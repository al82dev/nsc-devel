#include "nativesharp/LanguageService/LanguageService.h"

#include "nativesharp/Basic/Version.h"
#include "nativesharp/Compilation/PrecompiledProjectPreparation.h"
#include "nativesharp/Compilation/ProjectGraphLoader.h"
#include "nativesharp/Compilation/ProjectLoader.h"
#include "nativesharp/Frontend/ProjectCompilation.h"
#include "nativesharp/Frontend/ProjectMemberModel.h"
#include "nativesharp/Frontend/ProjectMethodBodyModel.h"
#include "nativesharp/Frontend/ProjectNameLookup.h"
#include "nativesharp/Frontend/ProjectNamespaceFunctionModel.h"
#include "nativesharp/Frontend/ProjectSyntaxUnit.h"
#include "nativesharp/Lexer/Keyword.h"
#include "nativesharp/Lexer/Token.h"
#include "nativesharp/Target/TargetInfo.h"
#include "Internal/IndexedCall.h"
#include "Internal/IndexedReference.h"
#include "Internal/LineBraceSummary.h"
#include "Internal/AnalysisSnapshotImplementation.h"
#include "Internal/Implementation.h"
#include "Internal/MemberCompletionAnalysis.h"
#include "Internal/MemberCompletionResolver.h"
#include "Internal/SemanticIndex.h"
#include "Internal/SourcePositions.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <mutex>
#include <optional>
#include <set>
#include <tuple>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace nativesharp::language_service
{
namespace
{
std::string pathKey(const std::filesystem::path& path)
{
    std::string key = path.lexically_normal().generic_string();
    std::ranges::transform(key, key.begin(),
                           [](unsigned char value)
                           {
                               return static_cast<char>(std::tolower(value));
                           });
    return key;
}

bool positionLess(TextPosition left, TextPosition right) noexcept
{
    return left.line < right.line || (left.line == right.line && left.character < right.character);
}

bool contains(TextRange range, TextPosition position) noexcept
{
    return !positionLess(position, range.start) && positionLess(position, range.end);
}

std::uint64_t rangeSize(TextRange range) noexcept
{
    return (static_cast<std::uint64_t>(range.end.line - range.start.line) << 32U) + range.end.character -
           (range.start.line == range.end.line ? range.start.character : 0U);
}

std::optional<LanguageLocation> languageLocation(SourcePositions& sources, FileId fileId, SourceRange range)
{
    const source::SourceFile* file = sources.file(fileId);
    if (file == nullptr || !range.isValid())
    {
        return std::nullopt;
    }
    const auto start = sources.position(*file, range.begin().offset());
    const auto end = sources.position(*file, range.end().offset());
    if (!start.has_value() || !end.has_value())
    {
        return std::nullopt;
    }
    return LanguageLocation{file->path(), TextRange{*start, *end}};
}

struct FileIdentifiers
{
    std::vector<const lexer::Token*> tokens;
    bool ordered = true;
};

using IdentifierIndex = std::unordered_map<std::uint32_t, FileIdentifiers>;

IdentifierIndex indexIdentifiers(const frontend::ProjectCompilation& compilation)
{
    IdentifierIndex files;
    for (const auto& unit : compilation.units())
    {
        if (!unit)
        {
            continue;
        }
        auto& file = files[unit->fileId().value()];
        for (const auto& token : unit->tokens())
        {
            if (token.kind() != lexer::TokenKind::Identifier || !token.range().isValid())
            {
                continue;
            }
            if (!file.tokens.empty() && file.tokens.back()->range().begin().offset() > token.range().begin().offset())
            {
                file.ordered = false;
            }
            file.tokens.push_back(&token);
        }
    }
    return files;
}

std::optional<LanguageLocation> identifierLocation(const IdentifierIndex& identifiers, SourcePositions& sources,
                                                   FileId fileId, SourceRange enclosingRange, std::string_view name)
{
    if (!enclosingRange.isValid() || name.empty())
    {
        return std::nullopt;
    }
    const auto found = identifiers.find(fileId.value());
    if (found == identifiers.end())
    {
        return std::nullopt;
    }
    const auto& file = found->second;
    auto it = file.tokens.begin();
    // Generated tokens may have nonmonotonic offsets. Keep their original precedence.
    if (file.ordered)
    {
        it = std::lower_bound(it, file.tokens.end(), enclosingRange.begin().offset(),
                              [](const lexer::Token* token, auto start)
                              {
                                  return token->range().begin().offset() < start;
                              });
    }
    for (; it != file.tokens.end(); ++it)
    {
        const auto range = (*it)->range();
        if (file.ordered && range.begin().offset() > enclosingRange.end().offset())
        {
            break;
        }
        if (range.begin().offset() >= enclosingRange.begin().offset() &&
            range.end().offset() <= enclosingRange.end().offset() && (*it)->lexeme() == name)
        {
            return languageLocation(sources, fileId, range);
        }
    }
    return std::nullopt;
}

using LocationKey = std::tuple<std::string, std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t>;

LocationKey locationKey(const LanguageLocation& location)
{
    const auto& range = location.range;
    return {pathKey(location.path), range.start.line, range.start.character, range.end.line, range.end.character};
}

bool validRenameIdentifier(std::string_view name)
{
    if (name.empty())
    {
        return false;
    }
    const auto start = [](unsigned char value)
    {
        return std::isalpha(value) != 0 || value == '_';
    };
    const auto part = [&](unsigned char value)
    {
        return start(value) || std::isdigit(value) != 0;
    };
    if (!start(static_cast<unsigned char>(name.front())))
    {
        return false;
    }
    if (!std::ranges::all_of(name.substr(1),
                             [&](char value)
                             {
                                 return part(static_cast<unsigned char>(value));
                             }))
    {
        return false;
    }
    return lexer::keywordKind(name) == lexer::TokenKind::Identifier;
}

std::optional<std::string> absolutePathKey(const std::filesystem::path& path)
{
    if (path.empty())
    {
        return std::nullopt;
    }
    std::error_code error;
    std::filesystem::path absolute = std::filesystem::absolute(path, error);
    if (error)
    {
        return std::nullopt;
    }
    return pathKey(absolute);
}

bool completionIdentifierPart(char value) noexcept
{
    const unsigned char byte = static_cast<unsigned char>(value);
    return std::isalnum(byte) != 0 || value == '_';
}

std::unordered_set<std::string> completionReservedNames(const frontend::ProjectCompilation* compilation)
{
    std::unordered_set<std::string> result;
    if (compilation == nullptr)
    {
        return result;
    }
    if (const frontend::ProjectMemberModel* members = compilation->memberModel())
    {
        for (const frontend::ClassMemberSymbol& member : members->members())
        {
            result.insert(member.name);
            if (!member.associatedName.empty())
            {
                result.insert(member.associatedName);
            }
        }
    }
    if (const frontend::ProjectNamespaceFunctionModel* functions = compilation->namespaceFunctionModel())
    {
        for (const frontend::NamespaceFunctionSymbol& function : functions->functions())
        {
            result.insert(function.name);
        }
        for (const frontend::NamespaceStateSymbol& state : functions->states())
        {
            result.insert(state.name);
        }
    }
    if (const frontend::ProjectNameLookup* names = compilation->nameLookup())
    {
        for (const frontend::NamedTypeDeclaration& type : names->namedTypes())
        {
            result.insert(type.identity.name());
        }
        for (const auto& module : names->modules())
        {
            if (module == nullptr)
            {
                continue;
            }
            std::vector<const frontend::NamespaceSymbol*> pending = {&module->globalNamespace().root()};
            for (std::size_t index = 0; index < pending.size(); ++index)
            {
                for (const auto& child : pending[index]->children())
                {
                    if (child == nullptr)
                    {
                        continue;
                    }
                    result.insert(std::string(child->name()));
                    pending.push_back(child.get());
                }
            }
        }
    }
    return result;
}

bool makeMemberCompletionOverlay(std::string_view text, const MemberCompletionRequest& request,
                                 const std::unordered_set<std::string>& reservedNames, std::string& overlay)
{
    const auto operatorOffset = byteOffsetForUtf16Position(text, request.operatorPosition);
    const auto caretOffset = byteOffsetForUtf16Position(text, request.caretPosition);
    if (!operatorOffset.has_value() || !caretOffset.has_value() || *operatorOffset >= text.size() ||
        *caretOffset > text.size())
    {
        return false;
    }
    std::size_t dotOffset = *operatorOffset;
    if (text[dotOffset] == '?' && dotOffset + 1 < text.size() && text[dotOffset + 1] == '.')
    {
        ++dotOffset;
    }
    if (text[dotOffset] != '.' || *caretOffset < dotOffset + 1)
    {
        return false;
    }
    for (std::size_t index = dotOffset + 1; index < *caretOffset; ++index)
    {
        if (!completionIdentifierPart(text[index]))
        {
            return false;
        }
    }
    std::string placeholder = "__nsc_member_completion_placeholder";
    while (text.find(placeholder) != std::string_view::npos || reservedNames.contains(placeholder))
    {
        placeholder.push_back('_');
    }
    overlay = std::string(text);
    overlay.insert(*caretOffset, placeholder);
    return true;
}

std::uint64_t completionClockNanoseconds() noexcept
{
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
            .count());
}

MemberCompletionResult finishMemberCompletionTiming(MemberCompletionResult result, std::uint64_t analysisNanoseconds,
                                                    std::uint64_t resolutionStarted)
{
    result.analysisNanoseconds = analysisNanoseconds;
    result.resolutionNanoseconds = completionClockNanoseconds() - resolutionStarted;
    return result;
}

std::string indentation(std::uint32_t depth, DocumentFormattingOptions options)
{
    if (options.insertSpaces)
    {
        return std::string(static_cast<std::size_t>(depth) * options.tabSize, ' ');
    }
    return std::string(depth, '\t');
}

LineBraceSummary summarizeBraces(std::string_view line, bool& blockComment)
{
    LineBraceSummary result;
    bool stringLiteral = false;
    bool characterLiteral = false;
    bool escaped = false;
    bool sawToken = false;
    for (std::size_t index = 0; index < line.size(); ++index)
    {
        const char value = line[index];
        const char next = index + 1 < line.size() ? line[index + 1] : '\0';
        if (blockComment)
        {
            if (value == '*' && next == '/')
            {
                blockComment = false;
                ++index;
            }
            continue;
        }
        if (stringLiteral || characterLiteral)
        {
            if (escaped)
            {
                escaped = false;
                continue;
            }
            if (value == '\\')
            {
                escaped = true;
                continue;
            }
            if (stringLiteral && value == '"')
            {
                stringLiteral = false;
            }
            if (characterLiteral && value == '\'')
            {
                characterLiteral = false;
            }
            continue;
        }
        if (value == '/' && next == '/')
        {
            break;
        }
        if (value == '/' && next == '*')
        {
            blockComment = true;
            ++index;
            continue;
        }
        if (value == '"')
        {
            stringLiteral = true;
            sawToken = true;
            continue;
        }
        if (value == '\'')
        {
            characterLiteral = true;
            sawToken = true;
            continue;
        }
        if (std::isspace(static_cast<unsigned char>(value)) != 0)
        {
            continue;
        }
        if (!sawToken)
        {
            result.beginsWithClose = value == '}';
        }
        sawToken = true;
        if (value == '{')
        {
            ++result.opens;
        }
        if (value == '}')
        {
            ++result.closes;
        }
    }
    return result;
}

bool containsInlineAssembly(std::string_view text)
{
    bool blockComment = false;
    bool lineComment = false;
    bool stringLiteral = false;
    bool characterLiteral = false;
    bool escaped = false;
    for (std::size_t index = 0; index < text.size(); ++index)
    {
        const char value = text[index];
        const char next = index + 1 < text.size() ? text[index + 1] : '\0';
        if (lineComment)
        {
            if (value == '\n')
            {
                lineComment = false;
            }
            continue;
        }
        if (blockComment)
        {
            if (value == '*' && next == '/')
            {
                blockComment = false;
                ++index;
            }
            continue;
        }
        if (stringLiteral || characterLiteral)
        {
            if (escaped)
            {
                escaped = false;
                continue;
            }
            if (value == '\\')
            {
                escaped = true;
                continue;
            }
            if (stringLiteral && value == '"')
            {
                stringLiteral = false;
            }
            if (characterLiteral && value == '\'')
            {
                characterLiteral = false;
            }
            continue;
        }
        if (value == '/' && next == '/')
        {
            lineComment = true;
            ++index;
            continue;
        }
        if (value == '/' && next == '*')
        {
            blockComment = true;
            ++index;
            continue;
        }
        if (value == '"')
        {
            stringLiteral = true;
            continue;
        }
        if (value == '\'')
        {
            characterLiteral = true;
            continue;
        }
        const unsigned char byte = static_cast<unsigned char>(value);
        if (std::isalpha(byte) == 0 && value != '_')
        {
            continue;
        }
        std::size_t end = index + 1;
        while (end < text.size())
        {
            const unsigned char part = static_cast<unsigned char>(text[end]);
            if (std::isalnum(part) == 0 && text[end] != '_')
            {
                break;
            }
            ++end;
        }
        if (text.substr(index, end - index) == "asm")
        {
            std::size_t brace = end;
            while (brace < text.size() && std::isspace(static_cast<unsigned char>(text[brace])) != 0)
            {
                ++brace;
            }
            if (brace < text.size() && text[brace] == '{')
            {
                return true;
            }
        }
        index = end - 1;
    }
    return false;
}

std::string formatDocumentText(std::string_view text, DocumentFormattingOptions options)
{
    if (containsInlineAssembly(text))
    {
        return std::string(text);
    }
    options.tabSize = std::clamp(options.tabSize, 1U, 16U);
    const std::string_view newline = text.find("\r\n") != std::string_view::npos ? "\r\n" : "\n";
    std::string result;
    result.reserve(text.size());
    std::uint32_t depth = 0;
    bool blockComment = false;
    std::size_t offset = 0;
    while (offset < text.size())
    {
        const std::size_t end = text.find('\n', offset);
        const bool hasNewline = end != std::string_view::npos;
        std::string_view line = text.substr(offset, (hasNewline ? end : text.size()) - offset);
        if (!line.empty() && line.back() == '\r')
        {
            line.remove_suffix(1);
        }
        while (!line.empty() && (line.back() == ' ' || line.back() == '\t'))
        {
            line.remove_suffix(1);
        }
        const std::size_t first = line.find_first_not_of(" \t");
        if (first != std::string_view::npos)
        {
            const std::string_view content = line.substr(first);
            bool scanBlockComment = blockComment;
            const LineBraceSummary summary = summarizeBraces(content, scanBlockComment);
            const std::uint32_t lineDepth = summary.beginsWithClose && depth > 0 ? depth - 1 : depth;
            result += indentation(lineDepth, options);
            result.append(content);
            blockComment = scanBlockComment;
            depth = summary.closes > depth + summary.opens ? 0 : depth + summary.opens - summary.closes;
        }
        if (hasNewline)
        {
            result.append(newline);
        }
        offset = hasNewline ? end + 1 : text.size();
    }
    return result;
}

LanguageSymbolKind typeSymbolKind(frontend::NamedTypeDeclarationKind kind) noexcept
{
    switch (kind)
    {
    case frontend::NamedTypeDeclarationKind::Class:
        return LanguageSymbolKind::Class;
    case frontend::NamedTypeDeclarationKind::Interface:
        return LanguageSymbolKind::Interface;
    case frontend::NamedTypeDeclarationKind::Struct:
        return LanguageSymbolKind::Struct;
    case frontend::NamedTypeDeclarationKind::Enum:
        return LanguageSymbolKind::Enum;
    case frontend::NamedTypeDeclarationKind::Delegate:
        return LanguageSymbolKind::Delegate;
    }
    return LanguageSymbolKind::Struct;
}

LanguageSymbolKind memberSymbolKind(frontend::ClassMemberKind kind) noexcept
{
    switch (kind)
    {
    case frontend::ClassMemberKind::Field:
        return LanguageSymbolKind::Field;
    case frontend::ClassMemberKind::Event:
        return LanguageSymbolKind::Event;
    case frontend::ClassMemberKind::Method:
        return LanguageSymbolKind::Method;
    case frontend::ClassMemberKind::Constructor:
        return LanguageSymbolKind::Constructor;
    case frontend::ClassMemberKind::Destructor:
        return LanguageSymbolKind::Destructor;
    }
    return LanguageSymbolKind::Field;
}

std::string callableDetail(std::string_view resultType, std::string_view qualifiedName,
                           std::span<const frontend::MethodParameterSymbol> parameters)
{
    std::string detail;
    if (!resultType.empty())
    {
        detail.append(resultType);
        detail.push_back(' ');
    }
    detail.append(qualifiedName);
    detail.push_back('(');
    for (std::size_t index = 0; index < parameters.size(); ++index)
    {
        if (index != 0)
        {
            detail.append(", ");
        }
        detail.append(parameters[index].typeKey);
        detail.push_back(' ');
        detail.append(parameters[index].name);
    }
    detail.push_back(')');
    return detail;
}

std::shared_ptr<SemanticIndex> buildSemanticIndex(std::shared_ptr<frontend::ProjectCompilation> compilation)
{
    auto index = std::make_shared<SemanticIndex>();
    index->compilation = std::move(compilation);
    const auto* names = index->compilation->nameLookup();
    const auto* members = index->compilation->memberModel();
    const auto* functions = index->compilation->namespaceFunctionModel();
    const auto* bodies = index->compilation->methodBodyModel();
    if (names == nullptr || members == nullptr || functions == nullptr || bodies == nullptr)
    {
        return index;
    }
    SourcePositions sources(index->compilation->sourceManager());
    const auto identifiers = indexIdentifiers(*index->compilation);

    const auto addSymbol = [&](LanguageSymbol symbol)
    {
        index->symbols.push_back(std::move(symbol));
        return index->symbols.size() - 1;
    };
    const auto makeSymbol = [&](std::string name, std::string qualifiedName, std::string detail,
                                LanguageSymbolKind kind, FileId fileId, SourceRange range) -> std::optional<std::size_t>
    {
        const auto location = languageLocation(sources, fileId, range);
        if (!location.has_value())
        {
            return std::nullopt;
        }
        const auto selection = identifierLocation(identifiers, sources, fileId, range, name);
        return addSymbol(LanguageSymbol{std::move(name), std::move(qualifiedName), std::move(detail), kind, *location,
                                        selection.has_value() ? selection->range : location->range,
                                        selection.has_value()});
    };

    std::vector<std::optional<std::size_t>> typeSymbols(names->namedTypes().size());
    const auto indexTypes = [&]()
    {
        for (std::size_t ordinal = 0; ordinal < names->namedTypes().size(); ++ordinal)
        {
            const auto& type = names->namedTypes()[ordinal];
            if (type.isPrecompiled)
            {
                continue;
            }
            const std::string qualified = type.identity.fullyQualifiedName();
            typeSymbols[ordinal] =
                makeSymbol(type.identity.name(), qualified,
                           std::string(frontend::namedTypeDeclarationKindName(type.kind)) + " " + qualified,
                           typeSymbolKind(type.kind), type.fileId, type.range);
        }
    };
    indexTypes();

    std::vector<std::optional<std::size_t>> memberSymbols(members->members().size());
    std::unordered_map<std::uint64_t, std::size_t> parameterSymbols;
    const auto indexMembers = [&]()
    {
        for (std::size_t ordinal = 0; ordinal < members->members().size(); ++ordinal)
        {
            const auto& member = members->members()[ordinal];
            if (member.isPrecompiled || member.isCompilerGenerated ||
                member.declaringTypeOrdinal >= names->namedTypes().size())
            {
                continue;
            }
            const std::string qualified =
                names->namedTypes()[member.declaringTypeOrdinal].identity.fullyQualifiedName() + "." + member.name;
            std::string detail = member.kind == frontend::ClassMemberKind::Method ||
                                         member.kind == frontend::ClassMemberKind::Constructor ||
                                         member.kind == frontend::ClassMemberKind::Destructor
                                     ? callableDetail(member.declaredTypeKey, qualified, member.parameters)
                                     : member.declaredTypeKey + " " + qualified;
            memberSymbols[ordinal] = makeSymbol(member.name, qualified, std::move(detail),
                                                memberSymbolKind(member.kind), member.fileId, member.range);
            for (std::size_t parameterOrdinal = 0; parameterOrdinal < member.parameters.size(); ++parameterOrdinal)
            {
                const auto& parameter = member.parameters[parameterOrdinal];
                const auto added = makeSymbol(parameter.name, qualified + "." + parameter.name,
                                              parameter.typeKey + " " + parameter.name, LanguageSymbolKind::Parameter,
                                              parameter.fileId, parameter.range);
                if (added.has_value())
                {
                    parameterSymbols.emplace((static_cast<std::uint64_t>(ordinal) << 32U) | parameterOrdinal, *added);
                }
            }
        }
    };
    indexMembers();

    std::vector<std::optional<std::size_t>> functionSymbols(functions->functions().size());
    const auto indexFunctions = [&]()
    {
        for (std::size_t ordinal = 0; ordinal < functions->functions().size(); ++ordinal)
        {
            const auto& function = functions->functions()[ordinal];
            if (function.isPrecompiled)
            {
                continue;
            }
            const std::string qualified =
                function.namespaceName.empty() ? function.name : function.namespaceName + "." + function.name;
            functionSymbols[ordinal] = makeSymbol(
                function.name, qualified, callableDetail(function.declaredTypeKey, qualified, function.parameters),
                LanguageSymbolKind::Function, function.fileId, function.range);
        }
    };
    indexFunctions();

    std::vector<std::optional<std::size_t>> stateSymbols(functions->states().size());
    const auto indexStates = [&]()
    {
        for (std::size_t ordinal = 0; ordinal < functions->states().size(); ++ordinal)
        {
            const auto& state = functions->states()[ordinal];
            if (state.isPrecompiled)
            {
                continue;
            }
            const std::string qualified =
                state.namespaceName.empty() ? state.name : state.namespaceName + "." + state.name;
            stateSymbols[ordinal] = makeSymbol(state.name, qualified, state.declaredTypeKey + " " + qualified,
                                               LanguageSymbolKind::Variable, state.fileId, state.range);
        }
    };
    indexStates();

    std::vector<std::optional<std::size_t>> localSymbols(bodies->locals().size());
    const auto indexLocals = [&]()
    {
        for (std::size_t ordinal = 0; ordinal < bodies->locals().size(); ++ordinal)
        {
            const auto& local = bodies->locals()[ordinal];
            const std::string qualified = "local::" + local.name;
            localSymbols[ordinal] = makeSymbol(local.name, qualified, local.typeKey + " " + local.name,
                                               LanguageSymbolKind::Variable, local.fileId, local.range);
        }
    };
    indexLocals();

    const auto addReference =
        [&](FileId fileId, SourceRange range, std::vector<std::size_t> targets, std::string_view name)
    {
        if (targets.empty())
        {
            return;
        }
        auto location = identifierLocation(identifiers, sources, fileId, range, name);
        const bool exact = location.has_value();
        if (!location.has_value())
        {
            location = languageLocation(sources, fileId, range);
        }
        if (location.has_value())
        {
            index->references.push_back({*location, std::move(targets), exact});
        }
    };
    const auto addCall = [&](const ast::AstNode* syntax, const LanguageSymbol& symbol,
                             std::span<const frontend::MethodParameterSymbol> parameters,
                             std::span<const std::size_t> ordinals)
    {
        if (syntax == nullptr || !syntax->range().isValid())
        {
            return;
        }
        const auto location = languageLocation(sources, syntax->range().begin().fileId(), syntax->range());
        if (!location.has_value())
        {
            return;
        }
        IndexedCall indexed{*location,
                            SignatureInformation{symbol.detail, {}},
                            {},
                            std::vector<std::size_t>(ordinals.begin(), ordinals.end())};
        for (const auto& parameter : parameters)
        {
            indexed.signature.parameters.push_back(parameter.typeKey + " " + parameter.name);
        }
        for (const ast::AstNode* argument : syntax->children())
        {
            if (argument == nullptr)
            {
                continue;
            }
            const auto argumentLocation =
                languageLocation(sources, argument->range().begin().fileId(), argument->range());
            if (argumentLocation.has_value())
            {
                indexed.argumentRanges.push_back(argumentLocation->range);
            }
        }
        index->calls.push_back(std::move(indexed));
    };
    const auto indexTypeReferences = [&]()
    {
        for (const auto& binding : names->bindings())
        {
            if (binding.syntax == nullptr || !binding.targetTypeOrdinal.has_value())
            {
                continue;
            }
            const std::size_t target = *binding.targetTypeOrdinal;
            if (target < typeSymbols.size() && typeSymbols[target].has_value())
            {
                addReference(binding.fileId, binding.syntax->range(), {*typeSymbols[target]},
                             index->symbols[*typeSymbols[target]].name);
            }
        }
    };
    indexTypeReferences();
    const auto indexNameReferences = [&]()
    {
        for (const auto& binding : bodies->nameBindings())
        {
            if (binding.syntax == nullptr)
            {
                continue;
            }
            std::vector<std::size_t> targets;
            if (binding.localOrdinal.has_value() && *binding.localOrdinal < localSymbols.size() &&
                localSymbols[*binding.localOrdinal].has_value())
            {
                targets.push_back(*localSymbols[*binding.localOrdinal]);
            }
            if (binding.parameterOrdinal.has_value())
            {
                const std::uint64_t key =
                    (static_cast<std::uint64_t>(binding.methodMemberOrdinal) << 32U) | *binding.parameterOrdinal;
                if (const auto found = parameterSymbols.find(key); found != parameterSymbols.end())
                {
                    targets.push_back(found->second);
                }
            }
            for (const std::size_t member : binding.candidateMemberOrdinals)
            {
                if (member < memberSymbols.size() && memberSymbols[member].has_value())
                {
                    targets.push_back(*memberSymbols[member]);
                }
            }
            addReference(binding.syntax->range().begin().fileId(), binding.syntax->range(), std::move(targets),
                         binding.name);
        }
    };
    indexNameReferences();
    const auto indexMemberCalls = [&]()
    {
        for (const auto& call : bodies->calls())
        {
            if (call.syntax == nullptr || !call.selectedMemberOrdinal.has_value())
            {
                continue;
            }
            const std::size_t member = *call.selectedMemberOrdinal;
            if (member < memberSymbols.size() && memberSymbols[member].has_value())
            {
                const ast::AstNode* callee = call.syntax->first() != nullptr ? call.syntax->first() : call.syntax;
                addReference(callee->range().begin().fileId(), callee->range(), {*memberSymbols[member]},
                             call.methodName);
                addCall(call.syntax, index->symbols[*memberSymbols[member]], members->members()[member].parameters,
                        call.selectedArgumentParameterOrdinals);
            }
        }
    };
    indexMemberCalls();
    const auto indexFunctionReferences = [&]()
    {
        for (const auto& reference : functions->referenceBindings())
        {
            if (reference.calleeSyntax == nullptr)
            {
                continue;
            }
            std::vector<std::size_t> targets;
            for (const std::size_t function : reference.candidateFunctionOrdinals)
            {
                if (function < functionSymbols.size() && functionSymbols[function].has_value())
                {
                    targets.push_back(*functionSymbols[function]);
                }
            }
            addReference(reference.fileId, reference.calleeSyntax->range(), std::move(targets),
                         reference.writtenName.substr(reference.writtenName.find_last_of('.') + 1));
        }
    };
    indexFunctionReferences();
    const auto indexStateReferences = [&]()
    {
        for (const auto& reference : functions->stateReferenceBindings())
        {
            if (reference.expressionSyntax == nullptr)
            {
                continue;
            }
            std::vector<std::size_t> targets;
            for (const std::size_t state : reference.candidateStateOrdinals)
            {
                if (state < stateSymbols.size() && stateSymbols[state].has_value())
                {
                    targets.push_back(*stateSymbols[state]);
                }
            }
            addReference(reference.fileId, reference.expressionSyntax->range(), std::move(targets),
                         reference.writtenName.substr(reference.writtenName.find_last_of('.') + 1));
        }
    };
    indexStateReferences();
    const auto indexNamespaceFunctionCalls = [&]()
    {
        for (const auto& call : bodies->namespaceFunctionCalls())
        {
            if (call.syntax == nullptr || !call.selectedFunctionOrdinal.has_value())
            {
                continue;
            }
            const std::size_t function = *call.selectedFunctionOrdinal;
            if (function >= functionSymbols.size() || !functionSymbols[function].has_value())
            {
                continue;
            }
            const ast::AstNode* callee = call.syntax->first() != nullptr ? call.syntax->first() : call.syntax;
            addReference(callee->range().begin().fileId(), callee->range(), {*functionSymbols[function]},
                         call.writtenName.substr(call.writtenName.find_last_of('.') + 1));
            addCall(call.syntax, index->symbols[*functionSymbols[function]],
                    functions->functions()[function].parameters, call.selectedArgumentParameterOrdinals);
        }
    };
    indexNamespaceFunctionCalls();

    // Keep ordinals in discovery order. Overload queries merge their lists
    // by ordinal so a reference with multiple targets is visited only once.
    index->referencesBySymbol.resize(index->symbols.size());
    for (std::size_t i = 0; i < index->symbols.size(); ++i)
    {
        const auto& symbol = index->symbols[i];
        index->files[pathKey(symbol.location.path)].symbols.push_back(i);
        if (symbol.kind == LanguageSymbolKind::Method || symbol.kind == LanguageSymbolKind::Function)
        {
            index->overloads[symbol.qualifiedName].push_back(i);
        }
    }
    for (std::size_t i = 0; i < index->references.size(); ++i)
    {
        const auto& reference = index->references[i];
        index->files[pathKey(reference.location.path)].references.push_back(i);
        for (const auto target : reference.targetSymbolIndices)
        {
            if (target >= index->symbols.size())
            {
                continue;
            }
            auto& ordinals = index->referencesBySymbol[target];
            if (ordinals.empty() || ordinals.back() != i)
            {
                ordinals.push_back(i);
            }
        }
    }
    return index;
}

const IndexedReference* bestReferenceAt(const SemanticIndex& index, const std::filesystem::path& path,
                                        TextPosition position)
{
    const std::string wanted = pathKey(path);
    const IndexedReference* best = nullptr;
    const auto file = index.files.find(wanted);
    if (file == index.files.end())
    {
        return nullptr;
    }
    for (const auto ordinal : file->second.references)
    {
        const auto& reference = index.references[ordinal];
        if (!contains(reference.location.range, position))
        {
            continue;
        }
        if (best == nullptr || rangeSize(reference.location.range) < rangeSize(best->location.range) ||
            (rangeSize(reference.location.range) == rangeSize(best->location.range) &&
             reference.targetSymbolIndices.size() < best->targetSymbolIndices.size()))
        {
            best = &reference;
        }
    }
    return best;
}

std::vector<std::size_t> targetIndicesAt(const SemanticIndex& index, const std::filesystem::path& path,
                                         TextPosition position)
{
    std::vector<std::size_t> result;
    if (const IndexedReference* reference = bestReferenceAt(index, path, position))
    {
        result = reference->targetSymbolIndices;
    }
    else
    {
        const auto file = index.files.find(pathKey(path));
        if (file == index.files.end())
        {
            return result;
        }
        for (const auto ordinal : file->second.symbols)
        {
            if (contains(index.symbols[ordinal].selectionRange, position))
            {
                result.push_back(ordinal);
            }
        }
    }
    if (result.empty())
    {
        return result;
    }
    const LanguageSymbol& selected = index.symbols[result.front()];
    if (selected.kind == LanguageSymbolKind::Method || selected.kind == LanguageSymbolKind::Function)
    {
        std::unordered_set<std::size_t> included(result.begin(), result.end());
        for (const auto ordinal : index.overloads.at(selected.qualifiedName))
        {
            if (index.symbols[ordinal].kind == selected.kind && included.insert(ordinal).second)
            {
                result.push_back(ordinal);
            }
        }
    }
    return result;
}

std::vector<std::size_t> referenceOrdinals(const SemanticIndex& index, const std::vector<std::size_t>& targets)
{
    std::vector<std::size_t> result;
    for (const auto target : targets)
    {
        if (target >= index.referencesBySymbol.size())
        {
            continue;
        }
        const auto& ordinals = index.referencesBySymbol[target];
        result.insert(result.end(), ordinals.begin(), ordinals.end());
    }
    if (targets.size() > 1)
    {
        std::ranges::sort(result);
        result.erase(std::unique(result.begin(), result.end()), result.end());
    }
    return result;
}
} // namespace

AnalysisSnapshot::AnalysisSnapshot(std::shared_ptr<Implementation> implementation) noexcept
    : implementation_(std::move(implementation))
{
}

bool AnalysisSnapshot::available() const noexcept
{
    return implementation_ != nullptr;
}

AnalysisTimings AnalysisSnapshot::timings() const noexcept
{
    return implementation_ ? implementation_->timings : AnalysisTimings{};
}

std::uint64_t AnalysisSnapshot::generation() const noexcept
{
    return implementation_ != nullptr ? implementation_->generation : 0;
}

const std::filesystem::path& AnalysisSnapshot::projectPath() const noexcept
{
    static const std::filesystem::path empty;
    return implementation_ != nullptr ? implementation_->projectPath : empty;
}

std::optional<std::int64_t> AnalysisSnapshot::analyzedDocumentVersion(const std::filesystem::path& path) const
{
    if (implementation_ == nullptr)
    {
        return std::nullopt;
    }
    const auto key = absolutePathKey(path);
    if (!key.has_value())
    {
        return std::nullopt;
    }
    const auto found = implementation_->documentVersions.find(*key);
    if (found == implementation_->documentVersions.end())
    {
        return std::nullopt;
    }
    return found->second;
}

bool AnalysisSnapshot::currentAnalysisSucceeded() const noexcept
{
    return implementation_ != nullptr && implementation_->currentAnalysisSucceeded;
}

bool AnalysisSnapshot::semanticModelAvailable() const noexcept
{
    return implementation_ != nullptr && implementation_->semanticIndex != nullptr;
}

bool AnalysisSnapshot::usedPreviousSemanticModel() const noexcept
{
    return implementation_ != nullptr && implementation_->usedPreviousSemanticModel;
}

bool AnalysisSnapshot::cancelled() const noexcept
{
    return implementation_ != nullptr && implementation_->cancelled;
}

std::string_view AnalysisSnapshot::error() const noexcept
{
    return implementation_ != nullptr ? std::string_view(implementation_->error) : std::string_view{};
}

std::span<const LanguageDiagnostic> AnalysisSnapshot::diagnostics() const noexcept
{
    return implementation_ != nullptr ? std::span<const LanguageDiagnostic>(implementation_->diagnostics)
                                      : std::span<const LanguageDiagnostic>{};
}

std::vector<LanguageSymbol> AnalysisSnapshot::documentSymbols(const std::filesystem::path& path) const
{
    std::vector<LanguageSymbol> result;
    if (implementation_ == nullptr || implementation_->semanticIndex == nullptr)
    {
        return result;
    }
    const std::string wanted = pathKey(path);
    for (const LanguageSymbol& symbol : implementation_->semanticIndex->symbols)
    {
        if (pathKey(symbol.location.path) == wanted)
        {
            result.push_back(symbol);
        }
    }
    return result;
}

std::vector<LanguageSymbol> AnalysisSnapshot::workspaceSymbols(std::string_view query, std::size_t limit) const
{
    std::vector<LanguageSymbol> result;
    if (implementation_ == nullptr || implementation_->semanticIndex == nullptr || limit == 0)
    {
        return result;
    }
    std::string needle(query);
    std::ranges::transform(needle, needle.begin(),
                           [](unsigned char value)
                           {
                               return static_cast<char>(std::tolower(value));
                           });
    for (const LanguageSymbol& symbol : implementation_->semanticIndex->symbols)
    {
        std::string candidate = symbol.qualifiedName;
        std::ranges::transform(candidate, candidate.begin(),
                               [](unsigned char value)
                               {
                                   return static_cast<char>(std::tolower(value));
                               });
        if (needle.empty() || candidate.find(needle) != std::string::npos)
        {
            result.push_back(symbol);
            if (result.size() == limit)
            {
                break;
            }
        }
    }
    return result;
}

std::optional<LanguageSymbol> AnalysisSnapshot::symbolAt(const std::filesystem::path& path, TextPosition position) const
{
    if (implementation_ == nullptr || implementation_->semanticIndex == nullptr)
    {
        return std::nullopt;
    }
    const std::string wanted = pathKey(path);
    const IndexedReference* bestReference = bestReferenceAt(*implementation_->semanticIndex, path, position);
    if (bestReference != nullptr && !bestReference->targetSymbolIndices.empty())
    {
        return implementation_->semanticIndex->symbols[bestReference->targetSymbolIndices.front()];
    }

    const LanguageSymbol* bestSymbol = nullptr;
    for (const LanguageSymbol& symbol : implementation_->semanticIndex->symbols)
    {
        if (pathKey(symbol.location.path) != wanted || !contains(symbol.selectionRange, position))
        {
            continue;
        }
        if (bestSymbol == nullptr || rangeSize(symbol.selectionRange) < rangeSize(bestSymbol->selectionRange))
        {
            bestSymbol = &symbol;
        }
    }
    return bestSymbol != nullptr ? std::optional<LanguageSymbol>(*bestSymbol) : std::nullopt;
}

std::vector<LanguageLocation> AnalysisSnapshot::definitions(const std::filesystem::path& path,
                                                            TextPosition position) const
{
    std::vector<LanguageLocation> result;
    if (implementation_ == nullptr || implementation_->semanticIndex == nullptr)
    {
        return result;
    }
    const IndexedReference* bestReference = bestReferenceAt(*implementation_->semanticIndex, path, position);
    if (bestReference != nullptr)
    {
        for (const std::size_t target : bestReference->targetSymbolIndices)
        {
            if (target < implementation_->semanticIndex->symbols.size())
            {
                result.push_back(implementation_->semanticIndex->symbols[target].location);
            }
        }
        return result;
    }
    if (const auto symbol = symbolAt(path, position))
    {
        result.push_back(symbol->location);
    }
    return result;
}

std::vector<CompletionItem> AnalysisSnapshot::completions(const std::filesystem::path& path, std::string_view prefix,
                                                          std::size_t limit) const
{
    std::vector<CompletionItem> result;
    if (implementation_ == nullptr || implementation_->semanticIndex == nullptr || limit == 0)
    {
        return result;
    }
    std::string needle(prefix);
    std::ranges::transform(needle, needle.begin(),
                           [](unsigned char value)
                           {
                               return static_cast<char>(std::tolower(value));
                           });
    const std::string wanted = pathKey(path);
    std::unordered_set<std::string> seen;
    for (const LanguageSymbol& symbol : implementation_->semanticIndex->symbols)
    {
        if ((symbol.kind == LanguageSymbolKind::Variable || symbol.kind == LanguageSymbolKind::Parameter) &&
            pathKey(symbol.location.path) != wanted)
        {
            continue;
        }
        std::string candidate = symbol.name;
        std::ranges::transform(candidate, candidate.begin(),
                               [](unsigned char value)
                               {
                                   return static_cast<char>(std::tolower(value));
                               });
        if (!needle.empty() && !candidate.starts_with(needle))
        {
            continue;
        }
        const std::string identity = symbol.name + "\n" + symbol.detail;
        if (!seen.insert(identity).second)
        {
            continue;
        }
        result.push_back({symbol.name, symbol.detail, symbol.kind});
        if (result.size() == limit)
        {
            break;
        }
    }
    std::ranges::sort(result,
                      [](const CompletionItem& left, const CompletionItem& right)
                      {
                          return left.label < right.label || (left.label == right.label && left.detail < right.detail);
                      });
    return result;
}

MemberCompletionResult AnalysisSnapshot::memberCompletions(const MemberCompletionRequest& request) const
{
    const std::uint64_t resolutionStarted = completionClockNanoseconds();
    MemberCompletionResult result;
    if (request.cancellationCheck && request.cancellationCheck())
    {
        result.status = MemberCompletionStatus::Cancelled;
        return finishMemberCompletionTiming(std::move(result), 0, resolutionStarted);
    }
    if (implementation_ == nullptr)
    {
        result.status = MemberCompletionStatus::Unavailable;
        return finishMemberCompletionTiming(std::move(result), 0, resolutionStarted);
    }
    const auto projectKey = absolutePathKey(request.projectPath);
    const auto snapshotProjectKey = absolutePathKey(implementation_->projectPath);
    const auto documentKey = absolutePathKey(request.documentPath);
    if (!projectKey.has_value() || !snapshotProjectKey.has_value() || *projectKey != *snapshotProjectKey ||
        !documentKey.has_value())
    {
        result.status = MemberCompletionStatus::Unavailable;
        return finishMemberCompletionTiming(std::move(result), implementation_->analysisNanoseconds, resolutionStarted);
    }
    const auto version = implementation_->documentVersions.find(*documentKey);
    if (version == implementation_->documentVersions.end() || version->second != request.documentVersion)
    {
        result.status = MemberCompletionStatus::StaleDocument;
        return finishMemberCompletionTiming(std::move(result), implementation_->analysisNanoseconds, resolutionStarted);
    }
    if (implementation_->currentCompilation == nullptr)
    {
        result.status = MemberCompletionStatus::Incomplete;
        return finishMemberCompletionTiming(std::move(result), implementation_->analysisNanoseconds, resolutionStarted);
    }
    result = MemberCompletionResolver(*implementation_->currentCompilation, request).resolve();
    if (request.cancellationCheck && request.cancellationCheck())
    {
        result.entries.clear();
        result.status = MemberCompletionStatus::Cancelled;
    }
    return finishMemberCompletionTiming(std::move(result), implementation_->analysisNanoseconds, resolutionStarted);
}

std::optional<SignatureHelp> AnalysisSnapshot::signatureHelp(const std::filesystem::path& path,
                                                             TextPosition position) const
{
    if (implementation_ == nullptr || implementation_->semanticIndex == nullptr)
    {
        return std::nullopt;
    }
    const std::string wanted = pathKey(path);
    const IndexedCall* best = nullptr;
    for (const IndexedCall& call : implementation_->semanticIndex->calls)
    {
        if (pathKey(call.location.path) != wanted || !contains(call.location.range, position))
        {
            continue;
        }
        if (best == nullptr || rangeSize(call.location.range) < rangeSize(best->location.range))
        {
            best = &call;
        }
    }
    if (best == nullptr)
    {
        return std::nullopt;
    }
    std::size_t argument = 0;
    for (std::size_t index = 0; index < best->argumentRanges.size(); ++index)
    {
        if (contains(best->argumentRanges[index], position))
        {
            argument = index;
            break;
        }
        if (!positionLess(position, best->argumentRanges[index].end))
        {
            argument = index + 1;
        }
    }
    std::size_t parameter = argument;
    if (argument < best->argumentParameterOrdinals.size())
    {
        parameter = best->argumentParameterOrdinals[argument];
    }
    if (!best->signature.parameters.empty())
    {
        parameter = std::min(parameter, best->signature.parameters.size() - 1);
    }
    return SignatureHelp{{best->signature}, 0, parameter};
}

std::vector<LanguageLocation> AnalysisSnapshot::references(const std::filesystem::path& path, TextPosition position,
                                                           bool includeDeclaration) const
{
    std::vector<LanguageLocation> result;
    if (implementation_ == nullptr || implementation_->semanticIndex == nullptr)
    {
        return result;
    }
    const SemanticIndex& index = *implementation_->semanticIndex;
    const std::vector<std::size_t> targets = targetIndicesAt(index, path, position);
    if (targets.empty())
    {
        return result;
    }
    std::set<LocationKey> seen;
    const auto append = [&](const LanguageLocation& location)
    {
        if (seen.insert(locationKey(location)).second)
        {
            result.push_back(location);
        }
    };
    if (includeDeclaration)
    {
        for (const std::size_t target : targets)
        {
            if (target < index.symbols.size())
            {
                append({index.symbols[target].location.path, index.symbols[target].selectionRange});
            }
        }
    }
    for (const auto ordinal : referenceOrdinals(index, targets))
    {
        append(index.references[ordinal].location);
    }
    return result;
}

std::optional<TextRange> AnalysisSnapshot::prepareRename(const std::filesystem::path& path, TextPosition position) const
{
    if (implementation_ == nullptr || implementation_->semanticIndex == nullptr)
    {
        return std::nullopt;
    }
    const SemanticIndex& index = *implementation_->semanticIndex;
    const std::vector<std::size_t> targets = targetIndicesAt(index, path, position);
    if (targets.empty() || std::ranges::any_of(targets,
                                               [&](std::size_t target)
                                               {
                                                   return target >= index.symbols.size() ||
                                                          !index.symbols[target].renameable;
                                               }))
    {
        return std::nullopt;
    }
    if (const IndexedReference* reference = bestReferenceAt(index, path, position))
    {
        return reference->exactIdentifierRange ? std::optional<TextRange>(reference->location.range) : std::nullopt;
    }
    return index.symbols[targets.front()].selectionRange;
}

RenameResult AnalysisSnapshot::rename(const std::filesystem::path& path, TextPosition position,
                                      std::string_view newName) const
{
    RenameResult result;
    if (!validRenameIdentifier(newName))
    {
        result.error = "the new name is not a valid NativeSharp identifier";
        return result;
    }
    if (implementation_ == nullptr || implementation_->semanticIndex == nullptr)
    {
        result.error = "no semantic model is available";
        return result;
    }
    const SemanticIndex& index = *implementation_->semanticIndex;
    const std::vector<std::size_t> targets = targetIndicesAt(index, path, position);
    if (targets.empty() || !prepareRename(path, position).has_value())
    {
        result.error = "the selected symbol cannot be renamed safely";
        return result;
    }
    std::set<LocationKey> seen;
    const auto append = [&](const LanguageLocation& location)
    {
        if (seen.insert(locationKey(location)).second)
        {
            result.edits.push_back({location, std::string(newName)});
        }
    };
    for (const std::size_t target : targets)
    {
        append({index.symbols[target].location.path, index.symbols[target].selectionRange});
    }
    for (const auto ordinal : referenceOrdinals(index, targets))
    {
        const auto& reference = index.references[ordinal];
        if (!reference.exactIdentifierRange)
        {
            result.edits.clear();
            result.error = "a reference does not have an exact identifier range";
            return result;
        }
        append(reference.location);
    }
    result.allowed = !result.edits.empty();
    if (!result.allowed)
    {
        result.error = "the selected symbol has no editable occurrences";
    }
    return result;
}

std::vector<LanguageSemanticToken> AnalysisSnapshot::semanticTokens(const std::filesystem::path& path) const
{
    std::vector<LanguageSemanticToken> result;
    if (implementation_ == nullptr || implementation_->semanticIndex == nullptr)
    {
        return result;
    }
    const SemanticIndex& index = *implementation_->semanticIndex;
    const std::string wanted = pathKey(path);
    using TokenKey = std::tuple<std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t, LanguageSymbolKind, bool>;
    std::set<TokenKey> seen;
    const auto append = [&](TextRange range, LanguageSymbolKind kind, bool declaration)
    {
        if (seen.emplace(range.start.line, range.start.character, range.end.line, range.end.character, kind,
                         declaration)
                .second)
        {
            result.push_back({range, kind, declaration});
        }
    };
    const auto file = index.files.find(wanted);
    if (file == index.files.end())
    {
        return result;
    }
    for (const auto ordinal : file->second.symbols)
    {
        const auto& symbol = index.symbols[ordinal];
        if (symbol.renameable)
        {
            append(symbol.selectionRange, symbol.kind, true);
        }
    }
    for (const auto ordinal : file->second.references)
    {
        const auto& reference = index.references[ordinal];
        if (!reference.exactIdentifierRange || reference.targetSymbolIndices.empty())
        {
            continue;
        }
        const std::size_t target = reference.targetSymbolIndices.front();
        if (target < index.symbols.size())
        {
            append(reference.location.range, index.symbols[target].kind, false);
        }
    }
    std::ranges::sort(result,
                      [](const LanguageSemanticToken& left, const LanguageSemanticToken& right)
                      {
                          return positionLess(left.range.start, right.range.start) ||
                                 (left.range.start == right.range.start &&
                                  positionLess(left.range.end, right.range.end));
                      });
    return result;
}

LanguageService::LanguageService() : implementation_(std::make_unique<Implementation>())
{
}

LanguageService::LanguageService(LanguageService&&) noexcept = default;
LanguageService& LanguageService::operator=(LanguageService&&) noexcept = default;
LanguageService::~LanguageService() = default;

LanguageServiceIdentity LanguageService::identity() const noexcept
{
    return LanguageServiceIdentity{kCompilerReleaseVersion, kCompilerStage,
                                   target::TargetInfo::WindowsX64().llvmTriple(), kCompilerBuildId,
                                   kAnalysisAbiVersion};
}

bool LanguageService::openDocument(const std::filesystem::path& path, std::string text, std::int64_t version,
                                   std::string& error)
{
    error.clear();
    const auto keyedPath = Implementation::documentKey(path);
    if (!keyedPath.has_value() || version < 0)
    {
        error = version < 0 ? "document version cannot be negative" : "document path is invalid";
        return false;
    }
    std::scoped_lock lock(implementation_->mutex);
    if (implementation_->documents.contains(keyedPath->first))
    {
        error = "document is already open";
        return false;
    }
    implementation_->documents.emplace(
        keyedPath->first,
        Implementation::StoredDocument{keyedPath->second, std::make_shared<const std::string>(std::move(text)),
                                       ++implementation_->documentRevision, version});
    return true;
}

bool LanguageService::updateDocument(const std::filesystem::path& path, std::string text, std::int64_t version,
                                     std::string& error)
{
    error.clear();
    const auto keyedPath = Implementation::documentKey(path);
    if (!keyedPath.has_value() || version < 0)
    {
        error = version < 0 ? "document version cannot be negative" : "document path is invalid";
        return false;
    }
    std::scoped_lock lock(implementation_->mutex);
    const auto found = implementation_->documents.find(keyedPath->first);
    if (found == implementation_->documents.end())
    {
        error = "document is not open";
        return false;
    }
    if (version <= found->second.version)
    {
        error = "document version is not newer than the current version";
        return false;
    }
    found->second.text = std::make_shared<const std::string>(std::move(text));
    found->second.version = version;
    found->second.revision = ++implementation_->documentRevision;
    return true;
}

bool LanguageService::closeDocument(const std::filesystem::path& path) noexcept
{
    const auto keyedPath = Implementation::documentKey(path);
    if (!keyedPath.has_value())
    {
        return false;
    }
    std::scoped_lock lock(implementation_->mutex);
    if (!implementation_->documents.erase(keyedPath->first))
    {
        return false;
    }
    ++implementation_->documentRevision;
    return true;
}

std::optional<DocumentSnapshot> LanguageService::document(const std::filesystem::path& path) const
{
    const auto keyedPath = Implementation::documentKey(path);
    if (!keyedPath.has_value())
    {
        return std::nullopt;
    }
    std::scoped_lock lock(implementation_->mutex);
    const auto found = implementation_->documents.find(keyedPath->first);
    if (found == implementation_->documents.end())
    {
        return std::nullopt;
    }
    return DocumentSnapshot{found->second.path, *found->second.text, found->second.version};
}

std::optional<LanguageTextEdit> LanguageService::formatDocument(const std::filesystem::path& path,
                                                                DocumentFormattingOptions options) const
{
    const auto snapshot = document(path);
    if (!snapshot.has_value())
    {
        return std::nullopt;
    }
    std::string formatted = formatDocumentText(snapshot->text, options);
    if (formatted == snapshot->text)
    {
        return std::nullopt;
    }
    const auto end = utf16PositionForOffset(snapshot->text, snapshot->text.size());
    if (!end.has_value())
    {
        return std::nullopt;
    }
    return LanguageTextEdit{LanguageLocation{snapshot->path, TextRange{{0, 0}, *end}}, std::move(formatted)};
}

std::vector<LanguageCodeAction> LanguageService::codeActions(const std::filesystem::path& path, TextRange range,
                                                             std::span<const std::string> diagnosticCodes,
                                                             DocumentFormattingOptions options) const
{
    std::vector<LanguageCodeAction> result;
    const auto snapshot = document(path);
    if (!snapshot.has_value())
    {
        return result;
    }

    const bool unexpectedCharacter = std::ranges::find(diagnosticCodes, "UnexpectedCharacter") != diagnosticCodes.end();
    if (unexpectedCharacter)
    {
        const auto begin = byteOffsetForUtf16Position(snapshot->text, range.start);
        const auto end = byteOffsetForUtf16Position(snapshot->text, range.end);
        if (begin.has_value() && end.has_value() && *begin < *end)
        {
            LanguageCodeAction action;
            action.title = "Remove unexpected character";
            action.kind = LanguageCodeActionKind::QuickFix;
            action.preferred = false;
            action.diagnosticCodes.push_back("UnexpectedCharacter");
            action.edits.push_back(LanguageTextEdit{LanguageLocation{snapshot->path, range}, {}});
            result.push_back(std::move(action));
        }
    }

    if (auto edit = formatDocument(path, options))
    {
        LanguageCodeAction action;
        action.title = "Format NativeSharp document";
        action.kind = LanguageCodeActionKind::SourceFixAll;
        action.edits.push_back(std::move(*edit));
        result.push_back(std::move(action));
    }
    return result;
}

std::size_t LanguageService::documentCount() const noexcept
{
    std::scoped_lock lock(implementation_->mutex);
    return implementation_->documents.size();
}

AnalysisSnapshot LanguageService::analyzeProject(const std::filesystem::path& project, std::size_t jobs,
                                                 std::function<bool()> cancellationCheck)
{
    const std::uint64_t analysisStarted = completionClockNanoseconds();
    auto result = std::make_shared<AnalysisSnapshot::Implementation>();
    result->generation = implementation_->nextGeneration.fetch_add(1, std::memory_order_relaxed);
    const auto keyedProject = Implementation::documentKey(project);
    if (!keyedProject.has_value())
    {
        result->error = "project path is invalid";
        result->analysisNanoseconds = completionClockNanoseconds() - analysisStarted;
        result->timings.totalNanoseconds = result->analysisNanoseconds;
        return AnalysisSnapshot(std::move(result));
    }
    result->projectPath = keyedProject->second;

    // Record only paths actually requested by this project. An edit in a
    // different project must not cancel an otherwise current analysis.
    struct Inputs
    {
        std::mutex mutex;
        std::unordered_set<std::string> paths;
    };

    auto inputs = std::make_shared<Inputs>();
    std::shared_ptr<const SourceGraphSnapshot> previousGraph;
    std::shared_ptr<const frontend::ProjectBodyCache> previousBodies;
    std::uint64_t revision;
    std::unordered_map<std::string, std::shared_ptr<const std::string>> overlays;
    {
        std::scoped_lock lock(implementation_->mutex);
        revision = implementation_->documentRevision;
        const auto previous = implementation_->lastProjectSnapshots.find(keyedProject->first);
        if (previous != implementation_->lastProjectSnapshots.end())
        {
            previousGraph = previous->second.implementation_->sourceGraph;
            previousBodies = previous->second.implementation_->bodyCache;
        }
        overlays.reserve(implementation_->documents.size());
        for (const auto& [key, document] : implementation_->documents)
        {
            overlays.emplace(key, document.text);
            result->documentVersions.emplace(key, document.version);
        }
    }

    auto compilation = std::make_shared<frontend::ProjectCompilation>();
    const std::size_t effectiveJobs = std::max<std::size_t>(jobs, 1);
    const ::nativesharp::compilation::ProjectLoadOptions loadOptions;
    result->projectLoadOptions = loadOptions;
    ::nativesharp::compilation::ProjectLoader projectLoader;
    projectLoader.trackSourceDescriptors();
    ::nativesharp::compilation::ProjectGraphLoader graphLoader(
        effectiveJobs,
        [&projectLoader, loadOptions](const std::filesystem::path& path, std::string& loadError)
        {
            return projectLoader.load(path, loadOptions, loadError);
        });
    compilation->setCompilationJobs(effectiveJobs);
    compilation->setProjectLoadOptions(loadOptions);
    compilation->setCancellationCheck(cancellationCheck);
    compilation->setSourceBufferProvider(
        [inputs, overlays = std::move(overlays)](const std::filesystem::path& path) -> std::optional<std::string>
        {
            const auto keyedPath = Implementation::documentKey(path);
            if (!keyedPath.has_value())
            {
                return std::nullopt;
            }
            {
                std::scoped_lock lock(inputs->mutex);
                inputs->paths.insert(keyedPath->first);
            }
            const auto found = overlays.find(keyedPath->first);
            return found != overlays.end() ? std::optional<std::string>(*found->second) : std::nullopt;
        });

    result->currentCompilation = compilation;
    const auto compilationStarted = completionClockNanoseconds();
    std::optional<::nativesharp::compilation::ProjectGraph> graph;
    std::error_code canonicalError;
    if (previousGraph &&
        std::filesystem::canonical(result->projectPath, canonicalError) == previousGraph->graph.rootProjectFile() &&
        !canonicalError &&
        std::ranges::all_of(previousGraph->graph.projects(),
                            [&](const auto& node)
                            {
                                return previousGraph->loader.sourceProjectUnchanged(node);
                            }))
    {
        graph = previousGraph->graph;
        result->sourceGraph = previousGraph;
        result->timings.reusedSourceGraph = true;
    }
    else
    {
        graph = graphLoader.load(result->projectPath, result->error);
        if (graph && std::ranges::all_of(graph->projects(),
                                         [](const auto& node)
                                         {
                                             return node.libraryReferences().empty() &&
                                                    node.cppLibraryReferences().empty() && node.sdkReferences().empty();
                                         }))
        {
            result->sourceGraph = std::make_shared<SourceGraphSnapshot>(SourceGraphSnapshot{projectLoader, *graph});
        }
    }
    frontend::ProjectBodyReuse reuse{*compilation, result->timings.reusedSourceGraph ? previousBodies : nullptr, {}};
    result->currentAnalysisSucceeded = graph.has_value() &&
                                       ::nativesharp::compilation::preparePrecompiledProject(
                                           std::move(*graph), loadOptions, *compilation, result->error) &&
                                       compilation->compileEditorMethodBodies(result->projectPath, result->error,
                                                                              result->sourceGraph ? &reuse : nullptr);
    if (const auto* model = compilation->methodBodyModel())
    {
        const auto& stats = model->callableAnalysisStatistics();
        result->timings.analyzedBodies = stats.callablesAnalyzed;
        result->timings.reusedBodies = stats.callablesReused;
        result->timings.invalidatedProjects = reuse.invalidatedProjects;
    }
    if (result->currentAnalysisSucceeded && !compilation->diagnostics().hasErrors())
    {
        result->bodyCache = std::move(reuse.current);
    }
    result->timings.compilationNanoseconds = completionClockNanoseconds() - compilationStarted;
    result->cancelled = cancellationCheck && cancellationCheck();
    result->analysisNanoseconds = completionClockNanoseconds() - analysisStarted;
    SourcePositions diagnosticPositions(compilation->sourceManager());
    for (const diagnostics::Diagnostic& diagnostic : compilation->diagnostics().diagnostics())
    {
        if (auto converted = makeLanguageDiagnostic(diagnostic, diagnosticPositions))
        {
            result->diagnostics.push_back(std::move(*converted));
        }
    }

    std::shared_ptr<SemanticIndex> candidate;
    if (!result->cancelled && result->currentAnalysisSucceeded && !compilation->diagnostics().hasErrors())
    {
        const auto indexStarted = completionClockNanoseconds();
        candidate = buildSemanticIndex(compilation);
        result->timings.indexNanoseconds = completionClockNanoseconds() - indexStarted;
    }
    if (cancellationCheck && cancellationCheck())
    {
        result->cancelled = true;
    }

    // Release displaced compilations after unlocking. Never call the workspace
    // cancellation predicate while holding the language-service mutex.
    AnalysisSnapshot displaced;
    std::shared_ptr<SemanticIndex> displacedIndex;
    const auto waitStarted = completionClockNanoseconds();
    std::scoped_lock lock(implementation_->mutex);
    const auto publicationStarted = completionClockNanoseconds();
    result->timings.publicationWaitNanoseconds = publicationStarted - waitStarted;
    auto& snapshots = implementation_->lastProjectSnapshots;
    const auto resident = snapshots.find(keyedProject->first);
    if (resident != snapshots.end() && resident->second.generation() > result->generation)
    {
        result->cancelled = true;
    }
    if (revision != implementation_->documentRevision)
    {
        std::scoped_lock inputsLock(inputs->mutex);
        for (const auto& path : inputs->paths)
        {
            const auto current = implementation_->documents.find(path);
            if (current == implementation_->documents.end() ? result->documentVersions.contains(path)
                                                            : current->second.revision > revision)
            {
                result->cancelled = true;
                break;
            }
        }
    }
    if (result->cancelled)
    {
        result->currentAnalysisSucceeded = false;
    }
    if (candidate && !result->cancelled)
    {
        result->semanticIndex = std::move(candidate);
        auto& lastGood = implementation_->lastGoodSemantic[keyedProject->first];
        displacedIndex = std::exchange(lastGood, result->semanticIndex);
    }
    else
    {
        const auto previous = implementation_->lastGoodSemantic.find(keyedProject->first);
        if (previous != implementation_->lastGoodSemantic.end())
        {
            result->semanticIndex = previous->second;
            result->usedPreviousSemanticModel = true;
        }
    }
    AnalysisSnapshot snapshot(result);
    if (!result->cancelled)
    {
        displaced = std::exchange(snapshots[keyedProject->first], snapshot);
    }
    const auto finished = completionClockNanoseconds();
    result->timings.publicationNanoseconds = finished - publicationStarted;
    result->timings.totalNanoseconds = finished - analysisStarted;
    return snapshot;
}

MemberCompletionResult LanguageService::memberCompletions(const MemberCompletionRequest& request, std::size_t jobs)
{
    const std::uint64_t resolutionStarted = completionClockNanoseconds();
    MemberCompletionResult result;
    if (request.cancellationCheck && request.cancellationCheck())
    {
        result.status = MemberCompletionStatus::Cancelled;
        return finishMemberCompletionTiming(std::move(result), 0, resolutionStarted);
    }
    const auto project = Implementation::documentKey(request.projectPath);
    const auto document = Implementation::documentKey(request.documentPath);
    if (!project.has_value() || !document.has_value())
    {
        result.status = MemberCompletionStatus::Unavailable;
        return finishMemberCompletionTiming(std::move(result), 0, resolutionStarted);
    }
    AnalysisSnapshot residentSnapshot;
    std::shared_ptr<const std::string> activeText;
    {
        std::scoped_lock lock(implementation_->mutex);
        const auto active = implementation_->documents.find(document->first);
        if (active == implementation_->documents.end() || active->second.version != request.documentVersion)
        {
            result.status = MemberCompletionStatus::StaleDocument;
            return finishMemberCompletionTiming(std::move(result), 0, resolutionStarted);
        }
        activeText = active->second.text;
        const auto resident = implementation_->lastProjectSnapshots.find(project->first);
        if (resident != implementation_->lastProjectSnapshots.end())
        {
            residentSnapshot = resident->second;
        }
    }
    if (residentSnapshot.implementation_ != nullptr && residentSnapshot.implementation_->currentCompilation != nullptr)
    {
        result = MemberCompletionResolver(*residentSnapshot.implementation_->currentCompilation, request, *activeText)
                     .resolve();
        return finishMemberCompletionTiming(std::move(result), 0, resolutionStarted);
    }

    AnalysisSnapshot currentSnapshot = analyzeProject(request.projectPath, jobs, request.cancellationCheck);
    result = currentSnapshot.memberCompletions(request);
    if (result.status != MemberCompletionStatus::Incomplete)
    {
        return result;
    }
    const std::uint64_t currentAnalysisNanoseconds = result.analysisNanoseconds;
    const std::unordered_set<std::string> reservedNames = completionReservedNames(
        currentSnapshot.implementation_ != nullptr ? currentSnapshot.implementation_->currentCompilation.get()
                                                   : nullptr);
    result = {};
    std::unordered_map<std::string, std::shared_ptr<const std::string>> overlays;
    {
        std::scoped_lock lock(implementation_->mutex);
        const auto active = implementation_->documents.find(document->first);
        if (active == implementation_->documents.end() || active->second.version != request.documentVersion)
        {
            result.status = MemberCompletionStatus::StaleDocument;
            return finishMemberCompletionTiming(std::move(result), currentAnalysisNanoseconds, resolutionStarted);
        }
        activeText = active->second.text;
        for (const auto& [key, stored] : implementation_->documents)
        {
            overlays.emplace(key, stored.text);
        }
    }
    const auto documentVersionIsCurrent = [&]
    {
        std::scoped_lock lock(implementation_->mutex);
        const auto current = implementation_->documents.find(document->first);
        return current != implementation_->documents.end() && current->second.version == request.documentVersion;
    };
    auto completionText = std::make_shared<std::string>();
    if (!makeMemberCompletionOverlay(*activeText, request, reservedNames, *completionText))
    {
        result.status = MemberCompletionStatus::InvalidPosition;
        return finishMemberCompletionTiming(std::move(result), currentAnalysisNanoseconds, resolutionStarted);
    }
    overlays[document->first] = std::move(completionText);
    std::string error;
    const std::uint64_t analysisStarted = completionClockNanoseconds();
    std::shared_ptr<frontend::ProjectCompilation> compilation =
        analyzeMemberCompletionOverlay(project->second, std::move(overlays), jobs, request.cancellationCheck, error);
    const std::uint64_t analysisNanoseconds =
        currentAnalysisNanoseconds + (completionClockNanoseconds() - analysisStarted);
    if (request.cancellationCheck && request.cancellationCheck())
    {
        result.status = MemberCompletionStatus::Cancelled;
        return finishMemberCompletionTiming(std::move(result), analysisNanoseconds, resolutionStarted);
    }
    if (!documentVersionIsCurrent())
    {
        result.status = MemberCompletionStatus::StaleDocument;
        return finishMemberCompletionTiming(std::move(result), analysisNanoseconds, resolutionStarted);
    }
    if (compilation == nullptr)
    {
        result.status = MemberCompletionStatus::Incomplete;
        return finishMemberCompletionTiming(std::move(result), analysisNanoseconds, resolutionStarted);
    }
    const std::uint64_t resolverStarted = completionClockNanoseconds();
    result = MemberCompletionResolver(*compilation, request).resolve();
    if (request.cancellationCheck && request.cancellationCheck())
    {
        result.entries.clear();
        result.status = MemberCompletionStatus::Cancelled;
    }
    else if (!documentVersionIsCurrent())
    {
        result.entries.clear();
        result.status = MemberCompletionStatus::StaleDocument;
    }
    return finishMemberCompletionTiming(std::move(result), analysisNanoseconds, resolverStarted);
}
} // namespace nativesharp::language_service
