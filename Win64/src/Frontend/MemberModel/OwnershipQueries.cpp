#include "nativesharp/Frontend/ProjectMemberModel.h"
#include "../Internal/EnumInitializerResolver.h"
#include "../Internal/AnonymousMemberPromotionVisitState.h"
#include "../Internal/EnumValue.h"
#include "../Internal/EnumSuccessor.h"

#include "nativesharp/Language/AggregateSemantics.h"
#include "nativesharp/Language/CallableSemantics.h"
#include "nativesharp/Language/AbiSemantics.h"
#include "nativesharp/Language/TraitSemantics.h"
#include "nativesharp/Language/GenericSemantics.h"
#include "nativesharp/Language/CoroutineSemantics.h"
#include "nativesharp/Frontend/ProjectGenericModel.h"
#include "nativesharp/Compilation/ProjectGraph.h"

#include "nativesharp/Frontend/EnumUnderlyingType.h"
#include "nativesharp/Frontend/ProjectIntegerEvaluator.h"
#include "nativesharp/Frontend/PrecompiledMemberIdentityIndex.h"
#include "nativesharp/Frontend/ProjectTypeConversion.h"

#include "nativesharp/Diagnostics/DiagnosticEngine.h"
#include "nativesharp/Diagnostics/DiagnosticId.h"
#include "nativesharp/Diagnostics/DiagnosticSeverity.h"
#include "nativesharp/Lexer/TokenKind.h"

#include <algorithm>
#include <cctype>
#include <deque>
#include <filesystem>
#include <functional>
#include <limits>
#include <sstream>
#include <string>
#include <vector>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace nativesharp::frontend
{
bool ProjectMemberModel::typeTransitivelyOwnsStorage(std::string_view typeKey) const
{
    if (nameLookup_ == nullptr)
    {
        return false;
    }

    std::string current(typeKey);
    while (const std::optional<std::string> element = fixedArrayElementTypeKey(current))
    {
        current = *element;
    }
    const std::optional<std::size_t> ordinal = typeOrdinalForKey(current);
    return ordinal.has_value() && *ordinal < transitiveOwnershipCache_.size() &&
           nameLookup_->namedTypes()[*ordinal].kind == NamedTypeDeclarationKind::Struct &&
           transitiveOwnershipCache_[*ordinal] != 0;
}

void ProjectMemberModel::buildTransitiveOwnershipCache()
{
    transitiveOwnershipCache_.assign(membersByType_.size(), 0);
    std::vector<std::vector<std::size_t>> dependents(membersByType_.size());
    std::deque<std::size_t> pending;

    for (std::size_t typeOrdinal = 0; typeOrdinal < membersByType_.size(); ++typeOrdinal)
    {
        if (nameLookup_ == nullptr || typeOrdinal >= nameLookup_->namedTypes().size() ||
            nameLookup_->namedTypes()[typeOrdinal].kind != NamedTypeDeclarationKind::Struct)
        {
            continue;
        }

        for (const std::size_t memberOrdinal : membersByType_[typeOrdinal])
        {
            if (memberOrdinal >= members_.size())
            {
                continue;
            }
            const ClassMemberSymbol& member = members_[memberOrdinal];
            if (member.kind != ClassMemberKind::Field || member.isStatic)
            {
                continue;
            }
            if (member.declaredOwnership == sema::OwnershipKind::Owned)
            {
                if (transitiveOwnershipCache_[typeOrdinal] == 0)
                {
                    transitiveOwnershipCache_[typeOrdinal] = 1;
                    pending.push_back(typeOrdinal);
                }
                continue;
            }

            std::string nestedTypeKey(member.declaredTypeKey);
            while (const std::optional<std::string> element = fixedArrayElementTypeKey(nestedTypeKey))
            {
                nestedTypeKey = *element;
            }
            const std::optional<std::size_t> nestedOrdinal = typeOrdinalForKey(nestedTypeKey);
            if (!nestedOrdinal.has_value() || *nestedOrdinal >= membersByType_.size() ||
                nameLookup_->namedTypes()[*nestedOrdinal].kind != NamedTypeDeclarationKind::Struct)
            {
                continue;
            }
            dependents[*nestedOrdinal].push_back(typeOrdinal);
        }
    }

    while (!pending.empty())
    {
        const std::size_t owner = pending.front();
        pending.pop_front();
        for (const std::size_t dependent : dependents[owner])
        {
            if (transitiveOwnershipCache_[dependent] != 0)
            {
                continue;
            }
            transitiveOwnershipCache_[dependent] = 1;
            pending.push_back(dependent);
        }
    }
}

bool ProjectMemberModel::typeTransitivelyHasCustomDestructor(std::string_view typeKey) const
{
    if (nameLookup_ == nullptr)
    {
        return false;
    }

    std::vector<std::string> pending{std::string(typeKey)};
    std::unordered_set<std::size_t> visited;
    while (!pending.empty())
    {
        std::string candidate = std::move(pending.back());
        pending.pop_back();
        if (const std::optional<std::vector<std::string>> tuple =
                ProjectTypeConversion::tupleElementTypeKeys(candidate))
        {
            pending.insert(pending.end(), tuple->begin(), tuple->end());
            continue;
        }
        while (const std::optional<std::string> element = fixedArrayElementTypeKey(candidate))
        {
            candidate = *element;
        }
        const std::optional<std::size_t> ordinal = typeOrdinalForKey(candidate);
        if (!ordinal.has_value() || nameLookup_->namedTypes()[*ordinal].kind != NamedTypeDeclarationKind::Struct)
        {
            continue;
        }
        // EN: X2-06. A C++ record whose copy, assignment and destruction are trivial (a transport value) has no
        //     destructor to run, although its lifetime family declares one: a struct holding it needs no drop glue,
        //     which a precompiled surface would otherwise publish as a destructor (making it move-only in lib).
        // ES: X2-06. Un record C++ con copia, asignacion y destruccion triviales no tiene destructor que ejecutar,
        //     aunque su familia de vida lo declare: un struct que lo contiene no necesita drop glue, que una
        //     superficie precompilada publicaria como destructor (y lo volveria move-only en lib).
        //     Only as a field: the record's own lifetime family keeps its contract.
        //     Solo como campo: la familia de vida del propio record conserva su contrato.
        if (const auto* imported = nameLookup_->cppImportedType(*ordinal);
            candidate != typeKey && imported && imported->origin == CppImportedTypeOrigin::CppRecord &&
            nameLookup_->cppTrivialValueEligible(*ordinal))
        {
            continue;
        }
        if (!visited.insert(*ordinal).second)
        {
            continue;
        }
        for (const std::size_t memberOrdinal : membersByType_[*ordinal])
        {
            if (memberOrdinal >= members_.size())
            {
                continue;
            }
            const ClassMemberSymbol& member = members_[memberOrdinal];
            if (member.kind == ClassMemberKind::Destructor)
            {
                return true;
            }
            if (member.kind == ClassMemberKind::Field && !member.isStatic)
            {
                pending.push_back(member.declaredTypeKey);
            }
        }
    }
    return false;
}

bool ProjectMemberModel::typeRequiresValueDrop(std::string_view typeKey) const
{
    // NS304-T06-F07: iterator/async-iterator carry a Drop function pointer and therefore always
    // require a value drop (the drop glue dispatches through it), like a custom-destructor struct.
    // EN: Freeze C-14: a future carries its Drop function pointer too.
    // ES: Congelamiento C-14: un future tambien lleva su puntero a funcion Drop.
    return typeTransitivelyOwnsStorage(typeKey) || typeTransitivelyHasCustomDestructor(typeKey) ||
           typeKey.starts_with("iterator:") || typeKey.starts_with("async-iterator:") ||
           (typeKey.starts_with("future:") && !typeKey.ends_with("*"));
}

bool ProjectMemberModel::typeIsImplicitlyCopyable(std::string_view typeKey) const
{
    std::vector<std::string> pending{std::string(typeKey)};
    std::unordered_set<std::size_t> visited;
    while (!pending.empty())
    {
        std::string candidate = std::move(pending.back());
        pending.pop_back();
        if (candidate.empty() || candidate == "<error>" || candidate == "builtin:void")
        {
            return false;
        }
        if (language::isFunctionTypeIdentity(candidate))
        {
            continue;
        }
        if (candidate.starts_with("builtin:") || candidate.ends_with("*") || candidate.ends_with("[]"))
        {
            continue;
        }
        if (const std::optional<std::vector<std::string>> tuple =
                ProjectTypeConversion::tupleElementTypeKeys(candidate))
        {
            pending.insert(pending.end(), tuple->begin(), tuple->end());
            continue;
        }
        if (const std::optional<std::string> element = fixedArrayElementTypeKey(candidate))
        {
            pending.push_back(*element);
            continue;
        }
        if (nameLookup_ == nullptr)
        {
            return false;
        }
        const std::optional<std::size_t> ordinal = typeOrdinalForKey(candidate);
        if (!ordinal.has_value())
        {
            return false;
        }
        const NamedTypeDeclaration& declaration = nameLookup_->namedTypes()[*ordinal];
        if (declaration.kind != NamedTypeDeclarationKind::Struct)
        {
            continue;
        }
        if (const auto* imported = nameLookup_->cppImportedType(*ordinal);
            imported && imported->origin == CppImportedTypeOrigin::CppRecord)
        {
            if (!nameLookup_->cppTrivialValueEligible(*ordinal))
            {
                return false;
            }
            continue;
        }

        const std::string_view markers =
            declaration.syntax != nullptr ? std::string_view(declaration.syntax->auxiliaryText()) : std::string_view{};
        const bool declaredMoveOnly = markers.find("move-only-value") != std::string_view::npos;
        const bool explicitCopy = markers.find("copy") != std::string_view::npos;
        if (declaredMoveOnly && !explicitCopy)
        {
            return false;
        }
        // Recursive by-value aggregates are rejected by layout. Returning true at the recursive
        // edge avoids manufacturing a second diagnostic while the outer fields are inspected.
        if (!visited.insert(*ordinal).second)
        {
            continue;
        }
        for (const std::size_t memberOrdinal : membersByType_[*ordinal])
        {
            if (memberOrdinal >= members_.size())
            {
                continue;
            }
            const ClassMemberSymbol& field = members_[memberOrdinal];
            // EN: Freeze C-11: a destructor is a non-trivial lifetime. A plain copy of such a
            //     value ran the destructor once per copy (a returned local was destroyed in the
            //     callee and again in the caller), so the value is move-only, as with an owned
            //     field.
            // ES: Congelamiento C-11: un destructor es un lifetime no trivial. Una copia simple
            //     de ese valor corria el destructor una vez por copia (un local retornado se
            //     destruia en el llamado y otra vez en el llamador), asi que el valor es move-only,
            //     igual que con un campo owned.
            if (field.kind == ClassMemberKind::Destructor && !field.isStatic)
            {
                return false;
            }
            if (field.kind != ClassMemberKind::Field || field.isStatic || field.isConst)
            {
                continue;
            }
            if (field.declaredOwnership == sema::OwnershipKind::Owned)
            {
                return false;
            }
            pending.push_back(field.declaredTypeKey);
        }
    }
    return true;
}

bool ProjectMemberModel::typeIsPlainData(std::string_view typeKey) const
{
    std::vector<std::string> pending{std::string(typeKey)};
    std::unordered_set<std::size_t> visited;
    while (!pending.empty())
    {
        std::string candidate = std::move(pending.back());
        pending.pop_back();
        if (candidate.empty() || candidate == "<error>" || candidate == "builtin:void" ||
            candidate == "builtin:string" || candidate == "builtin:null" || candidate.ends_with("*") ||
            candidate.ends_with("[]") || language::isFunctionTypeIdentity(candidate))
        {
            return false;
        }
        if (candidate.starts_with("builtin:"))
        {
            continue;
        }
        if (const std::optional<std::vector<std::string>> tuple =
                ProjectTypeConversion::tupleElementTypeKeys(candidate))
        {
            pending.insert(pending.end(), tuple->begin(), tuple->end());
            continue;
        }
        if (const std::optional<std::string> element = fixedArrayElementTypeKey(candidate))
        {
            pending.push_back(*element);
            continue;
        }
        if (nameLookup_ == nullptr)
        {
            return false;
        }
        const std::optional<std::size_t> ordinal = typeOrdinalForKey(candidate);
        if (!ordinal.has_value())
        {
            return false;
        }
        const NamedTypeDeclaration& declaration = nameLookup_->namedTypes()[*ordinal];
        if (declaration.kind == NamedTypeDeclarationKind::Enum)
        {
            continue;
        }
        if (declaration.kind != NamedTypeDeclarationKind::Struct)
        {
            return false;
        }
        if (typeRequiresValueDrop(candidate))
        {
            return false;
        }
        if (!visited.insert(*ordinal).second)
        {
            continue;
        }
        for (const std::size_t memberOrdinal : membersByType_[*ordinal])
        {
            if (memberOrdinal >= members_.size())
            {
                continue;
            }
            const ClassMemberSymbol& field = members_[memberOrdinal];
            if (field.kind != ClassMemberKind::Field || field.isStatic || field.isConst)
            {
                continue;
            }
            pending.push_back(field.declaredTypeKey);
        }
    }
    return true;
}

bool ProjectMemberModel::typeContainsThreadLocalSharedPointer(std::string_view typeKey) const
{
    if (nameLookup_ == nullptr)
    {
        return false;
    }
    const std::size_t namedTypeCount = nameLookup_->namedTypes().size();
    if (threadLocalSharedPointerCache_.size() < namedTypeCount * 2U)
    {
        threadLocalSharedPointerCache_.assign(namedTypeCount * 2U, 0);
    }

    std::vector<std::size_t> visitedInThisCall;

    const auto checkOrdinal = [&](auto&& self, std::size_t ordinal, bool includeDerived) -> bool
    {
        if (ordinal >= namedTypeCount)
        {
            return false;
        }
        const std::size_t stateIndex = ordinal * 2U + (includeDerived ? 1U : 0U);
        const std::uint8_t cached = threadLocalSharedPointerCache_[stateIndex];
        if (cached == 3U)
        {
            return true;
        }
        if (cached == 2U || cached == 1U)
        {
            return false;
        }

        threadLocalSharedPointerCache_[stateIndex] = 1U;
        visitedInThisCall.push_back(stateIndex);
        const auto& declaration = nameLookup_->namedTypes()[ordinal];
        if (genericModel_ != nullptr)
        {
            const std::string candidateKey = "type:" + declaration.identity.key();
            const auto* specialization = genericModel_->specializationForTypeKey(candidateKey);
            if (specialization != nullptr && specialization->templateOrdinal < genericModel_->templates().size())
            {
                const auto& original = genericModel_->templates()[specialization->templateOrdinal];
                const std::string expected =
                    original.moduleName + "::" + original.namespaceName + "." + specialization->specializedName;
                if (original.namespaceName == "NativeSharp.Core" && original.ownerName.empty() &&
                    (original.name == "Rc" || original.name == "WeakRc") &&
                    specialization->specializedName == declaration.identity.name() &&
                    declaration.identity.key() == expected && specialization->templateKey == original.canonicalKey)
                {
                    threadLocalSharedPointerCache_[stateIndex] = 3U;
                    return true;
                }
            }
        }

        const auto checkKey = [&](auto&& selfKey, std::string_view candidate, bool childIncludeDerived) -> bool
        {
            if (candidate.starts_with("ref:") || candidate.starts_with("refmut:"))
            {
                return selfKey(selfKey, candidate.substr(candidate.find(':') + 1), childIncludeDerived);
            }
            if (candidate.ends_with('*'))
            {
                return selfKey(selfKey, candidate.substr(0, candidate.size() - 1), childIncludeDerived);
            }
            if (const auto element = ProjectTypeConversion::nativeArrayElementType(candidate))
            {
                return selfKey(selfKey, *element, childIncludeDerived);
            }
            if (const auto element = fixedArrayElementTypeKey(candidate))
            {
                return selfKey(selfKey, *element, childIncludeDerived);
            }
            if (const auto elements = ProjectTypeConversion::tupleElementTypeKeys(candidate))
            {
                for (const auto& element : *elements)
                {
                    if (selfKey(selfKey, element, childIncludeDerived))
                    {
                        return true;
                    }
                }
                return false;
            }
            const auto childOrdinal = typeOrdinalForKey(candidate);
            if (!childOrdinal.has_value())
            {
                return false;
            }
            return self(self, *childOrdinal, childIncludeDerived);
        };

        if (includeDerived && ordinal < sharedStaticDerivedByType_.size())
        {
            for (const std::size_t derived : sharedStaticDerivedByType_[ordinal])
            {
                if (self(self, derived, true))
                {
                    threadLocalSharedPointerCache_[stateIndex] = 3U;
                    return true;
                }
            }
        }
        if (declaration.kind == NamedTypeDeclarationKind::Class)
        {
            for (const auto& part : declaration.parts)
            {
                if (part.syntax == nullptr)
                {
                    continue;
                }
                if (!part.syntax->typeSyntaxes().empty())
                {
                    for (const ast::TypeSyntax* base : part.syntax->typeSyntaxes())
                    {
                        if (checkKey(checkKey, canonicalTypeKey(base, *nameLookup_), false))
                        {
                            threadLocalSharedPointerCache_[stateIndex] = 3U;
                            return true;
                        }
                    }
                }
                else if (part.syntax->typeSyntax() != nullptr)
                {
                    if (checkKey(checkKey, canonicalTypeKey(part.syntax->typeSyntax(), *nameLookup_), false))
                    {
                        threadLocalSharedPointerCache_[stateIndex] = 3U;
                        return true;
                    }
                }
            }
        }
        if (ordinal < membersByType_.size())
        {
            for (const std::size_t memberOrdinal : membersByType_[ordinal])
            {
                if (memberOrdinal >= members_.size())
                {
                    continue;
                }
                const auto& field = members_[memberOrdinal];
                if (field.kind != ClassMemberKind::Field || field.isStatic)
                {
                    continue;
                }
                if (checkKey(checkKey, field.declaredTypeKey, true))
                {
                    threadLocalSharedPointerCache_[stateIndex] = 3U;
                    return true;
                }
            }
        }

        return false;
    };

    const auto checkRootKey = [&](auto&& selfKey, std::string_view candidate) -> bool
    {
        if (candidate.starts_with("ref:") || candidate.starts_with("refmut:"))
        {
            return selfKey(selfKey, candidate.substr(candidate.find(':') + 1));
        }
        if (candidate.ends_with('*'))
        {
            return selfKey(selfKey, candidate.substr(0, candidate.size() - 1));
        }
        if (const auto element = ProjectTypeConversion::nativeArrayElementType(candidate))
        {
            return selfKey(selfKey, *element);
        }
        if (const auto element = fixedArrayElementTypeKey(candidate))
        {
            return selfKey(selfKey, *element);
        }
        if (const auto elements = ProjectTypeConversion::tupleElementTypeKeys(candidate))
        {
            for (const auto& element : *elements)
            {
                if (selfKey(selfKey, element))
                {
                    return true;
                }
            }
            return false;
        }
        const auto ordinal = typeOrdinalForKey(candidate);
        if (!ordinal.has_value())
        {
            return false;
        }
        return checkOrdinal(checkOrdinal, *ordinal, true);
    };

    const bool found = checkRootKey(checkRootKey, typeKey);
    const std::uint8_t finalState = found ? 0U : 2U;
    for (const std::size_t stateIndex : visitedInThisCall)
    {
        if (threadLocalSharedPointerCache_[stateIndex] == 1U)
        {
            threadLocalSharedPointerCache_[stateIndex] = finalState;
        }
    }
    return found;
}

bool ProjectMemberModel::isCppRangeType(std::string_view typeKey) const
{
    if (nameLookup_ == nullptr || !typeKey.starts_with("type:") || typeKey.ends_with('*'))
    {
        return false;
    }
    const auto ordinal = nameLookup_->typeOrdinalForIdentity(typeKey.substr(5));
    const auto* imported = ordinal ? nameLookup_->cppImportedType(*ordinal) : nullptr;
    return imported != nullptr && imported->origin == CppImportedTypeOrigin::CppRecord &&
           !findMembers(*ordinal, "begin").empty() && !findMembers(*ordinal, "end").empty() &&
           findMembers(*ordinal, "GetEnumerator").empty();
}

std::optional<std::string> ProjectMemberModel::aggregateHeldCppRecord(std::string_view typeKey) const
{
    if (nameLookup_ == nullptr)
    {
        return std::nullopt;
    }
    std::vector<std::string> pending;
    if (const auto tuple = ProjectTypeConversion::tupleElementTypeKeys(typeKey))
    {
        pending = *tuple;
    }
    else if (const auto element = fixedArrayElementTypeKey(typeKey))
    {
        pending.push_back(*element);
    }
    while (!pending.empty())
    {
        std::string candidate = std::move(pending.back());
        pending.pop_back();
        if (const auto tuple = ProjectTypeConversion::tupleElementTypeKeys(candidate))
        {
            pending.insert(pending.end(), tuple->begin(), tuple->end());
            continue;
        }
        if (const auto element = fixedArrayElementTypeKey(candidate))
        {
            pending.push_back(*element);
            continue;
        }
        if (!candidate.starts_with("type:") || candidate.ends_with('*'))
        {
            continue;
        }
        const auto ordinal = nameLookup_->typeOrdinalForIdentity(std::string_view(candidate).substr(5));
        if (!ordinal)
        {
            continue;
        }
        const auto* imported = nameLookup_->cppImportedType(*ordinal);
        if (imported && imported->origin == CppImportedTypeOrigin::CppRecord &&
            !nameLookup_->cppTrivialValueEligible(*ordinal))
        {
            return candidate.substr(5);
        }
    }
    return std::nullopt;
}

bool ProjectMemberModel::typeIsMoveOnly(std::string_view typeKey) const
{
    std::vector<std::string> pending{std::string(typeKey)};
    while (!pending.empty())
    {
        std::string candidate = std::move(pending.back());
        pending.pop_back();
        if (candidate.empty() || candidate == "<error>" || candidate == "builtin:void" ||
            candidate.starts_with("builtin:") || candidate.ends_with("*") || candidate.ends_with("[]"))
        {
            continue;
        }
        // EN: Freeze C-14: a future owns its frame, so a copy would release it twice.
        // ES: Congelamiento C-14: un future es dueno de su frame; una copia lo liberaria dos veces.
        if (candidate.starts_with("future:"))
        {
            return true;
        }
        if (const std::optional<std::vector<std::string>> tuple =
                ProjectTypeConversion::tupleElementTypeKeys(candidate))
        {
            pending.insert(pending.end(), tuple->begin(), tuple->end());
            continue;
        }
        if (const std::optional<std::string> element = fixedArrayElementTypeKey(candidate))
        {
            pending.push_back(*element);
            continue;
        }
        const std::optional<std::size_t> ordinal = typeOrdinalForKey(candidate);
        if (ordinal.has_value() && nameLookup_ != nullptr &&
            nameLookup_->namedTypes()[*ordinal].kind == NamedTypeDeclarationKind::Struct &&
            !typeIsImplicitlyCopyable(candidate))
        {
            return true;
        }
    }
    return false;
}

std::span<const std::size_t> ProjectMemberModel::promotedMembersOfType(std::size_t typeOrdinal) const noexcept
{
    static const std::vector<std::size_t> empty;
    return typeOrdinal < promotedMembersByType_.size()
               ? std::span<const std::size_t>(promotedMembersByType_[typeOrdinal])
               : std::span<const std::size_t>(empty);
}

void ProjectMemberModel::addCppMirrorSymbol(std::size_t memberOrdinal, const std::string& symbol)
{
    if (memberOrdinal >= members_.size())
    {
        return;
    }
    auto& symbols = members_[memberOrdinal].cppMirrorSymbols;
    if (("\n" + symbols + "\n").find("\n" + symbol + "\n") != std::string::npos)
    {
        return;
    }
    symbols += (symbols.empty() ? "" : "\n") + symbol;
}

std::span<const std::size_t> ProjectMemberModel::findMembers(std::size_t typeOrdinal,
                                                             std::string_view name) const noexcept
{
    static const std::vector<std::size_t> empty;
    if (typeOrdinal >= membersByName_.size())
    {
        return empty;
    }
    const auto found = membersByName_[typeOrdinal].find(name);
    return found != membersByName_[typeOrdinal].end() ? std::span<const std::size_t>(found->second)
                                                      : std::span<const std::size_t>(empty);
}

std::span<const std::size_t> ProjectMemberModel::findMembers(std::string_view name) const noexcept
{
    return indexes_->memberOrdinalsForName(name);
}

std::span<const std::size_t> ProjectMemberModel::findMembersBySignature(std::size_t typeOrdinal,
                                                                        std::string_view signature) const noexcept
{
    return indexes_->memberOrdinalsForSignature(typeOrdinal, signature);
}

std::optional<std::size_t> ProjectMemberModel::typeOrdinalForKey(std::string_view typeKey) const noexcept
{
    if (!typeKey.starts_with("type:"))
    {
        return std::nullopt;
    }
    const auto found = typeOrdinalByKey_.find(typeKey.substr(5));
    return found != typeOrdinalByKey_.end() ? std::optional<std::size_t>(found->second) : std::nullopt;
}

void ProjectMemberModel::buildMemberNameIndex()
{
    membersByName_.clear();
    membersByName_.resize(membersByType_.size());
    for (std::size_t typeOrdinal = 0; typeOrdinal < membersByType_.size(); ++typeOrdinal)
    {
        MemberNameIndex& byName = membersByName_[typeOrdinal];
        for (const std::size_t memberOrdinal : membersByType_[typeOrdinal])
        {
            if (memberOrdinal >= members_.size())
            {
                continue;
            }
            const ClassMemberSymbol& member = members_[memberOrdinal];
            if (member.isCppAnonymousCarrier ||
                (member.isCompilerGenerated && member.syntax != nullptr &&
                 member.syntax->auxiliaryText().find("anonymous-member-carrier") != std::string::npos))
            {
                continue;
            }
            byName[member.name].push_back(memberOrdinal);
        }
        if (typeOrdinal >= promotedMembersByType_.size())
        {
            continue;
        }
        for (const std::size_t memberOrdinal : promotedMembersByType_[typeOrdinal])
        {
            if (memberOrdinal < members_.size())
            {
                byName[members_[memberOrdinal].name].push_back(memberOrdinal);
            }
        }
    }
}

void ProjectMemberModel::buildMembersDeclaredByTypeIndex()
{
    const std::size_t typeCount = nameLookup_ != nullptr ? nameLookup_->namedTypes().size() : membersByType_.size();
    membersDeclaredByType_.clear();
    membersDeclaredByType_.resize(typeCount);
    for (std::size_t memberOrdinal = 0; memberOrdinal < members_.size(); ++memberOrdinal)
    {
        const std::size_t typeOrdinal = members_[memberOrdinal].declaringTypeOrdinal;
        if (typeOrdinal < membersDeclaredByType_.size())
        {
            membersDeclaredByType_[typeOrdinal].push_back(memberOrdinal);
        }
    }
    membersDeclaredByTypeIndexBuilt_ = true;
}

} // namespace nativesharp::frontend
