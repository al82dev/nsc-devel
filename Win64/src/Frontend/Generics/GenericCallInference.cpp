#include "nativesharp/Frontend/ProjectGenericModel.h"
#include "../Internal/CloneDepthGuard.h"
#include "../Cache/CachePayloadReader.h"
#include "../Internal/EnumConstResolver.h"
#include "../Internal/SpecializationWaveTimer.h"
#include "../Internal/InterfaceFingerprint.h"
#include "../Internal/ImplementationFingerprint.h"
#include "../Internal/LocatedNode.h"
#include "../Internal/MirFunctionKey.h"
#include "../Internal/MirCacheRecord.h"
#include "../Internal/ProjectGenericDependencyFrame.h"
#include "../Internal/ProjectGenericBodyFrame.h"
#include "../Internal/ProjectGenericAliasFrame.h"
#include "../Internal/ProjectGenericChildWork.h"
#include "../Internal/ProjectGenericCollectFrame.h"
#include "../Internal/ProjectGenericProcessFrame.h"
#include "../Internal/ProjectGenericReservedDemand.h"
#include "../Internal/TypeWork.h"
#include "nativesharp/Frontend/ProjectOpaqueResultModel.h"

#include "nativesharp/AST/TypeSyntax.h"
#include "nativesharp/Basic/Sha256.h"
#include "nativesharp/Diagnostics/DiagnosticEngine.h"
#include "nativesharp/Diagnostics/DiagnosticId.h"
#include "nativesharp/Diagnostics/DiagnosticSeverity.h"
#include "nativesharp/Frontend/IntegerLiteralTyping.h"
#include "nativesharp/Frontend/ProjectIntegerEvaluator.h"
#include "nativesharp/Frontend/ProjectTypeConversion.h"
#include "nativesharp/Language/CallableSemantics.h"
#include "nativesharp/Lexer/TokenKind.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <future>
#include <iomanip>
#include <limits>
#include <sstream>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include "GenericModelSupport.h"
#include "Support/TemplateClassification.h"
#include "Support/TemplateSpelling.h"
#include "Support/ConstGenericArguments.h"
#include "Support/GenericPatterns.h"
#include "Cache/TemplateCatalogCodec.h"

namespace nativesharp::frontend
{
using internal::appendOwner;
using internal::CachePayloadReader;
using internal::computeTemplateSourceFingerprint;
using internal::constArgumentExpression;
using internal::constGenericParameterTypeKey;
using internal::decodeConstGenericArgument;
using internal::deserializeAstNodeTree;
using internal::enclosingTypeSpellings;
using internal::EnumConstResolver;
using internal::genericArityAccepts;
using internal::genericAritySpelling;
using internal::genericTemplateAccessibility;
using internal::genericTypeTemplateKind;
using internal::isGenericMethodTemplateNode;
using internal::isGenericTypeTemplateNode;
using internal::isNamedTypeDeclaration;
using internal::isStructuralGenericSurface;
using internal::methodSpecializationFamilyKey;
using internal::MirCacheRecord;
using internal::normalizeConstExpressionArgument;
using internal::qualifiedName;
using internal::receiverSourceSpelling;
using internal::restoreCatalogEntry;
using internal::serializeAstNodeTree;
using internal::serializeCatalogEntry;
using internal::serializeMirCacheRecord;
using internal::SpecializationWaveTimer;
using internal::splitDotted;
using internal::stableHashSuffix;
using internal::templateCacheKey;
using internal::templateSourceSpelling;
using internal::trailingPackIndex;
using internal::valueParameterCount;
#if 0  // INSTRUMENTATION CODE
using internal::genericNodeDetail;
using internal::genericTypeDetail;
using internal::genericUnitDetail;
using internal::GenericWorkProgress;
#endif // INSTRUMENTATION CODE
namespace
{
// L-126: whether a parameter or result type names one of the method's type parameters (also as a constant array
//     extent, a tuple element or a function type part). / Si un tipo nombra un parametro de tipo del metodo.
bool mentionsGenericParameter(const ast::TypeSyntax* type, const std::unordered_set<std::string>& parameters)
{
    if (type == nullptr)
    {
        return false;
    }
    if (parameters.contains(type->baseName()))
    {
        return true;
    }
    for (const ast::TypeSyntax* argument : type->typeArguments())
    {
        if (mentionsGenericParameter(argument, parameters))
        {
            return true;
        }
    }
    for (const ast::TypeModifierSyntax& modifier : type->modifiers())
    {
        if (modifier.arrayCount != nullptr && modifier.arrayCount->kind() == ast::AstNodeKind::IdentifierExpression &&
            parameters.contains(modifier.arrayCount->text()))
        {
            return true;
        }
    }
    return type->isFunction() && (mentionsGenericParameter(type->functionReturnType(), parameters) ||
                                  mentionsGenericParameter(type->functionErrorType(), parameters));
}
} // namespace

std::vector<ProjectGenericModel::TemplateState*>
ProjectGenericModel::resolveGenericInferenceCandidates(const ProjectSyntaxUnit& unit, const std::string& namespaceName,
                                                       const std::string& ownerName, const GenericLookupScope& scope,
                                                       const ast::AstNode* callee, const std::string& methodName)
{
    if (callee->kind() == ast::AstNodeKind::IdentifierExpression ||
        (callee->kind() == ast::AstNodeKind::MemberExpression && callee->first() != nullptr &&
         callee->first()->kind() == ast::AstNodeKind::ThisExpression))
    {
        const std::size_t dot = ownerName.find_last_of(".+");
        const std::string_view closedName =
            dot == std::string::npos ? std::string_view(ownerName) : std::string_view(ownerName).substr(dot + 1U);
        const ast::AstNode* ownerTemplate = nullptr;
        for (const GenericSpecializationRecord& specialization : specializations_)
        {
            if (specialization.specializedName != closedName ||
                specialization.templateOrdinal >= templateStates_.size())
            {
                continue;
            }
            const TemplateState& owner = templateStates_[specialization.templateOrdinal];
            if (owner.record.projectOrdinal != unit.projectOrdinal() || owner.record.namespaceName != namespaceName ||
                (owner.record.kind != GenericTemplateKind::Class && owner.record.kind != GenericTemplateKind::Struct))
            {
                continue;
            }
            if (ownerTemplate != nullptr && ownerTemplate != specialization.templateSyntax)
            {
                return {};
            }
            ownerTemplate = specialization.templateSyntax;
        }
        if (ownerTemplate != nullptr)
        {
            std::vector<TemplateState*> candidates;
            if (const auto bucket = methodsByName_.find(methodName); bucket != methodsByName_.end())
            {
                for (TemplateState* candidate : bucket->second)
                {
                    if (candidate != nullptr && candidate->parent == ownerTemplate &&
                        templateVisible(unit.projectOrdinal(), candidate->record))
                    {
                        candidates.push_back(candidate);
                    }
                }
            }
            return candidates;
        }
    }
    // Resolve implicit, this and base receivers against the enclosing ordinary class, including
    // inherited methods. A declaration of the name hides declarations in more distant bases.
    const bool implicitReceiver = callee->kind() == ast::AstNodeKind::IdentifierExpression;
    const bool thisReceiver = callee->kind() == ast::AstNodeKind::MemberExpression && callee->first() &&
                              callee->first()->kind() == ast::AstNodeKind::ThisExpression;
    const bool baseReceiver = callee->kind() == ast::AstNodeKind::MemberExpression && callee->first() &&
                              callee->first()->kind() == ast::AstNodeKind::BaseExpression;
    if ((implicitReceiver || thisReceiver || baseReceiver) && !ownerName.empty())
    {
        std::string sourceName = qualifiedName(namespaceName, ownerName);
        std::replace(sourceName.begin(), sourceName.end(), '+', '.');
        const ast::AstNode* owner = nullptr;
        if (const auto found = declaredTypeIdentitiesBySourceName_.find(sourceName);
            found != declaredTypeIdentitiesBySourceName_.end())
        {
            for (const std::size_t index : found->second)
            {
                const auto& item = declaredTypeIdentities_[index];
                if (item.projectOrdinal != unit.projectOrdinal())
                {
                    continue;
                }
                if (owner != nullptr)
                {
                    owner = nullptr;
                    break;
                }
                owner = item.syntax;
            }
        }
        bool skipCurrent = baseReceiver;
        std::unordered_set<const ast::AstNode*> visited;
        while (owner != nullptr && visited.insert(owner).second)
        {
            if (!skipCurrent)
            {
                std::vector<TemplateState*> candidates;
                if (const auto bucket = methodsByName_.find(methodName); bucket != methodsByName_.end())
                {
                    for (TemplateState* candidate : bucket->second)
                    {
                        if (candidate && candidate->parent == owner &&
                            templateVisible(unit.projectOrdinal(), candidate->record))
                        {
                            candidates.push_back(candidate);
                        }
                    }
                }
                if (!candidates.empty())
                {
                    return candidates;
                }
                if (std::ranges::any_of(owner->children(),
                                        [&](const ast::AstNode* member)
                                        {
                                            return member && member->kind() == ast::AstNodeKind::MethodDeclaration &&
                                                   member->text() == methodName;
                                        }))
                {
                    break;
                }
            }
            skipCurrent = false;
            const auto context = declaredFieldContexts_.find(owner);
            if (context == declaredFieldContexts_.end() || context->second.unit == nullptr)
            {
                break;
            }
            GenericLookupScope baseScope;
            baseScope.importedNamespaces.write() = context->second.imports;
            baseScope.aliases.write() = context->second.aliases;
            const ast::AstNode* next = nullptr;
            for (const ast::TypeSyntax* base : owner->typeSyntaxes())
            {
                if (!base || !base->typeArguments().empty())
                {
                    continue;
                }
                const DeclaredTypeIdentity* resolved = resolveDeclaredTypeIdentity(
                    base, context->second.unit->projectOrdinal(), context->second.namespaceName, baseScope);
                if (!resolved || !resolved->syntax || resolved->syntax->kind() != ast::AstNodeKind::ClassDeclaration)
                {
                    continue;
                }
                if (next)
                {
                    next = nullptr;
                    break;
                }
                next = resolved->syntax;
            }
            owner = next;
        }
    }
    if (callee->kind() == ast::AstNodeKind::MemberExpression && callee->first() != nullptr)
    {
        const auto bucket = methodsByName_.find(methodName);
        const bool hasNamedCandidates = bucket != methodsByName_.end();
        const ast::TypeSyntax* actual = nullptr;
        if (hasNamedCandidates && callee->first()->kind() == ast::AstNodeKind::IdentifierExpression)
        {
            actual = scope.findValueType(callee->first()->text());
            if (actual == nullptr)
            {
                actual = callee->first()->typeSyntax();
            }
        }
        else if (hasNamedCandidates && callee->first()->kind() == ast::AstNodeKind::CallExpression)
        {
            const auto inferred = inferredCallReturnTypes_.find(callee->first());
            if (inferred != inferredCallReturnTypes_.end())
            {
                actual = inferred->second;
            }
            else if (const auto ordinary = ordinaryCallableReturnTypes_.find(methodCalleeName(callee->first()));
                     ordinary != ordinaryCallableReturnTypes_.end())
            {
                actual = ordinary->second;
            }
        }
        const ast::AstNode* receiverDeclaration = nullptr;
        const DeclaredTypeIdentity* ordinaryReceiver = nullptr;
        if (actual != nullptr && !actual->typeArguments().empty())
        {
            TypeResolution owner =
                resolveTypeTemplate(unit, namespaceName, actual->baseName(), actual->typeArguments().size(), scope);
            if (owner.kind == TypeResolutionKind::Unique && owner.state != nullptr)
            {
                receiverDeclaration = owner.state->syntax;
            }
        }
        else if (actual != nullptr)
        {
            ordinaryReceiver = resolveDeclaredTypeIdentity(actual, unit.projectOrdinal(), namespaceName, scope);
        }
        if (receiverDeclaration != nullptr || ordinaryReceiver != nullptr)
        {
            std::vector<TemplateState*> candidates;
            for (TemplateState* candidate : bucket->second)
            {
                const bool sameOwner =
                    receiverDeclaration != nullptr
                        ? candidate->parent == receiverDeclaration
                        : candidate->parent != nullptr && candidate->parent->genericParameters().empty() &&
                              candidate->record.projectOrdinal == ordinaryReceiver->projectOrdinal &&
                              templateSourceSpelling(candidate->record.namespaceName, candidate->record.ownerName) ==
                                  ordinaryReceiver->sourceName;
                if (sameOwner && templateVisible(unit.projectOrdinal(), candidate->record))
                {
                    candidates.push_back(candidate);
                }
            }
            // Search ordinary class bases in declaration scope when the receiver itself has no
            // candidate. Do not skip a declaration that hides the inherited name.
            if (candidates.empty() && ordinaryReceiver != nullptr)
            {
                const ast::AstNode* owner = ordinaryReceiver->syntax;
                std::unordered_set<const ast::AstNode*> visited;
                while (owner != nullptr && visited.insert(owner).second)
                {
                    const bool declaresName =
                        std::ranges::any_of(owner->children(),
                                            [&](const ast::AstNode* member)
                                            {
                                                return member != nullptr &&
                                                       member->kind() == ast::AstNodeKind::MethodDeclaration &&
                                                       member->text() == methodName;
                                            });
                    if (declaresName)
                    {
                        break;
                    }
                    const auto context = declaredFieldContexts_.find(owner);
                    if (context == declaredFieldContexts_.end() || context->second.unit == nullptr)
                    {
                        break;
                    }
                    GenericLookupScope baseScope;
                    baseScope.importedNamespaces.write() = context->second.imports;
                    baseScope.aliases.write() = context->second.aliases;
                    const ast::AstNode* baseOwner = nullptr;
                    for (const ast::TypeSyntax* base : owner->typeSyntaxes())
                    {
                        if (base == nullptr || !base->typeArguments().empty())
                        {
                            continue;
                        }
                        const DeclaredTypeIdentity* resolved = resolveDeclaredTypeIdentity(
                            base, context->second.unit->projectOrdinal(), context->second.namespaceName, baseScope);
                        if (resolved == nullptr || resolved->syntax == nullptr ||
                            resolved->syntax->kind() != ast::AstNodeKind::ClassDeclaration)
                        {
                            continue;
                        }
                        if (baseOwner != nullptr)
                        {
                            baseOwner = nullptr;
                            break;
                        }
                        baseOwner = resolved->syntax;
                    }
                    owner = baseOwner;
                    if (owner == nullptr)
                    {
                        break;
                    }
                    for (TemplateState* candidate : bucket->second)
                    {
                        if (candidate != nullptr && candidate->parent == owner &&
                            templateVisible(unit.projectOrdinal(), candidate->record))
                        {
                            candidates.push_back(candidate);
                        }
                    }
                    if (!candidates.empty())
                    {
                        break;
                    }
                }
            }
            // TL-LANG-412: a generic method of an extension of the receiver type has the extension, not
            // the type, as parent. When the receiver type declares no such method and an extension does,
            // continue to the namespace-level lookup below, which finds extension members
            // (NS304-T08-F06), as it did before 8046d2223 added this owner path.
            bool extensionDeclares = false;
            for (const TemplateState* candidate : bucket->second)
            {
                if (candidate != nullptr && candidate->parent != nullptr &&
                    candidate->parent->kind() == ast::AstNodeKind::ExtensionDeclaration)
                {
                    extensionDeclares = true;
                }
            }
            if (!candidates.empty() || !extensionDeclares)
            {
                return candidates;
            }
        }
    }
    std::string requestedOwner = templateSourceSpelling(namespaceName, ownerName);
    if (callee->kind() == ast::AstNodeKind::MemberExpression)
    {
        const std::string written = receiverSourceSpelling(callee->first());
        if (!written.empty())
        {
            requestedOwner = written;
        }
    }
    QualifiedNameSiteContext siteContext = makeQualifiedNameSite(namespaceName, ownerName, scope);
    const QualifiedNameSite& site = siteContext.site;
    constexpr std::size_t kAny = std::numeric_limits<std::size_t>::max();
    std::vector<TemplateState*> named = templatesNamedBy(unit, site, requestedOwner, methodName, kAny, kAny);
    // NS304-T08-F06: an extension member access has a VALUE receiver, not an owner. When the
    // receiver spelling finds no template, the extension is a namespace-level declaration, so
    // retry with the lexical namespace as the owner.
    if (named.empty() && callee->kind() == ast::AstNodeKind::MemberExpression)
    {
        named = templatesNamedBy(unit, site, templateSourceSpelling(namespaceName, {}), methodName, kAny, kAny);
    }
    // EN: GN1. A bare name called inside a class (`projectWorldCoordToScreen(x, y, z, ...)`) also names a generic
    //     function of the enclosing namespace, as the ordinary lookup finds a non-generic one: when the class
    //     declares no such generic method, the namespace level is searched and T is inferred from the arguments.
    // ES: GN1. Un nombre simple llamado dentro de una clase tambien nombra una funcion generica del namespace que la
    //     contiene: si la clase no declara tal metodo generico, se busca en el namespace y T se infiere.
    if (named.empty() && callee->kind() == ast::AstNodeKind::IdentifierExpression && !ownerName.empty())
    {
        named = templatesNamedBy(unit, site, templateSourceSpelling(namespaceName, {}), methodName, kAny, kAny);
    }
    return named;
}

void ProjectGenericModel::inferNestedGenericCallArguments(ProjectSyntaxUnit& unit, ast::AstNode* call,
                                                          const std::string& namespaceName,
                                                          const std::string& ownerName, const GenericLookupScope& scope,
                                                          diagnostics::DiagnosticEngine& diagnostics,
                                                          std::size_t inferenceDepth)
{
    // First collect bottom-up evidence without diagnosing a missing context. A later candidate may
    // provide an exact parameter type to the inner call (for example `int x = Id(Make())`).
    // The source AST is finite and inferenceDepth applies the same public bound as materialization.
    for (ast::AstNode* argument : call->children())
    {
        if (argument == nullptr || argument->kind() != ast::AstNodeKind::CallExpression ||
            (!argument->typeSyntaxes().empty() || argument->flag()))
        {
            continue;
        }
        inferGenericCall(unit, argument, namespaceName, ownerName, scope, diagnostics, nullptr, false,
                         inferenceDepth + 1U);
        if (!argument->typeSyntaxes().empty())
        {
            processGenericCall(unit, argument, namespaceName, ownerName, scope, diagnostics);
        }
    }
}

bool ProjectGenericModel::hasApplicableNonGenericOverload(const std::vector<TemplateState*>& candidates,
                                                          const ast::AstNode* call, const std::string& methodName,
                                                          const ast::TypeSyntax* expectedType,
                                                          std::size_t projectOrdinal, std::string_view namespaceName,
                                                          const GenericLookupScope& scope) const
{
    // A potentially applicable non-generic overload remains an ordinary overload-resolution
    // problem. An exact expected type can, however, prove an overload irrelevant by return type;
    // adding such an unrelated declaration must not disable otherwise deterministic inference.
    const auto* expected = resolveDeclaredTypeIdentity(expectedType, projectOrdinal, namespaceName, scope);
    const auto returnTypeMatchesExpected = [&](const ast::TypeSyntax* result, const TemplateState& candidate)
    {
        if (expectedType == nullptr || result == nullptr)
        {
            return true;
        }
        // Imported signatures carry module-qualified names. Resolve each side in its own
        // context so a consumer's using directive cannot alias two different libraries.
        if (expected != nullptr && result->modifiers().empty() && expectedType->modifiers().empty())
        {
            GenericLookupScope declarationScope;
            if (result->baseName().find("::") == std::string::npos)
            {
                declarationScope.importedNamespaces.write() = candidate.declarationImports;
                declarationScope.aliases.write() = candidate.declarationAliases;
            }
            const auto* declared = resolveDeclaredTypeIdentity(result, candidate.record.projectOrdinal,
                                                               candidate.record.namespaceName, declarationScope);
            if (declared != nullptr)
            {
                return declared->identityKey == expected->identityKey;
            }
        }
        const auto* left = resolvedTypeIdentity(result);
        const auto* right = resolvedTypeIdentity(expectedType);
        if (left != nullptr && right != nullptr)
        {
            return *left == *right;
        }
        if (typeSpelling(result) == typeSpelling(expectedType))
        {
            return true;
        }
        // Only erase a module qualifier when the other spelling lacks one.
        // Two different explicit qualifiers must remain distinct.
        const auto& a = result->baseName();
        const auto& b = expectedType->baseName();
        const auto aModule = a.find("::");
        const auto bModule = b.find("::");
        if ((aModule == std::string::npos) == (bModule == std::string::npos))
        {
            return false;
        }
        const auto* qualified = aModule != std::string::npos ? result : expectedType;
        const auto* plain = qualified == result ? expectedType : result;
        const auto spelling = typeSpelling(qualified);
        const auto separator = spelling.find("::");
        return separator != std::string::npos && spelling.substr(separator + 2U) == typeSpelling(plain);
    };
    for (const TemplateState* candidate : candidates)
    {
        if (candidate == nullptr || candidate->parent == nullptr)
        {
            continue;
        }
        std::vector<const ast::AstNode*> parentNodes;
        parentNodes.push_back(candidate->parent);
        if (!candidate->record.ownerName.empty())
        {
            std::string sourceName = qualifiedName(candidate->record.namespaceName, candidate->record.ownerName);
            std::replace(sourceName.begin(), sourceName.end(), '+', '.');
            if (const auto found = declaredTypeIdentitiesBySourceName_.find(sourceName);
                found != declaredTypeIdentitiesBySourceName_.end())
            {
                for (const std::size_t position : found->second)
                {
                    const DeclaredTypeIdentity& declaration = declaredTypeIdentities_[position];
                    if (declaration.projectOrdinal == candidate->record.projectOrdinal &&
                        declaration.syntax != nullptr && declaration.syntax != candidate->parent)
                    {
                        parentNodes.push_back(declaration.syntax);
                    }
                }
            }
        }
        for (const ast::AstNode* parentNode : parentNodes)
        {
            for (const ast::AstNode* sibling : parentNode->children())
            {
                if (sibling != nullptr && sibling->kind() == ast::AstNodeKind::MethodDeclaration &&
                    sibling->genericParameters().empty() && sibling->text() == methodName &&
                    valueParameterCount(sibling) == call->children().size())
                {
                    if (returnTypeMatchesExpected(sibling->typeSyntax(), *candidate))
                    {
                        return true;
                    }
                }
            }
        }
    }
    return false;
}

bool ProjectGenericModel::hasExactNonGenericOverload(ProjectSyntaxUnit& unit,
                                                     const std::vector<TemplateState*>& candidates,
                                                     const ast::AstNode* call, const std::string& methodName,
                                                     const GenericLookupScope& scope,
                                                     const ast::TypeSyntax* expectedType)
{
    // L09: A non-generic overload dominates generic inference only when all call arguments match its
    // declared parameter types exactly (or when an argument type cannot be inferred locally). When a
    // non-generic overload would require an implicit conversion (e.g., `int -> float` on `Mod(float, float)`
    // alongside `Mod<T>(T, T)`), let generic inference try an exact match first.
    std::vector<std::string> actualSpellings;
    actualSpellings.reserve(call->children().size());
    bool allActualsKnown = true;
    for (const ast::AstNode* argument : call->children())
    {
        ast::TypeSyntax* actual = inferExpressionType(unit, argument, scope);
        if (actual == nullptr)
        {
            allActualsKnown = false;
            actualSpellings.emplace_back();
            continue;
        }
        bool conflict = false;
        const ast::TypeSyntax* resolved = cloneAliasType(unit.arena(), actual, {}, conflict);
        actualSpellings.push_back(typeSpelling(!conflict && resolved != nullptr ? resolved : actual));
    }
    for (const TemplateState* candidate : candidates)
    {
        if (candidate == nullptr || candidate->parent == nullptr)
        {
            continue;
        }
        std::vector<const ast::AstNode*> parentNodes;
        parentNodes.push_back(candidate->parent);
        if (!candidate->record.ownerName.empty())
        {
            std::string sourceName = qualifiedName(candidate->record.namespaceName, candidate->record.ownerName);
            std::replace(sourceName.begin(), sourceName.end(), '+', '.');
            if (const auto found = declaredTypeIdentitiesBySourceName_.find(sourceName);
                found != declaredTypeIdentitiesBySourceName_.end())
            {
                for (const std::size_t position : found->second)
                {
                    const DeclaredTypeIdentity& declaration = declaredTypeIdentities_[position];
                    if (declaration.projectOrdinal == candidate->record.projectOrdinal &&
                        declaration.syntax != nullptr && declaration.syntax != candidate->parent)
                    {
                        parentNodes.push_back(declaration.syntax);
                    }
                }
            }
        }
        for (const ast::AstNode* parentNode : parentNodes)
        {
            for (const ast::AstNode* sibling : parentNode->children())
            {
                if (sibling == nullptr || sibling->kind() != ast::AstNodeKind::MethodDeclaration ||
                    !sibling->genericParameters().empty() || sibling->text() != methodName ||
                    valueParameterCount(sibling) != call->children().size())
                {
                    continue;
                }
                if (expectedType != nullptr && sibling->typeSyntax() != nullptr &&
                    typeSpelling(sibling->typeSyntax()) != typeSpelling(expectedType))
                {
                    continue;
                }
                if (!allActualsKnown)
                {
                    return true;
                }
                std::vector<const ast::AstNode*> params;
                params.reserve(call->children().size());
                for (const ast::AstNode* child : sibling->children())
                {
                    if (child != nullptr && child->kind() == ast::AstNodeKind::ParameterDeclaration)
                    {
                        params.push_back(child);
                    }
                }
                if (params.size() != actualSpellings.size())
                {
                    continue;
                }
                bool exact = true;
                for (std::size_t index = 0; index < params.size(); ++index)
                {
                    const ast::TypeSyntax* paramType = params[index]->typeSyntax();
                    if (paramType == nullptr)
                    {
                        exact = false;
                        break;
                    }
                    bool conflict = false;
                    const ast::TypeSyntax* resolvedParam = cloneAliasType(unit.arena(), paramType, {}, conflict);
                    const std::string paramSpelling =
                        typeSpelling(!conflict && resolvedParam != nullptr ? resolvedParam : paramType);
                    if (paramSpelling != actualSpellings[index])
                    {
                        exact = false;
                        break;
                    }
                }
                if (exact)
                {
                    return true;
                }
            }
        }
    }
    return false;
}

std::size_t ProjectGenericModel::genericPatternSpecificity(const ast::TypeSyntax* pattern,
                                                           const std::unordered_set<std::string>& parameters) const
{
    if (pattern == nullptr)
    {
        return 0;
    }
    std::size_t score = parameters.contains(pattern->baseName()) && pattern->typeArguments().empty() ? 0U : 4U;
    score += pattern->modifiers().size() * 2U;
    for (const ast::TypeSyntax* argument : pattern->typeArguments())
    {
        score += genericPatternSpecificity(argument, parameters);
    }
    return score;
}

bool ProjectGenericModel::mapGenericCallArguments(const ast::AstNode* call, const TemplateState& candidate,
                                                  std::vector<const ast::AstNode*>& parameters,
                                                  std::vector<std::optional<std::size_t>>& mapping,
                                                  bool& extensionCandidate) const
{
    for (const ast::AstNode* child : candidate.syntax->children())
    {
        if (child != nullptr && child->kind() == ast::AstNodeKind::ParameterDeclaration)
        {
            parameters.push_back(child);
        }
    }
    mapping.resize(call->children().size());
    std::vector<bool> used(parameters.size(), false);
    // EN: LKF-355: an extension's first parameter is its receiver, which travels in the callee and is
    //     never a call argument. The positional mapping started at that parameter, so `b.Pick(2)`
    //     matched 2 with the receiver type and inference failed.
    // ES: LKF-355: el primer parámetro de una extensión es su receptor, que viaja en el callee y nunca
    //     es un argumento. El mapeo posicional empezaba en ese parámetro, así que `b.Pick(2)`
    //     emparejaba 2 con el tipo del receptor y la inferencia fallaba.
    extensionCandidate = candidate.syntax->auxiliaryText().find("nsc-extension") != std::string::npos;
    if (extensionCandidate && !used.empty())
    {
        used[0] = true;
    }
    // Value packs: a trailing `Args... args` parameter takes every remaining positional argument,
    // or none.
    const std::optional<std::size_t> valuePack = !parameters.empty() && parameters.back()->typeSyntax() != nullptr &&
                                                         parameters.back()->typeSyntax()->isPackExpansion()
                                                     ? std::optional<std::size_t>(parameters.size() - 1U)
                                                     : std::nullopt;
    std::size_t nextPositional = 0;
    for (std::size_t argumentIndex = 0; argumentIndex < call->children().size(); ++argumentIndex)
    {
        const ast::AstNode* argument = call->children()[argumentIndex];
        std::optional<std::size_t> parameterIndex;
        if (argument != nullptr && !argument->argumentName().empty())
        {
            for (std::size_t index = 0; index < parameters.size(); ++index)
            {
                if (parameters[index]->text() == argument->argumentName())
                {
                    parameterIndex = index;
                    break;
                }
            }
        }
        else
        {
            while (nextPositional < used.size() && used[nextPositional] && nextPositional != valuePack)
            {
                ++nextPositional;
            }
            if (nextPositional < used.size())
            {
                parameterIndex = nextPositional == valuePack ? nextPositional : nextPositional++;
            }
        }
        if (!parameterIndex.has_value() || (used[*parameterIndex] && parameterIndex != valuePack))
        {
            return false;
        }
        used[*parameterIndex] = true;
        mapping[argumentIndex] = parameterIndex;
    }
    // NS304-T08-F06: the extension receiver (first parameter, prepended as `nsc-extension`) is
    // not a call argument, so it must not trigger the "missing argument" check.
    for (std::size_t index = 0; index < parameters.size(); ++index)
    {
        if (!used[index] && parameters[index]->first() == nullptr && !(extensionCandidate && index == 0) &&
            index != valuePack)
        {
            return false;
        }
    }
    return true;
}

bool ProjectGenericModel::inferGenericCandidateEvidence(
    ProjectSyntaxUnit& unit, const ast::AstNode* call, TemplateState& candidate,
    const std::vector<const ast::AstNode*>& parameters, const std::vector<std::optional<std::size_t>>& mapping,
    bool extensionCandidate, const std::unordered_set<std::string>& genericParameters, const GenericLookupScope& scope,
    const ast::TypeSyntax* expectedType, std::unordered_map<std::string, ast::TypeSyntax*>& inferred)
{
    bool viable = true;
    std::unordered_map<std::string, const ast::TypeSyntax*> ownerSubstitutions;
    if (candidate.parent != nullptr && !candidate.parent->genericParameters().empty() && call->first() != nullptr &&
        call->first()->kind() == ast::AstNodeKind::MemberExpression)
    {
        ast::TypeSyntax* receiver = inferExpressionType(unit, call->first()->first(), scope);
        if (receiver != nullptr && receiver->typeArguments().size() == candidate.parent->genericParameters().size())
        {
            for (std::size_t i = 0; i < receiver->typeArguments().size(); ++i)
            {
                if (!genericParameters.contains(candidate.parent->genericParameters()[i]))
                {
                    ownerSubstitutions.emplace(candidate.parent->genericParameters()[i], receiver->typeArguments()[i]);
                }
            }
        }
    }
    const auto ownerPattern = [&](const ast::TypeSyntax* pattern) -> const ast::TypeSyntax*
    {
        if (ownerSubstitutions.empty() || pattern == nullptr)
        {
            return pattern;
        }
        bool conflict = false;
        ast::TypeSyntax* substituted = cloneAliasType(unit.arena(), pattern, ownerSubstitutions, conflict);
        return conflict || substituted == nullptr ? pattern : substituted;
    };
    for (std::size_t index = 0; viable && index < call->children().size(); ++index)
    {
        // Value packs: the arguments of a `Args... args` parameter form the pack (inferGenericCandidate).
        if (parameters[*mapping[index]]->typeSyntax() != nullptr &&
            parameters[*mapping[index]]->typeSyntax()->isPackExpansion())
        {
            continue;
        }
        ast::TypeSyntax* actual = inferExpressionType(unit, call->children()[index], scope);
        const ast::TypeSyntax* pattern = ownerPattern(parameters[*mapping[index]]->typeSyntax());
        // An `in` parameter's type carries the by-reference pointer; an argument passed without `in`
        // is the value itself, so it is evidence for the type without that pointer.
        const ast::AstNode* argument = call->children()[index];
        if (pattern != nullptr && !pattern->modifiers().empty() &&
            pattern->modifiers().back().kind == ast::TypeModifierSyntaxKind::Pointer &&
            parameters[*mapping[index]]->auxiliaryText() == "pass:in" &&
            !(argument != nullptr && argument->auxiliaryText().starts_with("pass:")))
        {
            bool conflict = false;
            ast::TypeSyntax* value = cloneAliasType(unit.arena(), pattern, {}, conflict);
            if (!conflict && value != nullptr)
            {
                value->removeLastModifier();
                pattern = value;
            }
        }
        // EN: L-126. A parameter whose type names no type parameter of the method infers nothing; whether the
        //     argument converts to it is applicability, decided among candidates (selectBestGenericInferences)
        //     and by the semantic analysis, as in C#. Matching it exactly here rejected `insertValues(string s,
        //     ...)` for the call `insertValues("text", ...)` inside `stringw r = ...` and every conversion.
        // ES: L-126. Un parametro cuyo tipo no nombra parametros de tipo del metodo no infiere nada; si el
        //     argumento convierte a el es aplicabilidad, que se decide entre candidatos y en el analisis semantico.
        if (!mentionsGenericParameter(pattern, genericParameters))
        {
            continue;
        }
        // `null`, an unresolved member, or another expression without a local type supplies no
        // evidence. It is not a contradiction: an exact expected result may still infer T.
        if (actual != nullptr)
        {
            viable = inferTypeArguments(unit, pattern, actual, candidate.record, genericParameters, inferred);
        }
        else if (call->children()[index] != nullptr &&
                 call->children()[index]->kind() == ast::AstNodeKind::LambdaExpression)
        {
            viable = inferLambdaTypeArguments(unit, call->children()[index], pattern, candidate.record,
                                              genericParameters, scope, inferred);
        }
    }
    // NS304-T08-F06: an extension receiver supplies the inference evidence when the call has no
    // explicit arguments (`b.Twice()` on `Box<I>` for `Twice<T>` over `Box<T>`).
    // LKF-355: the receiver is evidence with arguments too. / LKF-355: el receptor también es evidencia
    // cuando hay argumentos.
    if (viable && call->first() != nullptr && call->first()->kind() == ast::AstNodeKind::MemberExpression &&
        call->first()->first() != nullptr && !parameters.empty() && extensionCandidate)
    {
        ast::TypeSyntax* receiverActual = inferExpressionType(unit, call->first()->first(), scope);
        if (receiverActual != nullptr && parameters.front()->typeSyntax() != nullptr)
        {
            viable = inferTypeArguments(unit, parameters.front()->typeSyntax(), receiverActual, candidate.record,
                                        genericParameters, inferred);
        }
    }
    // L-126: a result type that names no type parameter is no evidence. / Un resultado sin parametros de tipo no
    //     es evidencia.
    if (viable && expectedType != nullptr && candidate.syntax->typeSyntax() != nullptr &&
        mentionsGenericParameter(ownerPattern(candidate.syntax->typeSyntax()), genericParameters))
    {
        viable = inferTypeArguments(unit, ownerPattern(candidate.syntax->typeSyntax()), expectedType, candidate.record,
                                    genericParameters, inferred);
    }
    return viable;
}

bool ProjectGenericModel::applyGenericCandidateContext(
    ProjectSyntaxUnit& unit, ast::AstNode* call, TemplateState& candidate,
    const std::vector<const ast::AstNode*>& parameters, const std::vector<std::optional<std::size_t>>& mapping,
    const std::unordered_set<std::string>& genericParameters, const std::string& namespaceName,
    const std::string& ownerName, const GenericLookupScope& scope, diagnostics::DiagnosticEngine& diagnostics,
    std::size_t inferenceDepth, std::unordered_map<std::string, ast::TypeSyntax*>& inferred)
{
    // With one visible generic template there is no candidate-state leak: any parameter type
    // made fully concrete by the first pass is safe context for an unresolved nested
    // expression. This is the top-down half of the ordered bidirectional algorithm.
    const std::function<bool(const ast::TypeSyntax*)> containsOpenParameter = [&](const ast::TypeSyntax* syntax)
    {
        if (syntax == nullptr)
        {
            return false;
        }
        if (genericParameters.contains(syntax->baseName()) && syntax->typeArguments().empty())
        {
            return true;
        }
        return std::ranges::any_of(syntax->typeArguments(), containsOpenParameter);
    };
    std::unordered_map<std::string, const ast::TypeSyntax*> substitutions;
    for (const auto& [name, type] : inferred)
    {
        substitutions.emplace(name, type);
    }
    for (std::size_t index = 0; index < call->children().size(); ++index)
    {
        if (inferExpressionType(unit, call->children()[index], scope) != nullptr)
        {
            continue;
        }
        bool conflict = false;
        ast::TypeSyntax* contextualParameter =
            cloneAliasType(unit.arena(), parameters[*mapping[index]]->typeSyntax(), substitutions, conflict);
        if (conflict || contextualParameter == nullptr || containsOpenParameter(contextualParameter))
        {
            continue;
        }
        if (!applyExpectedTypeToExpression(unit, call->children()[index], contextualParameter, namespaceName, ownerName,
                                           scope, diagnostics, inferenceDepth + 1U))
        {
            return false;
        }
        ast::TypeSyntax* actual = inferExpressionType(unit, call->children()[index], scope);
        if (actual != nullptr && !inferTypeArguments(unit, parameters[*mapping[index]]->typeSyntax(), actual,
                                                     candidate.record, genericParameters, inferred))
        {
            return false;
        }
    }
    return true;
}

bool ProjectGenericModel::inferGenericCandidate(ProjectSyntaxUnit& unit, ast::AstNode* call, TemplateState& candidate,
                                                std::size_t candidateCount, const std::string& namespaceName,
                                                const std::string& ownerName, const GenericLookupScope& scope,
                                                diagnostics::DiagnosticEngine& diagnostics,
                                                const ast::TypeSyntax* expectedType, std::size_t inferenceDepth,
                                                std::vector<ast::TypeSyntax*>& arguments, std::size_t& specificity)
{
    if (candidate.syntax == nullptr)
    {
        return false;
    }
    std::optional<TemplateState> closedCandidate;
    const ast::AstNode* callee = call->first();
    if (candidate.parent != nullptr && !candidate.parent->genericParameters().empty() && callee != nullptr &&
        (callee->kind() == ast::AstNodeKind::IdentifierExpression ||
         (callee->kind() == ast::AstNodeKind::MemberExpression && callee->first() != nullptr &&
          callee->first()->kind() == ast::AstNodeKind::ThisExpression)))
    {
        const std::size_t separator = ownerName.find_last_of(".+");
        const std::string_view closedName = separator == std::string::npos
                                                ? std::string_view(ownerName)
                                                : std::string_view(ownerName).substr(separator + 1U);
        for (const GenericSpecializationRecord& owner : specializations_)
        {
            if (owner.templateSyntax != candidate.parent || owner.specializedName != closedName ||
                owner.specializedSyntax == nullptr)
            {
                continue;
            }
            for (const ast::AstNode* member : owner.specializedSyntax->children())
            {
                if (member != nullptr && isGenericMethodTemplateNode(member) &&
                    member->range().begin().fileId() == candidate.syntax->range().begin().fileId() &&
                    member->range().begin().offset() == candidate.syntax->range().begin().offset())
                {
                    closedCandidate = candidate;
                    closedCandidate->syntax = const_cast<ast::AstNode*>(member);
                    break;
                }
            }
            break;
        }
    }
    TemplateState& inferenceCandidate = closedCandidate.has_value() ? *closedCandidate : candidate;
    std::vector<const ast::AstNode*> parameters;
    std::vector<std::optional<std::size_t>> mapping;
    bool extensionCandidate = false;
    if (!mapGenericCallArguments(call, inferenceCandidate, parameters, mapping, extensionCandidate))
    {
        return false;
    }
    const std::unordered_set<std::string> genericParameters(candidate.record.parameters.begin(),
                                                            candidate.record.parameters.end());
    std::unordered_map<std::string, ast::TypeSyntax*> inferred;
    if (!inferGenericCandidateEvidence(unit, call, inferenceCandidate, parameters, mapping, extensionCandidate,
                                       genericParameters, scope, expectedType, inferred))
    {
        return false;
    }
    if (candidateCount == 1U &&
        !applyGenericCandidateContext(unit, call, inferenceCandidate, parameters, mapping, genericParameters,
                                      namespaceName, ownerName, scope, diagnostics, inferenceDepth, inferred))
    {
        return false;
    }
    // Value packs: a trailing `Args... args` parameter names the trailing type pack, whose elements
    // are the types of the arguments it takes, in order.
    std::optional<std::string> valuePackType;
    std::vector<ast::TypeSyntax*> valuePackArguments;
    const std::optional<std::size_t> packIndex = trailingPackIndex(candidate.record);
    if (!parameters.empty() && parameters.back()->typeSyntax() != nullptr &&
        parameters.back()->typeSyntax()->isPackExpansion())
    {
        const ast::TypeSyntax* pattern = parameters.back()->typeSyntax();
        if (!packIndex.has_value() || !pattern->typeArguments().empty() ||
            pattern->baseName() != candidate.record.parameters[*packIndex] || inferred.contains(pattern->baseName()))
        {
            return false;
        }
        valuePackType = pattern->baseName();
        for (std::size_t index = 0; index < call->children().size(); ++index)
        {
            if (mapping[index] != parameters.size() - 1U)
            {
                continue;
            }
            ast::TypeSyntax* actual = inferExpressionType(unit, call->children()[index], scope);
            if (actual == nullptr)
            {
                return false;
            }
            valuePackArguments.push_back(actual);
        }
    }
    // EN: L-125. A trailing type pack that no parameter mentions and no argument infers is empty, as C++ deduces
    //     a trailing template parameter pack ([temp.arg.explicit]/4): the end of a recursion `la(args...)` with
    //     an empty pack calls `la<pack Types>()`.
    // ES: L-125. Un pack de tipos final que ningun parametro menciona ni argumento infiere es vacio, como lo
    //     deduce C++.
    if (!valuePackType.has_value() && packIndex.has_value() &&
        !inferred.contains(candidate.record.parameters[*packIndex]) &&
        inferred.size() + 1U == candidate.record.parameters.size() &&
        std::ranges::none_of(parameters,
                             [&](const ast::AstNode* parameter)
                             {
                                 return mentionsGenericParameter(parameter->typeSyntax(),
                                                                 {candidate.record.parameters[*packIndex]});
                             }))
    {
        valuePackType = candidate.record.parameters[*packIndex];
    }
    if (inferred.size() + (valuePackType.has_value() ? 1U : 0U) != candidate.record.parameters.size())
    {
        return false;
    }
    for (const ast::AstNode* parameter : parameters)
    {
        specificity += genericPatternSpecificity(parameter->typeSyntax(), genericParameters);
    }
    for (const std::string& parameter : candidate.record.parameters)
    {
        if (parameter == valuePackType)
        {
            arguments.insert(arguments.end(), valuePackArguments.begin(), valuePackArguments.end());
        }
        else
        {
            arguments.push_back(inferred.at(parameter));
        }
    }
    return true;
}

void ProjectGenericModel::collectGenericCallInferences(
    ProjectSyntaxUnit& unit, ast::AstNode* call, const std::vector<TemplateState*>& candidates,
    const std::string& namespaceName, const std::string& ownerName, const GenericLookupScope& scope,
    diagnostics::DiagnosticEngine& diagnostics, const ast::TypeSyntax* expectedType, std::size_t inferenceDepth,
    std::vector<std::tuple<TemplateState*, std::vector<ast::TypeSyntax*>, std::size_t>>& successes)
{
    for (TemplateState* candidate : candidates)
    {
        if (candidate == nullptr)
        {
            continue;
        }
        std::vector<ast::TypeSyntax*> arguments;
        std::size_t specificity = 0;
        if (inferGenericCandidate(unit, call, *candidate, candidates.size(), namespaceName, ownerName, scope,
                                  diagnostics, expectedType, inferenceDepth, arguments, specificity))
        {
            successes.emplace_back(candidate, std::move(arguments), specificity);
        }
    }
}

void ProjectGenericModel::recordGenericInferenceReturnType(
    ProjectSyntaxUnit& unit, ast::AstNode* call,
    const std::vector<std::tuple<TemplateState*, std::vector<ast::TypeSyntax*>, std::size_t>>& successes)
{
    std::string returnSpelling;
    ast::TypeSyntax* inferredReturn = nullptr;
    bool commonReturn = true;
    for (const auto& success : successes)
    {
        TemplateState* candidate = std::get<0>(success);
        const std::vector<ast::TypeSyntax*>& arguments = std::get<1>(success);
        // A trailing pack takes every argument from its index on (`f<T, pack Args>` inferred from
        // `f(1, 2, 3)` has three arguments for two parameters); only the fixed parameters name
        // a single type.
        const std::size_t fixedParameterCount = std::min(
            arguments.size(), trailingPackIndex(candidate->record).value_or(candidate->record.parameters.size()));
        std::unordered_map<std::string, const ast::TypeSyntax*> substitutions;
        for (std::size_t index = 0; index < fixedParameterCount; ++index)
        {
            substitutions.emplace(candidate->record.parameters[index], arguments[index]);
        }
        bool conflict = false;
        ast::TypeSyntax* candidateReturn =
            cloneAliasType(unit.arena(), candidate->syntax->typeSyntax(), substitutions, conflict);
        // A returned generic type belongs to its declaration context, not the caller's imports.
        if (successes.size() == 1U && !conflict && candidateReturn != nullptr && candidate->unit != nullptr &&
            !candidateReturn->typeArguments().empty())
        {
            GenericLookupScope declarationScope;
            declarationScope.importedNamespaces.write() = candidate->declarationImports;
            declarationScope.aliases.write() = candidate->declarationAliases;
            const TypeResolution type =
                resolveTypeTemplate(*candidate->unit, candidate->record.namespaceName, candidateReturn->baseName(),
                                    candidateReturn->typeArguments().size(), declarationScope);
            if (type.kind == TypeResolutionKind::Unique && type.state != nullptr)
            {
                resolvedGenericTypeTemplates_.emplace(candidateReturn, type.state);
            }
        }
        const std::string spelling = typeSpelling(candidateReturn);
        if (inferredReturn == nullptr)
        {
            inferredReturn = candidateReturn;
            returnSpelling = spelling;
        }
        else if (spelling != returnSpelling)
        {
            commonReturn = false;
        }
    }
    if (commonReturn && inferredReturn != nullptr)
    {
        inferredCallReturnTypes_[call] = inferredReturn;
    }
}

// EN: L-126. C# overload resolution (ECMA-334 12.6.4) among the generic candidates whose type arguments were
//     inferred for one call: `FillS<T, pack Args>(List<string>, T v, Args...)` and `FillS<pack Args>(List<string>,
//     string v, Args...)`, or the `insertValues<pack Args>` front ends over `string`, `sbyte const*`,
//     `in irr.core.stringw` and `char const*`. This pass runs before the semantic model, so each argument is
//     classified against the parameter type with its inferred arguments substituted only as far as the syntax
//     proves it:
//     - identity: the same type (a parameter of a type parameter or of a pack element always is);
//     - not applicable: two builtin value types (numeric, bool, char, string) with no implicit conversion, or a
//       builtin value type against a pointer; the candidate is dropped;
//     - otherwise a conversion that may exist (the semantic analysis decides it).
//     A candidate is better than another when no argument converts worse and one converts better (identity beats
//     a conversion; between two builtin numeric targets the one that converts implicitly to the other is better);
//     with equal conversions, when its parameter types are more specific (a type that is not a bare type
//     parameter is more specific than one). The candidates that no other is better than are kept.
// ES: L-126. Resolucion de sobrecargas de C# entre los candidatos genericos cuyos argumentos de tipo se infirieron
//     para una llamada. Esta pasada corre antes del modelo semantico: cada argumento se clasifica contra el tipo
//     del parametro solo hasta donde la sintaxis lo prueba (identidad, no aplicable, conversion posible). Se
//     conservan los candidatos de los que ningun otro es mejor.
void ProjectGenericModel::selectBestGenericInferences(
    ProjectSyntaxUnit& unit, const ast::AstNode* call, const std::string& namespaceName,
    const GenericLookupScope& scope,
    std::vector<std::tuple<TemplateState*, std::vector<ast::TypeSyntax*>, std::size_t>>& successes)
{
    if (successes.size() < 2U)
    {
        return;
    }
    enum class Fit
    {
        Identity,
        Conversion,
        None
    };

    struct Argument
    {
        Fit fit = Fit::Conversion;
        std::string builtinTarget; // the builtin numeric target of a conversion, else empty
        std::size_t specificity = 0;
    };

    struct Ranked
    {
        std::vector<Argument> arguments;
        bool applicable = true;
    };

    const std::size_t argumentCount = call->children().size();
    std::vector<const ast::TypeSyntax*> actuals(argumentCount, nullptr);
    for (std::size_t index = 0; index < argumentCount; ++index)
    {
        ast::TypeSyntax* actual = inferExpressionType(unit, call->children()[index], scope);
        if (actual == nullptr)
        {
            continue;
        }
        bool conflict = false;
        const ast::TypeSyntax* resolved = cloneAliasType(unit.arena(), actual, {}, conflict);
        actuals[index] = !conflict && resolved != nullptr ? resolved : actual;
    }
    const auto isBuiltinValue = [](const ast::TypeSyntax* type)
    {
        return type != nullptr && type->baseTokenKind() != lexer::TokenKind::Identifier && type->modifiers().empty() &&
               type->typeArguments().empty() && !type->isPackExpansion();
    };
    const auto isPointer = [](const ast::TypeSyntax* type)
    {
        return type != nullptr && !type->modifiers().empty() &&
               type->modifiers().back().kind == ast::TypeModifierSyntaxKind::Pointer;
    };
    const auto sameType = [&](const ast::TypeSyntax* left, const ast::TypeSyntax* right)
    {
        if (typeSpelling(left) == typeSpelling(right))
        {
            return true;
        }
        if (left->baseTokenKind() != lexer::TokenKind::Identifier ||
            right->baseTokenKind() != lexer::TokenKind::Identifier || !left->modifiers().empty() ||
            !right->modifiers().empty() || !left->typeArguments().empty() || !right->typeArguments().empty())
        {
            return false;
        }
        const DeclaredTypeIdentity* a = resolveDeclaredTypeIdentity(left, unit.projectOrdinal(), namespaceName, scope);
        const DeclaredTypeIdentity* b = resolveDeclaredTypeIdentity(right, unit.projectOrdinal(), namespaceName, scope);
        return a != nullptr && b != nullptr && a->identityKey == b->identityKey;
    };
    std::vector<Ranked> ranked(successes.size());
    for (std::size_t candidateIndex = 0; candidateIndex < successes.size(); ++candidateIndex)
    {
        TemplateState& candidate = *std::get<0>(successes[candidateIndex]);
        const std::vector<ast::TypeSyntax*>& inferred = std::get<1>(successes[candidateIndex]);
        Ranked& rank = ranked[candidateIndex];
        std::vector<const ast::AstNode*> parameters;
        std::vector<std::optional<std::size_t>> mapping;
        bool extensionCandidate = false;
        if (candidate.syntax == nullptr ||
            !mapGenericCallArguments(call, candidate, parameters, mapping, extensionCandidate))
        {
            rank.applicable = false;
            continue;
        }
        const std::unordered_set<std::string> genericParameters(candidate.record.parameters.begin(),
                                                                candidate.record.parameters.end());
        std::unordered_map<std::string, const ast::TypeSyntax*> substitutions;
        const std::size_t fixedCount =
            std::min(inferred.size(), trailingPackIndex(candidate.record).value_or(candidate.record.parameters.size()));
        for (std::size_t index = 0; index < fixedCount; ++index)
        {
            substitutions.emplace(candidate.record.parameters[index], inferred[index]);
        }
        rank.arguments.resize(argumentCount);
        for (std::size_t index = 0; index < argumentCount; ++index)
        {
            Argument& argument = rank.arguments[index];
            const ast::AstNode* parameter = parameters[*mapping[index]];
            const ast::TypeSyntax* pattern = parameter->typeSyntax();
            argument.specificity = genericPatternSpecificity(pattern, genericParameters);
            // A pack element's type is the argument's own type. / El tipo de un elemento de pack es el del argumento.
            if (pattern == nullptr || pattern->isPackExpansion())
            {
                argument.fit = Fit::Identity;
                continue;
            }
            const ast::TypeSyntax* actual = actuals[index];
            if (actual == nullptr)
            {
                continue;
            }
            bool conflict = false;
            const ast::TypeSyntax* target = cloneAliasType(unit.arena(), pattern, substitutions, conflict);
            if (conflict || target == nullptr)
            {
                continue;
            }
            // An `in`/`ref` parameter's type carries the by-reference pointer. / Lleva el puntero por referencia.
            const ast::TypeSyntax* byValue = nullptr;
            if (parameter->auxiliaryText().starts_with("pass:") && isPointer(target))
            {
                bool valueConflict = false;
                ast::TypeSyntax* value = cloneAliasType(unit.arena(), target, {}, valueConflict);
                if (!valueConflict && value != nullptr)
                {
                    value->removeLastModifier();
                    byValue = value;
                }
            }
            if (sameType(actual, target) || (byValue != nullptr && sameType(actual, byValue)))
            {
                argument.fit = Fit::Identity;
                continue;
            }
            const ast::TypeSyntax* valueTarget = byValue != nullptr ? byValue : target;
            if (isBuiltinValue(actual) && isBuiltinValue(valueTarget))
            {
                std::optional<ProjectIntegerConstant> constant;
                const ast::AstNode* expression = call->children()[index];
                if (expression != nullptr && expression->kind() == ast::AstNodeKind::IntegerLiteralExpression)
                {
                    if (const auto value = ProjectIntegerEvaluator(nullptr).evaluate(expression))
                    {
                        const bool isSigned = ProjectIntegerEvaluator::isSignedInteger(value->typeKey);
                        const bool negative = isSigned && value->asSigned() < 0;
                        constant =
                            ProjectIntegerConstant{negative ? ~value->bits + 1U : value->bits, !isSigned, negative};
                    }
                }
                const std::string targetKey = "builtin:" + valueTarget->baseName();
                if (!ProjectTypeConversion::classifyImplicit("builtin:" + actual->baseName(), targetKey, constant)
                         .exists())
                {
                    rank.applicable = false;
                    break;
                }
                if (ProjectTypeConversion::isNumeric(targetKey))
                {
                    argument.builtinTarget = targetKey;
                }
                continue;
            }
            if ((isBuiltinValue(actual) && actual->baseName() != "string" && isPointer(valueTarget)) ||
                (isBuiltinValue(valueTarget) && isPointer(actual)))
            {
                rank.applicable = false;
                break;
            }
        }
    }
    const auto better = [&](const Ranked& left, const Ranked& right)
    {
        bool betterConversion = false;
        for (std::size_t index = 0; index < argumentCount; ++index)
        {
            const Argument& a = left.arguments[index];
            const Argument& b = right.arguments[index];
            if (a.fit == b.fit)
            {
                if (a.fit != Fit::Conversion || a.builtinTarget.empty() || b.builtinTarget.empty() ||
                    a.builtinTarget == b.builtinTarget)
                {
                    continue;
                }
                const bool aToB = ProjectTypeConversion::classifyImplicit(a.builtinTarget, b.builtinTarget).exists();
                const bool bToA = ProjectTypeConversion::classifyImplicit(b.builtinTarget, a.builtinTarget).exists();
                if (bToA && !aToB)
                {
                    return false;
                }
                if (aToB && !bToA)
                {
                    betterConversion = true;
                }
                continue;
            }
            if (b.fit == Fit::Identity)
            {
                return false;
            }
            betterConversion = true;
        }
        if (betterConversion)
        {
            return true;
        }
        // Equal conversions: the more specific parameter types. / Conversiones iguales: los tipos mas especificos.
        bool moreSpecific = false;
        for (std::size_t index = 0; index < argumentCount; ++index)
        {
            const Argument& a = left.arguments[index];
            const Argument& b = right.arguments[index];
            if (a.fit != b.fit || a.builtinTarget != b.builtinTarget)
            {
                return false;
            }
            if (a.specificity < b.specificity)
            {
                return false;
            }
            if (a.specificity > b.specificity)
            {
                moreSpecific = true;
            }
        }
        return moreSpecific;
    };
    std::vector<bool> keep(successes.size(), false);
    bool anyApplicable = false;
    for (std::size_t index = 0; index < successes.size(); ++index)
    {
        if (!ranked[index].applicable)
        {
            continue;
        }
        anyApplicable = true;
        bool dominated = false;
        for (std::size_t other = 0; other < successes.size() && !dominated; ++other)
        {
            dominated = other != index && ranked[other].applicable && better(ranked[other], ranked[index]);
        }
        keep[index] = !dominated;
    }
    // With no applicable candidate the call keeps its candidates and its diagnostic. / Sin candidatos aplicables
    //     la llamada conserva sus candidatos y su diagnostico.
    if (!anyApplicable)
    {
        return;
    }
    std::size_t at = 0;
    std::erase_if(successes,
                  [&](const auto&)
                  {
                      return !keep[at++];
                  });
}

bool ProjectGenericModel::haveSameGenericInferenceArguments(
    const std::tuple<TemplateState*, std::vector<ast::TypeSyntax*>, std::size_t>& candidate,
    const std::tuple<TemplateState*, std::vector<ast::TypeSyntax*>, std::size_t>& first) const
{
    const std::vector<ast::TypeSyntax*>& candidateArguments = std::get<1>(candidate);
    const std::vector<ast::TypeSyntax*>& firstArguments = std::get<1>(first);
    if (candidateArguments.size() != firstArguments.size())
    {
        return false;
    }
    for (std::size_t index = 0; index < candidateArguments.size(); ++index)
    {
        if (typeSpelling(candidateArguments[index]) != typeSpelling(firstArguments[index]))
        {
            return false;
        }
    }
    return true;
}

bool ProjectGenericModel::commitGenericCallInference(
    ProjectSyntaxUnit& unit, ast::AstNode* call, const std::string& methodName, bool reportFailure,
    diagnostics::DiagnosticEngine& diagnostics,
    std::vector<std::tuple<TemplateState*, std::vector<ast::TypeSyntax*>, std::size_t>>& successes)
{
    if (successes.empty())
    {
        if (reportFailure)
        {
            diagnostics.report(diagnostics::DiagnosticId::InvalidCall, diagnostics::DiagnosticSeverity::Error,
                               call->range(),
                               "type arguments for generic method '" + methodName +
                                   "' cannot be inferred from the local call arguments or exact expected type; "
                                   "write them explicitly");
        }
        return false;
    }
    std::size_t bestSpecificity = 0;
    for (const auto& inference : successes)
    {
        bestSpecificity = std::max(bestSpecificity, std::get<2>(inference));
    }
    std::erase_if(successes,
                  [&](const auto& inference)
                  {
                      return std::get<2>(inference) != bestSpecificity;
                  });
    recordGenericInferenceReturnType(unit, call, successes);
    for (const auto& success : successes)
    {
        if (haveSameGenericInferenceArguments(success, successes.front()))
        {
            continue;
        }
        if (reportFailure)
        {
            diagnostics.report(diagnostics::DiagnosticId::InvalidCall, diagnostics::DiagnosticSeverity::Error,
                               call->range(),
                               "generic method call '" + methodName +
                                   "' has equally specific but incompatible type inferences; "
                                   "write type arguments explicitly");
        }
        return false;
    }
    inferredGenericCalls_.insert(call);
    for (ast::TypeSyntax* argument : std::get<1>(successes.front()))
    {
        bool conflict = false;
        ast::TypeSyntax* clone = cloneAliasType(unit.arena(), argument, {}, conflict);
        if (clone != nullptr && argument != nullptr)
        {
            substitutedTypeCloneSources_.emplace(clone, argument);
        }
        call->addTypeSyntax(clone);
    }
    // EN: L-125 / L-134. An empty pack infers no type argument at all (`count()` of `count<pack Args>(Args...)`,
    //     `FillS(all_vals, v)` of `FillS<pack Args>(List<string>, string, Args...)`); the call is still generic,
    //     as if written with an empty argument list `<>`.
    // ES: L-125 / L-134. Un pack vacio no infiere ningun argumento de tipo; la llamada sigue siendo generica, como
    //     escrita con una lista vacia `<>`.
    if (std::get<1>(successes.front()).empty())
    {
        call->setFlag(true);
    }
    return true;
}

bool ProjectGenericModel::inferGenericCall(ProjectSyntaxUnit& unit, ast::AstNode* call,
                                           const std::string& namespaceName, const std::string& ownerName,
                                           const GenericLookupScope& scope, diagnostics::DiagnosticEngine& diagnostics,
                                           const ast::TypeSyntax* expectedType, bool reportFailure,
                                           std::size_t inferenceDepth)
{
    if (call == nullptr || call->kind() != ast::AstNodeKind::CallExpression || !call->typeSyntaxes().empty())
    {
        return true;
    }
#if 0  // INSTRUMENTATION CODE
    const GenericWorkProgress progress(
        telemetry_, "generics.infer-generic-call",
        genericNodeDetail(unit, *call) + " depth=" + std::to_string(inferenceDepth));
#endif // INSTRUMENTATION CODE
    if (inferenceDepth > DefaultMaximumInstantiationDepth)
    {
        if (reportFailure)
        {
            diagnostics.report(
                diagnostics::DiagnosticId::InvalidCall, diagnostics::DiagnosticSeverity::Error, call->range(),
                "generic inference exceeded the bounded expression depth (" +
                    std::to_string(DefaultMaximumInstantiationDepth) + "); write type arguments explicitly");
        }
        return false;
    }
    ast::AstNode* callee = methodCalleeSyntax(call);
    const std::string methodName = methodCalleeName(call);
    if (callee == nullptr || methodName.empty())
    {
        return true;
    }
    const std::vector<TemplateState*> candidates =
        resolveGenericInferenceCandidates(unit, namespaceName, ownerName, scope, callee, methodName);
    if (candidates.empty())
    {
        return true;
    }
    inferNestedGenericCallArguments(unit, call, namespaceName, ownerName, scope, diagnostics, inferenceDepth);
    if (hasExactNonGenericOverload(unit, candidates, call, methodName, scope, expectedType))
    {
        return true;
    }
    const bool hasArityNonGeneric = hasApplicableNonGenericOverload(candidates, call, methodName, expectedType,
                                                                    unit.projectOrdinal(), namespaceName, scope);
    std::vector<std::tuple<TemplateState*, std::vector<ast::TypeSyntax*>, std::size_t>> successes;
    collectGenericCallInferences(unit, call, candidates, namespaceName, ownerName, scope, diagnostics, expectedType,
                                 inferenceDepth, successes);
    if (hasArityNonGeneric && successes.empty())
    {
        return true;
    }
    selectBestGenericInferences(unit, call, namespaceName, scope, successes); // L-126
    const bool committed = commitGenericCallInference(unit, call, methodName, reportFailure, diagnostics, successes);
    // EN: L-126. With several candidates, the one overload resolution chose is the one processGenericCall
    //     specializes: the inferred type arguments alone may fit more than one of them (two pack methods).
    // ES: L-126. Con varios candidatos, processGenericCall especializa el que eligio la resolucion de
    //     sobrecargas: los argumentos de tipo inferidos solos pueden encajar en mas de uno.
    if (committed && !successes.empty() &&
        std::ranges::all_of(successes,
                            [&](const auto& success)
                            {
                                return std::get<0>(success) == std::get<0>(successes.front());
                            }))
    {
        inferredGenericCallTemplates_[call] = std::get<0>(successes.front());
    }
    return committed;
}

// NSC305-G08. Materializes every shared-overload candidate of a generic call (see the header).
bool ProjectGenericModel::materializeSharedOverloads(ProjectSyntaxUnit& unit, ast::AstNode* call, ast::AstNode* callee,
                                                     const std::string& methodName, const std::string& namespaceName,
                                                     const std::vector<TemplateState*>& shared,
                                                     ast::AstNode* closedOwner, const std::string& closedOwnerKey,
                                                     diagnostics::DiagnosticEngine& diagnostics)
{
    std::string sharedName = methodName + "__g" + std::to_string(call->typeSyntaxes().size());
    for (const ast::TypeSyntax* argument : call->typeSyntaxes())
    {
        sharedName += "__" + sanitize(typeSpelling(argument));
    }

    currentInstantiationProjectOrdinal_ = unit.projectOrdinal();
    currentInstantiationNamespace_ = namespaceName;
    currentInstantiationRange_ = call->range();
    // NSC-LIMIT-007: las que salen de aqui son ALTERNATIVAS entre si, no obligaciones
    // simultaneas. Se marcan con un grupo comun para que la validacion de constraints exija
    // que fallen todas antes de decir nada.
    currentOverloadGroup_ = ++nextOverloadGroup_;
    for (TemplateState* candidate : shared)
    {
        if (!genericArityAccepts(candidate->record, call->typeSyntaxes().size()))
        {
            continue;
        }
        if (!normalizeGenericArguments(candidate->record, call->typeSyntaxes(), call->range(), diagnostics))
        {
            currentOverloadGroup_ = 0;
            return false;
        }
        if (ensureMethodSpecialization(*candidate, call->typeSyntaxes(), diagnostics, sharedName, closedOwner,
                                       closedOwnerKey)
                .empty())
        {
            currentOverloadGroup_ = 0;
            return false;
        }
    }
    currentOverloadGroup_ = 0;
    if (callee != nullptr)
    {
        callee->setText(sharedName);
    }
    preserveCallTypeArguments(call);
    call->clearTypeSyntaxes();
    call->setFlag(false);
    return true;
}

// NSC305-G08. Normalizes and materializes the single resolved method (see the header).
bool ProjectGenericModel::materializeUniqueMethod(ProjectSyntaxUnit& unit, ast::AstNode* call, ast::AstNode* callee,
                                                  TemplateState& state, const std::string& namespaceName,
                                                  ast::AstNode* closedOwner, const std::string& closedOwnerKey,
                                                  diagnostics::DiagnosticEngine& diagnostics)
{
    if (!normalizeGenericArguments(state.record, call->typeSyntaxes(), call->range(), diagnostics))
    {
        return false;
    }

    currentInstantiationProjectOrdinal_ = unit.projectOrdinal();
    currentInstantiationNamespace_ = namespaceName;
    currentInstantiationRange_ = call->range();
    const std::string specialized =
        ensureMethodSpecialization(state, call->typeSyntaxes(), diagnostics, {}, closedOwner, closedOwnerKey);
    if (specialized.empty())
    {
        return false;
    }
    if (callee != nullptr)
    {
        callee->setText(specialized);
    }
    preserveCallTypeArguments(call);
    call->clearTypeSyntaxes();
    call->setFlag(false);
    return true;
}

bool ProjectGenericModel::processGenericCall(ProjectSyntaxUnit& unit, ast::AstNode* call,
                                             const std::string& namespaceName, const std::string& ownerName,
                                             const GenericLookupScope& scope,
                                             diagnostics::DiagnosticEngine& diagnostics)
{
    if (call == nullptr || call->kind() != ast::AstNodeKind::CallExpression)
    {
        return false;
    }
#if 0  // INSTRUMENTATION CODE
    const GenericWorkProgress progress(
        telemetry_, "generics.process-generic-call", genericNodeDetail(unit, *call));
#endif // INSTRUMENTATION CODE
    for (ast::TypeSyntax* argument : call->typeSyntaxes())
    {
        if (!processTypeSyntax(unit, argument, namespaceName, scope, diagnostics))
        {
            return false;
        }
    }

    ast::AstNode* callee = methodCalleeSyntax(call);
    const std::string methodName = methodCalleeName(call);
    // La escritura del receptor, o --si no hay receptor escrito-- la del tipo desde el que se
    // llama, que es como se nombra a un metodo estatico del propio tipo.
    std::string requestedOwner = templateSourceSpelling(namespaceName, ownerName);
    if (callee != nullptr && callee->kind() == ast::AstNodeKind::MemberExpression)
    {
        const std::string written = receiverSourceSpelling(callee->first());
        if (!written.empty())
        {
            requestedOwner = written;
        }
    }

    // ID 132. Los argumentos de VALOR de la llamada. Los hijos de un nodo de llamada son sus
    // argumentos; el receptor viaja en el callee, no aqui.
    const std::size_t argumentCount = call->children().size();

    // ID 132, SEGUNDA MITAD -- las que comparten cuenta de parametros y difieren en los TIPOS.
    //
    // Filtrar por cuenta de argumentos separa `Cuenta<T>(T[])` de `Cuenta<T>(T[], int, int)`. Lo
    // que NO puede separar es `F<T>(T)` de `F<T>(T[])`: los dos toman uno, y elegir necesita el
    // TIPO del argumento -- que esta pasada no conoce, porque corre antes del modelo semantico.
    //
    // ANTES SE RENDIA: "duplicate generic template identity", y habia que renombrar.
    // AHORA SE MATERIALIZAN TODAS con el MISMO nombre especializado, y a partir de ese momento son
    // sobrecargas ORDINARIAS -- metodos no genericos con el mismo nombre y listas de parametros
    // distintas, que este compilador resuelve por tipos desde siempre.
    //
    // No se adivina nada: se le pasa el problema a la capa que tiene los datos. Y si dos
    // especializaciones acaban con la MISMA lista de parametros --`F<int>(int)` y `F<T>(int)`--
    // el choque lo detecta la deteccion de metodos duplicados de siempre, que es su sitio.
    // EL SITIO DE LA LLAMADA, en la forma que entiende la escala compartida.
    QualifiedNameSiteContext siteContext = makeQualifiedNameSite(namespaceName, ownerName, scope);
    const QualifiedNameSite& site = siteContext.site;

    GenericCallResolution resolution =
        resolveGenericCall(unit, site, requestedOwner, methodName, call->typeSyntaxes().size(), argumentCount);
    ast::AstNode* closedOwner = nullptr;
    std::string closedOwnerKey;
    const ast::AstNode* resolvedReceiverSyntax = nullptr;
    if (callee != nullptr && (callee->kind() == ast::AstNodeKind::IdentifierExpression ||
                              (callee->kind() == ast::AstNodeKind::MemberExpression && callee->first() != nullptr &&
                               callee->first()->kind() == ast::AstNodeKind::ThisExpression)))
    {
        const std::size_t separator = ownerName.find_last_of(".+");
        const std::string_view closedName = separator == std::string::npos
                                                ? std::string_view(ownerName)
                                                : std::string_view(ownerName).substr(separator + 1U);
        for (const GenericSpecializationRecord& owner : specializations_)
        {
            if (owner.specializedName == closedName && owner.specializedSyntax != nullptr &&
                owner.templateOrdinal < templateStates_.size() &&
                templateStates_[owner.templateOrdinal].record.projectOrdinal == unit.projectOrdinal() &&
                templateStates_[owner.templateOrdinal].record.namespaceName == namespaceName)
            {
                closedOwner = const_cast<ast::AstNode*>(owner.specializedSyntax);
                closedOwnerKey = owner.specializationKey;
                break;
            }
        }
        const std::vector<TemplateState*> candidates =
            resolveGenericInferenceCandidates(unit, namespaceName, ownerName, scope, callee, methodName);
        const bool knownClosedOwner =
            std::ranges::any_of(candidates,
                                [&](const TemplateState* candidate)
                                {
                                    return candidate != nullptr && candidate->parent != nullptr &&
                                           !candidate->parent->genericParameters().empty() &&
                                           std::ranges::any_of(specializations_,
                                                               [&](const GenericSpecializationRecord& owner)
                                                               {
                                                                   return owner.specializedName == closedName &&
                                                                          owner.templateSyntax == candidate->parent;
                                                               });
                                });
        if (knownClosedOwner)
        {
            resolution = GenericCallResolution{};
            std::vector<TemplateState*> matching;
            for (TemplateState* candidate : candidates)
            {
                if (valueParameterCount(candidate->syntax) != argumentCount)
                {
                    continue;
                }
                matching.push_back(candidate);
                if (genericArityAccepts(candidate->record, call->typeSyntaxes().size()))
                {
                    resolution.named.push_back(candidate);
                }
            }
            resolution.shared = collectMethodTemplatesFromNamed(resolution.named);
            if (resolution.shared.size() == 1U)
            {
                resolution.unique = resolution.shared.front();
            }
            else if (resolution.named.empty() && matching.size() == 1U)
            {
                resolution.unique = matching.front();
            }
        }
    }
    if (callee != nullptr && callee->kind() == ast::AstNodeKind::MemberExpression)
    {
        const auto bucket = methodsByName_.find(methodName);
        const bool hasGenericOwner = bucket != methodsByName_.end() &&
                                     std::ranges::any_of(bucket->second,
                                                         [](const TemplateState* candidate)
                                                         {
                                                             return candidate != nullptr &&
                                                                    candidate->parent != nullptr &&
                                                                    !candidate->parent->genericParameters().empty();
                                                         });
        ProjectSyntaxUnit* receiverUnit = &unit;
        std::string receiverNamespace = namespaceName;
        GenericLookupScope fieldScope;
        const GenericLookupScope* receiverScope = &scope;
        // EN: A value receiver of a non-generic owner (`device.Draw<T>(...)`) is spelled as the variable, so the
        //     lexical resolution above can only search every visible template by name and argument count. That
        //     search fails when the receiver type has overloads with the same argument count, or when another
        //     type declares a generic method of the same name and count (`Texture2D.SetData<T>(T[])` and
        //     `VertexBuffer.SetData<T>(T[])`). Only when it has already failed, the receiver's static type selects
        //     the owner below, as it does for generic owners; a call it resolves keeps its resolution.
        // ES: Un receptor valor de un dueno no generico (`device.Draw<T>(...)`) se escribe como la variable, asi que
        //     la resolucion lexica de arriba solo puede buscar entre todas las plantillas visibles por nombre y
        //     numero de argumentos. Falla si el tipo del receptor tiene sobrecargas con el mismo numero de
        //     argumentos, o si otro tipo declara un metodo generico con el mismo nombre y numero. Solo cuando ya
        //     fallo, el tipo estatico del receptor elige abajo el dueno, como con duenos genericos; una llamada que
        //     resuelve conserva su resolucion.
        const bool unresolvedValueReceiver = !hasGenericOwner && bucket != methodsByName_.end() &&
                                             resolution.unique == nullptr && resolution.shared.size() <= 1U &&
                                             callee->first() != nullptr;
        ast::TypeSyntax* actual =
            hasGenericOwner || unresolvedValueReceiver ? inferExpressionType(unit, callee->first(), scope) : nullptr;
        if (actual == nullptr && hasGenericOwner && callee->first() != nullptr &&
            callee->first()->kind() == ast::AstNodeKind::IndexExpression)
        {
            ast::TypeSyntax* collection = inferExpressionType(unit, callee->first()->first(), scope);
            const GenericSpecializationRecord* thisSpecialization = nullptr;
            if (collection == nullptr && callee->first()->first() != nullptr && !ownerName.empty() &&
                callee->first()->first()->kind() == ast::AstNodeKind::ThisExpression)
            {
                std::string name = qualifiedName(namespaceName, ownerName);
                std::replace(name.begin(), name.end(), '+', '.');
                const std::string identity = std::string(unit.moduleName()) + "::" + name;
                const DeclaredTypeIdentity* declaration =
                    resolveModuleQualifiedDeclaredTypeIdentity(identity, unit.projectOrdinal());
                if (declaration != nullptr && declaration->projectOrdinal == unit.projectOrdinal())
                {
                    collection = unit.arena().make<ast::TypeSyntax>(callee->first()->first()->range(),
                                                                    lexer::TokenKind::Identifier, identity);
                }
                if (collection == nullptr)
                {
                    for (const GenericSpecializationRecord& specialization : specializations_)
                    {
                        const std::string repeatedOwner =
                            specialization.specializedName + "+" + specialization.specializedName;
                        if ((specialization.specializedName != ownerName && repeatedOwner != ownerName) ||
                            specialization.specializedSyntax == nullptr ||
                            specialization.templateOrdinal >= templateStates_.size())
                        {
                            continue;
                        }
                        const TemplateState& state = templateStates_[specialization.templateOrdinal];
                        if (state.record.projectOrdinal != unit.projectOrdinal() ||
                            state.record.namespaceName != namespaceName || !state.record.ownerName.empty())
                        {
                            continue;
                        }
                        if (thisSpecialization != nullptr)
                        {
                            thisSpecialization = nullptr;
                            break;
                        }
                        thisSpecialization = &specialization;
                    }
                }
            }
            if (collection != nullptr && !collection->modifiers().empty() &&
                collection->modifiers().back().kind == ast::TypeModifierSyntaxKind::DynamicArray)
            {
                actual = cloneType(unit.arena(), collection, {}, collection->modifiers().size() - 1U);
            }
            else if ((collection != nullptr && collection->modifiers().empty()) || thisSpecialization != nullptr)
            {
                const ast::AstNode* owner = nullptr;
                TemplateState* containerTemplate = nullptr;
                ast::TypeSyntax* containerCopy = nullptr;
                if (thisSpecialization != nullptr)
                {
                    owner = thisSpecialization->specializedSyntax;
                    containerTemplate = &templateStates_[thisSpecialization->templateOrdinal];
                }
                else if (collection->typeArguments().empty())
                {
                    const DeclaredTypeIdentity* declaration =
                        resolveDeclaredTypeIdentity(collection, unit.projectOrdinal(), namespaceName, scope);
                    owner = declaration != nullptr ? declaration->syntax : nullptr;
                }
                else
                {
                    TypeResolution resolved = resolveTypeTemplate(unit, namespaceName, collection->baseName(),
                                                                  collection->typeArguments().size(), scope);
                    if (resolved.kind == TypeResolutionKind::Unique && resolved.state != nullptr)
                    {
                        bool conflict = false;
                        containerCopy = cloneAliasType(unit.arena(), collection, {}, conflict);
                        if (containerCopy != nullptr && !conflict && !hasOpenGenericParameter(containerCopy, scope))
                        {
                            for (ast::TypeSyntax* argument : containerCopy->typeArguments())
                            {
                                if (!processTypeSyntax(unit, argument, namespaceName, scope, diagnostics))
                                {
                                    return false;
                                }
                            }
                            if (!normalizeGenericArguments(resolved.state->record, containerCopy->typeArguments(),
                                                           containerCopy->range(), diagnostics))
                            {
                                return false;
                            }
                            containerTemplate = resolved.state;
                            owner = containerTemplate->syntax;
                        }
                    }
                }
                auto context = declaredFieldContexts_.find(owner);
                std::vector<std::pair<const ast::AstNode*, const ast::AstNode*>> indexers;
                bool completeIndexerSet = true;
                const ast::AstNode* accessingOwner = nullptr;
                if (!ownerName.empty())
                {
                    std::string sourceName = qualifiedName(namespaceName, ownerName);
                    std::replace(sourceName.begin(), sourceName.end(), '+', '.');
                    auto callers = declaredTypeIdentitiesBySourceName_.find(sourceName);
                    if (callers != declaredTypeIdentitiesBySourceName_.end())
                    {
                        for (std::size_t position : callers->second)
                        {
                            const DeclaredTypeIdentity& caller = declaredTypeIdentities_[position];
                            if (caller.projectOrdinal != unit.projectOrdinal())
                            {
                                continue;
                            }
                            if (accessingOwner != nullptr)
                            {
                                accessingOwner = nullptr;
                                break;
                            }
                            accessingOwner = caller.syntax;
                        }
                    }
                }
                std::unordered_set<const ast::AstNode*> visitedOwners;
                while (owner != nullptr && visitedOwners.insert(owner).second &&
                       ((context != declaredFieldContexts_.end() && context->second.unit != nullptr) ||
                        (containerTemplate != nullptr && containerTemplate->unit != nullptr)))
                {
                    bool hasDeclaredIndexer = false;
                    if (!owner->typeSyntaxes().empty())
                    {
                        completeIndexerSet = false;
                    }
                    for (const ast::AstNode* member : owner->children())
                    {
                        if (member == nullptr || member->kind() != ast::AstNodeKind::IndexerDeclaration ||
                            member->typeSyntax() == nullptr)
                        {
                            continue;
                        }
                        hasDeclaredIndexer = true;
                        for (const ast::AstNode* accessor : member->children())
                        {
                            if (accessor == nullptr || accessor->text() != "get_Item")
                            {
                                continue;
                            }
                            if (containerTemplate == nullptr && owner->genericParameters().empty() &&
                                accessor->hasModifier(lexer::TokenKind::KwPrivate) && accessingOwner != nullptr &&
                                accessingOwner != owner)
                            {
                                continue;
                            }
                            if (valueParameterCount(accessor) != callee->first()->children().size())
                            {
                                completeIndexerSet = false;
                                continue;
                            }
                            if (!accessor->hasModifier(lexer::TokenKind::KwPublic) ||
                                !accessor->genericConstraints().empty() || accessor->isReference() ||
                                accessor->hasModifier(lexer::TokenKind::KwReadonly))
                            {
                                completeIndexerSet = false;
                            }
                            for (const ast::AstNode* parameter : accessor->children())
                            {
                                if (parameter != nullptr &&
                                    parameter->kind() == ast::AstNodeKind::ParameterDeclaration &&
                                    (parameter->isVariadic() || parameter->isReference() ||
                                     parameter->first() != nullptr))
                                {
                                    completeIndexerSet = false;
                                }
                            }
                            indexers.emplace_back(member, accessor);
                        }
                    }
                    if (hasDeclaredIndexer || context == declaredFieldContexts_.end() ||
                        context->second.unit == nullptr || owner->kind() != ast::AstNodeKind::ClassDeclaration)
                    {
                        break;
                    }
                    GenericLookupScope baseScope;
                    baseScope.importedNamespaces.write() = context->second.imports;
                    baseScope.aliases.write() = context->second.aliases;
                    const ast::AstNode* baseOwner = nullptr;
                    TemplateState* baseTemplate = nullptr;
                    ast::TypeSyntax* baseCopy = nullptr;
                    for (const ast::TypeSyntax* base : owner->typeSyntaxes())
                    {
                        if (base == nullptr)
                        {
                            continue;
                        }
                        if (!base->typeArguments().empty())
                        {
                            std::unordered_map<std::string, const ast::TypeSyntax*> substitutions;
                            auto previousPacks = std::move(activePackSubstitutions_);
                            if (containerTemplate != nullptr && containerCopy != nullptr)
                            {
                                prepareSpecializationSubstitutions(*containerTemplate, containerCopy->typeArguments(),
                                                                   substitutions);
                            }
                            ast::TypeSyntax* candidate = cloneType(context->second.unit->arena(), base, substitutions);
                            activePackSubstitutions_ = std::move(previousPacks);
                            TypeResolution resolved = resolveTypeTemplate(
                                *context->second.unit, context->second.namespaceName, candidate->baseName(),
                                candidate->typeArguments().size(), baseScope);
                            if (resolved.kind != TypeResolutionKind::Unique || resolved.state == nullptr ||
                                resolved.state->syntax == nullptr ||
                                resolved.state->syntax->kind() != ast::AstNodeKind::ClassDeclaration)
                            {
                                continue;
                            }
                            if (baseOwner != nullptr)
                            {
                                baseOwner = nullptr;
                                break;
                            }
                            for (ast::TypeSyntax* argument : candidate->typeArguments())
                            {
                                if (!processTypeSyntax(*context->second.unit, argument, context->second.namespaceName,
                                                       baseScope, diagnostics))
                                {
                                    return false;
                                }
                            }
                            if (!normalizeGenericArguments(resolved.state->record, candidate->typeArguments(),
                                                           candidate->range(), diagnostics))
                            {
                                return false;
                            }
                            baseOwner = resolved.state->syntax;
                            baseTemplate = resolved.state;
                            baseCopy = candidate;
                        }
                        else
                        {
                            const DeclaredTypeIdentity* resolved = resolveDeclaredTypeIdentity(
                                base, context->second.unit->projectOrdinal(), context->second.namespaceName, baseScope);
                            if (resolved == nullptr || resolved->syntax == nullptr ||
                                resolved->syntax->kind() != ast::AstNodeKind::ClassDeclaration)
                            {
                                continue;
                            }
                            if (baseOwner != nullptr)
                            {
                                baseOwner = nullptr;
                                break;
                            }
                            baseOwner = resolved->syntax;
                        }
                    }
                    owner = baseOwner;
                    containerTemplate = baseTemplate;
                    containerCopy = baseCopy;
                    context = declaredFieldContexts_.find(owner);
                }
                const ast::AstNode* indexer = indexers.size() == 1U ? indexers.front().first : nullptr;
                if (indexers.size() > 1U)
                {
                    GenericLookupScope declarationScope;
                    ProjectSyntaxUnit* declarationUnit = nullptr;
                    std::string declarationNamespace;
                    if (containerTemplate != nullptr)
                    {
                        declarationUnit = containerTemplate->unit;
                        declarationNamespace = containerTemplate->record.namespaceName;
                        declarationScope.importedNamespaces.write() = containerTemplate->record.declarationImports;
                        declarationScope.aliases.write().insert(containerTemplate->record.declarationAliases.begin(),
                                                                containerTemplate->record.declarationAliases.end());
                    }
                    else if (context != declaredFieldContexts_.end())
                    {
                        declarationUnit = context->second.unit;
                        declarationNamespace = context->second.namespaceName;
                        declarationScope.importedNamespaces.write() = context->second.imports;
                        declarationScope.aliases.write() = context->second.aliases;
                    }
                    bool unknown = declarationUnit == nullptr;
                    for (const auto& [member, accessor] : indexers)
                    {
                        bool exact = true;
                        std::size_t argument = 0;
                        for (const ast::AstNode* parameter : accessor->children())
                        {
                            if (parameter == nullptr || parameter->kind() != ast::AstNodeKind::ParameterDeclaration)
                            {
                                continue;
                            }
                            ast::TypeSyntax* type =
                                inferExpressionType(unit, callee->first()->children()[argument++], scope);
                            const ast::TypeSyntax* expected = parameter->typeSyntax();
                            if (type == nullptr || expected == nullptr || parameter->isReference() ||
                                type->baseTokenKind() == lexer::TokenKind::Invalid ||
                                expected->baseTokenKind() == lexer::TokenKind::Invalid ||
                                !type->typeArguments().empty() || !expected->typeArguments().empty() ||
                                !type->modifiers().empty() || !expected->modifiers().empty())
                            {
                                unknown = true;
                                exact = false;
                                break;
                            }
                            const bool actualNominal = type->baseTokenKind() == lexer::TokenKind::Identifier;
                            const bool expectedNominal = expected->baseTokenKind() == lexer::TokenKind::Identifier;
                            const DeclaredTypeIdentity* actualIdentity =
                                actualNominal
                                    ? resolveDeclaredTypeIdentity(type, unit.projectOrdinal(), namespaceName, scope)
                                    : nullptr;
                            const DeclaredTypeIdentity* expectedIdentity =
                                expectedNominal && declarationUnit != nullptr
                                    ? resolveDeclaredTypeIdentity(expected, declarationUnit->projectOrdinal(),
                                                                  declarationNamespace, declarationScope)
                                    : nullptr;
                            if ((actualNominal && actualIdentity == nullptr) ||
                                (expectedNominal && expectedIdentity == nullptr))
                            {
                                unknown = true;
                            }
                            if (actualNominal || expectedNominal)
                            {
                                exact = actualIdentity != nullptr && expectedIdentity != nullptr &&
                                        actualIdentity->identityKey == expectedIdentity->identityKey;
                            }
                            else
                            {
                                exact = type->baseTokenKind() == expected->baseTokenKind();
                            }
                            if (!exact)
                            {
                                break;
                            }
                        }
                        if (!exact)
                        {
                            continue;
                        }
                        if (indexer != nullptr)
                        {
                            indexer = nullptr;
                            unknown = true;
                            break;
                        }
                        indexer = member;
                    }
                    if (unknown)
                    {
                        indexer = nullptr;
                    }
                    if (indexer == nullptr && !unknown)
                    {
                        struct NumericCandidate final
                        {
                            const ast::AstNode* member;
                            std::vector<ProjectImplicitConversion> conversions;
                        };

                        std::vector<NumericCandidate> viable;
                        bool numericOnly = true;
                        for (const auto& [member, accessor] : indexers)
                        {
                            NumericCandidate candidate{member, {}};
                            bool candidateViable = true;
                            std::size_t argument = 0;
                            for (const ast::AstNode* parameter : accessor->children())
                            {
                                if (parameter == nullptr || parameter->kind() != ast::AstNodeKind::ParameterDeclaration)
                                {
                                    continue;
                                }
                                const ast::AstNode* argumentExpression = callee->first()->children()[argument++];
                                ast::TypeSyntax* type = inferExpressionType(unit, argumentExpression, scope);
                                const ast::TypeSyntax* expected = parameter->typeSyntax();
                                if (type == nullptr || expected == nullptr || parameter->isReference() ||
                                    type->baseTokenKind() == lexer::TokenKind::Identifier ||
                                    expected->baseTokenKind() == lexer::TokenKind::Identifier ||
                                    !type->typeArguments().empty() || !expected->typeArguments().empty() ||
                                    !type->modifiers().empty() || !expected->modifiers().empty())
                                {
                                    numericOnly = false;
                                    break;
                                }
                                const std::string sourceKey = "builtin:" + type->baseName();
                                const std::string targetKey = "builtin:" + expected->baseName();
                                if (!ProjectTypeConversion::isNumeric(sourceKey) ||
                                    !ProjectTypeConversion::isNumeric(targetKey))
                                {
                                    numericOnly = false;
                                    break;
                                }
                                std::optional<ProjectIntegerConstant> constant;
                                if (argumentExpression->kind() == ast::AstNodeKind::IntegerLiteralExpression)
                                {
                                    const auto value = ProjectIntegerEvaluator(nullptr).evaluate(argumentExpression);
                                    if (!value.has_value())
                                    {
                                        numericOnly = false;
                                        break;
                                    }
                                    const bool isSigned = ProjectIntegerEvaluator::isSignedInteger(value->typeKey);
                                    const bool negative = isSigned && value->asSigned() < 0;
                                    constant = ProjectIntegerConstant{negative ? ~value->bits + 1U : value->bits,
                                                                      !isSigned, negative};
                                }
                                ProjectImplicitConversion conversion =
                                    ProjectTypeConversion::classifyImplicit(sourceKey, targetKey, constant);
                                if (!conversion.exists())
                                {
                                    const bool knownValueBinding =
                                        argumentExpression->kind() == ast::AstNodeKind::IdentifierExpression &&
                                        scope.findValueType(argumentExpression->text()) != nullptr;
                                    if (!constant.has_value() && !knownValueBinding)
                                    {
                                        numericOnly = false;
                                    }
                                    candidateViable = false;
                                    break;
                                }
                                candidate.conversions.push_back(std::move(conversion));
                            }
                            if (!numericOnly)
                            {
                                break;
                            }
                            if (candidateViable)
                            {
                                viable.push_back(std::move(candidate));
                            }
                        }
                        const auto better = [](const NumericCandidate& left, const NumericCandidate& right)
                        {
                            bool strictlyBetter = false;
                            for (std::size_t i = 0; i < left.conversions.size(); ++i)
                            {
                                const auto& a = left.conversions[i];
                                const auto& b = right.conversions[i];
                                if (a.rank > b.rank)
                                {
                                    return false;
                                }
                                if (a.rank < b.rank)
                                {
                                    strictlyBetter = true;
                                }
                                if (a.rank != b.rank || a.targetTypeKey == b.targetTypeKey)
                                {
                                    continue;
                                }
                                const bool aToB =
                                    ProjectTypeConversion::classifyImplicit(a.targetTypeKey, b.targetTypeKey).exists();
                                const bool bToA =
                                    ProjectTypeConversion::classifyImplicit(b.targetTypeKey, a.targetTypeKey).exists();
                                if (bToA && !aToB)
                                {
                                    return false;
                                }
                                if (aToB && !bToA)
                                {
                                    strictlyBetter = true;
                                }
                            }
                            return strictlyBetter;
                        };
                        if (numericOnly)
                        {
                            for (std::size_t i = 0; i < viable.size(); ++i)
                            {
                                bool dominated = false;
                                for (std::size_t j = 0; j < viable.size(); ++j)
                                {
                                    if (i != j && better(viable[j], viable[i]))
                                    {
                                        dominated = true;
                                        break;
                                    }
                                }
                                if (dominated)
                                {
                                    continue;
                                }
                                if (indexer != nullptr)
                                {
                                    indexer = nullptr;
                                    if (completeIndexerSet)
                                    {
                                        diagnostics.report(diagnostics::DiagnosticId::InvalidCall,
                                                           diagnostics::DiagnosticSeverity::Error,
                                                           callee->first()->range(),
                                                           "ambiguous indexer call to 'get_Item'");
                                        return false;
                                    }
                                    break;
                                }
                                indexer = viable[i].member;
                            }
                        }
                    }
                }
                if (indexer != nullptr)
                {
                    if (containerTemplate != nullptr)
                    {
                        receiverUnit = containerTemplate->unit;
                        receiverNamespace = containerTemplate->record.namespaceName;
                        fieldScope.importedNamespaces.write() = containerTemplate->record.declarationImports;
                        fieldScope.aliases.write().insert(containerTemplate->record.declarationAliases.begin(),
                                                          containerTemplate->record.declarationAliases.end());
                    }
                    else
                    {
                        receiverUnit = context->second.unit;
                        receiverNamespace = context->second.namespaceName;
                        fieldScope.importedNamespaces.write() = context->second.imports;
                        fieldScope.aliases.write() = context->second.aliases;
                    }
                    receiverScope = &fieldScope;
                    if (containerTemplate != nullptr && containerCopy != nullptr)
                    {
                        std::unordered_map<std::string, const ast::TypeSyntax*> substitutions;
                        auto previousPacks = std::move(activePackSubstitutions_);
                        prepareSpecializationSubstitutions(*containerTemplate, containerCopy->typeArguments(),
                                                           substitutions);
                        actual = cloneType(receiverUnit->arena(), indexer->typeSyntax(), substitutions);
                        activePackSubstitutions_ = std::move(previousPacks);
                    }
                    else
                    {
                        actual = cloneInferredType(*receiverUnit, indexer->typeSyntax());
                    }
                }
            }
        }
        if (actual == nullptr && hasGenericOwner && callee->first() != nullptr &&
            callee->first()->kind() == ast::AstNodeKind::MemberExpression)
        {
            const ast::AstNode* access = callee->first();
            ast::TypeSyntax* containingType = inferExpressionType(unit, access->first(), scope);
            if (containingType == nullptr && access->first() != nullptr &&
                access->first()->kind() == ast::AstNodeKind::IndexExpression)
            {
                ast::TypeSyntax* collection = inferExpressionType(unit, access->first()->first(), scope);
                if (collection != nullptr && !collection->modifiers().empty() &&
                    collection->modifiers().back().kind == ast::TypeModifierSyntaxKind::DynamicArray)
                {
                    containingType = cloneType(unit.arena(), collection, {}, collection->modifiers().size() - 1U);
                }
                else if (collection != nullptr && collection->modifiers().empty())
                {
                    const ast::AstNode* containerSyntax = nullptr;
                    TemplateState* indexedTemplate = nullptr;
                    ast::TypeSyntax* indexedCopy = nullptr;
                    if (collection->typeArguments().empty())
                    {
                        const DeclaredTypeIdentity* container =
                            resolveDeclaredTypeIdentity(collection, unit.projectOrdinal(), namespaceName, scope);
                        if (container != nullptr)
                        {
                            containerSyntax = container->syntax;
                        }
                    }
                    else
                    {
                        const TypeResolution resolved = resolveTypeTemplate(unit, namespaceName, collection->baseName(),
                                                                            collection->typeArguments().size(), scope);
                        if (resolved.kind == TypeResolutionKind::Unique && resolved.state != nullptr)
                        {
                            bool conflict = false;
                            indexedCopy = cloneAliasType(unit.arena(), collection, {}, conflict);
                            if (indexedCopy != nullptr && !conflict && !hasOpenGenericParameter(indexedCopy, scope))
                            {
                                for (ast::TypeSyntax* argument : indexedCopy->typeArguments())
                                {
                                    if (!processTypeSyntax(unit, argument, namespaceName, scope, diagnostics))
                                    {
                                        return false;
                                    }
                                }
                                if (!normalizeGenericArguments(resolved.state->record, indexedCopy->typeArguments(),
                                                               indexedCopy->range(), diagnostics))
                                {
                                    return false;
                                }
                                indexedTemplate = resolved.state;
                                containerSyntax = indexedTemplate->syntax;
                            }
                        }
                    }
                    const ast::AstNode* indexer = nullptr;
                    const ast::AstNode* getter = nullptr;
                    bool multiple = false;
                    if (containerSyntax != nullptr && containerSyntax->typeSyntaxes().empty())
                    {
                        for (const ast::AstNode* member : containerSyntax->children())
                        {
                            if (member == nullptr || member->kind() != ast::AstNodeKind::IndexerDeclaration)
                            {
                                continue;
                            }
                            if (indexer != nullptr)
                            {
                                multiple = true;
                                break;
                            }
                            indexer = member;
                            for (const ast::AstNode* accessor : member->children())
                            {
                                if (accessor != nullptr && accessor->text() == "get_Item" &&
                                    accessor->hasModifier(lexer::TokenKind::KwPublic) &&
                                    valueParameterCount(accessor) == access->first()->children().size())
                                {
                                    getter = accessor;
                                }
                            }
                        }
                    }
                    const auto context = declaredFieldContexts_.find(containerSyntax);
                    if (!multiple && indexer != nullptr && getter != nullptr && indexer->typeSyntax() != nullptr &&
                        ((context != declaredFieldContexts_.end() && context->second.unit != nullptr) ||
                         (indexedTemplate != nullptr && indexedTemplate->unit != nullptr)))
                    {
                        if (indexedTemplate != nullptr)
                        {
                            receiverUnit = indexedTemplate->unit;
                            receiverNamespace = indexedTemplate->record.namespaceName;
                            fieldScope.importedNamespaces.write() = indexedTemplate->record.declarationImports;
                            fieldScope.aliases.write().insert(indexedTemplate->record.declarationAliases.begin(),
                                                              indexedTemplate->record.declarationAliases.end());
                        }
                        else
                        {
                            receiverUnit = context->second.unit;
                            receiverNamespace = context->second.namespaceName;
                            fieldScope.importedNamespaces.write() = context->second.imports;
                            fieldScope.aliases.write() = context->second.aliases;
                        }
                        receiverScope = &fieldScope;
                        if (indexedTemplate != nullptr && indexedCopy != nullptr)
                        {
                            std::unordered_map<std::string, const ast::TypeSyntax*> substitutions;
                            auto previousPacks = std::move(activePackSubstitutions_);
                            prepareSpecializationSubstitutions(*indexedTemplate, indexedCopy->typeArguments(),
                                                               substitutions);
                            containingType = cloneType(receiverUnit->arena(), indexer->typeSyntax(), substitutions);
                            activePackSubstitutions_ = std::move(previousPacks);
                        }
                        else
                        {
                            containingType = cloneInferredType(*receiverUnit, indexer->typeSyntax());
                        }
                    }
                }
            }
            const DeclaredTypeIdentity* declaration =
                containingType == nullptr ? nullptr
                                          : resolveDeclaredTypeIdentity(containingType, receiverUnit->projectOrdinal(),
                                                                        receiverNamespace, *receiverScope);
            TemplateState* containingTemplate = nullptr;
            ast::TypeSyntax* containingCopy = nullptr;
            if (containingType != nullptr && !containingType->typeArguments().empty())
            {
                TypeResolution containing =
                    resolveTypeTemplate(*receiverUnit, receiverNamespace, containingType->baseName(),
                                        containingType->typeArguments().size(), *receiverScope);
                if (containing.kind == TypeResolutionKind::Unique && containing.state != nullptr)
                {
                    bool conflict = false;
                    containingCopy = cloneAliasType(receiverUnit->arena(), containingType, {}, conflict);
                    if (containingCopy != nullptr && !conflict &&
                        !hasOpenGenericParameter(containingCopy, *receiverScope))
                    {
                        for (ast::TypeSyntax* argument : containingCopy->typeArguments())
                        {
                            if (!processTypeSyntax(*receiverUnit, argument, receiverNamespace, *receiverScope,
                                                   diagnostics))
                            {
                                return false;
                            }
                        }
                        if (!normalizeGenericArguments(containing.state->record, containingCopy->typeArguments(),
                                                       containingCopy->range(), diagnostics))
                        {
                            return false;
                        }
                        containingTemplate = containing.state;
                    }
                }
            }
            const ast::AstNode* selectedField = nullptr;
            const ast::AstNode* containingSyntax = containingTemplate != nullptr
                                                       ? containingTemplate->syntax
                                                       : (declaration != nullptr ? declaration->syntax : nullptr);
            std::unordered_set<const ast::AstNode*> visitedOwners;
            while (containingSyntax != nullptr && visitedOwners.insert(containingSyntax).second)
            {
                for (const ast::AstNode* member : containingSyntax->children())
                {
                    if (member != nullptr && member->kind() == ast::AstNodeKind::FieldDeclaration &&
                        member->text() == access->text() && member->typeSyntax() != nullptr)
                    {
                        if (selectedField != nullptr)
                        {
                            selectedField = nullptr;
                            break;
                        }
                        selectedField = member;
                    }
                }
                if (selectedField != nullptr)
                {
                    break;
                }
                const auto ownerContext = declaredFieldContexts_.find(containingSyntax);
                if (ownerContext == declaredFieldContexts_.end() || ownerContext->second.unit == nullptr)
                {
                    break;
                }
                GenericLookupScope baseScope;
                baseScope.importedNamespaces.write() = ownerContext->second.imports;
                baseScope.aliases.write() = ownerContext->second.aliases;
                const ast::AstNode* baseSyntax = nullptr;
                TemplateState* baseTemplate = nullptr;
                ast::TypeSyntax* baseCopy = nullptr;
                for (const ast::TypeSyntax* base : containingSyntax->typeSyntaxes())
                {
                    if (base != nullptr && !base->typeArguments().empty())
                    {
                        std::unordered_map<std::string, const ast::TypeSyntax*> substitutions;
                        auto previousPacks = std::move(activePackSubstitutions_);
                        if (containingTemplate != nullptr && containingCopy != nullptr)
                        {
                            prepareSpecializationSubstitutions(*containingTemplate, containingCopy->typeArguments(),
                                                               substitutions);
                        }
                        ast::TypeSyntax* candidate = cloneType(ownerContext->second.unit->arena(), base, substitutions);
                        activePackSubstitutions_ = std::move(previousPacks);
                        TypeResolution resolved =
                            resolveTypeTemplate(*ownerContext->second.unit, ownerContext->second.namespaceName,
                                                candidate->baseName(), candidate->typeArguments().size(), baseScope);
                        if (resolved.kind != TypeResolutionKind::Unique || resolved.state == nullptr ||
                            resolved.state->syntax == nullptr ||
                            resolved.state->syntax->kind() != ast::AstNodeKind::ClassDeclaration)
                        {
                            continue;
                        }
                        if (baseSyntax != nullptr)
                        {
                            baseSyntax = nullptr;
                            break;
                        }
                        for (ast::TypeSyntax* argument : candidate->typeArguments())
                        {
                            if (!processTypeSyntax(*ownerContext->second.unit, argument,
                                                   ownerContext->second.namespaceName, baseScope, diagnostics))
                            {
                                return false;
                            }
                        }
                        if (!normalizeGenericArguments(resolved.state->record, candidate->typeArguments(),
                                                       candidate->range(), diagnostics))
                        {
                            return false;
                        }
                        baseSyntax = resolved.state->syntax;
                        baseTemplate = resolved.state;
                        baseCopy = candidate;
                        continue;
                    }
                    const DeclaredTypeIdentity* resolved =
                        resolveDeclaredTypeIdentity(base, ownerContext->second.unit->projectOrdinal(),
                                                    ownerContext->second.namespaceName, baseScope);
                    if (resolved == nullptr || resolved->syntax == nullptr ||
                        resolved->syntax->kind() != ast::AstNodeKind::ClassDeclaration)
                    {
                        continue;
                    }
                    if (baseSyntax != nullptr)
                    {
                        baseSyntax = nullptr;
                        break;
                    }
                    baseSyntax = resolved->syntax;
                }
                containingSyntax = baseSyntax;
                containingTemplate = baseTemplate;
                containingCopy = baseCopy;
            }
            if (selectedField != nullptr)
            {
                const auto context = declaredFieldContexts_.find(selectedField);
                if (context != declaredFieldContexts_.end() && context->second.unit != nullptr)
                {
                    receiverUnit = context->second.unit;
                    receiverNamespace = context->second.namespaceName;
                    fieldScope.importedNamespaces.write() = context->second.imports;
                    fieldScope.aliases.write() = context->second.aliases;
                }
                else if (containingTemplate != nullptr && containingTemplate->unit != nullptr)
                {
                    receiverUnit = containingTemplate->unit;
                    receiverNamespace = containingTemplate->record.namespaceName;
                    fieldScope.importedNamespaces.write() = containingTemplate->record.declarationImports;
                    fieldScope.aliases.write().insert(containingTemplate->record.declarationAliases.begin(),
                                                      containingTemplate->record.declarationAliases.end());
                }
                else
                {
                    selectedField = nullptr;
                }
                if (selectedField != nullptr)
                {
                    receiverScope = &fieldScope;
                    if (containingTemplate != nullptr && containingCopy != nullptr)
                    {
                        std::unordered_map<std::string, const ast::TypeSyntax*> substitutions;
                        auto previousPacks = std::move(activePackSubstitutions_);
                        prepareSpecializationSubstitutions(*containingTemplate, containingCopy->typeArguments(),
                                                           substitutions);
                        actual = cloneType(receiverUnit->arena(), selectedField->typeSyntax(), substitutions);
                        activePackSubstitutions_ = std::move(previousPacks);
                    }
                    else
                    {
                        actual = cloneInferredType(*receiverUnit, selectedField->typeSyntax());
                    }
                }
            }
        }
        if (actual == nullptr && hasGenericOwner && callee->first() != nullptr)
        {
            actual = callee->first()->typeSyntax();
        }
        if (actual != nullptr && !actual->typeArguments().empty())
        {
            TypeResolution owner = resolveTypeTemplate(*receiverUnit, receiverNamespace, actual->baseName(),
                                                       actual->typeArguments().size(), *receiverScope);
            if (owner.kind == TypeResolutionKind::Unique && owner.state != nullptr)
            {
                bool conflict = false;
                ast::TypeSyntax* receiverCopy = cloneAliasType(receiverUnit->arena(), actual, {}, conflict);
                if (receiverCopy != nullptr && !conflict && !hasOpenGenericParameter(receiverCopy, *receiverScope))
                {
                    for (ast::TypeSyntax* argument : receiverCopy->typeArguments())
                    {
                        if (!processTypeSyntax(*receiverUnit, argument, receiverNamespace, *receiverScope, diagnostics))
                        {
                            return false;
                        }
                    }
                    if (!normalizeGenericArguments(owner.state->record, receiverCopy->typeArguments(),
                                                   receiverCopy->range(), diagnostics) ||
                        !materializeTypeSyntax(*receiverUnit, receiverCopy, *owner.state, receiverNamespace,
                                               diagnostics, &closedOwnerKey))
                    {
                        return false;
                    }
                }
                if (!closedOwnerKey.empty())
                {
                    if (const auto found = specializationPlanner_.request(closedOwnerKey))
                    {
                        const GenericSpecializationRecord& instance = specializations_[*found];
                        closedOwner = const_cast<ast::AstNode*>(instance.specializedSyntax);
                        if (closedOwner == nullptr && instance.templateOrdinal < templateStates_.size())
                        {
                            const GenericTemplateRecord& ownerRecord = templateStates_[instance.templateOrdinal].record;
                            const std::string physicalName =
                                ownerRecord.moduleName + "::" +
                                qualifiedName(ownerRecord.namespaceName,
                                              appendOwner(ownerRecord.ownerName, instance.specializedName));
                            const DeclaredTypeIdentity* physical = resolveModuleQualifiedDeclaredTypeIdentity(
                                physicalName, receiverUnit->projectOrdinal());
                            if (physical != nullptr)
                            {
                                closedOwner = const_cast<ast::AstNode*>(physical->syntax);
                            }
                        }
                    }
                }
            }
        }
        const ast::AstNode* receiverDeclaration = nullptr;
        const DeclaredTypeIdentity* ordinaryReceiver = nullptr;
        if (actual != nullptr && !actual->typeArguments().empty())
        {
            TypeResolution owner = resolveTypeTemplate(*receiverUnit, receiverNamespace, actual->baseName(),
                                                       actual->typeArguments().size(), *receiverScope);
            if (owner.kind == TypeResolutionKind::Unique && owner.state != nullptr)
            {
                receiverDeclaration = owner.state->syntax;
            }
        }
        else if (actual != nullptr)
        {
            ordinaryReceiver = resolveDeclaredTypeIdentity(actual, unit.projectOrdinal(), namespaceName, scope);
            if (ordinaryReceiver != nullptr && ordinaryReceiver->syntax != nullptr)
            {
                for (const GenericSpecializationRecord& imported : specializations_)
                {
                    if (imported.specializedSyntax != nullptr || imported.templateSyntax == nullptr ||
                        imported.templateOrdinal >= templateStates_.size() ||
                        imported.specializedName != ordinaryReceiver->syntax->text())
                    {
                        continue;
                    }
                    const GenericTemplateRecord& owner = templateStates_[imported.templateOrdinal].record;
                    const std::string expected =
                        owner.moduleName + "::" +
                        qualifiedName(owner.namespaceName, appendOwner(owner.ownerName, imported.specializedName));
                    if (expected != ordinaryReceiver->identityKey)
                    {
                        continue;
                    }
                    receiverDeclaration = imported.templateSyntax;
                    closedOwner = const_cast<ast::AstNode*>(ordinaryReceiver->syntax);
                    closedOwnerKey = imported.specializationKey;
                    ordinaryReceiver = nullptr;
                    break;
                }
            }
        }
        if (receiverDeclaration != nullptr || ordinaryReceiver != nullptr)
        {
            resolvedReceiverSyntax = receiverDeclaration != nullptr
                                         ? receiverDeclaration
                                         : (ordinaryReceiver != nullptr ? ordinaryReceiver->syntax : nullptr);
            // TL-LANG-412: kept for a receiver type that declares no method of this name; see below.
            const GenericCallResolution lexicalResolution = resolution;
            resolution = GenericCallResolution{};
            std::vector<TemplateState*> sameOwnerAndArguments;
            for (TemplateState* candidate : bucket->second)
            {
                const bool sameOwner =
                    receiverDeclaration != nullptr
                        ? candidate->parent == receiverDeclaration
                        : candidate->parent != nullptr && candidate->parent->genericParameters().empty() &&
                              candidate->record.projectOrdinal == ordinaryReceiver->projectOrdinal &&
                              templateSourceSpelling(candidate->record.namespaceName, candidate->record.ownerName) ==
                                  ordinaryReceiver->sourceName;
                if (!sameOwner || !templateVisible(unit.projectOrdinal(), candidate->record) ||
                    valueParameterCount(candidate->syntax) != argumentCount)
                {
                    continue;
                }
                sameOwnerAndArguments.push_back(candidate);
                if (!genericArityAccepts(candidate->record, call->typeSyntaxes().size()))
                {
                    continue;
                }
                resolution.named.push_back(candidate);
            }
            resolution.shared = collectMethodTemplatesFromNamed(resolution.named);
            if (resolution.shared.size() == 1U)
            {
                resolution.unique = resolution.shared.front();
            }
            else if (resolution.named.empty() && sameOwnerAndArguments.size() == 1U)
            {
                resolution.unique = sameOwnerAndArguments.front();
            }
            // TL-LANG-412: an extension member of the receiver type has the extension, not the type, as
            // parent. When the receiver type declares no candidate and the lexical resolution names an
            // extension member, keep that resolution, as before 8046d2223 added this owner path.
            if (resolution.named.empty() && sameOwnerAndArguments.empty() && lexicalResolution.unique != nullptr &&
                lexicalResolution.unique->parent != nullptr &&
                lexicalResolution.unique->parent->kind() == ast::AstNodeKind::ExtensionDeclaration)
            {
                resolution = lexicalResolution;
            }
            // EN: A value receiver whose type declares no candidate (an inherited method, for instance) keeps the
            //     lexical result and its diagnostic, exactly as before the receiver type was consulted.
            // ES: Un receptor valor cuyo tipo no declara candidatos (un metodo heredado, por ejemplo) conserva el
            //     resultado lexico y su diagnostico, exactamente como antes de consultar el tipo del receptor.
            if (unresolvedValueReceiver && resolution.named.empty() && sameOwnerAndArguments.empty())
            {
                resolution = lexicalResolution;
            }
        }
    }
    // L-126: the overload chosen when the type arguments were inferred. / La sobrecarga elegida al inferir.
    if (const auto chosen = inferredGenericCallTemplates_.find(call);
        chosen != inferredGenericCallTemplates_.end() && chosen->second != nullptr &&
        genericArityAccepts(chosen->second->record, call->typeSyntaxes().size()))
    {
        resolution.named = {chosen->second};
        resolution.shared = {chosen->second};
        resolution.unique = chosen->second;
    }
    const std::vector<TemplateState*>& namedAtWinningRung = resolution.named;
    const std::vector<TemplateState*>& shared = resolution.shared;
    if (shared.size() > 1U)
    {
        for (std::size_t i = 0; i < call->typeSyntaxes().size(); ++i)
        {
            bool allConstant = true;
            bool anyCandidate = false;
            for (const TemplateState* candidate : shared)
            {
                if (!genericArityAccepts(candidate->record, call->typeSyntaxes().size()))
                {
                    continue;
                }
                anyCandidate = true;
                if (candidate->record.parameterSyntaxes.empty())
                {
                    allConstant = false;
                    break;
                }
                const std::size_t parameter = std::min(i, candidate->record.parameterSyntaxes.size() - 1);
                const auto kind = candidate->record.parameterSyntaxes[parameter].kind;
                if (!((i == parameter && kind == ast::GenericParameterSyntaxKind::Constant) ||
                      kind == ast::GenericParameterSyntaxKind::ConstantPack))
                {
                    allConstant = false;
                    break;
                }
            }
            if (anyCandidate && allConstant)
            {
                processImportedEnumArgument(unit, call->typeSyntaxes()[i], namespaceName, scope);
            }
        }
        return materializeSharedOverloads(unit, call, callee, methodName, namespaceName, shared, closedOwner,
                                          closedOwnerKey, diagnostics);
    }

    TemplateState* state = resolution.unique;
    // EN: X2. A member call with template arguments whose name no NativeSharp generic method has (`m.add<int>(40)`
    //     on a C++ record) is left to the body analysis, which asks Clang for a member function template.
    // ES: X2. Una llamada a miembro con argumentos de plantilla cuyo nombre no tiene ningun metodo generico
    //     NativeSharp se deja al analisis de cuerpos, que pide a Clang una plantilla de funcion miembro.
    if (state == nullptr && namedAtWinningRung.empty() && callee != nullptr &&
        callee->kind() == ast::AstNodeKind::MemberExpression && !methodsByName_.contains(methodName))
    {
        return true;
    }
    if (state == nullptr)
    {
        const bool ambiguous = namedAtWinningRung.size() > 1U;
        diagnostics.report(
            diagnostics::DiagnosticId::InvalidCall, diagnostics::DiagnosticSeverity::Error, call->range(),
            ambiguous ? "generic call '" + methodName + "<...>' is ambiguous between " +
                            std::to_string(namedAtWinningRung.size()) + " visible generic method declarations"
                      : "generic call '" + methodName + "<...>' does not match any visible generic method declaration");
        if (!ambiguous && resolvedReceiverSyntax != nullptr &&
            resolvedReceiverSyntax->kind() == ast::AstNodeKind::InterfaceDeclaration)
        {
            const std::string_view metadata = resolvedReceiverSyntax->auxiliaryText();
            const bool isTrait =
                metadata == "nsc-trait" || metadata.find("nsc-meta:nsc-trait") != std::string_view::npos;
            if (!isTrait)
            {
                const ast::AstNode* matchingMember = nullptr;
                for (const ast::AstNode* member : resolvedReceiverSyntax->children())
                {
                    if (member != nullptr && member->kind() == ast::AstNodeKind::MethodDeclaration &&
                        member->text() == methodName)
                    {
                        matchingMember = member;
                        break;
                    }
                }
                if (matchingMember != nullptr)
                {
                    diagnostics.report(diagnostics::DiagnosticId::InvalidCall, diagnostics::DiagnosticSeverity::Note,
                                       matchingMember->range(),
                                       "interface '" + resolvedReceiverSyntax->text() + "' declares '" + methodName +
                                           "', but interface methods cannot be generic because interface dispatch uses "
                                           "a fixed vtable");
                }
            }
        }
        return false;
    }
    if (!genericArityAccepts(state->record, call->typeSyntaxes().size()))
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidArgumentCount, diagnostics::DiagnosticSeverity::Error,
                           call->range(),
                           "generic method '" + methodName + "' expects " +
                               (trailingPackIndex(state->record).has_value()
                                    ? "at least " + std::to_string(*trailingPackIndex(state->record))
                                    : std::to_string(state->record.parameters.size())) +
                               " type argument(s) but received " + std::to_string(call->typeSyntaxes().size()));
        return false;
    }
    for (std::size_t i = 0; i < call->typeSyntaxes().size() && !state->record.parameterSyntaxes.empty(); ++i)
    {
        const std::size_t parameter = std::min(i, state->record.parameterSyntaxes.size() - 1);
        const auto kind = state->record.parameterSyntaxes[parameter].kind;
        if ((i == parameter && kind == ast::GenericParameterSyntaxKind::Constant) ||
            kind == ast::GenericParameterSyntaxKind::ConstantPack)
        {
            processImportedEnumArgument(unit, call->typeSyntaxes()[i], namespaceName, scope);
        }
    }
    return materializeUniqueMethod(unit, call, callee, *state, namespaceName, closedOwner, closedOwnerKey, diagnostics);
}
} // namespace nativesharp::frontend
