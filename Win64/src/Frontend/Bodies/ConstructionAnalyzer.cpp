#include "nativesharp/Frontend/ProjectMethodBodyModel.h"

#include "MethodBodyInternals.h"

#include "nativesharp/Diagnostics/DiagnosticEngine.h"
#include "nativesharp/Diagnostics/DiagnosticId.h"
#include "nativesharp/Diagnostics/DiagnosticSeverity.h"
#include "nativesharp/Frontend/EnumUnderlyingType.h"
#include "nativesharp/Frontend/IntegerLiteralTyping.h"
#include "nativesharp/Frontend/ProjectConversionClassifier.h"
#include "nativesharp/Frontend/ProjectGenericConstraintModel.h"
#include "nativesharp/Frontend/ProjectGenericModel.h"
#include "nativesharp/Frontend/ProjectIntegerEvaluator.h"
#include "nativesharp/Frontend/ProjectMemberAccessibility.h"
#include "nativesharp/Frontend/ProjectReferenceEscapeEvaluator.h"
#include "nativesharp/Language/AbiSemantics.h"
#include "nativesharp/Language/CallableSemantics.h"
#include "nativesharp/Language/ExpressionErgonomics.h"
#include "nativesharp/Language/MemoryModel.h"
#include "nativesharp/Language/SumTypeSemantics.h"
#include "nativesharp/Language/TraitSemantics.h"
#include "nativesharp/Lexer/TokenKind.h"

#include <algorithm>
#include <cstdint>
#include <functional>
#include <limits>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

namespace nativesharp::frontend
{
using lexer::TokenKind;
using method_body_detail::pointerContract;

bool ProjectMethodBodyModel::aggregateIsUnion(std::string_view typeKey) const noexcept
{
    const NamedTypeDeclaration* type = namedTypeForTypeKey(typeKey);
    return type != nullptr && type->syntax != nullptr &&
           type->syntax->auxiliaryText().find("union") != std::string::npos;
}

bool ProjectMethodBodyModel::aggregateRequiresActiveMember(std::string_view typeKey) const noexcept
{
    const NamedTypeDeclaration* type = namedTypeForTypeKey(typeKey);
    return type != nullptr && type->syntax != nullptr &&
           type->syntax->auxiliaryText().find("active-member-safe") != std::string::npos;
}

bool ProjectMethodBodyModel::aggregateAllowsSynthesizedMember(std::string_view typeKey,
                                                              std::string_view memberName) const noexcept
{
    // Ordinary 2.x structs and structural tuples retain their existing root members. Only a
    // NativeSharp record changes to explicit opt-ins. The declaration marker survives generic
    // specialization but never enters the value layout.
    if (nameLookup_ == nullptr || !typeKey.starts_with("type:"))
    {
        return memberName != "Clone";
    }
    const NamedTypeDeclaration* type = namedTypeForTypeKey(typeKey);
    if (type != nullptr && type->syntax != nullptr)
    {
        const std::string* metadata = &type->syntax->auxiliaryText();
        // Stage 44 replaces a closed generic declaration's auxiliary text with its canonical
        // specialization key. The specialization catalog retains the originating template AST;
        // derive policy belongs to that source declaration and must be read from there.
        constexpr std::string_view metadataDelimiter = ";nsc-meta:";
        const auto sourceMetadata = [&](const std::string& value) -> std::string_view
        {
            const std::size_t delimiter = value.find(metadataDelimiter);
            return delimiter == std::string::npos
                       ? std::string_view(value)
                       : std::string_view(value).substr(delimiter + metadataDelimiter.size());
        };
        const auto hasMarker = [](std::string_view list, std::string_view marker) noexcept
        {
            std::size_t cursor = 0;
            while (cursor <= list.size())
            {
                const std::size_t separator = list.find(',', cursor);
                const std::string_view item = list.substr(
                    cursor, separator == std::string_view::npos ? std::string_view::npos : separator - cursor);
                if (item == marker)
                {
                    return true;
                }
                if (separator == std::string_view::npos)
                {
                    break;
                }
                cursor = separator + 1;
            }
            return false;
        };
        if (!hasMarker(sourceMetadata(*metadata), "record") && genericModel_ != nullptr)
        {
            if (const GenericSpecializationRecord* specialization = genericModel_->specializationForTypeKey(typeKey);
                specialization != nullptr && specialization->templateSyntax != nullptr)
            {
                metadata = &specialization->templateSyntax->auxiliaryText();
            }
        }
        const std::string_view recordMetadata = sourceMetadata(*metadata);
        if (!hasMarker(recordMetadata, "record"))
        {
            return memberName != "Clone";
        }
        const std::string_view derive = memberName == "Equals"        ? "Equality"
                                        : memberName == "GetHashCode" ? "Hash"
                                        : memberName == "ToString"    ? "Print"
                                        : memberName == "Clone"       ? "Clone"
                                                                      : std::string_view{};
        if (derive.empty())
        {
            return false;
        }

        // The parser emits one canonical ordered marker: derive=Equality|Hash|Print|Clone.
        // Compare complete list elements so `Hash` can never match a future longer derive name.
        const std::size_t marker = recordMetadata.find("derive=");
        if (marker == std::string::npos)
        {
            return false;
        }
        const std::size_t begin = marker + std::string_view("derive=").size();
        const std::size_t end = recordMetadata.find(',', begin);
        const std::string_view list =
            recordMetadata.substr(begin, (end == std::string::npos ? recordMetadata.size() : end) - begin);
        std::size_t cursor = 0;
        while (cursor <= list.size())
        {
            const std::size_t separator = list.find('|', cursor);
            const std::string_view item =
                list.substr(cursor, separator == std::string_view::npos ? std::string_view::npos : separator - cursor);
            if (item == derive)
            {
                return true;
            }
            if (separator == std::string_view::npos)
            {
                break;
            }
            cursor = separator + 1;
        }
        return false;
    }
    return memberName != "Clone";
}

bool ProjectMethodBodyModel::aggregateSupportsSynthesizedMember(std::string_view typeKey, std::string_view memberName,
                                                                std::string& reason) const
{
    reason.clear();
    if (memberName == "ToString")
    {
        return true;
    }
    if (memberModel_ == nullptr || nameLookup_ == nullptr || inheritanceModel_ == nullptr)
    {
        reason = "record derive validation requires the complete member and type models";
        return false;
    }

    const std::string_view requiredDerive = memberName == "Equals"        ? "Equality"
                                            : memberName == "GetHashCode" ? "Hash"
                                            : memberName == "Clone"       ? "Clone"
                                                                          : std::string_view{};
    if (requiredDerive.empty())
    {
        reason = "unknown synthesized record member '" + std::string(memberName) + "'";
        return false;
    }

    std::unordered_set<std::string> activeTypes;
    return aggregateSupportsSynthesizedMemberVisit(typeKey, requiredDerive, memberName, reason, activeTypes, {}, false);
}

bool ProjectMethodBodyModel::aggregateSupportsSynthesizedMemberVisit(std::string_view currentTypeKey,
                                                                     std::string_view requiredDerive,
                                                                     std::string_view memberName, std::string& reason,
                                                                     std::unordered_set<std::string>& activeTypes,
                                                                     const std::string& path, bool nested) const
{
    if (const std::optional<std::string> element = ProjectMemberModel::fixedArrayElementTypeKey(currentTypeKey);
        element.has_value())
    {
        return aggregateSupportsSynthesizedMemberVisit(*element, requiredDerive, memberName, reason, activeTypes,
                                                       path + "[]", true);
    }
    if (const std::optional<std::vector<std::string>> elements =
            ProjectTypeConversion::tupleElementTypeKeys(currentTypeKey);
        elements.has_value())
    {
        return aggregateTupleSupportsSynthesizedMember(*elements, requiredDerive, memberName, reason, activeTypes,
                                                       path);
    }
    if (!typeKeyIsStruct(currentTypeKey))
    {
        return true;
    }

    if (aggregateIsUnion(currentTypeKey))
    {
        reason = "field '" + (path.empty() ? std::string("<self>") : path) + "' has union type '" +
                 std::string(currentTypeKey) + "'; a generated '" + std::string(memberName) +
                 "' cannot determine which union member is live";
        return false;
    }
    if (nested && memberName != "Clone" && !aggregateAllowsSynthesizedMember(currentTypeKey, memberName))
    {
        reason = "field '" + path + "' has record type '" + std::string(currentTypeKey) + "' that does not derive " +
                 std::string(requiredDerive) + "; the outer record cannot synthesize '" + std::string(memberName) + "'";
        return false;
    }

    const std::string stableKey(currentTypeKey);
    if (!activeTypes.insert(stableKey).second)
    {
        return true;
    }
    const std::optional<std::size_t> typeOrdinal = inheritanceModel_->typeOrdinalForTypeKey(currentTypeKey);
    if (!typeOrdinal.has_value())
    {
        activeTypes.erase(stableKey);
        reason = "record derive validation cannot resolve value type '" + stableKey + "'";
        return false;
    }

    // Destructors do not participate in ordinary name lookup. The declaring-owner index is
    // authoritative for collected members and promoted aliases, so Clone cannot miss
    // lifetime-only members without scanning unrelated owners.
    std::vector<std::size_t> fallbackMemberOrdinals;
    std::span<const std::size_t> memberOrdinals = memberModel_->membersDeclaredByType(*typeOrdinal);
    if (!memberModel_->hasMembersDeclaredByTypeIndex())
    {
        for (std::size_t ordinal = 0; ordinal < memberModel_->members().size(); ++ordinal)
        {
            if (memberModel_->members()[ordinal].declaringTypeOrdinal == *typeOrdinal)
            {
                fallbackMemberOrdinals.push_back(ordinal);
            }
        }
        memberOrdinals = fallbackMemberOrdinals;
    }
    for (const std::size_t memberOrdinal : memberOrdinals)
    {
        if (memberOrdinal >= memberModel_->members().size())
        {
            continue;
        }
        const ClassMemberSymbol& member = memberModel_->members()[memberOrdinal];
        if (member.kind == ClassMemberKind::Destructor && memberName == "Clone")
        {
            reason = "field '" + (path.empty() ? std::string("<self>") : path) +
                     "' has a destructor; generated Clone is a plain value copy and would "
                     "duplicate a non-trivial lifetime";
            activeTypes.erase(stableKey);
            return false;
        }
        if (member.kind != ClassMemberKind::Field || member.isStatic)
        {
            continue;
        }
        const std::string fieldPath = path.empty() ? member.name : path + "." + member.name;
        if (memberName == "Clone" && member.declaredOwnership == sema::OwnershipKind::Owned)
        {
            reason = "field '" + fieldPath +
                     "' owns storage; generated Clone is a plain value copy and would create "
                     "two owners";
            activeTypes.erase(stableKey);
            return false;
        }
        if (!aggregateSupportsSynthesizedMemberVisit(member.declaredTypeKey, requiredDerive, memberName, reason,
                                                     activeTypes, fieldPath, true))
        {
            activeTypes.erase(stableKey);
            return false;
        }
    }
    activeTypes.erase(stableKey);
    return true;
}

bool ProjectMethodBodyModel::aggregateTupleSupportsSynthesizedMember(std::span<const std::string> elements,
                                                                     std::string_view requiredDerive,
                                                                     std::string_view memberName, std::string& reason,
                                                                     std::unordered_set<std::string>& activeTypes,
                                                                     const std::string& path) const
{
    for (std::size_t index = 0; index < elements.size(); ++index)
    {
        if (!aggregateSupportsSynthesizedMemberVisit(elements[index], requiredDerive, memberName, reason, activeTypes,
                                                     path + "." + std::to_string(index), true))
        {
            return false;
        }
    }
    return true;
}

// SHR-013: la marca `borrowedview` que el parser escribio en el texto auxiliar de la
// declaracion, leida igual que "union" justo arriba. Un solo sitio la escribe y un solo sitio la
// lee, que es la razon de haberla puesto ahi y no en un AstNodeKind nuevo.
bool ProjectMethodBodyModel::aggregateIsBorrowedView(std::string_view typeKey) const noexcept
{
    const NamedTypeDeclaration* type = namedTypeForTypeKey(typeKey);
    return type != nullptr && type->syntax != nullptr &&
           type->syntax->auxiliaryText().find("borrowedview") != std::string::npos;
}

std::optional<std::vector<std::string>> ProjectMethodBodyModel::aggregateElementTypeKeys(std::string_view typeKey) const
{
    if (const std::optional<std::vector<std::string>> tuple = ProjectTypeConversion::tupleElementTypeKeys(typeKey);
        tuple.has_value())
    {
        return tuple;
    }
    if (const std::optional<std::string> element = ProjectMemberModel::fixedArrayElementTypeKey(typeKey);
        element.has_value())
    {
        const std::optional<std::uint64_t> count = ProjectMemberModel::fixedArrayCount(typeKey);
        if (!count.has_value())
        {
            return std::nullopt;
        }
        return std::vector<std::string>(static_cast<std::size_t>(*count), *element);
    }
    if (nameLookup_ == nullptr || memberModel_ == nullptr || inheritanceModel_ == nullptr)
    {
        return std::nullopt;
    }
    if (!typeKeyHasDefinedDefaultStorage(typeKey))
    {
        return std::nullopt;
    }
    const std::optional<std::size_t> typeOrdinal = inheritanceModel_->typeOrdinalForTypeKey(typeKey);
    if (!typeOrdinal.has_value())
    {
        return std::nullopt;
    }
    // Same marker ProjectObjectLayoutModel reads (see parseStructLayoutOptions there); the
    // markers are comma-joined, so a substring test is what identifies the union flag.
    const bool isUnion = aggregateIsUnion(typeKey);
    std::vector<std::string> elements;
    for (const std::size_t memberOrdinal : memberModel_->membersOfType(*typeOrdinal))
    {
        const ClassMemberSymbol& member = memberModel_->members()[memberOrdinal];
        if (member.kind != ClassMemberKind::Field || member.isStatic || member.isConst || member.isUnnamedBitField)
        {
            continue;
        }
        elements.push_back(member.declaredTypeKey);
        if (isUnion)
        {
            break;
        }
    }
    return elements;
}

std::optional<std::vector<std::string>> ProjectMethodBodyModel::aggregateElementNames(std::string_view typeKey) const
{
    if (const std::optional<std::vector<std::string>> tuple = ProjectTypeConversion::tupleElementTypeKeys(typeKey);
        tuple.has_value())
    {
        std::vector<std::string> names;
        names.reserve(tuple->size());
        for (std::size_t index = 0; index < tuple->size(); ++index)
        {
            names.push_back("Item" + std::to_string(index + 1));
        }
        return names;
    }
    if (const std::optional<std::string> element = ProjectMemberModel::fixedArrayElementTypeKey(typeKey);
        element.has_value())
    {
        const std::optional<std::uint64_t> count = ProjectMemberModel::fixedArrayCount(typeKey);
        if (!count.has_value())
        {
            return std::nullopt;
        }
        return std::vector<std::string>(static_cast<std::size_t>(*count));
    }
    if (nameLookup_ == nullptr || memberModel_ == nullptr || inheritanceModel_ == nullptr ||
        !typeKey.starts_with("type:"))
    {
        return std::nullopt;
    }
    const std::optional<std::size_t> typeOrdinal = inheritanceModel_->typeOrdinalForTypeKey(typeKey);
    if (!typeOrdinal.has_value())
    {
        return std::nullopt;
    }
    const bool isUnion = aggregateIsUnion(typeKey);
    std::vector<std::string> names;
    for (const std::size_t memberOrdinal : memberModel_->membersOfType(*typeOrdinal))
    {
        const ClassMemberSymbol& member = memberModel_->members()[memberOrdinal];
        if (member.kind != ClassMemberKind::Field || member.isStatic || member.isConst || member.isUnnamedBitField)
        {
            continue;
        }
        names.push_back(member.name);
        if (isUnion)
        {
            break;
        }
    }
    return names;
}

std::vector<std::optional<std::size_t>>
ProjectMethodBodyModel::aggregateElementMemberOrdinals(std::string_view targetTypeKey, std::size_t elementCount,
                                                       std::optional<std::size_t>& targetTypeOrdinal) const
{
    std::vector<std::optional<std::size_t>> elementMemberOrdinals(elementCount);
    if (inheritanceModel_ != nullptr && targetTypeKey.starts_with("type:"))
    {
        targetTypeOrdinal = inheritanceModel_->typeOrdinalForTypeKey(targetTypeKey);
    }
    if (!targetTypeOrdinal.has_value() || memberModel_ == nullptr)
    {
        return elementMemberOrdinals;
    }
    std::size_t elementOrdinal = 0;
    for (const std::size_t memberOrdinal : memberModel_->membersOfType(*targetTypeOrdinal))
    {
        if (memberOrdinal >= memberModel_->members().size())
        {
            continue;
        }
        const ClassMemberSymbol& member = memberModel_->members()[memberOrdinal];
        if (member.kind != ClassMemberKind::Field || member.isStatic || member.isConst || member.isUnnamedBitField)
        {
            continue;
        }
        if (elementOrdinal < elementMemberOrdinals.size())
        {
            elementMemberOrdinals[elementOrdinal] = memberOrdinal;
        }
        ++elementOrdinal;
        if (elementOrdinal >= elementMemberOrdinals.size())
        {
            break;
        }
    }
    return elementMemberOrdinals;
}

bool ProjectMethodBodyModel::aggregateInitializerIsGeneralized(const ast::AstNode* syntax) const
{
    return std::ranges::any_of(syntax->children(),
                               [](const ast::AstNode* element)
                               {
                                   return element != nullptr &&
                                          (!element->argumentName().empty() ||
                                           element->kind() == ast::AstNodeKind::SpreadElementExpression);
                               });
}

void ProjectMethodBodyModel::reserveNamedAggregateTargets(const ast::AstNode* syntax, std::string_view targetTypeKey,
                                                          std::span<const std::string> names,
                                                          std::vector<bool>& reservedByName,
                                                          std::vector<std::optional<std::size_t>>& namedTargets,
                                                          bool& valid, diagnostics::DiagnosticEngine& diagnostics) const
{
    for (std::size_t index = 0; index < syntax->children().size(); ++index)
    {
        const ast::AstNode* element = syntax->children()[index];
        if (element == nullptr || element->argumentName().empty())
        {
            continue;
        }
        const auto found = std::ranges::find(names, element->argumentName());
        if (found == names.end())
        {
            diagnostics.report(diagnostics::DiagnosticId::UnknownMember, diagnostics::DiagnosticSeverity::Error,
                               element->range(),
                               "aggregate '" + std::string(targetTypeKey) + "' has no initializable member named '" +
                                   element->argumentName() + "'");
            valid = false;
            continue;
        }
        const std::size_t target = static_cast<std::size_t>(std::distance(names.begin(), found));
        if (reservedByName[target])
        {
            diagnostics.report(diagnostics::DiagnosticId::DuplicateSymbol, diagnostics::DiagnosticSeverity::Error,
                               element->range(),
                               "initializer member '" + element->argumentName() + "' is assigned more than once");
            valid = false;
            continue;
        }
        reservedByName[target] = true;
        namedTargets[index] = target;
    }
}

bool ProjectMethodBodyModel::resolveAggregateMoveSpreadRoot(const ast::AstNode* sourceValue,
                                                            std::size_t methodMemberOrdinal, std::size_t scopeOrdinal,
                                                            MethodAggregateInitializerEntryBinding& entry,
                                                            diagnostics::DiagnosticEngine& diagnostics)
{
    const bool namedSource = sourceValue != nullptr && sourceValue->kind() == ast::AstNodeKind::IdentifierExpression;
    const std::optional<ScopeName> sourceName =
        namedSource ? lookupScopeName(scopeOrdinal, sourceValue->text()) : std::optional<ScopeName>{};
    bool movableRoot = false;
    if (sourceName.has_value() && sourceName->kind == ScopeNameKind::Local &&
        sourceName->semanticOrdinal < locals_.size())
    {
        const MethodLocalSymbol& local = locals_[sourceName->semanticOrdinal];
        movableRoot = local.isMoveOnly && !local.isPinned;
        if (local.isPinned)
        {
            diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                               sourceValue->range(), "cannot move-spread pinned local '" + local.name + "'");
        }
        else if (movableRoot && hasActiveBorrowOfOwnerLocal(sourceName->semanticOrdinal, scopeOrdinal, std::nullopt))
        {
            movableRoot = false;
            diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                               sourceValue->range(),
                               "cannot move-spread local '" + local.name + "' while a borrowed local is alive");
        }
        if (movableRoot)
        {
            entry.moveSourceLocalOrdinal = sourceName->semanticOrdinal;
        }
        return movableRoot;
    }
    if (!sourceName.has_value())
    {
        return false;
    }
    const ClassMemberSymbol* method = methodSymbol(methodMemberOrdinal);
    if (method == nullptr || sourceName->semanticOrdinal >= method->parameters.size())
    {
        return false;
    }
    const MethodParameterSymbol& parameter = method->parameters[sourceName->semanticOrdinal];
    movableRoot = parameter.passKind == ParameterPassKind::Value && memberModel_ != nullptr &&
                  memberModel_->typeIsMoveOnly(parameter.typeKey);
    if (movableRoot && hasActiveBorrowOfOwnedParameter(sourceName->semanticOrdinal, scopeOrdinal, std::nullopt))
    {
        movableRoot = false;
        diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                           sourceValue->range(),
                           "cannot move-spread parameter '" + parameter.name + "' while a borrowed local is alive");
    }
    if (movableRoot)
    {
        entry.moveSourceParameterOrdinal = sourceName->semanticOrdinal;
    }
    return movableRoot;
}

void ProjectMethodBodyModel::validateAggregateMoveSpread(const ast::AstNode* element, const ast::AstNode* sourceValue,
                                                         std::string_view targetTypeKey,
                                                         std::size_t methodMemberOrdinal, std::size_t scopeOrdinal,
                                                         MethodAggregateInitializerEntryBinding& entry, bool& valid,
                                                         diagnostics::DiagnosticEngine& diagnostics)
{
    if (!resolveAggregateMoveSpreadRoot(sourceValue, methodMemberOrdinal, scopeOrdinal, entry, diagnostics))
    {
        diagnostics.report(diagnostics::DiagnosticId::NS3020InvalidValueCategory,
                           diagnostics::DiagnosticSeverity::Error,
                           sourceValue != nullptr ? sourceValue->range() : element->range(),
                           "move-spread source must be a named move-only local or by-value parameter");
        valid = false;
    }
    if (memberModel_ != nullptr && memberModel_->typeTransitivelyHasCustomDestructor(targetTypeKey))
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                           element->range(),
                           "cannot move-spread value of type '" + std::string(targetTypeKey) +
                               "' because its custom destructor requires the complete value");
        valid = false;
    }
}

void ProjectMethodBodyModel::bindAggregateSpreadEntry(const ast::AstNode* element, std::string_view targetTypeKey,
                                                      std::size_t methodMemberOrdinal, std::size_t scopeOrdinal,
                                                      bool allowMoveSpread, bool nontrivialTarget,
                                                      MethodAggregateInitializerEntryBinding& entry,
                                                      bool& hasMoveSpread, bool& valid,
                                                      diagnostics::DiagnosticEngine& diagnostics)
{
    const ast::AstNode* source = element->first();
    const ast::AstNode* sourceValue = source;
    if (nontrivialTarget)
    {
        if (!allowMoveSpread || source == nullptr || source->kind() != ast::AstNodeKind::MoveExpression ||
            source->first() == nullptr)
        {
            diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                               element->range(),
                               "move-only aggregate spread for '" + std::string(targetTypeKey) +
                                   "' requires '..move(source)' in a local initializer");
            valid = false;
        }
        else
        {
            sourceValue = source->first();
            entry.moveSpread = true;
            hasMoveSpread = true;
        }
    }
    // A move-spread is a set of field projections, not a whole-value read. Reuse the
    // partial-projection guard so a second spread may still move untouched siblings while
    // the ordinary use of an already partial value remains rejected.
    if (entry.moveSpread)
    {
        ++partialProjectionReceiverDepth_;
    }
    const ExpressionResult sourceResult =
        analyzeExpression(sourceValue, methodMemberOrdinal, scopeOrdinal, diagnostics);
    if (entry.moveSpread)
    {
        --partialProjectionReceiverDepth_;
    }
    if (!sourceResult.valid || sourceResult.typeKey != targetTypeKey)
    {
        if (sourceResult.valid)
        {
            diagnostics.report(diagnostics::DiagnosticId::InvalidConversion, diagnostics::DiagnosticSeverity::Error,
                               source != nullptr ? source->range() : element->range(),
                               "spread source for '" + std::string(targetTypeKey) + "' must have the same type, not '" +
                                   sourceResult.typeKey + "'");
        }
        valid = false;
    }
    if (entry.moveSpread)
    {
        validateAggregateMoveSpread(element, sourceValue, targetTypeKey, methodMemberOrdinal, scopeOrdinal, entry,
                                    valid, diagnostics);
    }
}

std::optional<std::size_t> ProjectMethodBodyModel::resolveAggregateEntryTarget(
    const ast::AstNode* syntax, const ast::AstNode* element, std::span<const std::string> elements,
    const std::vector<bool>& assigned, const std::vector<bool>& reservedByName, std::optional<std::size_t> namedTarget,
    std::size_t& nextPositional, std::string_view targetTypeKey, bool generalized, bool& valid,
    diagnostics::DiagnosticEngine& diagnostics) const
{
    std::optional<std::size_t> target = namedTarget;
    if (!target.has_value())
    {
        while (nextPositional < elements.size() && (assigned[nextPositional] || reservedByName[nextPositional]))
        {
            ++nextPositional;
        }
        if (nextPositional < elements.size())
        {
            target = nextPositional++;
        }
    }
    if (!target.has_value())
    {
        diagnostics.report(
            diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error, element->range(),
            generalized ? "aggregate initializer for '" + std::string(targetTypeKey) + "' has more values than elements"
                        : "aggregate initializer for '" + std::string(targetTypeKey) + "' has " +
                              std::to_string(syntax->children().size()) + " values but the type takes " +
                              std::to_string(elements.size()));
        valid = false;
        return std::nullopt;
    }
    if (assigned[*target])
    {
        diagnostics.report(diagnostics::DiagnosticId::DuplicateSymbol, diagnostics::DiagnosticSeverity::Error,
                           element->range(),
                           "aggregate element " + std::to_string(*target) + " is assigned more than once");
        valid = false;
        return std::nullopt;
    }
    return target;
}

void ProjectMethodBodyModel::validateAggregateEntryAccessibility(
    const ast::AstNode* element, std::size_t target, std::span<const std::optional<std::size_t>> elementMemberOrdinals,
    std::optional<std::size_t> targetTypeOrdinal, std::size_t methodMemberOrdinal, bool& valid,
    diagnostics::DiagnosticEngine& diagnostics) const
{
    if (target >= elementMemberOrdinals.size() || !elementMemberOrdinals[target].has_value() ||
        memberModel_ == nullptr || methodMemberOrdinal >= memberModel_->members().size() ||
        !targetTypeOrdinal.has_value() || nameLookup_ == nullptr || inheritanceModel_ == nullptr)
    {
        return;
    }
    const ClassMemberSymbol& field = memberModel_->members()[*elementMemberOrdinals[target]];
    const ClassMemberSymbol& caller = memberModel_->members()[methodMemberOrdinal];
    if (ProjectMemberAccessibility::isAccessible(field, caller.declaringTypeOrdinal, *targetTypeOrdinal, *nameLookup_,
                                                 *inheritanceModel_))
    {
        return;
    }
    diagnostics.report(diagnostics::DiagnosticId::InaccessibleMember, diagnostics::DiagnosticSeverity::Error,
                       element->range(),
                       "aggregate member '" + field.name + "' is not accessible in this initializer context");
    valid = false;
}

bool ProjectMethodBodyModel::bindAggregateValueEntry(const ast::AstNode* element, std::size_t target,
                                                     std::string_view elementTypeKey, std::string_view targetTypeKey,
                                                     std::span<const std::string> names,
                                                     std::span<const std::optional<std::size_t>> elementMemberOrdinals,
                                                     std::size_t methodMemberOrdinal, std::size_t scopeOrdinal,
                                                     bool& valid, diagnostics::DiagnosticEngine& diagnostics)
{
    // EN: LT1. A field's own pointee qualifier applies to its elements; an element of a fixed array keeps the array's.
    // ES: LT1. El calificador del apuntado de un campo se aplica a sus elementos; el de un arreglo fijo se conserva.
    const bool fieldElement = target < elementMemberOrdinals.size() && elementMemberOrdinals[target].has_value() &&
                              memberModel_ != nullptr &&
                              *elementMemberOrdinals[target] < memberModel_->members().size();
    const bool arrayElement = !fieldElement && !ProjectTypeConversion::tupleElementTypeKeys(targetTypeKey).has_value();
    const bool pointeeReadonly =
        fieldElement ? memberModel_->members()[*elementMemberOrdinals[target]].declaredPointerPointeeReadonly
                     : arrayElement && aggregateArrayPointeeReadonly_;
    if (element->kind() == ast::AstNodeKind::AggregateInitializerExpression)
    {
        const bool previousPointeeReadonly = aggregateArrayPointeeReadonly_;
        aggregateArrayPointeeReadonly_ = pointeeReadonly;
        const ExpressionResult nested = bindAggregateInitializer(element, std::string(elementTypeKey),
                                                                 methodMemberOrdinal, scopeOrdinal, diagnostics, false);
        aggregateArrayPointeeReadonly_ = previousPointeeReadonly;
        valid = valid && nested.valid;
        return true;
    }
    const bool ownedTarget =
        target < elementMemberOrdinals.size() && elementMemberOrdinals[target].has_value() && memberModel_ != nullptr &&
        *elementMemberOrdinals[target] < memberModel_->members().size() &&
        memberModel_->members()[*elementMemberOrdinals[target]].declaredOwnership == sema::OwnershipKind::Owned;
    // FA1: a method group for an element of function pointer type binds to that type, as a local's initializer does
    //     (`Callback[2] table = { First, Second };`).
    const bool delegateElement = isDelegateTypeKey(elementTypeKey);
    // EN: HN2. `new T(...)` of a C++ record that is a whole element of a pointer element type
    //     (`btCollisionShape*[3] shape = {new btBoxShape(...), ...}`) is created on the heap, as for a pointer
    //     initializer (HN1). / Un elemento puntero inicializado con `new T(...)` de un record C++ va al heap (HN1).
    const std::string previousElementTarget = activeTargetTypeKey_;
    const ast::AstNode* const previousElementSource = targetTypedSource_;
    const bool heapElement = element != nullptr && element->kind() == ast::AstNodeKind::ObjectCreationExpression &&
                             elementTypeKey.ends_with('*');
    if (heapElement)
    {
        activeTargetTypeKey_ = std::string(elementTypeKey);
        targetTypedSource_ = element;
    }
    ExpressionResult value =
        analyzeExpression(element, methodMemberOrdinal, scopeOrdinal, diagnostics, delegateElement, false, ownedTarget);
    if (heapElement)
    {
        activeTargetTypeKey_ = previousElementTarget;
        targetTypedSource_ = previousElementSource;
    }
    if (value.methodGroup && delegateElement)
    {
        value = bindMethodGroupToDelegate(element, value, std::string(elementTypeKey), methodMemberOrdinal,
                                          scopeOrdinal, diagnostics);
    }
    if (!value.valid)
    {
        valid = false;
        return false;
    }
    if (value.addressable && memberModel_ != nullptr &&
        ProjectTypeConversion::tupleElementTypeKeys(targetTypeKey).has_value() &&
        memberModel_->typeIsMoveOnly(value.typeKey) && element->kind() != ast::AstNodeKind::MoveExpression)
    {
        diagnostics.report(diagnostics::DiagnosticId::NS3020InvalidValueCategory,
                           diagnostics::DiagnosticSeverity::Error, element->range(),
                           "move-only value cannot be copied into a tuple element");
        valid = false;
        return true;
    }
    if (value.readonlyBorrowedObject)
    {
        const NamedTypeDeclaration* aggregate = namedTypeForTypeKey(targetTypeKey);
        const bool unqualifiedStructField =
            aggregate != nullptr && aggregate->kind == NamedTypeDeclarationKind::Struct &&
            target < elementMemberOrdinals.size() && elementMemberOrdinals[target].has_value() &&
            memberModel_ != nullptr && *elementMemberOrdinals[target] < memberModel_->members().size() &&
            memberModel_->members()[*elementMemberOrdinals[target]].declaredOwnership == sema::OwnershipKind::None;
        if (unqualifiedStructField || ProjectTypeConversion::tupleElementTypeKeys(targetTypeKey).has_value())
        {
            diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                               element->range(),
                               "readonly borrowed value cannot be stored in an aggregate without lifetime tracking");
            valid = false;
            return true;
        }
    }
    // EN: LT1. A string literal initializes a pointer element to read-only 8-bit characters (`T const*[N]`, or a
    //     `T const*` field) with its static NUL-terminated bytes, as it initializes such a local (L-078). An element
    //     that may write through the pointer does not receive it.
    // ES: LT1. Un literal inicializa un elemento puntero a caracteres de 8 bits de solo lectura con sus bytes
    //     estaticos con NUL, como inicializa un local asi. Un elemento que puede escribir por el puntero no lo recibe.
    const bool readonlyStringLiteral =
        value.typeKey == "string-literal" && pointeeReadonly &&
        (elementTypeKey == "builtin:sbyte*" || elementTypeKey == "builtin:byte*" || elementTypeKey == "builtin:char*");
    const ProjectImplicitConversion conversion =
        readonlyStringLiteral ? ProjectImplicitConversion{ProjectConversionKind::StringLiteralToCharPointer, 5,
                                                          value.typeKey, std::string(elementTypeKey), std::nullopt}
                              : classifyImplicit(value.typeKey, elementTypeKey, value.integerConstant);
    if (!conversion.exists())
    {
        diagnostics.report(
            diagnostics::DiagnosticId::InvalidConversion, diagnostics::DiagnosticSeverity::Error, element->range(),
            "cannot initialize element " + std::to_string(target) + " of '" + std::string(targetTypeKey) +
                "' of type '" + std::string(elementTypeKey) + "' from '" + value.typeKey + "'");
        valid = false;
    }
    if (ownedTarget)
    {
        const bool freshObject = element->kind() == ast::AstNodeKind::ObjectCreationExpression;
        const bool nullValue = element->kind() == ast::AstNodeKind::NullLiteralExpression;
        const bool transferred = value.ownership == sema::OwnershipKind::Owned && value.ownershipTransfer;
        if (!freshObject && !nullValue && !transferred)
        {
            diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                               element->range(),
                               "initializer for owned aggregate field '" + names[target] +
                                   "' requires move(owner), new T(...), null, or an owned-returning call");
            valid = false;
        }
    }
    return true;
}

void ProjectMethodBodyModel::markAggregateMoveSpreadFields(const ast::AstNode* syntax,
                                                           std::span<const std::string> names,
                                                           std::span<const std::size_t> missing,
                                                           MethodAggregateInitializerEntryBinding& spread, bool& valid,
                                                           diagnostics::DiagnosticEngine& diagnostics)
{
    const std::string root =
        spread.moveSourceLocalOrdinal.has_value()       ? "L" + std::to_string(*spread.moveSourceLocalOrdinal)
        : spread.moveSourceParameterOrdinal.has_value() ? "P" + std::to_string(*spread.moveSourceParameterOrdinal)
                                                        : std::string{};
    if (root.empty())
    {
        return;
    }
    const bool namedFields = std::ranges::all_of(missing,
                                                 [&](std::size_t index)
                                                 {
                                                     return index < names.size() && !names[index].empty();
                                                 });
    if (!namedFields)
    {
        if (placeOrAncestorIsPartiallyMoved(root) || placeHasMovedDescendant(root) ||
            placeOrAncestorIsMaybePartiallyMoved(root) || placeHasMaybeMovedDescendant(root))
        {
            diagnostics.report(diagnostics::DiagnosticId::NS3020InvalidValueCategory,
                               diagnostics::DiagnosticSeverity::Error,
                               spread.syntax != nullptr ? spread.syntax->range() : syntax->range(),
                               "cannot move-spread an aggregate source that is already partially moved");
            valid = false;
        }
        if (valid)
        {
            partiallyMovedPlaces_.insert(root);
            maybePartiallyMovedPlaces_.erase(root);
        }
        return;
    }
    std::vector<std::string> movedFields;
    movedFields.reserve(missing.size());
    for (const std::size_t index : missing)
    {
        const std::string place = root + "/" + names[index];
        movedFields.push_back(place);
        if (placeOrAncestorIsPartiallyMoved(place) || placeHasMovedDescendant(place) ||
            placeOrAncestorIsMaybePartiallyMoved(place) || placeHasMaybeMovedDescendant(place))
        {
            diagnostics.report(diagnostics::DiagnosticId::NS3020InvalidValueCategory,
                               diagnostics::DiagnosticSeverity::Error,
                               spread.syntax != nullptr ? spread.syntax->range() : syntax->range(),
                               "cannot move-spread already moved field path '" + place + "'");
            valid = false;
        }
    }
    if (!valid)
    {
        return;
    }
    for (const std::string& place : movedFields)
    {
        partiallyMovedPlaces_.insert(place);
        maybePartiallyMovedPlaces_.erase(place);
    }
}

void ProjectMethodBodyModel::finalizeAggregateSpread(const ast::AstNode* syntax, std::span<const std::string> names,
                                                     std::vector<bool>& assigned, std::vector<std::size_t>& missing,
                                                     std::optional<std::size_t> spreadEntry,
                                                     MethodAggregateInitializerBinding& binding, bool& valid,
                                                     diagnostics::DiagnosticEngine& diagnostics)
{
    if (!spreadEntry.has_value() || *spreadEntry >= binding.entries.size())
    {
        return;
    }
    binding.entries[*spreadEntry].targetElementOrdinals = missing;
    MethodAggregateInitializerEntryBinding& spread = binding.entries[*spreadEntry];
    if (spread.moveSpread)
    {
        if (missing.empty())
        {
            diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                               spread.syntax != nullptr ? spread.syntax->range() : syntax->range(),
                               "move-spread must transfer at least one aggregate field");
            valid = false;
        }
        markAggregateMoveSpreadFields(syntax, names, missing, spread, valid, diagnostics);
    }
    for (const std::size_t index : missing)
    {
        assigned[index] = true;
    }
    missing.clear();
}

std::vector<std::size_t> ProjectMethodBodyModel::bindAggregateInitializerEntries(
    const ast::AstNode* syntax, std::string_view targetTypeKey, std::span<const std::string> elements,
    std::span<const std::string> names, std::span<const std::optional<std::size_t>> elementMemberOrdinals,
    std::optional<std::size_t> targetTypeOrdinal, const std::vector<bool>& reservedByName,
    std::span<const std::optional<std::size_t>> namedTargets, std::size_t methodMemberOrdinal, std::size_t scopeOrdinal,
    bool allowMoveSpread, bool nontrivialTarget, bool& hasMoveSpread, MethodAggregateInitializerBinding& binding,
    bool& valid, diagnostics::DiagnosticEngine& diagnostics)
{
    std::vector<bool> assigned(elements.size(), false);
    std::size_t nextPositional = 0;
    std::optional<std::size_t> spreadEntry;
    for (std::size_t index = 0; index < syntax->children().size(); ++index)
    {
        const ast::AstNode* element = syntax->children()[index];
        if (element == nullptr)
        {
            valid = false;
            continue;
        }
        MethodAggregateInitializerEntryBinding entry;
        entry.syntax = element;
        if (element->kind() == ast::AstNodeKind::SpreadElementExpression)
        {
            entry.spread = true;
            if (spreadEntry.has_value())
            {
                diagnostics.report(diagnostics::DiagnosticId::DuplicateSymbol, diagnostics::DiagnosticSeverity::Error,
                                   element->range(), "an aggregate initializer may contain only one spread entry");
                valid = false;
            }
            bindAggregateSpreadEntry(element, targetTypeKey, methodMemberOrdinal, scopeOrdinal, allowMoveSpread,
                                     nontrivialTarget, entry, hasMoveSpread, valid, diagnostics);
            if (!spreadEntry.has_value())
            {
                spreadEntry = binding.entries.size();
            }
            binding.entries.push_back(std::move(entry));
            continue;
        }
        const std::optional<std::size_t> target =
            resolveAggregateEntryTarget(syntax, element, elements, assigned, reservedByName, namedTargets[index],
                                        nextPositional, targetTypeKey, binding.generalized, valid, diagnostics);
        if (!target.has_value())
        {
            binding.entries.push_back(std::move(entry));
            continue;
        }
        validateAggregateEntryAccessibility(element, *target, elementMemberOrdinals, targetTypeOrdinal,
                                            methodMemberOrdinal, valid, diagnostics);
        assigned[*target] = true;
        entry.targetElementOrdinals.push_back(*target);
        if (!bindAggregateValueEntry(element, *target, elements[*target], targetTypeKey, names, elementMemberOrdinals,
                                     methodMemberOrdinal, scopeOrdinal, valid, diagnostics))
        {
            continue;
        }
        binding.entries.push_back(std::move(entry));
    }
    std::vector<std::size_t> missing;
    for (std::size_t index = 0; index < assigned.size(); ++index)
    {
        if (!assigned[index])
        {
            missing.push_back(index);
        }
    }
    finalizeAggregateSpread(syntax, names, assigned, missing, spreadEntry, binding, valid, diagnostics);
    return missing;
}

void ProjectMethodBodyModel::validateAggregateInitializerCompleteness(
    const ast::AstNode* syntax, std::string_view targetTypeKey, const MethodAggregateInitializerBinding& binding,
    std::span<const std::size_t> missing, bool nontrivialTarget, bool hasMoveSpread, bool& valid,
    diagnostics::DiagnosticEngine& diagnostics) const
{
    if (binding.generalized && nontrivialTarget && !hasMoveSpread)
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                           syntax->range(),
                           "generalized initializer for move-only aggregate '" + std::string(targetTypeKey) +
                               "' requires exactly one '..move(source)' spread");
        valid = false;
    }
    if (binding.generalized && !missing.empty())
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                           syntax->range(),
                           "generalized initializer for '" + std::string(targetTypeKey) + "' leaves " +
                               std::to_string(missing.size()) +
                               " member(s) uninitialized; name every member or provide one spread source");
        valid = false;
    }
}

bool ProjectMethodBodyModel::tryBindCppBracedInitializer(const ast::AstNode* syntax, const std::string& targetTypeKey,
                                                         std::size_t methodMemberOrdinal, std::size_t scopeOrdinal,
                                                         diagnostics::DiagnosticEngine& diagnostics,
                                                         ExpressionResult& outResult)
{
    if (syntax == nullptr || nameLookup_ == nullptr || memberModel_ == nullptr || !targetTypeKey.starts_with("type:"))
    {
        return false;
    }
    const auto ordinal = nameLookup_->typeOrdinalForIdentity(std::string_view(targetTypeKey).substr(5));
    if (!ordinal.has_value())
    {
        return false;
    }
    const auto* imported = nameLookup_->cppImportedType(*ordinal);
    if (imported == nullptr || imported->origin != CppImportedTypeOrigin::CppRecord || imported->isIncomplete ||
        !imported->deferredImportError.empty())
    {
        return false;
    }

    const auto findDefaultCtor = [&](std::size_t typeOrd) -> std::optional<std::size_t>
    {
        for (const std::size_t memberOrd : memberModel_->findMembers(typeOrd, ".ctor"))
        {
            if (memberOrd >= memberModel_->members().size())
            {
                continue;
            }
            const ClassMemberSymbol& ctor = memberModel_->members()[memberOrd];
            if (ctor.isCppExternal && !ctor.cppDeleted && !ctor.cppFactoryConstructor &&
                ctor.accessibility == ClassMemberAccessibility::Public && ctor.parameters.empty())
            {
                return memberOrd;
            }
        }
        return std::nullopt;
    };

    const auto findCppAssign = [&](const std::string& lhsKey, const ExpressionResult& rhs,
                                   CppBracedInitElementBinding& elem) -> bool
    {
        if (!lhsKey.starts_with("type:"))
        {
            return true;
        }
        const auto lhsOrd = nameLookup_->typeOrdinalForIdentity(std::string_view(lhsKey).substr(5));
        const auto* lhsImp = lhsOrd ? nameLookup_->cppImportedType(*lhsOrd) : nullptr;
        if (lhsImp == nullptr || lhsImp->origin != CppImportedTypeOrigin::CppRecord ||
            nameLookup_->cppTrivialValueEligible(*lhsOrd))
        {
            const ProjectImplicitConversion conv = classifyImportedFlexibleConversion(rhs, lhsKey);
            if (!conv.exists())
            {
                return false;
            }
            elem.valueConversion = conv;
            return true;
        }
        if (namespaceFunctionModel_ == nullptr)
        {
            return false;
        }
        const auto& functions = namespaceFunctionModel_->functions();
        const bool sameType = rhs.typeKey == lhsKey;
        ProjectImplicitConversion conv;
        const auto findOp = [&](std::string_view opName, bool allowStringLiteral) -> std::optional<std::size_t>
        {
            for (std::size_t idx = 0; idx < functions.size(); ++idx)
            {
                const auto& fn = functions[idx];
                if (fn.name != opName || fn.parameters.size() != 2)
                {
                    continue;
                }
                if (fn.parameters[0].passKind != ParameterPassKind::Ref || fn.parameters[0].pointeeTypeKey != lhsKey)
                {
                    continue;
                }
                if (sameType)
                {
                    if (fn.parameters[1].passKind == ParameterPassKind::Value ||
                        fn.parameters[1].pointeeTypeKey != lhsKey)
                    {
                        continue;
                    }
                }
                else
                {
                    const std::string& rhsTarget = fn.parameters[1].passKind == ParameterPassKind::Value
                                                       ? fn.parameters[1].typeKey
                                                       : fn.parameters[1].pointeeTypeKey;
                    if (rhsTarget != rhs.typeKey)
                    {
                        if (allowStringLiteral && rhs.typeKey == "string-literal" &&
                            fn.parameters[1].passKind == ParameterPassKind::Value &&
                            fn.parameters[1].pointerPointeeReadonly &&
                            (rhsTarget == "builtin:sbyte*" || rhsTarget == "builtin:byte*" ||
                             rhsTarget == "builtin:char*"))
                        {
                            conv = ProjectImplicitConversion{ProjectConversionKind::StringLiteralToCharPointer, 5,
                                                             rhs.typeKey, rhsTarget, std::nullopt};
                            return idx;
                        }
                        continue;
                    }
                }
                return idx;
            }
            return std::nullopt;
        };
        const bool prvalue = !rhs.addressable;
        std::optional<std::size_t> selected = prvalue ? findOp("__nsc_cpp_assign_move", false) : std::nullopt;
        if (!selected)
        {
            selected = findOp("__nsc_cpp_assign_copy", false);
        }
        if (!selected && !sameType)
        {
            selected = findOp("__nsc_cpp_assign_move", true);
            if (!selected)
            {
                selected = findOp("__nsc_cpp_assign_copy", true);
            }
        }
        if (!selected && !sameType)
        {
            const ProjectImplicitConversion converted = classifyImplicit(rhs.typeKey, lhsKey, rhs.integerConstant);
            if (converted.exists() && converted.kind == ProjectConversionKind::UserDefinedImplicit)
            {
                const auto findSame = [&](std::string_view opName) -> std::optional<std::size_t>
                {
                    for (std::size_t idx = 0; idx < functions.size(); ++idx)
                    {
                        const auto& fn = functions[idx];
                        if (fn.name == opName && fn.parameters.size() == 2 &&
                            fn.parameters[0].passKind == ParameterPassKind::Ref &&
                            fn.parameters[0].pointeeTypeKey == lhsKey &&
                            fn.parameters[1].passKind != ParameterPassKind::Value &&
                            fn.parameters[1].pointeeTypeKey == lhsKey)
                        {
                            return idx;
                        }
                    }
                    return std::nullopt;
                };
                selected = findSame("__nsc_cpp_assign_move");
                if (!selected)
                {
                    selected = findSame("__nsc_cpp_assign_copy");
                }
                if (selected)
                {
                    conv = converted;
                }
            }
        }
        if (!selected)
        {
            return false;
        }
        elem.assignFunctionOrdinal = *selected;
        elem.assignRightByAddress = functions[*selected].parameters[1].passKind != ParameterPassKind::Value;
        elem.assignRightHasConversion = conv.exists() && conv.kind != ProjectConversionKind::Identity;
        elem.assignRightConversion = conv;
        return true;
    };

    const auto recordResult = [&](MethodAggregateInitializerBinding binding, bool valid)
    {
        aggregateInitializerBindingBySyntax_[syntax] = aggregateInitializerBindings_.size();
        aggregateInitializerBindings_.push_back(std::move(binding));
        outResult = {};
        outResult.typeKey = targetTypeKey;
        outResult.valid = valid;
        outResult.addressable = false;
        outResult.assignable = false;
        recordExpressionType(syntax, methodMemberOrdinal, scopeOrdinal, outResult);
    };

    const auto& children = syntax->children();
    const std::string& recName = imported->identity.name();

    // Case 1: empty `{}` -> C++ default constructor.
    if (children.empty())
    {
        if (const auto defaultCtor = findDefaultCtor(*ordinal))
        {
            MethodAggregateInitializerBinding binding;
            binding.syntax = syntax;
            binding.targetTypeKey = targetTypeKey;
            binding.cppKind = CppBracedInitKind::DefaultConstruct;
            binding.cppTargetTypeOrdinal = *ordinal;
            binding.cppConstructorOrdinal = *defaultCtor;
            recordResult(std::move(binding), true);
            return true;
        }
        return false;
    }

    // Case 2: `std::array<E, N>` with `{{ e0, e1, ... }}` or `{ e0, e1, ... }`.
    if (recName.starts_with("array__t"))
    {
        const auto defaultCtor = findDefaultCtor(*ordinal);
        std::optional<std::size_t> indexMethod;
        std::string elemTypeKey;
        for (const std::size_t mOrd : memberModel_->findMembers(*ordinal, "get_Item"))
        {
            if (mOrd >= memberModel_->members().size())
            {
                continue;
            }
            const ClassMemberSymbol& m = memberModel_->members()[mOrd];
            if (m.isCppExternal && !m.isStatic && !m.isReadonly && m.parameters.size() == 1 &&
                ProjectTypeConversion::isIntegral(m.parameters[0].typeKey) && m.isReferenceReturn &&
                m.accessibility == ClassMemberAccessibility::Public)
            {
                indexMethod = mOrd;
                elemTypeKey = m.declaredTypeKey;
                break;
            }
        }
        if (defaultCtor.has_value() && indexMethod.has_value() && !elemTypeKey.empty())
        {
            const std::vector<ast::AstNode*>* elems = &children;
            if (children.size() == 1 && children[0] != nullptr &&
                children[0]->kind() == ast::AstNodeKind::AggregateInitializerExpression &&
                children[0]->typeSyntax() == nullptr)
            {
                elems = &children[0]->children();
            }

            MethodAggregateInitializerBinding binding;
            binding.syntax = syntax;
            binding.targetTypeKey = targetTypeKey;
            binding.cppKind = CppBracedInitKind::ArrayElements;
            binding.cppTargetTypeOrdinal = *ordinal;
            binding.cppConstructorOrdinal = *defaultCtor;
            binding.cppElementTypeKey = elemTypeKey;
            bool valid = true;
            for (const ast::AstNode* elemNode : *elems)
            {
                ExpressionResult elemRes =
                    (elemNode != nullptr && elemNode->kind() == ast::AstNodeKind::AggregateInitializerExpression &&
                     elemNode->typeSyntax() == nullptr)
                        ? bindAggregateInitializer(elemNode, elemTypeKey, methodMemberOrdinal, scopeOrdinal,
                                                   diagnostics)
                        : analyzeExpression(elemNode, methodMemberOrdinal, scopeOrdinal, diagnostics, false, false,
                                            true);
                CppBracedInitElementBinding eb;
                eb.valueSyntax = elemNode;
                eb.callMemberOrdinal = *indexMethod;
                if (!elemRes.valid)
                {
                    valid = false;
                }
                else if (!findCppAssign(elemTypeKey, elemRes, eb))
                {
                    diagnostics.report(diagnostics::DiagnosticId::InvalidConversion,
                                       diagnostics::DiagnosticSeverity::Error, elemNode->range(),
                                       "cannot convert braced initializer element of type '" + elemRes.typeKey +
                                           "' to std::array element type '" + elemTypeKey + "'");
                    valid = false;
                }
                binding.cppElements.push_back(std::move(eb));
            }
            recordResult(std::move(binding), valid);
            return true;
        }
    }

    // Case 3: `std::map<K, V>` / `std::unordered_map<K, V>` with `{ { k0, v0 }, ... }`.
    if (recName.starts_with("map__t") || recName.starts_with("unordered_map__t"))
    {
        const bool allPairs =
            std::ranges::all_of(children,
                                [](const ast::AstNode* entry)
                                {
                                    return entry != nullptr &&
                                           entry->kind() == ast::AstNodeKind::AggregateInitializerExpression &&
                                           entry->typeSyntax() == nullptr && entry->children().size() == 2;
                                });
        const auto defaultCtor = findDefaultCtor(*ordinal);
        std::vector<std::size_t> indexMethods;
        std::string keyTypeKey;
        std::string valTypeKey;
        for (const std::size_t mOrd : memberModel_->findMembers(*ordinal, "get_Item"))
        {
            if (mOrd >= memberModel_->members().size())
            {
                continue;
            }
            const ClassMemberSymbol& m = memberModel_->members()[mOrd];
            if (m.isCppExternal && !m.isStatic && m.parameters.size() == 1 && m.isReferenceReturn &&
                m.accessibility == ClassMemberAccessibility::Public)
            {
                indexMethods.push_back(mOrd);
                if (keyTypeKey.empty())
                {
                    keyTypeKey = m.parameters[0].passKind == ParameterPassKind::Value ? m.parameters[0].typeKey
                                                                                      : m.parameters[0].pointeeTypeKey;
                    valTypeKey = m.declaredTypeKey;
                }
            }
        }
        if (allPairs && defaultCtor.has_value() && !indexMethods.empty() && !keyTypeKey.empty() && !valTypeKey.empty())
        {
            MethodAggregateInitializerBinding binding;
            binding.syntax = syntax;
            binding.targetTypeKey = targetTypeKey;
            binding.cppKind = CppBracedInitKind::MapEntries;
            binding.cppTargetTypeOrdinal = *ordinal;
            binding.cppConstructorOrdinal = *defaultCtor;
            binding.cppElementTypeKey = valTypeKey;
            bool valid = true;
            for (const ast::AstNode* pairNode : children)
            {
                const ast::AstNode* keyNode = pairNode->children()[0];
                const ast::AstNode* valNode = pairNode->children()[1];
                ExpressionResult keyRes =
                    (keyNode != nullptr && keyNode->kind() == ast::AstNodeKind::AggregateInitializerExpression &&
                     keyNode->typeSyntax() == nullptr)
                        ? bindAggregateInitializer(keyNode, keyTypeKey, methodMemberOrdinal, scopeOrdinal, diagnostics)
                        : analyzeExpression(keyNode, methodMemberOrdinal, scopeOrdinal, diagnostics, false, false,
                                            true);
                ExpressionResult valRes =
                    (valNode != nullptr && valNode->kind() == ast::AstNodeKind::AggregateInitializerExpression &&
                     valNode->typeSyntax() == nullptr)
                        ? bindAggregateInitializer(valNode, valTypeKey, methodMemberOrdinal, scopeOrdinal, diagnostics)
                        : analyzeExpression(valNode, methodMemberOrdinal, scopeOrdinal, diagnostics, false, false,
                                            true);

                CppBracedInitElementBinding eb;
                eb.keySyntax = keyNode;
                eb.valueSyntax = valNode;
                if (!keyRes.valid || !valRes.valid)
                {
                    valid = false;
                    binding.cppElements.push_back(std::move(eb));
                    continue;
                }
                const ProjectImplicitConversion keyConv = classifyImportedFlexibleConversion(keyRes, keyTypeKey);
                if (!keyConv.exists())
                {
                    diagnostics.report(diagnostics::DiagnosticId::InvalidConversion,
                                       diagnostics::DiagnosticSeverity::Error, keyNode->range(),
                                       "cannot convert map initializer key of type '" + keyRes.typeKey + "' to '" +
                                           keyTypeKey + "'");
                    valid = false;
                }
                else
                {
                    eb.keyConversion = keyConv;
                    const bool keyIsTemp = !keyRes.addressable || keyConv.kind != ProjectConversionKind::Identity;
                    std::optional<std::size_t> chosenIndex;
                    for (const std::size_t mOrd : indexMethods)
                    {
                        const auto& param = memberModel_->members()[mOrd].parameters[0];
                        if (keyIsTemp && param.cppRvalueReference)
                        {
                            chosenIndex = mOrd;
                            break;
                        }
                        if (!keyIsTemp && param.cppConstReference)
                        {
                            chosenIndex = mOrd;
                            break;
                        }
                    }
                    if (!chosenIndex)
                    {
                        chosenIndex = indexMethods.front();
                    }
                    eb.callMemberOrdinal = *chosenIndex;
                }
                if (!findCppAssign(valTypeKey, valRes, eb))
                {
                    diagnostics.report(diagnostics::DiagnosticId::InvalidConversion,
                                       diagnostics::DiagnosticSeverity::Error, valNode->range(),
                                       "cannot convert map initializer value of type '" + valRes.typeKey + "' to '" +
                                           valTypeKey + "'");
                    valid = false;
                }
                binding.cppElements.push_back(std::move(eb));
            }
            recordResult(std::move(binding), valid);
            return true;
        }
    }

    // Case 4: `std::vector<E>` (`push_back`) / `std::set<E>` / `std::unordered_set<E>` (`insert`).
    const bool isVector = recName.starts_with("vector__t");
    const bool isSet = recName.starts_with("set__t") || recName.starts_with("unordered_set__t");
    if (isVector || isSet)
    {
        const auto defaultCtor = findDefaultCtor(*ordinal);
        const std::string_view insertName = isVector ? "push_back" : "insert";
        std::vector<std::size_t> insertMethods;
        std::string elemTypeKey;
        for (const std::size_t mOrd : memberModel_->findMembers(*ordinal, insertName))
        {
            if (mOrd >= memberModel_->members().size())
            {
                continue;
            }
            const ClassMemberSymbol& m = memberModel_->members()[mOrd];
            if (m.isCppExternal && !m.isStatic && m.parameters.size() == 1 &&
                m.accessibility == ClassMemberAccessibility::Public)
            {
                const std::string& pKey = m.parameters[0].passKind == ParameterPassKind::Value
                                              ? m.parameters[0].typeKey
                                              : m.parameters[0].pointeeTypeKey;
                if (pKey.empty() || pKey.find("initializer_list") != std::string::npos ||
                    pKey.find("node_handle") != std::string::npos)
                {
                    continue;
                }
                if (elemTypeKey.empty())
                {
                    elemTypeKey = pKey;
                }
                if (pKey == elemTypeKey)
                {
                    insertMethods.push_back(mOrd);
                }
            }
        }
        if (defaultCtor.has_value() && !insertMethods.empty() && !elemTypeKey.empty())
        {
            MethodAggregateInitializerBinding binding;
            binding.syntax = syntax;
            binding.targetTypeKey = targetTypeKey;
            binding.cppKind = CppBracedInitKind::SequenceInsert;
            binding.cppTargetTypeOrdinal = *ordinal;
            binding.cppConstructorOrdinal = *defaultCtor;
            binding.cppElementTypeKey = elemTypeKey;
            bool valid = true;
            for (const ast::AstNode* elemNode : children)
            {
                ExpressionResult elemRes =
                    (elemNode != nullptr && elemNode->kind() == ast::AstNodeKind::AggregateInitializerExpression &&
                     elemNode->typeSyntax() == nullptr)
                        ? bindAggregateInitializer(elemNode, elemTypeKey, methodMemberOrdinal, scopeOrdinal,
                                                   diagnostics)
                        : analyzeExpression(elemNode, methodMemberOrdinal, scopeOrdinal, diagnostics, false, false,
                                            true);
                CppBracedInitElementBinding eb;
                eb.valueSyntax = elemNode;
                if (!elemRes.valid)
                {
                    valid = false;
                    binding.cppElements.push_back(std::move(eb));
                    continue;
                }
                const ProjectImplicitConversion conv = classifyImportedFlexibleConversion(elemRes, elemTypeKey);
                if (!conv.exists())
                {
                    diagnostics.report(diagnostics::DiagnosticId::InvalidConversion,
                                       diagnostics::DiagnosticSeverity::Error, elemNode->range(),
                                       "cannot convert braced initializer element of type '" + elemRes.typeKey +
                                           "' to container element type '" + elemTypeKey + "'");
                    valid = false;
                }
                else
                {
                    eb.valueConversion = conv;
                    const bool isTemp = !elemRes.addressable || conv.kind != ProjectConversionKind::Identity;
                    std::optional<std::size_t> chosen;
                    for (const std::size_t mOrd : insertMethods)
                    {
                        const auto& param = memberModel_->members()[mOrd].parameters[0];
                        if (isTemp && param.cppRvalueReference)
                        {
                            chosen = mOrd;
                            break;
                        }
                        if (!isTemp && param.cppConstReference)
                        {
                            chosen = mOrd;
                            break;
                        }
                    }
                    if (!chosen)
                    {
                        chosen = insertMethods.front();
                    }
                    eb.callMemberOrdinal = *chosen;
                }
                binding.cppElements.push_back(std::move(eb));
            }
            recordResult(std::move(binding), valid);
            return true;
        }
    }

    // Case 5 & 6: Single-element unwrap (`{ std.make_pair(...) }`) or direct N-arg C++ constructor (`Type{a0, ...}`).
    const bool hasUntypedNested =
        std::ranges::any_of(children,
                            [](const ast::AstNode* child)
                            {
                                return child != nullptr &&
                                       child->kind() == ast::AstNodeKind::AggregateInitializerExpression &&
                                       child->typeSyntax() == nullptr;
                            });
    if (!hasUntypedNested)
    {
        std::vector<ExpressionResult> argResults;
        argResults.reserve(children.size());
        bool allValid = true;
        for (const ast::AstNode* child : children)
        {
            ExpressionResult res =
                analyzeExpression(child, methodMemberOrdinal, scopeOrdinal, diagnostics, false, false, true);
            if (!res.valid)
            {
                allValid = false;
            }
            argResults.push_back(std::move(res));
        }
        if (allValid && children.size() == 1)
        {
            const ProjectImplicitConversion conv = classifyImportedFlexibleConversion(argResults[0], targetTypeKey);
            if (conv.exists())
            {
                MethodAggregateInitializerBinding binding;
                binding.syntax = syntax;
                binding.targetTypeKey = targetTypeKey;
                binding.cppKind = CppBracedInitKind::SingleValueUnwrap;
                binding.cppTargetTypeOrdinal = *ordinal;
                CppBracedInitElementBinding eb;
                eb.valueSyntax = children[0];
                eb.valueConversion = conv;
                binding.cppElements.push_back(std::move(eb));
                recordResult(std::move(binding), true);
                return true;
            }
        }
        if (allValid)
        {
            std::optional<std::size_t> bestCtor;
            std::vector<ProjectImplicitConversion> bestConvs;
            int bestRankSum = std::numeric_limits<int>::max();
            for (const std::size_t memberOrd : memberModel_->findMembers(*ordinal, ".ctor"))
            {
                if (memberOrd >= memberModel_->members().size())
                {
                    continue;
                }
                const ClassMemberSymbol& ctor = memberModel_->members()[memberOrd];
                if (!ctor.isCppExternal || ctor.cppDeleted || ctor.cppFactoryConstructor ||
                    ctor.accessibility != ClassMemberAccessibility::Public || ctor.parameters.size() != children.size())
                {
                    continue;
                }
                bool viable = true;
                int rankSum = 0;
                std::vector<ProjectImplicitConversion> convs;
                convs.reserve(children.size());
                for (std::size_t i = 0; i < children.size(); ++i)
                {
                    const auto& param = ctor.parameters[i];
                    const std::string& pKey =
                        param.passKind == ParameterPassKind::Value ? param.typeKey : param.pointeeTypeKey;
                    const ProjectImplicitConversion conv = classifyImportedFlexibleConversion(argResults[i], pKey);
                    if (!conv.exists())
                    {
                        viable = false;
                        break;
                    }
                    rankSum += conv.rank;
                    convs.push_back(conv);
                }
                if (viable && rankSum < bestRankSum)
                {
                    bestRankSum = rankSum;
                    bestCtor = memberOrd;
                    bestConvs = std::move(convs);
                }
            }
            if (bestCtor.has_value())
            {
                MethodAggregateInitializerBinding binding;
                binding.syntax = syntax;
                binding.targetTypeKey = targetTypeKey;
                binding.cppKind = CppBracedInitKind::DirectConstruct;
                binding.cppTargetTypeOrdinal = *ordinal;
                binding.cppConstructorOrdinal = *bestCtor;
                for (std::size_t i = 0; i < children.size(); ++i)
                {
                    CppBracedInitElementBinding eb;
                    eb.valueSyntax = children[i];
                    eb.valueConversion = bestConvs[i];
                    binding.cppElements.push_back(std::move(eb));
                }
                recordResult(std::move(binding), true);
                return true;
            }
        }
    }

    return false;
}

ProjectMethodBodyModel::ExpressionResult
ProjectMethodBodyModel::bindAggregateInitializer(const ast::AstNode* syntax, const std::string& targetTypeKey,
                                                 std::size_t methodMemberOrdinal, std::size_t scopeOrdinal,
                                                 diagnostics::DiagnosticEngine& diagnostics, bool allowMoveSpread)
{
    ExpressionResult result;
    if (tryBindCppBracedInitializer(syntax, targetTypeKey, methodMemberOrdinal, scopeOrdinal, diagnostics, result))
    {
        return result;
    }
    const std::optional<std::vector<std::string>> elements = aggregateElementTypeKeys(targetTypeKey);
    const std::optional<std::vector<std::string>> names = aggregateElementNames(targetTypeKey);
    if (!elements.has_value())
    {
        diagnostics.report(
            diagnostics::DiagnosticId::InvalidType, diagnostics::DiagnosticSeverity::Error, syntax->range(),
            "an aggregate initializer requires a struct or fixed-array target, not '" + targetTypeKey + "'");
        return result;
    }
    if (!names.has_value() || names->size() != elements->size())
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidType, diagnostics::DiagnosticSeverity::Error,
                           syntax->range(),
                           "aggregate initializer could not enumerate the elements of '" + targetTypeKey + "'");
        return result;
    }

    // T02-F06. A spread copies the value as a whole and therefore does not expose private
    // representation, but every explicitly written entry is a direct field initialization and
    // must obey the same accessibility rule as `receiver.Field = value`. Keep the member
    // ordinals parallel to aggregateElementNames/aggregateElementTypeKeys so both named and
    // positional entries are checked; tuples and fixed arrays deliberately have no member gate.
    std::optional<std::size_t> targetTypeOrdinal;
    const std::vector<std::optional<std::size_t>> elementMemberOrdinals =
        aggregateElementMemberOrdinals(targetTypeKey, elements->size(), targetTypeOrdinal);
    MethodAggregateInitializerBinding binding;
    binding.syntax = syntax;
    binding.targetTypeKey = targetTypeKey;
    binding.generalized = aggregateInitializerIsGeneralized(syntax);
    bool valid = true;
    const bool nontrivialTarget = !elementTypeHasTrivialLifetime(targetTypeKey);
    bool hasMoveSpread = false;
    std::vector<bool> reservedByName(elements->size(), false);
    std::vector<std::optional<std::size_t>> namedTargets(syntax->children().size());
    reserveNamedAggregateTargets(syntax, targetTypeKey, *names, reservedByName, namedTargets, valid, diagnostics);

    const std::vector<std::size_t> missing = bindAggregateInitializerEntries(
        syntax, targetTypeKey, *elements, *names, elementMemberOrdinals, targetTypeOrdinal, reservedByName,
        namedTargets, methodMemberOrdinal, scopeOrdinal, allowMoveSpread, nontrivialTarget, hasMoveSpread, binding,
        valid, diagnostics);
    validateAggregateInitializerCompleteness(syntax, targetTypeKey, binding, missing, nontrivialTarget, hasMoveSpread,
                                             valid, diagnostics);
    aggregateInitializerBindingBySyntax_[syntax] = aggregateInitializerBindings_.size();
    aggregateInitializerBindings_.push_back(std::move(binding));
    result.typeKey = targetTypeKey;
    result.valid = valid;
    recordExpressionType(syntax, methodMemberOrdinal, scopeOrdinal, result);
    return result;
}

// EN: T6. A construction of a C++ record that declares constructor templates asks Clang to deduce them from the
//     argument types (`@constructor:<record USR>`, as a call asks for a function template): a deduced specialization
//     joins the record's constructors in the next deduction round (incorporateDeducedCppConstructors) and is ranked
//     with them, as C++ ranks template and non-template constructors together. A `ref`, `in` or `out` argument or
//     one without a type leaves the construction to the non-template constructors.
void ProjectMethodBodyModel::recordCppConstructorTemplateDeduction(const ProjectConstructionSite& site) const
{
    if (namespaceFunctionModel_ == nullptr || nameLookup_ == nullptr || site.syntax == nullptr ||
        !site.targetTypeOrdinal || site.factoryConstructorMemberOrdinal || !site.argumentsTyped)
    {
        return;
    }
    const CppImportedTypeDeclaration* imported = nameLookup_->cppImportedType(*site.targetTypeOrdinal);
    if (imported == nullptr || !imported->cppHasConstructorTemplates || !imported->clangUsr)
    {
        return;
    }
    CppTemplateDeductionRequest request;
    request.syntax = site.syntax;
    request.projectOrdinal = imported->projectOrdinal;
    request.qualifiedNames = {"@constructor:" + *imported->clangUsr};
    request.range = site.syntax->range();
    for (const MethodExpressionTypeBinding& argument : site.argumentTypes)
    {
        if (argument.argumentPassKind != ParameterPassKind::Value || argument.typeKey.empty())
        {
            return;
        }
        request.argumentTypeKeys.push_back(argument.typeKey);
    }
    recordCppTemplateDeductionInCallable(std::move(request));
}

void ProjectMethodBodyModel::recordConstructionSite(ProjectConstructionSite site)
{
    recordCppConstructorTemplateDeduction(site);
    const std::optional<std::size_t> previous = constructionSiteIndex_.latest(site.syntax, site.callableOrdinal);
    if (previous.has_value() && *previous < constructionSites_.size())
    {
        site.sequenceWithinCallable = constructionSites_[*previous].sequenceWithinCallable;
        constructionSites_[*previous] = std::move(site);
        return;
    }

    if (arrayReferenceReplaySource_ != nullptr)
    {
        arrayReferenceFlow_.noteTrace(ArrayReferenceTraceKind::Construction, site.syntax);
    }

    site.sequenceWithinCallable = nextConstructionSequenceByCallable_[site.callableOrdinal]++;
    const std::size_t siteOrdinal = constructionSites_.size();
    const ast::AstNode* syntax = site.syntax;
    const std::size_t callableOrdinal = site.callableOrdinal;
    constructionSites_.push_back(std::move(site));
    constructionSiteIndex_.record(callableOrdinal, syntax, siteOrdinal);
}
} // namespace nativesharp::frontend
