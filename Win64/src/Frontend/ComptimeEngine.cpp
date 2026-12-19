#include "nativesharp/Frontend/ComptimeEngine.h"
#include "Internal/ComptimeScan.h"
#include "Internal/IntegerExpression.h"
#include "Internal/ComptimeFunctionEvaluator.h"
#include "Internal/ComptimeCapabilityCall.h"
#include "nativesharp/Basic/Sha256.h"
#include "nativesharp/Language/MetaprogrammingSemantics.h"

#include <algorithm>
#include <charconv>
#include <cstdlib>
#include <fstream>
#include <limits>
#include <optional>
#include <span>

namespace nativesharp::frontend
{
namespace
{

using internal::asciiAlnum;
using internal::asciiAlpha;
using internal::asciiDigit;
using internal::asciiSpace;
using internal::identifierByte;
using internal::IntegerExpression;

bool startsWord(std::string_view source, std::size_t offset, std::string_view word)
{
    if (source.substr(offset, word.size()) != word)
    {
        return false;
    }
    if (offset != 0 && identifierByte(source[offset - 1]))
    {
        return false;
    }
    const std::size_t after = offset + word.size();
    return after >= source.size() || !identifierByte(source[after]);
}

std::string_view trim(std::string_view text) noexcept
{
    while (!text.empty() && asciiSpace(text.front()))
    {
        text.remove_prefix(1);
    }
    while (!text.empty() && asciiSpace(text.back()))
    {
        text.remove_suffix(1);
    }
    return text;
}

bool attributeIdentity(std::string_view text) noexcept
{
    if (text.empty() || (!asciiAlpha(text.front()) && text.front() != '_'))
    {
        return false;
    }
    for (const char value : text)
    {
        // NS304-T11-F08: a generic attribute identity carries `<...>` type arguments and `::`
        // module qualifiers. They are validated (consteval, non-ref-like, closed) downstream;
        // here we only admit the spelling so the identity can be matched and serialized.
        if (!identifierByte(value) && value != '.' && value != '<' && value != '>' && value != ',' && value != ':' &&
            value != ' ')
        {
            return false;
        }
    }
    return true;
}

std::optional<std::string_view> optionValue(std::string_view text, std::string_view option)
{
    const std::string needle = std::string(option) + "(";
    const std::size_t begin = text.find(needle);
    if (begin == std::string_view::npos)
    {
        return std::nullopt;
    }
    const std::size_t valueBegin = begin + needle.size();
    const std::size_t end = text.find(')', valueBegin);
    if (end == std::string_view::npos)
    {
        return std::nullopt;
    }
    return trim(text.substr(valueBegin, end - valueBegin));
}

bool parseConstantArguments(std::string_view text, std::vector<std::string>& arguments, std::string& error)
{
    text = trim(text);
    if (text.empty())
    {
        return true;
    }
    std::size_t begin = 0;
    bool string = false;
    bool escaped = false;
    for (std::size_t cursor = 0; cursor <= text.size(); ++cursor)
    {
        const char value = cursor < text.size() ? text[cursor] : ',';
        if (string)
        {
            if (escaped)
            {
                escaped = false;
            }
            else if (value == '\\')
            {
                escaped = true;
            }
            else if (value == '"')
            {
                string = false;
            }
            continue;
        }
        if (value == '"')
        {
            string = true;
            continue;
        }
        if (value != ',')
        {
            continue;
        }
        const std::string_view item = trim(text.substr(begin, cursor - begin));
        const bool quoted = item.size() >= 2 && item.front() == '"' && item.back() == '"';
        const bool boolean = item == "true" || item == "false";
        // NS304-T13-F06: `nameof(Identifier)` in an attribute argument is a string constant carrying
        // the identifier's spelling. Normalize it to the bare spelling so the consumer sees a name.
        const bool nameofString = item.size() >= 8 && item.starts_with("nameof(") && item.ends_with(")");
        std::size_t digit = (!item.empty() && (item.front() == '+' || item.front() == '-')) ? 1 : 0;
        bool integer = digit < item.size();
        for (; integer && digit < item.size(); ++digit)
        {
            integer = asciiDigit(item[digit]);
        }
        if ((!quoted && !boolean && !integer && !nameofString) || string)
        {
            error = "attribute arguments must be string, boolean, or integer constants";
            return false;
        }
        if (nameofString)
        {
            arguments.emplace_back(item.substr(7, item.size() - 8));
        }
        else
        {
            arguments.emplace_back(item);
        }
        begin = cursor + 1;
    }
    return true;
}

bool findAuthoredDiagnosticEnd(std::string_view source, std::size_t cursor, std::string_view directiveName,
                               std::size_t& open, std::size_t& end, std::string& error)
{
    open = cursor + directiveName.size();
    while (open < source.size() && asciiSpace(source[open]))
    {
        ++open;
    }
    if (open == source.size() || source[open] != '(')
    {
        error = "expected '(' after " + std::string(directiveName);
        return false;
    }
    std::size_t close = open + 1;
    unsigned depth = 1;
    bool quoted = false;
    bool escaped = false;
    for (; close < source.size() && depth != 0; ++close)
    {
        const char value = source[close];
        if (quoted)
        {
            if (escaped)
            {
                escaped = false;
            }
            else if (value == '\\')
            {
                escaped = true;
            }
            else if (value == '"')
            {
                quoted = false;
            }
            continue;
        }
        if (value == '"')
        {
            quoted = true;
            continue;
        }
        if (value == '(')
        {
            ++depth;
        }
        else if (value == ')')
        {
            --depth;
        }
    }
    if (depth != 0)
    {
        error = "unterminated authored diagnostic";
        return false;
    }
    end = close;
    return true;
}

bool parseAttributeDirective(std::string_view payload, std::size_t offset, std::size_t length,
                             ComptimeAttributeDirective& directive, std::string& error)
{
    payload = trim(payload);
    directive.offset = offset;
    directive.length = length;
    if (payload.starts_with("attribute "))
    {
        directive.isDefinition = true;
        payload.remove_prefix(10);
        payload = trim(payload);
        const std::size_t separator = payload.find_first_of(" \t\r\n");
        const std::string_view identity = payload.substr(0, separator);
        if (!attributeIdentity(identity))
        {
            error = "invalid attribute definition identity";
            return false;
        }
        directive.identity.assign(identity);
        const std::string_view options =
            separator == std::string_view::npos ? std::string_view{} : payload.substr(separator + 1);
        const auto targets = optionValue(options, "targets");
        if (!targets.has_value())
        {
            error = "attribute definition requires targets(...)";
            return false;
        }
        std::size_t begin = 0;
        while (begin <= targets->size())
        {
            const std::size_t pipe = targets->find('|', begin);
            const std::string_view target = trim(targets->substr(begin, pipe - begin));
            if (target == "type")
            {
                directive.targets.push_back(ComptimeAttributeTarget::Type);
            }
            else if (target == "field")
            {
                directive.targets.push_back(ComptimeAttributeTarget::Field);
            }
            else if (target == "method")
            {
                directive.targets.push_back(ComptimeAttributeTarget::Method);
            }
            else if (target == "function")
            {
                directive.targets.push_back(ComptimeAttributeTarget::Function);
            }
            else
            {
                error = "unknown attribute target '" + std::string(target) + "'";
                return false;
            }
            if (pipe == std::string_view::npos)
            {
                break;
            }
            begin = pipe + 1;
        }
        if (const auto repeatable = optionValue(options, "repeatable"); repeatable.has_value())
        {
            if (*repeatable == "true")
            {
                directive.repeatable = true;
            }
            else if (*repeatable != "false")
            {
                error = "repeatable(...) expects true or false";
                return false;
            }
        }
        if (const auto retention = optionValue(options, "retention"); retention.has_value())
        {
            if (*retention == "runtime")
            {
                directive.retention = ComptimeAttributeRetention::NativeRuntimeSection;
            }
            else if (*retention != "compiletime")
            {
                error = "retention(...) expects compiletime or runtime";
                return false;
            }
        }
        return true;
    }

    const std::size_t open = payload.find('(');
    const std::size_t close = payload.rfind(')');
    const std::string_view identity = trim(payload.substr(0, open));
    if (!attributeIdentity(identity))
    {
        error = "invalid attribute use identity";
        return false;
    }
    if ((open == std::string_view::npos) != (close == std::string_view::npos) ||
        (open != std::string_view::npos && close != payload.size() - 1))
    {
        error = "malformed attribute constant argument list";
        return false;
    }
    directive.identity.assign(identity);
    return open == std::string_view::npos ||
           parseConstantArguments(payload.substr(open + 1, close - open - 1), directive.constantArguments, error);
}

bool parseAuthoredDiagnostic(std::string_view source, std::size_t cursor, std::string_view directiveName,
                             const std::vector<MacroExpansionRecord>& macroExpansions,
                             ComptimeAuthoredDiagnostic& diagnostic, std::size_t& end, std::string& error)
{
    std::size_t open = 0;
    if (!findAuthoredDiagnosticEnd(source, cursor, directiveName, open, end, error))
    {
        return false;
    }
    std::vector<std::string> arguments;
    if (!parseConstantArguments(source.substr(open + 1, end - open - 2), arguments, error))
    {
        return false;
    }
    if (arguments.size() < 2 || arguments.size() > 4 || arguments[0].size() < 2 || arguments[0].front() != '"' ||
        arguments[0].back() != '"' || arguments[1].size() < 2 || arguments[1].front() != '"' ||
        arguments[1].back() != '"')
    {
        error = "authored diagnostic expects string message, string package code, and optional span offset/length";
        return false;
    }
    diagnostic.message = arguments[0].substr(1, arguments[0].size() - 2);
    diagnostic.code = arguments[1].substr(1, arguments[1].size() - 2);
    const std::size_t separator = diagnostic.code.find('-');
    const std::string package = separator == std::string::npos ? std::string{} : diagnostic.code.substr(0, separator);
    if (!language::validPackageDiagnosticCode(package, diagnostic.code))
    {
        error = "package diagnostic code cannot be empty or collide with NS3xxx";
        return false;
    }
    diagnostic.offset = cursor;
    diagnostic.length = end - cursor;
    if (arguments.size() >= 3)
    {
        std::size_t parsed = 0;
        const auto converted = std::from_chars(arguments[2].data(), arguments[2].data() + arguments[2].size(), parsed);
        if (converted.ec != std::errc{} || converted.ptr != arguments[2].data() + arguments[2].size())
        {
            error = "diagnostic span offset must be a non-negative integer";
            return false;
        }
        diagnostic.offset = parsed;
    }
    if (arguments.size() == 4)
    {
        std::size_t parsed = 0;
        const auto converted = std::from_chars(arguments[3].data(), arguments[3].data() + arguments[3].size(), parsed);
        if (converted.ec != std::errc{} || converted.ptr != arguments[3].data() + arguments[3].size())
        {
            error = "diagnostic span length must be a non-negative integer";
            return false;
        }
        diagnostic.length = parsed;
    }
    if (diagnostic.offset > source.size() || diagnostic.length > source.size() - diagnostic.offset)
    {
        error = "authored diagnostic span lies outside its source file";
        return false;
    }
    diagnostic.severity = directiveName == "#compile_warning" ? ComptimeDiagnosticSeverity::Warning
                          : directiveName == "#compile_note"  ? ComptimeDiagnosticSeverity::Note
                                                              : ComptimeDiagnosticSeverity::Error;
    for (const MacroExpansionRecord& expansion : macroExpansions)
    {
        diagnostic.notes.push_back("expanded from macro '" + expansion.macroName + "' at byte " +
                                   std::to_string(expansion.invocationOffset));
    }
    return true;
}

// EN: LKF-342: `limit` is the memory budget left. The input used to be read whole and compared
//     with the budget afterwards, so a large file or variable was copied into memory first; it is
//     now refused before it is copied, and a file is read at most one byte past the limit.
// ES: LKF-342: `limit` es el presupuesto de memoria restante. La entrada se leía completa y se
//     comparaba después, así que un archivo o una variable grande se copiaba antes a memoria; ahora
//     se rechaza antes de copiarla, y de un archivo se lee como mucho un byte más que el límite.
bool readCapabilityInput(std::string_view kind, const std::string& identity, const ComptimeExecutionContext& context,
                         std::size_t limit, std::string& content, std::string& error)
{
    static constexpr std::string_view budgetExceeded = "comptime memory budget exceeded while reading declared input";
    if (kind == "file")
    {
        const std::filesystem::path relative(identity);
        if (relative.is_absolute() || identity.find("..") != std::string::npos)
        {
            error = "comptime file capability must be project-relative and cannot escape its root";
            return false;
        }
        const std::filesystem::path path = (context.sourceDirectory / relative).lexically_normal();
        std::ifstream stream(path, std::ios::binary);
        if (!stream)
        {
            error = "cannot read declared comptime file '" + identity + "'";
            return false;
        }
        std::error_code sizeError;
        const std::uintmax_t size = std::filesystem::file_size(path, sizeError);
        if (!sizeError && size > limit)
        {
            error = std::string(budgetExceeded);
            return false;
        }
        content.clear();
        char buffer[4096];
        while (stream)
        {
            stream.read(buffer, sizeof(buffer));
            const std::size_t count = static_cast<std::size_t>(stream.gcount());
            if (count > limit - std::min(content.size(), limit))
            {
                content.clear();
                error = std::string(budgetExceeded);
                return false;
            }
            content.append(buffer, count);
        }
        return true;
    }

#if defined(_WIN32)
    char* value = nullptr;
    std::size_t valueLength = 0;
    const errno_t environmentError = _dupenv_s(&value, &valueLength, identity.c_str());
    if (environmentError != 0 || value == nullptr)
    {
        error = "declared comptime environment variable is unset: '" + identity + "'";
        return false;
    }
    const std::size_t length = valueLength == 0 ? 0 : valueLength - 1;
    if (length > limit)
    {
        std::free(value);
        error = std::string(budgetExceeded);
        return false;
    }
    content.assign(value, length);
    std::free(value);
    return true;
#else
    const char* value = std::getenv(identity.c_str());
    if (value == nullptr)
    {
        error = "declared comptime environment variable is unset: '" + identity + "'";
        return false;
    }
    const std::string environmentValue(value);
    if (environmentValue.size() > limit)
    {
        error = std::string(budgetExceeded);
        return false;
    }
    content = environmentValue;
    return true;
#endif
}

// Only call-shaped identifiers need function-source cache dependencies.
bool containsFunctionCall(std::string_view expression)
{
    for (std::size_t i = 0; i < expression.size(); ++i)
    {
        if (!asciiAlpha(expression[i]) && expression[i] != '_')
        {
            continue;
        }
        if (i != 0 && identifierByte(expression[i - 1]))
        {
            continue;
        }
        std::size_t end = i + 1;
        while (end < expression.size() && identifierByte(expression[end]))
        {
            ++end;
        }
        while (end < expression.size() && asciiSpace(expression[end]))
        {
            ++end;
        }
        if (end < expression.size() && expression[end] == '(')
        {
            return true;
        }
    }
    return false;
}

std::string comptimeCacheKey(std::string_view expression)
{
    std::string payload = "nativesharp-comptime-expression-v1\n";
    payload.append(expression);
    const auto bytes = std::span(reinterpret_cast<const std::uint8_t*>(payload.data()), payload.size());
    return basic::sha256Hex(basic::sha256(bytes));
}

std::string digestText(std::string_view text)
{
    const auto bytes = std::span(reinterpret_cast<const std::uint8_t*>(text.data()), text.size());
    return basic::sha256Hex(basic::sha256(bytes));
}

bool declaredCapability(std::span<const std::pair<std::string, std::string>> declarations, std::string_view kind,
                        std::string_view identity)
{
    return std::ranges::any_of(declarations,
                               [&](const auto& declaration)
                               {
                                   return declaration.first == kind && declaration.second == identity;
                               });
}

bool resolveCapabilityCalls(std::string_view expression,
                            std::span<const std::pair<std::string, std::string>> declarations,
                            const ComptimeExecutionContext& context, std::string& resolved,
                            std::vector<ComptimeDependency>& dependencies, std::size_t& memoryUsed,
                            std::size_t maximumMemoryBytes, std::string& error)
{
    resolved.assign(expression);
    using internal::ComptimeCapabilityCall;
    static constexpr ComptimeCapabilityCall calls[] = {{"file_i64", "file"}, {"env_i64", "env"}};
    for (const ComptimeCapabilityCall call : calls)
    {
        std::size_t search = 0;
        while ((search = resolved.find(call.name, search)) != std::string::npos)
        {
            std::size_t cursor = search + call.name.size();
            while (cursor < resolved.size() && asciiSpace(resolved[cursor]))
            {
                ++cursor;
            }
            if (cursor >= resolved.size() || resolved[cursor] != '(')
            {
                search += call.name.size();
                continue;
            }
            ++cursor;
            while (cursor < resolved.size() && asciiSpace(resolved[cursor]))
            {
                ++cursor;
            }
            if (cursor >= resolved.size() || resolved[cursor] != '"')
            {
                error = std::string(call.name) + " requires one string literal identity";
                return false;
            }
            const std::size_t identityBegin = ++cursor;
            while (cursor < resolved.size() && resolved[cursor] != '"')
            {
                ++cursor;
            }
            if (cursor == resolved.size())
            {
                error = "unterminated capability identity";
                return false;
            }
            const std::string identity = resolved.substr(identityBegin, cursor - identityBegin);
            ++cursor;
            while (cursor < resolved.size() && asciiSpace(resolved[cursor]))
            {
                ++cursor;
            }
            if (cursor >= resolved.size() || resolved[cursor] != ')')
            {
                error = std::string(call.name) + " accepts exactly one argument";
                return false;
            }
            const std::size_t callEnd = cursor + 1;
            if (!declaredCapability(declarations, call.kind, identity))
            {
                error = "comptime capability '" + std::string(call.kind) + ":" + identity + "' was not declared";
                return false;
            }

            std::string content;
            const std::size_t remaining = maximumMemoryBytes - std::min(memoryUsed, maximumMemoryBytes);
            if (!readCapabilityInput(call.kind, identity, context, remaining, content, error))
            {
                return false;
            }
            if (content.size() > maximumMemoryBytes - std::min(memoryUsed, maximumMemoryBytes))
            {
                error = "comptime memory budget exceeded while reading declared input";
                return false;
            }
            memoryUsed += content.size();
            std::string_view number = trim(content);
            std::int64_t parsed = 0;
            const auto converted = std::from_chars(number.data(), number.data() + number.size(), parsed);
            if (converted.ec != std::errc{} || converted.ptr != number.data() + number.size())
            {
                error = "declared comptime input '" + identity + "' is not a signed integer";
                return false;
            }
            dependencies.push_back({std::string(call.kind), identity, digestText(content)});
            const std::string replacement = std::to_string(parsed);
            resolved.replace(search, callEnd - search, replacement);
            search += replacement.size();
        }
    }
    if (resolved.find("clock_i64") != std::string::npos || resolved.find("random_i64") != std::string::npos ||
        resolved.find("ffi") != std::string::npos)
    {
        error = context.hermetic ? "hermetic comptime forbids clock, randomness, and FFI capabilities"
                                 : "non-hermetic clock/random/FFI execution requires an out-of-profile host provider";
        return false;
    }
    return true;
}

std::string reproducibilityDigestOf(const ComptimeResult& result)
{
    std::string payload = "nativesharp-comptime-result-v1\n";
    payload.append(result.source);
    payload.push_back('\n');
    for (const ComptimeDependency& dependency : result.dependencies)
    {
        payload.append(dependency.kind).push_back(':');
        payload.append(dependency.identity).push_back(':');
        payload.append(dependency.digest).push_back('\n');
    }
    for (const ComptimeEvaluation& evaluation : result.evaluations)
    {
        payload.append("value:").append(std::to_string(evaluation.value)).push_back('\n');
    }
    for (const ComptimeAttributeDirective& attribute : result.attributes)
    {
        payload.append(attribute.isDefinition ? "attribute-definition:" : "attribute-use:");
        payload.append(attribute.identity).push_back(':');
        for (const std::string& argument : attribute.constantArguments)
        {
            payload.append(argument).push_back(',');
        }
        payload.push_back('\n');
    }
    for (const ComptimeAuthoredDiagnostic& diagnostic : result.authoredDiagnostics)
    {
        payload.append("diagnostic:").append(diagnostic.code).push_back(':');
        payload.append(diagnostic.message).push_back('\n');
    }
    const auto bytes = std::span(reinterpret_cast<const std::uint8_t*>(payload.data()), payload.size());
    return basic::sha256Hex(basic::sha256(bytes));
}
} // namespace

std::optional<ComptimeCache::Entry> ComptimeCache::find(std::string_view key) const
{
    std::lock_guard lock(mutex_);
    const auto found = entries_.find(std::string(key));
    return found == entries_.end() ? std::nullopt : std::optional<Entry>(found->second);
}

void ComptimeCache::store(std::string key, Entry entry)
{
    std::lock_guard lock(mutex_);
    entries_.insert_or_assign(std::move(key), entry);
}

std::size_t ComptimeCache::size() const
{
    std::lock_guard lock(mutex_);
    return entries_.size();
}

ComptimeEngine::ComptimeEngine(ComptimeLimits limits, std::shared_ptr<ComptimeCache> cache,
                               ComptimeExecutionContext context) noexcept
    : limits_(limits), cache_(std::move(cache)), context_(std::move(context))
{
}

bool ComptimeEngine::cancellationRequested(ComptimeResult& result) const
{
    if (!context_.cancellationRequested || !context_.cancellationRequested())
    {
        return false;
    }
    result.error = "comptime evaluation cancelled";
    return true;
}

bool ComptimeEngine::initializeExecution(std::string_view& source, ComptimeResult& result) const
{
    if (source.size() > limits_.maximumSourceBytes)
    {
        result.error = "comptime source byte limit exceeded";
        return false;
    }
    if (source.size() > limits_.maximumMemoryBytes)
    {
        result.error = "comptime memory budget exceeded by source buffer";
        return false;
    }
    result.memoryUsed = source.size();
    if (cancellationRequested(result))
    {
        return false;
    }
    MacroExpansionResult macros = MacroExpansionEngine(limits_.maximumMacroExpansions).expand(source);
    if (!macros.success)
    {
        result.error = macros.error;
        return false;
    }
    result.source = std::move(macros.source);
    result.macroExpansions = std::move(macros.expansions);
    source = result.source;
    if (result.source.size() > limits_.maximumMemoryBytes)
    {
        result.error = "comptime memory budget exceeded by macro expansion";
        return false;
    }
    result.memoryUsed = result.source.size();
    return true;
}

bool ComptimeEngine::advanceScanState(std::string_view source, std::size_t& cursor, Scan& state, bool& escaped)
{
    const char current = source[cursor];
    const char next = cursor + 1 < source.size() ? source[cursor + 1] : '\0';
    if (state == Scan::LineComment)
    {
        if (current == '\n')
        {
            state = Scan::Code;
        }
        return true;
    }
    if (state == Scan::BlockComment)
    {
        if (current == '*' && next == '/')
        {
            state = Scan::Code;
            ++cursor;
        }
        return true;
    }
    if (state == Scan::String || state == Scan::Character)
    {
        if (escaped)
        {
            escaped = false;
            return true;
        }
        if (current == '\\')
        {
            escaped = true;
            return true;
        }
        if ((state == Scan::String && current == '"') || (state == Scan::Character && current == '\''))
        {
            state = Scan::Code;
        }
        return true;
    }
    if (current == '/' && next == '/')
    {
        state = Scan::LineComment;
        ++cursor;
        return true;
    }
    if (current == '/' && next == '*')
    {
        state = Scan::BlockComment;
        ++cursor;
        return true;
    }
    if (current == '"')
    {
        state = Scan::String;
        return true;
    }
    if (current == '\'')
    {
        state = Scan::Character;
        return true;
    }
    return false;
}

bool ComptimeEngine::processCapabilityDirective(std::string_view source, std::size_t& cursor, ComptimeResult& result,
                                                bool& matched) const
{
    matched = source.substr(cursor, 11) == "#capability";
    if (!matched)
    {
        return true;
    }
    std::size_t open = cursor + 11;
    while (open < source.size() && asciiSpace(source[open]))
    {
        ++open;
    }
    if (open == source.size() || source[open] != '(')
    {
        result.error = "expected '(' after #capability";
        return false;
    }
    const std::size_t close = source.find(')', open + 1);
    if (close == std::string_view::npos)
    {
        result.error = "unterminated #capability declaration";
        return false;
    }
    std::vector<std::string> arguments;
    std::string error;
    if (!parseConstantArguments(source.substr(open + 1, close - open - 1), arguments, error) || arguments.size() != 2 ||
        arguments[0].size() < 2 || arguments[1].size() < 2 || arguments[0].front() != '"' ||
        arguments[0].back() != '"' || arguments[1].front() != '"' || arguments[1].back() != '"')
    {
        result.error = "#capability expects string kind and string identity";
        return false;
    }
    const std::string kind = arguments[0].substr(1, arguments[0].size() - 2);
    const std::string identity = arguments[1].substr(1, arguments[1].size() - 2);
    if (kind != "file" && kind != "env" && kind != "clock" && kind != "random" && kind != "ffi")
    {
        result.error = "unknown comptime capability kind '" + kind + "'";
        return false;
    }
    if (context_.hermetic && kind != "file" && kind != "env")
    {
        result.error = "hermetic comptime forbids capability kind '" + kind + "'";
        return false;
    }
    result.declaredCapabilities.emplace_back(kind, identity);
    for (std::size_t index = cursor; index <= close; ++index)
    {
        if (result.source[index] != '\r' && result.source[index] != '\n')
        {
            result.source[index] = ' ';
        }
    }
    cursor = close;
    return true;
}

bool ComptimeEngine::processAuthoredDiagnosticDirective(std::string_view source, std::size_t& cursor,
                                                        ComptimeResult& result, bool& matched)
{
    std::string_view diagnosticName;
    if (source.substr(cursor, 14) == "#compile_error")
    {
        diagnosticName = "#compile_error";
    }
    else if (source.substr(cursor, 16) == "#compile_warning")
    {
        diagnosticName = "#compile_warning";
    }
    else if (source.substr(cursor, 13) == "#compile_note")
    {
        diagnosticName = "#compile_note";
    }
    matched = !diagnosticName.empty();
    if (!matched)
    {
        return true;
    }
    ComptimeAuthoredDiagnostic diagnostic;
    std::size_t end = cursor;
    std::string error;
    if (!parseAuthoredDiagnostic(source, cursor, diagnosticName, result.macroExpansions, diagnostic, end, error))
    {
        result.error = error + " (diagnostic at byte " + std::to_string(cursor) + ")";
        return false;
    }
    result.authoredDiagnostics.push_back(std::move(diagnostic));
    for (std::size_t index = cursor; index < end; ++index)
    {
        if (result.source[index] != '\r' && result.source[index] != '\n')
        {
            result.source[index] = ' ';
        }
    }
    cursor = end - 1;
    return true;
}

namespace
{
bool isDeclarationBoundaryBeforeBracket(std::string_view source, std::size_t cursor) noexcept
{
    std::size_t scan = cursor;
    while (scan > 0 && (source[scan - 1] == ' ' || source[scan - 1] == '\t'))
    {
        --scan;
    }
    if (scan == 0)
    {
        return true;
    }
    const char previous = source[scan - 1];
    return previous == '\n' || previous == '\r' || previous == '{' || previous == '}' || previous == ';' ||
           previous == ']';
}

bool isBuiltinBareMemoryContractAttribute(std::string_view source, std::size_t cursor) noexcept
{
    if (cursor >= source.size() || source[cursor] != '[' || !isDeclarationBoundaryBeforeBracket(source, cursor))
    {
        return false;
    }
    std::size_t pos = cursor + 1;
    while (pos < source.size() && asciiSpace(source[pos]))
    {
        ++pos;
    }
    const std::size_t nameBegin = pos;
    while (pos < source.size() && (asciiAlpha(source[pos]) || asciiDigit(source[pos]) || source[pos] == '_'))
    {
        ++pos;
    }
    const std::string_view name = source.substr(nameBegin, pos - nameBegin);
    while (pos < source.size() && asciiSpace(source[pos]))
    {
        ++pos;
    }
    if (pos >= source.size())
    {
        return false;
    }
    if (name == "no_alloc" || name == "zero_leak")
    {
        return source[pos] == ']' || source[pos] == '(';
    }
    if (name == "budget")
    {
        return source[pos] == '(' || source[pos] == ']';
    }
    return false;
}
} // namespace

bool ComptimeEngine::processAttributeDirective(std::string_view source, std::size_t& cursor, ComptimeResult& result,
                                               bool& matched)
{
    const bool hashBracket = source.substr(cursor, 2) == "#[";
    const bool bareContractBracket = !hashBracket && isBuiltinBareMemoryContractAttribute(source, cursor);
    matched = hashBracket || bareContractBracket;
    if (!matched)
    {
        return true;
    }
    const std::size_t payloadOffset = hashBracket ? 2U : 1U;
    std::size_t close = cursor + payloadOffset;
    bool inString = false;
    bool stringEscape = false;
    for (; close < source.size(); ++close)
    {
        const char value = source[close];
        if (inString)
        {
            if (stringEscape)
            {
                stringEscape = false;
            }
            else if (value == '\\')
            {
                stringEscape = true;
            }
            else if (value == '"')
            {
                inString = false;
            }
            continue;
        }
        if (value == '"')
        {
            inString = true;
            continue;
        }
        if (value == ']')
        {
            break;
        }
    }
    if (close == source.size())
    {
        result.error = "unterminated attribute directive at byte " + std::to_string(cursor);
        return false;
    }
    ComptimeAttributeDirective directive;
    std::string error;
    const std::size_t length = close + 1 - cursor;
    if (!parseAttributeDirective(source.substr(cursor + payloadOffset, close - cursor - payloadOffset), cursor, length,
                                 directive, error))
    {
        result.error = error + " (attribute at byte " + std::to_string(cursor) + ")";
        return false;
    }
    result.attributes.push_back(std::move(directive));
    for (std::size_t index = cursor; index <= close; ++index)
    {
        if (result.source[index] != '\r' && result.source[index] != '\n')
        {
            result.source[index] = ' ';
        }
    }
    cursor = close;
    return true;
}

bool ComptimeEngine::locateRunExpression(std::string_view source, std::size_t cursor, std::size_t& open,
                                         std::size_t& end, ComptimeResult& result) const
{
    open = cursor + 4;
    while (open < source.size() && asciiSpace(source[open]))
    {
        ++open;
    }
    if (open == source.size() || source[open] != '(')
    {
        result.error = "expected '(' after #run at byte " + std::to_string(cursor);
        return false;
    }
    std::size_t close = open + 1;
    unsigned depth = 1;
    for (; close < source.size() && depth != 0; ++close)
    {
        if (source[close] == '(')
        {
            ++depth;
        }
        else if (source[close] == ')')
        {
            --depth;
        }
    }
    if (depth != 0)
    {
        result.error = "unterminated #run expression at byte " + std::to_string(cursor);
        return false;
    }
    end = close;
    return true;
}

bool ComptimeEngine::resolveRunExpression(std::string_view source, std::string_view expression, std::size_t cursor,
                                          std::string& resolvedExpression, std::string& dependencyDigest,
                                          ComptimeResult& result) const
{
    std::vector<ComptimeDependency> externalDependencies;
    std::string capabilityError;
    if (!resolveCapabilityCalls(expression, result.declaredCapabilities, context_, resolvedExpression,
                                externalDependencies, result.memoryUsed, limits_.maximumMemoryBytes, capabilityError))
    {
        result.error = capabilityError + " (directive at byte " + std::to_string(cursor) + ")";
        return false;
    }
    std::string cacheMaterial = resolvedExpression;
    if (containsFunctionCall(resolvedExpression))
    {
        if (source.size() > internal::maximumComptimeFunctionSourceBytes)
        {
            result.error = "comptime function source limit exceeded";
            return false;
        }
        cacheMaterial += "\nsource=" + digestText(source);
    }
    for (const ComptimeDependency& dependency : externalDependencies)
    {
        cacheMaterial += "\n" + dependency.kind + ":" + dependency.identity + "=" + dependency.digest;
    }
    dependencyDigest = comptimeCacheKey(cacheMaterial);
    result.dependencies.push_back({"source-expression", "#run@" + std::to_string(cursor), dependencyDigest});
    result.dependencies.insert(result.dependencies.end(), externalDependencies.begin(), externalDependencies.end());
    return true;
}

bool ComptimeEngine::evaluateRunExpression(std::string_view source, const std::string& resolvedExpression,
                                           const std::string& dependencyDigest, std::size_t cursor,
                                           std::optional<std::int64_t>& value, bool& cacheHit,
                                           ComptimeResult& result) const
{
    std::string error;
    // Function results are not cached until cache entries also account for parse memory.
    if (cache_ && !containsFunctionCall(resolvedExpression))
    {
        if (const auto cached = cache_->find(dependencyDigest);
            cached.has_value() && cached->maximumObservedNesting.has_value() &&
            *cached->maximumObservedNesting <= limits_.maximumNesting)
        {
            if (cached->executedSteps > limits_.maximumSteps - std::min(result.executedSteps, limits_.maximumSteps))
            {
                result.error = "comptime step budget exceeded";
                return false;
            }
            result.executedSteps += cached->executedSteps;
            value = cached->value;
            cacheHit = true;
            ++result.cacheHits;
        }
    }
    if (!value.has_value())
    {
        const std::size_t stepsBefore = result.executedSteps;
        IntegerExpression evaluator(resolvedExpression, limits_.maximumSteps, limits_.maximumNesting,
                                    result.executedSteps, context_.cancellationRequested);
        value = evaluator.evaluate(error);
        if (!value.has_value() && containsFunctionCall(resolvedExpression) &&
            error == "comptime sandbox forbids identifiers, calls, FFI, and host access")
        {
            error.clear();
            value =
                internal::evaluateComptimeFunction(source, resolvedExpression, cursor, limits_, result.executedSteps,
                                                   result.memoryUsed, context_.cancellationRequested, error);
        }
        ++result.cacheMisses;
        if (value.has_value() && cache_ && !containsFunctionCall(resolvedExpression))
        {
            cache_->store(dependencyDigest,
                          {*value, result.executedSteps - stepsBefore, evaluator.maximumObservedNesting()});
        }
    }
    if (value.has_value())
    {
        return true;
    }
    result.error = error + " (directive at byte " + std::to_string(cursor) + ")";
    return false;
}

bool ComptimeEngine::commitRunEvaluation(std::size_t cursor, std::size_t end, const std::string& dependencyDigest,
                                         std::int64_t value, bool cacheHit, ComptimeResult& result)
{
    const std::string replacement = std::to_string(value);
    const std::size_t length = end - cursor;
    if (replacement.size() > length)
    {
        result.error = "#run result does not fit its source span at byte " + std::to_string(cursor);
        return false;
    }
    std::string padded = replacement;
    padded.append(length - replacement.size(), ' ');
    result.source.replace(cursor, length, padded);
    result.evaluations.push_back({cursor, length, value, dependencyDigest, cacheHit});
    return true;
}

bool ComptimeEngine::processRunDirective(std::string_view source, std::size_t& cursor, ComptimeResult& result,
                                         bool& matched) const
{
    matched = source.substr(cursor, 4) == "#run" && (cursor == 0 || !identifierByte(source[cursor - 1]));
    if (!matched)
    {
        return true;
    }
    if (result.evaluations.size() >= limits_.maximumDirectives)
    {
        result.error = "comptime directive limit exceeded";
        return false;
    }
    std::size_t open = 0;
    std::size_t end = 0;
    if (!locateRunExpression(source, cursor, open, end, result))
    {
        return false;
    }
    const std::string_view expression = source.substr(open + 1, end - open - 2);
    std::string resolvedExpression;
    std::string dependencyDigest;
    if (!resolveRunExpression(source, expression, cursor, resolvedExpression, dependencyDigest, result))
    {
        return false;
    }
    std::optional<std::int64_t> value;
    bool cacheHit = false;
    if (!evaluateRunExpression(source, resolvedExpression, dependencyDigest, cursor, value, cacheHit, result))
    {
        return false;
    }
    if (!commitRunEvaluation(cursor, end, dependencyDigest, *value, cacheHit, result))
    {
        return false;
    }
    cursor = end - 1;
    return true;
}

ComptimeResult ComptimeEngine::execute(std::string_view source) const
{
    const std::string_view authoredSource = source;
    ComptimeResult result;
    const auto cancelledResult = [&result, authoredSource]
    {
        ComptimeResult cancelled;
        cancelled.source = authoredSource;
        cancelled.error = "comptime evaluation cancelled";
        cancelled.executedSteps = result.executedSteps;
        cancelled.memoryUsed = result.memoryUsed;
        return cancelled;
    };
    if (!initializeExecution(source, result))
    {
        return result.error == "comptime evaluation cancelled" ? cancelledResult() : result;
    }
    Scan state = Scan::Code;
    bool escaped = false;
    for (std::size_t cursor = 0; cursor < source.size(); ++cursor)
    {
        if (cancellationRequested(result))
        {
            return cancelledResult();
        }
        if (advanceScanState(source, cursor, state, escaped))
        {
            continue;
        }
        if (startsWord(source, cursor, "comptime"))
        {
            result.source.replace(cursor, 8, 8, ' ');
            cursor += 7;
            continue;
        }
        bool matched = false;
        if (!processCapabilityDirective(source, cursor, result, matched))
        {
            return result;
        }
        if (matched)
        {
            continue;
        }
        if (!processAuthoredDiagnosticDirective(source, cursor, result, matched))
        {
            return result;
        }
        if (matched)
        {
            continue;
        }
        if (!processAttributeDirective(source, cursor, result, matched))
        {
            return result;
        }
        if (matched)
        {
            continue;
        }
        if (!processRunDirective(source, cursor, result, matched))
        {
            if (result.error == "comptime evaluation cancelled" ||
                result.error.starts_with("comptime evaluation cancelled (directive at byte "))
            {
                return cancelledResult();
            }
            return result;
        }
    }
    if (cancellationRequested(result))
    {
        return cancelledResult();
    }
    result.success = true;
    result.reproducibilityDigest = reproducibilityDigestOf(result);
    return result;
}
} // namespace nativesharp::frontend
