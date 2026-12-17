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
using internal::normalizeConstExpressionArgument;
using internal::qualifiedName;
using internal::receiverSourceSpelling;
using internal::restoreCatalogEntry;
using internal::serializeAstNodeTree;
using internal::serializeCatalogEntry;
using internal::serializeMirCacheRecord;
using internal::splitDotted;
using internal::stableHashSuffix;
using internal::templateCacheKey;
using internal::templateSourceSpelling;
using internal::trailingPackIndex;
using internal::valueParameterCount;

namespace
{
GenericTemplateSourceImport sourceAliasImport(const ProjectSyntaxUnit& unit, const ast::AstNode& node,
                                              const std::string& namespaceName)
{
    GenericTemplateSourceImport result{namespaceName, {}, {}};
    bool afterUsing = false;
    bool afterEqual = false;
    const auto tokens = unit.tokens();
    const auto begin = std::lower_bound(tokens.begin(), tokens.end(), node.range().begin().offset(),
                                        [](const lexer::Token& token, auto offset)
                                        {
                                            return token.range().begin().offset() < offset;
                                        });
    for (auto current = begin; current != tokens.end(); ++current)
    {
        const lexer::Token& token = *current;
        const SourceRange range = token.range();
        if (!range.isValid() || range.begin().fileId() != node.range().begin().fileId() ||
            range.begin().offset() < node.range().begin().offset())
        {
            continue;
        }
        if (range.end().offset() > node.range().end().offset())
        {
            break;
        }
        if (!afterUsing)
        {
            if (token.kind() == lexer::TokenKind::KwUsing)
            {
                afterUsing = true;
            }
            continue;
        }
        if (token.kind() == lexer::TokenKind::Semicolon)
        {
            break;
        }
        if (!afterEqual && token.kind() == lexer::TokenKind::Equal)
        {
            afterEqual = true;
            continue;
        }
        std::string& destination = afterEqual ? result.target : result.alias;
        if (!destination.empty())
        {
            destination.push_back(' ');
        }
        destination += token.lexeme();
    }
    return result;
}
} // namespace

using internal::MirCacheRecord;
using internal::SpecializationWaveTimer;
#if 0  // INSTRUMENTATION CODE
using internal::genericNodeDetail;
using internal::genericTypeDetail;
using internal::genericUnitDetail;
using internal::GenericWorkProgress;
#endif // INSTRUMENTATION CODE
void ProjectGenericModel::addDependencyImportedNamespace(GenericLookupScope& scope, std::string candidate) const
{
    auto& imported = scope.importedNamespaces.write();
    if (std::find(imported.begin(), imported.end(), candidate) == imported.end())
    {
        imported.push_back(std::move(candidate));
    }
}

void ProjectGenericModel::collectDependencyImports(const ast::AstNode* node, const std::string& currentNamespace,
                                                   GenericLookupScope& scope) const
{
    for (const ast::AstNode* child : node->children())
    {
        if (child == nullptr)
        {
            continue;
        }
        if (child->kind() == ast::AstNodeKind::UsingNamespaceDirective)
        {
            const std::string written = child->text();
            if (written.empty())
            {
                continue;
            }
            const std::vector<std::string> segments = splitDotted(currentNamespace);
            for (std::size_t depth = segments.size(); depth > 0; --depth)
            {
                std::string prefixed;
                for (std::size_t index = 0; index < depth; ++index)
                {
                    if (!prefixed.empty())
                    {
                        prefixed.push_back('.');
                    }
                    prefixed += segments[index];
                }
                prefixed.push_back('.');
                prefixed += written;
                addDependencyImportedNamespace(scope, std::move(prefixed));
            }
            addDependencyImportedNamespace(scope, written);
        }
        else if (child->kind() == ast::AstNodeKind::UsingAliasDirective && !child->auxiliaryText().empty())
        {
            scope.aliases.write()[child->text()] = child->auxiliaryText();
        }
    }
}

void ProjectGenericModel::discoverTemplateDependencies(ProjectSyntaxUnit& unit, ast::AstNode* node,
                                                       std::string namespaceName, std::string ownerName,
                                                       GenericLookupScope scope)
{
    // NSC305-G05. Iterative pre-order traversal with an explicit stack; the per-node logic is
    // unchanged, only the recursion is removed.
    std::vector<DependencyFrame> stack;
    stack.push_back(DependencyFrame{node, std::move(namespaceName), std::move(ownerName), std::move(scope), {}});
    while (!stack.empty())
    {
        DependencyFrame frame = std::move(stack.back());
        stack.pop_back();
        node = frame.node;
        namespaceName = std::move(frame.namespaceName);
        ownerName = std::move(frame.ownerName);
        scope = std::move(frame.scope);
        if (node == nullptr)
        {
            continue;
        }

        std::string currentNamespace = namespaceName;
        if (node->kind() == ast::AstNodeKind::NamespaceDeclaration)
        {
            currentNamespace = namespaceAppend(namespaceName, node->text());
        }

        GenericLookupScope currentScope = scope;
        collectDependencyImports(node, currentNamespace, currentScope);
        if ((node->kind() == ast::AstNodeKind::FieldDeclaration && node->typeSyntax() != nullptr) ||
            node->kind() == ast::AstNodeKind::ClassDeclaration || node->kind() == ast::AstNodeKind::StructDeclaration)
        {
            declaredFieldContexts_[node] = DeclaredFieldContext{
                &unit, currentNamespace, currentScope.importedNamespaces.read(), currentScope.aliases.read()};
        }
        if (node->kind() == ast::AstNodeKind::CompilationUnit || node->kind() == ast::AstNodeKind::NamespaceDeclaration)
        {
            for (const ast::AstNode* child : node->children())
            {
                if (child == nullptr)
                {
                    continue;
                }
                const std::size_t importsBefore = frame.sourceImports.size();
                if (child->kind() == ast::AstNodeKind::UsingNamespaceDirective && !child->text().empty())
                {
                    frame.sourceImports.push_back({currentNamespace, {}, child->text()});
                }
                else if (child->kind() == ast::AstNodeKind::UsingAliasDirective)
                {
                    if (!child->text().empty() && !child->auxiliaryText().empty())
                    {
                        frame.sourceImports.push_back({currentNamespace, child->text(), child->auxiliaryText()});
                    }
                    else
                    {
                        frame.sourceImports.push_back(sourceAliasImport(unit, *child, currentNamespace));
                    }
                }
                if (frame.sourceImports.size() != importsBefore)
                {
                    frame.sourceImports.back().importKind = static_cast<std::uint8_t>(child->integerValue());
                    frame.sourceImports.back().reexport = child->flag();
                }
            }
        }

        // The impl is serialized separately from its owner. Collect its own
        // constraint references in its lexical scope so publication can qualify
        // them just as it qualifies the owner's constraints.
        if (node->kind() == ast::AstNodeKind::ClassDeclaration && node->auxiliaryText() == "nsc-trait-impl" &&
            !node->genericParameters().empty())
        {
            const std::string ownerKey =
                std::string(unit.moduleName()) + "::" + qualifiedName(currentNamespace, node->text());
            const auto candidates = typesByModuleQualified_.find(ownerKey);
            if (candidates != typesByModuleQualified_.end())
            {
                for (TemplateState* candidate : candidates->second)
                {
                    const auto extensions = traitImplExtensions_.find(candidate->syntax);
                    if (extensions == traitImplExtensions_.end() ||
                        std::ranges::find(extensions->second, node) == extensions->second.end())
                    {
                        continue;
                    }
                    // Resolve all impl markers in their own lexical scope when
                    // this owner has a deferred conditional marker. Coherence
                    // compares these identities after dependency discovery.
                    const bool hasDeferred = std::ranges::any_of(
                        extensions->second,
                        [&](const ast::AstNode* extension)
                        {
                            return extension != nullptr && extension->isUnsafe() &&
                                   std::ranges::find(candidate->syntax->typeSyntaxes(), extension->typeSyntax()) ==
                                       candidate->syntax->typeSyntaxes().end();
                        });
                    if (hasDeferred)
                    {
                        collectTypeDependency(*candidate, unit, node->typeSyntax(), currentNamespace, currentScope);
                    }
                    for (const ast::GenericConstraintClause& clause : node->genericConstraints())
                    {
                        for (const ast::TypeSyntax* constraint : clause.typeConstraints)
                        {
                            collectTypeDependency(*candidate, unit, constraint, currentNamespace, currentScope);
                        }
                        collectTypeDependency(*candidate, unit, clause.equalityConstraint, currentNamespace,
                                              currentScope);
                    }
                    break;
                }
            }
        }

        if (TemplateState* root = stateForSyntax(node); root != nullptr)
        {
            root->record.declarationImports = currentScope.importedNamespaces.read();
            root->record.declarationAliases.assign(currentScope.aliases.read().begin(),
                                                   currentScope.aliases.read().end());
            std::ranges::sort(root->record.declarationAliases);
            root->record.sourceImports = frame.sourceImports;
            if (root->record.kind == GenericTemplateKind::Method)
            {
                root->declarationImports = currentScope.importedNamespaces.read();
                root->declarationAliases = currentScope.aliases.read();
            }
            const std::string templateOwner =
                root->record.kind == GenericTemplateKind::Method ? ownerName : appendOwner(ownerName, node->text());
            collectTemplateDependencies(*root, unit, node, currentNamespace, templateOwner, currentScope, node);
            continue;
        }

        const std::string childOwner =
            (node->kind() == ast::AstNodeKind::ClassDeclaration || node->kind() == ast::AstNodeKind::StructDeclaration)
                ? appendOwner(ownerName, node->text())
                : ownerName;
        // EN: The children are read in place: the frames below only record the pointers and nothing
        //     here edits the child list of `node`.
        // ES: Los hijos se leen en su lugar: los frames de abajo solo guardan los punteros y aquí
        //     nada modifica la lista de hijos de `node`.
        const std::vector<ast::AstNode*>& children = node->children();
        for (auto iterator = children.rbegin(); iterator != children.rend(); ++iterator)
        {
            stack.push_back(
                DependencyFrame{*iterator, currentNamespace, childOwner, currentScope, frame.sourceImports});
        }
    }
}

void ProjectGenericModel::collectTypeDependency(TemplateState& root, ProjectSyntaxUnit& unit,
                                                const ast::TypeSyntax* syntax, const std::string& namespaceName,
                                                const GenericLookupScope& scope)
{
    // NSC305-G05. Iterative traversal of the type-argument tree. The original recursed into
    // arguments first; because dependencies, unresolved dependencies and external references are
    // sorted and deduped later in build(), the visit order does not affect the final result, so a
    // plain stack suffices.
    std::vector<const ast::TypeSyntax*> stack;
    stack.push_back(syntax);
    while (!stack.empty())
    {
        const ast::TypeSyntax* current = stack.back();
        stack.pop_back();
        if (current == nullptr)
        {
            continue;
        }
        for (const ast::TypeSyntax* argument : current->typeArguments())
        {
            stack.push_back(argument);
        }
        // EN: LKF-366: `fn*(T) -> Box<T>` names Box in its result; the parameters are its type arguments
        //     already, the result and the error are not, so they are walked here.
        // ES: LKF-366: `fn*(T) -> Box<T>` nombra Box en su resultado; los parámetros ya son sus argumentos de
        //     tipo, el resultado y el error no, así que se recorren aquí.
        if (current->isFunction())
        {
            stack.push_back(current->functionReturnType());
            stack.push_back(current->functionErrorType());
            // EN: A function type is a structural surface: its parameters, result and error are walked; the
            //     surface itself (`$function`) has no template record for a reusable NSMETA closure.
            // ES: Un tipo funcion es una superficie estructural: se recorren sus parametros, resultado y error; la
            //     superficie (`$function`) no tiene registro de plantilla para un cierre NSMETA reutilizable.
            continue;
        }
        // packtype<Ts, index> is resolved by the generic cloner, not a nominal template.
        if (current->baseName() == "packtype" && current->typeArguments().size() == 2U)
        {
            continue;
        }
        // Future/Iterator/AsyncIterator, tuples, and portable SIMD are structural surfaces. Their
        // arguments may depend on nominal templates, but the surface itself has no template record
        // that a reusable NSMETA closure could or should include.
        if (isStructuralGenericSurface(current))
        {
            continue;
        }
        if (current->typeArguments().empty())
        {
            if (const DeclaredTypeIdentity* declaration =
                    resolveDeclaredTypeIdentity(current, unit.projectOrdinal(), namespaceName, scope);
                declaration != nullptr)
            {
                root.record.externalTypeReferences.push_back({current->range(), "type:" + declaration->identityKey});
            }
            continue;
        }

        TypeResolution resolution =
            resolveTypeTemplate(unit, namespaceName, current->baseName(), current->typeArguments().size(), scope);
        if (resolution.kind != TypeResolutionKind::Unique)
        {
            resolution = resolveTypeTemplate(unit, namespaceName, current->baseName(),
                                             std::numeric_limits<std::size_t>::max(), scope);
        }
        TemplateState* target = resolution.kind == TypeResolutionKind::Unique ? resolution.state : nullptr;
        if (target == nullptr)
        {
            root.record.unresolvedDependencies.push_back("generic type '" + current->baseName() + "<...>'");
            continue;
        }
        if (target->record.moduleName != root.record.moduleName)
        {
            root.record.externalTypeReferences.push_back({current->range(), "type:" + target->record.canonicalKey});
        }
        root.record.dependencies.push_back(target->record.canonicalKey);
    }
}

void ProjectGenericModel::collectCallDependency(TemplateState& root, ProjectSyntaxUnit& unit, const ast::AstNode* call,
                                                const std::string& namespaceName, const std::string& ownerName,
                                                const GenericLookupScope& scope)
{
    if (call == nullptr || call->kind() != ast::AstNodeKind::CallExpression || call->typeSyntaxes().empty())
    {
        return;
    }

    const ast::AstNode* callee = call->first();
    if (callee != nullptr && callee->kind() == ast::AstNodeKind::IdentifierExpression &&
        scope.genericLambdas.read().contains(callee->text()))
    {
        return;
    }
    const std::string methodName = methodCalleeName(call);
    if (callee != nullptr && callee->kind() == ast::AstNodeKind::MemberExpression && callee->first() != nullptr &&
        callee->first()->kind() == ast::AstNodeKind::IndexExpression && callee->first()->first() != nullptr &&
        callee->first()->first()->kind() == ast::AstNodeKind::ThisExpression && root.syntax != nullptr &&
        root.record.kind != GenericTemplateKind::Method &&
        ownerName == appendOwner(root.record.ownerName, root.record.name) && root.syntax->typeSyntaxes().empty())
    {
        std::vector<TemplateState*> returnOwners;
        bool unknown = false;
        bool complexGetter = false;
        std::size_t indexerCount = 0;
        for (const ast::AstNode* member : root.syntax->children())
        {
            if (member != nullptr && member->kind() == ast::AstNodeKind::IndexerDeclaration)
            {
                ++indexerCount;
                bool getterMatches = false;
                for (const ast::AstNode* accessor : member->children())
                {
                    if (accessor == nullptr || accessor->text() != "get_Item")
                    {
                        continue;
                    }
                    for (const ast::AstNode* parameter : accessor->children())
                    {
                        if (parameter != nullptr && parameter->kind() == ast::AstNodeKind::ParameterDeclaration &&
                            (parameter->isVariadic() || parameter->isReference() || parameter->first() != nullptr))
                        {
                            complexGetter = true;
                        }
                    }
                    if (valueParameterCount(accessor) == callee->first()->children().size())
                    {
                        getterMatches = true;
                    }
                }
                if (!getterMatches)
                {
                    continue;
                }
                if (member->typeSyntax() == nullptr || member->typeSyntax()->typeArguments().empty())
                {
                    unknown = true;
                    break;
                }
                const TypeResolution candidate =
                    resolveTypeTemplate(unit, namespaceName, member->typeSyntax()->baseName(),
                                        member->typeSyntax()->typeArguments().size(), scope);
                if (candidate.kind != TypeResolutionKind::Unique || candidate.state == nullptr ||
                    candidate.state->syntax == nullptr || !candidate.state->syntax->typeSyntaxes().empty())
                {
                    unknown = true;
                    break;
                }
                if (std::ranges::find(returnOwners, candidate.state) == returnOwners.end())
                {
                    returnOwners.push_back(candidate.state);
                }
            }
        }
        if (!unknown && !(indexerCount > 1U && complexGetter) && !returnOwners.empty())
        {
            const auto methods = methodsByName_.find(methodName);
            std::vector<std::string> dependencies;
            bool complete = true;
            for (const TemplateState* returnOwner : returnOwners)
            {
                bool found = false;
                if (methods != methodsByName_.end())
                {
                    for (const TemplateState* candidate : methods->second)
                    {
                        if (candidate != nullptr && candidate->parent == returnOwner->syntax &&
                            templateVisible(unit.projectOrdinal(), candidate->record) &&
                            genericArityAccepts(candidate->record, call->typeSyntaxes().size()) &&
                            valueParameterCount(candidate->syntax) == call->children().size())
                        {
                            dependencies.push_back(candidate->record.canonicalKey);
                            found = true;
                        }
                    }
                }
                if (!found)
                {
                    complete = false;
                    break;
                }
            }
            if (complete)
            {
                root.record.dependencies.insert(root.record.dependencies.end(), dependencies.begin(),
                                                dependencies.end());
                return;
            }
            if (returnOwners.size() == 1U)
            {
                if (!cppFunctionTemplateNames_.contains(methodName)) // X4: a C++ function template's call
                {
                    root.record.unresolvedDependencies.push_back("missing generic method '" + methodName + "<...>'");
                }
                return;
            }
        }
    }
    std::string requestedOwner = templateSourceSpelling(namespaceName, ownerName);
    if (callee != nullptr && callee->kind() == ast::AstNodeKind::MemberExpression)
    {
        const std::string written = receiverSourceSpelling(callee->first());
        if (!written.empty())
        {
            requestedOwner = written;
        }
    }

    QualifiedNameSiteContext siteContext = makeQualifiedNameSite(namespaceName, ownerName, scope);
    const QualifiedNameSite& site = siteContext.site;

    const std::size_t arity = call->typeSyntaxes().size();
    const std::size_t argumentCount = call->children().size();
    // NSC305-G03. Build the name ladder once; every arity/argument-count variation reuses it.
    const std::vector<QualifiedNameRung> ladder = qualifiedNameLadder(site, requestedOwner);
    const std::vector<TemplateState*> named =
        templatesNamedBy(unit, site, requestedOwner, methodName, arity, argumentCount, &ladder);
    const std::vector<TemplateState*> targets = collectMethodTemplatesFromNamed(named);
    if (!targets.empty())
    {
        for (const TemplateState* target : targets)
        {
            root.record.dependencies.push_back(target->record.canonicalKey);
        }
        return;
    }

    TemplateState* fallback =
        resolveMethodTemplate(unit, site, requestedOwner, methodName, arity, argumentCount, &named, &ladder);
    if (fallback == nullptr)
    {
        fallback = resolveMethodTemplate(unit, site, requestedOwner, methodName,
                                         std::numeric_limits<std::size_t>::max(), argumentCount, nullptr, &ladder);
    }
    if (fallback != nullptr)
    {
        root.record.dependencies.push_back(fallback->record.canonicalKey);
        return;
    }

    // X4: a call that names a C++ function template and no NativeSharp generic method is deduced where the body is
    //     instantiated. / Una llamada a una plantilla de funcion C++ se deduce donde se instancia el cuerpo.
    if (named.empty() && cppFunctionTemplateNames_.contains(methodName))
    {
        return;
    }
    root.record.unresolvedDependencies.push_back(
        std::string(named.size() > 1U ? "ambiguous generic method '" : "missing generic method '") + methodName +
        "<...>'");
}

void ProjectGenericModel::collectBodyDependencyImports(const ast::AstNode* node, GenericLookupScope& scope) const
{
    for (const ast::AstNode* child : node->children())
    {
        if (child == nullptr)
        {
            continue;
        }
        if (child->kind() == ast::AstNodeKind::UsingNamespaceDirective)
        {
            scope.importedNamespaces.write().push_back(child->text());
        }
        else if (child->kind() == ast::AstNodeKind::UsingAliasDirective && !child->auxiliaryText().empty())
        {
            scope.aliases.write()[child->text()] = child->auxiliaryText();
        }
    }
}

void ProjectGenericModel::collectTemplateDependencies(TemplateState& root, ProjectSyntaxUnit& unit, ast::AstNode* node,
                                                      std::string namespaceName, std::string ownerName,
                                                      GenericLookupScope scope, const ast::AstNode* rootSyntax)
{
    // NSC305-G05. Iterative pre-order traversal with an explicit stack; the per-node logic is
    // unchanged, only the recursion into first/second/third/children is removed.
    std::vector<BodyFrame> stack;
    stack.push_back(BodyFrame{node, std::move(namespaceName), std::move(ownerName), std::move(scope)});
    while (!stack.empty())
    {
        BodyFrame frame = std::move(stack.back());
        stack.pop_back();
        node = frame.node;
        namespaceName = std::move(frame.namespaceName);
        ownerName = std::move(frame.ownerName);
        scope = std::move(frame.scope);
        if (node == nullptr)
        {
            continue;
        }
        if (node != rootSyntax && stateForSyntax(node) != nullptr)
        {
            continue;
        }

        std::string currentNamespace = namespaceName;
        if (node->kind() == ast::AstNodeKind::NamespaceDeclaration)
        {
            currentNamespace = namespaceAppend(namespaceName, node->text());
        }

        GenericLookupScope currentScope = scope;
        collectBodyDependencyImports(node, currentScope);
        if (node->kind() == ast::AstNodeKind::LambdaExpression)
        {
            for (const ast::AstNode* child : node->children())
            {
                if (child != nullptr && child->kind() == ast::AstNodeKind::ParameterDeclaration)
                {
                    currentScope.genericLambdas.write().erase(child->text());
                }
            }
        }

        if (captureForeignReferenceCandidates_)
        {
            const auto capture = [&](const ast::TypeSyntax* typeSyntax)
            {
                root.record.foreignReferenceCandidates.push_back(
                    {node, typeSyntax, typeSyntax ? typeSyntax->baseName() : std::string{}, currentNamespace,
                     currentScope.importedNamespaces.read(), currentScope.aliases.read()});
            };
            const auto captureType = [&](const ast::TypeSyntax* typeSyntax)
            {
                std::vector<const ast::TypeSyntax*> pending;
                if (typeSyntax)
                {
                    pending.push_back(typeSyntax);
                }
                while (!pending.empty())
                {
                    const auto* current = pending.back();
                    pending.pop_back();
                    capture(current);
                    if (current->functionReturnType())
                    {
                        pending.push_back(current->functionReturnType());
                    }
                    if (current->functionErrorType())
                    {
                        pending.push_back(current->functionErrorType());
                    }
                    for (const auto* argument : current->typeArguments())
                    {
                        if (argument)
                        {
                            pending.push_back(argument);
                        }
                    }
                }
            };
            if (node->kind() == ast::AstNodeKind::CallExpression ||
                node->kind() == ast::AstNodeKind::IdentifierExpression ||
                node->kind() == ast::AstNodeKind::MemberExpression)
            {
                capture(nullptr);
            }
            captureType(node->typeSyntax());
            for (const auto* typeSyntax : node->typeSyntaxes())
            {
                captureType(typeSyntax);
            }
            for (const auto& clause : node->genericConstraints())
            {
                for (const auto* typeSyntax : clause.typeConstraints)
                {
                    captureType(typeSyntax);
                }
                captureType(clause.equalityConstraint);
                captureType(clause.substitutedArgument);
            }
        }

        collectTypeDependency(root, unit, node->typeSyntax(), currentNamespace, currentScope);
        for (const ast::TypeSyntax* syntax : node->typeSyntaxes())
        {
            collectTypeDependency(root, unit, syntax, currentNamespace, currentScope);
        }
        for (const ast::GenericConstraintClause& clause : node->genericConstraints())
        {
            for (const ast::TypeSyntax* constraint : clause.typeConstraints)
            {
                collectTypeDependency(root, unit, constraint, currentNamespace, currentScope);
            }
            collectTypeDependency(root, unit, clause.equalityConstraint, currentNamespace, currentScope);
            collectTypeDependency(root, unit, clause.substitutedArgument, currentNamespace, currentScope);
        }
        collectCallDependency(root, unit, node, currentNamespace, ownerName, currentScope);
        if (node->kind() == ast::AstNodeKind::MemberExpression && node->first() != nullptr)
        {
            const std::string written = receiverSourceSpelling(node->first());
            if (!written.empty())
            {
                const ast::TypeSyntax candidate(node->first()->range(), lexer::TokenKind::Identifier, written);
                const DeclaredTypeIdentity* declaration =
                    resolveDeclaredTypeIdentity(&candidate, unit.projectOrdinal(), currentNamespace, currentScope);
                // A value can shadow this spelling. Record only a potential dependency and leave the
                // expression untouched, so the ordinary binding rules decide its meaning later.
                if (declaration != nullptr && declaration->projectOrdinal == root.record.projectOrdinal)
                {
                    root.record.candidateReceiverTypeKeys.push_back("type:" + declaration->identityKey);
                }
            }
        }

        const std::string childOwner = node == rootSyntax ? ownerName
                                                          : ((node->kind() == ast::AstNodeKind::ClassDeclaration ||
                                                              node->kind() == ast::AstNodeKind::StructDeclaration)
                                                                 ? appendOwner(ownerName, node->text())
                                                                 : ownerName);
        // EN: The children are read in place: the frames below only record the pointers and nothing
        //     here edits the child list of `node`.
        // ES: Los hijos se leen en su lugar: los frames de abajo solo guardan los punteros y aquí
        //     nada modifica la lista de hijos de `node`.
        const std::vector<ast::AstNode*>& children = node->children();
        const bool hasLocalDeclaration = std::ranges::any_of(
            children,
            [](const ast::AstNode* child)
            {
                return child != nullptr && child->kind() == ast::AstNodeKind::VariableDeclarationStatement;
            });
        if (!hasLocalDeclaration)
        {
            for (auto iterator = children.rbegin(); iterator != children.rend(); ++iterator)
            {
                stack.push_back(BodyFrame{*iterator, currentNamespace, childOwner, currentScope});
            }
        }
        else
        {
            std::vector<GenericLookupScope> childScopes;
            childScopes.reserve(children.size());
            GenericLookupScope sequentialScope = currentScope;
            for (ast::AstNode* child : children)
            {
                childScopes.push_back(sequentialScope);
                if (child == nullptr || child->kind() != ast::AstNodeKind::VariableDeclarationStatement)
                {
                    continue;
                }
                auto& lambdas = sequentialScope.genericLambdas.write();
                lambdas.erase(child->text());
                ast::AstNode* initializer = child->first();
                if (initializer != nullptr && initializer->kind() == ast::AstNodeKind::LambdaExpression &&
                    !initializer->genericParameters().empty())
                {
                    lambdas.emplace(child->text(), GenericLookupScope::GenericLambda{initializer, child, nullptr});
                }
            }
            for (std::size_t index = children.size(); index > 0; --index)
            {
                stack.push_back(BodyFrame{children[index - 1U], currentNamespace, childOwner, childScopes[index - 1U]});
            }
        }
        if (node->third() != nullptr)
        {
            stack.push_back(BodyFrame{node->third(), currentNamespace, ownerName, currentScope});
        }
        if (node->second() != nullptr)
        {
            stack.push_back(BodyFrame{node->second(), currentNamespace, ownerName, currentScope});
        }
        if (node->first() != nullptr)
        {
            stack.push_back(BodyFrame{node->first(), currentNamespace, ownerName, currentScope});
        }
    }
}

bool ProjectGenericModel::templateVisible(std::size_t from, const GenericTemplateRecord& target) const noexcept
{
    // A materialization-only declaration remains usable while walking a clone owned by its
    // producer project. A different project may discover only the producer's public roots.
    return from == target.projectOrdinal || (target.accessibility == GenericTemplateAccessibility::Public &&
                                             projectVisible(from, target.projectOrdinal));
}
} // namespace nativesharp::frontend
