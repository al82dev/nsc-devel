#include "nativesharp/Frontend/ProjectNameLookup.h"
#include "nativesharp/Frontend/CppAliasEnumType.h"
#include "nativesharp/Frontend/CppAliasRecordType.h"
#include "nativesharp/Frontend/ProjectGenericModel.h"
#include "../Internal/LookupEnvironment.h"
#include "../Internal/ProjectNameLookupFrame.h"

#include "nativesharp/Frontend/QualifiedNameLadder.h"

#include "nativesharp/AST/AstNode.h"
#include "nativesharp/AST/AstNodeKind.h"
#include "nativesharp/Compilation/PartialTypeAggregator.h"
#include "nativesharp/Diagnostics/DiagnosticEngine.h"
#include "nativesharp/Diagnostics/DiagnosticId.h"
#include "nativesharp/Diagnostics/DiagnosticSeverity.h"
#include "nativesharp/Driver/CompilationWorkerPool.h"
#include "nativesharp/Language/GenericSemantics.h"
#include "nativesharp/Language/AbiSemantics.h"
#include "nativesharp/Lexer/TokenKind.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <deque>
#include <filesystem>
#include <functional>
#include <iterator>
#include <sstream>
#include <unordered_set>
#include <utility>

namespace nativesharp::frontend
{
// Open argument expressions are handled only after substitution. Avoid proving a name that
// could refer to a generic parameter, including a projection or a nested argument of one.
static bool dependsOnOpenGenericParameter(const ast::TypeSyntax* syntax, const std::vector<std::string>& parameters)
{
    if (syntax == nullptr || syntax->isFunction() || syntax->isTuple() || !syntax->modifiers().empty())
    {
        return true;
    }
    for (const std::string& parameter : parameters)
    {
        if (syntax->baseName() == parameter || syntax->baseName().starts_with(parameter + "."))
        {
            return true;
        }
    }
    for (const ast::TypeSyntax* argument : syntax->typeArguments())
    {
        if (dependsOnOpenGenericParameter(argument, parameters))
        {
            return true;
        }
    }
    return false;
}

void ProjectNameLookup::bindUnit(const ProjectSyntaxUnit& unit, diagnostics::DiagnosticEngine& diagnostics,
                                 UnitBindingIndex& index)
{
    const LookupEnvironment environment;
    bindScope(unit, unit.syntaxTree(), {}, environment, diagnostics, index);
}

void ProjectNameLookup::bindUsingNamespaceDirective(const ProjectSyntaxUnit& unit, const ast::AstNode* directive,
                                                    const std::vector<std::string>& namespaceSegments,
                                                    LookupEnvironment& environment,
                                                    diagnostics::DiagnosticEngine& diagnostics)
{
    const std::optional<std::string> resolved =
        resolveNamespaceTarget(unit.projectOrdinal(), namespaceSegments, directive->text());
    if (!resolved.has_value())
    {
        diagnostics.report(diagnostics::DiagnosticId::UnknownNamespace, diagnostics::DiagnosticSeverity::Error,
                           directive->range(), "unknown namespace '" + directive->text() + "'");
        return;
    }
    if (std::find(environment.importedNamespaces.begin(), environment.importedNamespaces.end(), *resolved) ==
        environment.importedNamespaces.end())
    {
        environment.importedNamespaces.push_back(*resolved);
    }
}

void ProjectNameLookup::bindUsingDirectives(const ProjectSyntaxUnit& unit, const ast::AstNode* scopeNode,
                                            const std::vector<std::string>& namespaceSegments,
                                            LookupEnvironment& environment, diagnostics::DiagnosticEngine& diagnostics)
{
    std::unordered_set<std::string> localAliases;
    for (const ast::AstNode* child : scopeNode->children())
    {
        if (child->kind() == ast::AstNodeKind::UsingNamespaceDirective)
        {
            bindUsingNamespaceDirective(unit, child, namespaceSegments, environment, diagnostics);
        }
        else if (child->kind() == ast::AstNodeKind::UsingAliasDirective)
        {
            bindUsingAliasDirective(unit, child, namespaceSegments, environment, localAliases, diagnostics);
        }
    }
}

bool ProjectNameLookup::bindGenericTemplateConstraints(const ProjectSyntaxUnit& unit, const ast::AstNode* node,
                                                       const std::vector<std::string>& namespaceSegments,
                                                       const LookupEnvironment& environment,
                                                       diagnostics::DiagnosticEngine& diagnostics,
                                                       UnitBindingIndex& index)
{
    if (node->genericParameters().empty())
    {
        return false;
    }
    // NSC-LIMIT-007, segunda vuelta. UNA PLANTILLA TAMBIEN RESUELVE SUS
    // CONSTRAINTS, aunque nadie la instancie.
    //
    // Este `return` existe porque el cuerpo de una plantilla habla de `T`,
    // que no es un tipo y no se puede resolver; la especializacion clonada
    // es la que se visita. Pero los tipos ESCRITOS EN UN `where` no son
    // eso: `where T : IComponente` nombra a `IComponente`, que existe con
    // independencia de que `T` llegue a cerrarse. Sin esta vuelta, una
    // plantilla nunca instanciada se llevaba sus errores de DECLARACION
    // --`where T : MiEnum`-- sin que los viera nadie, y la promesa del ID
    // quedaba a medias: el error existia solo si alguien usaba la
    // plantilla.
    //
    // Bind concrete names now; parameters are resolved after substitution.
    LookupEnvironment constraintEnvironment = environment.nestedScope();
    constraintEnvironment.openConstraintParameters = node->genericParameters();
    for (const ast::GenericConstraintClause& clause : node->genericConstraints())
    {
        for (const ast::TypeSyntax* constraint : clause.typeConstraints)
        {
            bindTypeSyntax(unit, constraint, namespaceSegments, constraintEnvironment, diagnostics, index);
        }
        if (clause.equalityConstraint == nullptr ||
            std::find(node->genericParameters().begin(), node->genericParameters().end(),
                      std::string(clause.equalityConstraint->baseName())) != node->genericParameters().end())
        {
            continue;
        }
        std::string constantType;
        std::string constantValue;
        if (!language::parseConstGenericArgumentMarker(clause.equalityConstraint->baseName(), constantType,
                                                       constantValue))
        {
            bindTypeSyntax(unit, clause.equalityConstraint, namespaceSegments, constraintEnvironment, diagnostics,
                           index);
        }
    }
    return true;
}

void ProjectNameLookup::bindSpecialNodeTypeReferences(const ProjectSyntaxUnit& unit, const ast::AstNode* node,
                                                      const std::vector<std::string>& namespaceSegments,
                                                      const LookupEnvironment& environment,
                                                      diagnostics::DiagnosticEngine& diagnostics,
                                                      UnitBindingIndex& index)
{
    if (node->kind() == ast::AstNodeKind::MemberExpression)
    {
        bindExpressionTypeReceiver(unit, node->first(), namespaceSegments, environment, index);
        return;
    }
    if (node->kind() != ast::AstNodeKind::NameOfExpression)
    {
        return;
    }
    const ast::AstNode* target = node->first();
    while (target != nullptr &&
           (target->kind() == ast::AstNodeKind::CallExpression || target->kind() == ast::AstNodeKind::IndexExpression))
    {
        target = target->first();
    }
    if (node->typeSyntax() != nullptr && node->typeSyntax()->typeArguments().empty())
    {
        bindTypeSyntax(unit, node->typeSyntax(), namespaceSegments, environment, diagnostics, index);
        return;
    }
    bindExpressionTypeReceiver(unit, target, namespaceSegments, environment, index);
    if (node->typeSyntax() == nullptr)
    {
        return;
    }
    for (const ast::TypeSyntax* argument : node->typeSyntax()->typeArguments())
    {
        bindTypeSyntax(unit, argument, namespaceSegments, environment, diagnostics, index);
    }
}

void ProjectNameLookup::bindConstraintTypeReferences(const ProjectSyntaxUnit& unit, const ast::AstNode* node,
                                                     const std::vector<std::string>& namespaceSegments,
                                                     const LookupEnvironment& environment,
                                                     diagnostics::DiagnosticEngine& diagnostics,
                                                     UnitBindingIndex& index)
{
    // NSC-LIMIT-007. Los tipos escritos en un `where` son referencias de tipo
    // como cualquier otra y se resuelven por el mismo camino: con el mismo
    // alcance, los mismos `using` y los mismos alias. Sin esta vuelta quedaban
    // sin resolver y la validacion de constraints solo veia
    // `unresolved:IComponente` -- que la habria obligado a llevar su propia
    // resolucion de nombres, o sea una segunda copia de la unica cosa que este
    // fichero hace.
    for (const ast::GenericConstraintClause& clause : node->genericConstraints())
    {
        for (const ast::TypeSyntax* constraint : clause.typeConstraints)
        {
            bindTypeSyntax(unit, constraint, namespaceSegments, environment, diagnostics, index);
        }
        if (clause.equalityConstraint != nullptr)
        {
            std::string constantType;
            std::string constantValue;
            if (!language::parseConstGenericArgumentMarker(clause.equalityConstraint->baseName(), constantType,
                                                           constantValue))
            {
                bindTypeSyntax(unit, clause.equalityConstraint, namespaceSegments, environment, diagnostics, index);
            }
        }
        std::string substitutedConstantType;
        std::string substitutedConstantValue;
        if (clause.substitutedArgument != nullptr &&
            !language::parseConstGenericArgumentMarker(clause.substitutedArgument->baseName(), substitutedConstantType,
                                                       substitutedConstantValue))
        {
            bindTypeSyntax(unit, clause.substitutedArgument, namespaceSegments, environment, diagnostics, index);
        }
    }
}

void ProjectNameLookup::bindNode(const ProjectSyntaxUnit& unit, const ast::AstNode* node,
                                 const std::vector<std::string>& namespaceSegments,
                                 const LookupEnvironment& environment, diagnostics::DiagnosticEngine& diagnostics,
                                 UnitBindingIndex& index)
{

    std::deque<LookupEnvironment> scopedEnvironments;
    std::vector<Frame> frames;
    frames.push_back(Frame{node, &environment, Stage::Enter});
    while (!frames.empty())
    {
        const Frame frame = frames.back();
        frames.pop_back();
        node = frame.node;
        if (node == nullptr || frame.environment == nullptr)
        {
            continue;
        }
        const LookupEnvironment* activeEnvironment = frame.environment;

        if (frame.stage == Stage::Enter)
        {
            if (genericArgumentPrepass_ && genericModel_ != nullptr &&
                genericModel_->specializationForSyntax(node) != nullptr)
            {
                continue;
            }
            if (!genericArgumentPrepass_ &&
                bindGenericTemplateConstraints(unit, node, namespaceSegments, *activeEnvironment, diagnostics, index))
            {
                continue;
            }

            if (bindNamespaceDeclaration(unit, node, namespaceSegments, *activeEnvironment, diagnostics, index))
            {
                continue;
            }

            // NSC-LIMIT-009. Entrar en un tipo AMPLIA el alcance: dentro de `Outer`,
            // `Item` se busca primero como `Outer.Item`, y un anidado `private` de
            // `Outer` se ve. El entorno se copia solo cuando de verdad se entra en un
            // tipo; en cualquier otro nodo se sigue usando el heredado, que es la
            // referencia que llega, sin copias por nodo del arbol.
            const std::optional<std::size_t> ordinal = enclosingTypeOrdinal(node);
            if (ordinal.has_value())
            {
                scopedEnvironments.push_back(activeEnvironment->nestedScope());
                scopedEnvironments.back().enclosingTypeOrdinals.push_back(*ordinal);
                // IB1: the bases the type declares, for the lookup of their nested types in the regular pass.
                if (genericArgumentPrepass_)
                {
                    for (const ast::TypeSyntax* base : node->typeSyntaxes())
                    {
                        if (base == nullptr)
                        {
                            continue;
                        }
                        diagnostics::DiagnosticEngine baseDiagnostics(diagnostics.errorLimit());
                        UnitBindingIndex baseIndex;
                        bindTypeSyntax(unit, base, namespaceSegments, *activeEnvironment, baseDiagnostics, baseIndex);
                        if (baseDiagnostics.hasErrors())
                        {
                            continue;
                        }
                        if (const auto found = baseIndex.bindingBySyntax.find(base);
                            found != baseIndex.bindingBySyntax.end() &&
                            baseIndex.bindings[found->second].targetTypeOrdinal)
                        {
                            index.declaredBases.emplace_back(*ordinal,
                                                             *baseIndex.bindings[found->second].targetTypeOrdinal);
                        }
                    }
                }
                for (const ast::AstNode* child : node->children())
                {
                    if (child != nullptr && child->kind() == ast::AstNodeKind::FieldDeclaration &&
                        !child->text().empty())
                    {
                        scopedEnvironments.back().localValueNames.insert(child->text());
                    }
                }
                activeEnvironment = &scopedEnvironments.back();
            }
            if (!genericArgumentPrepass_ &&
                (node->kind() == ast::AstNodeKind::MethodDeclaration ||
                 node->kind() == ast::AstNodeKind::ConstructorDeclaration ||
                 node->kind() == ast::AstNodeKind::FunctionDeclaration ||
                 node->kind() == ast::AstNodeKind::BlockStatement || node->kind() == ast::AstNodeKind::ForStatement ||
                 node->kind() == ast::AstNodeKind::ForeachStatement || node->kind() == ast::AstNodeKind::CatchClause))
            {
                scopedEnvironments.push_back(activeEnvironment->nestedScope());
                if ((node->kind() == ast::AstNodeKind::ForeachStatement ||
                     node->kind() == ast::AstNodeKind::CatchClause) &&
                    !node->text().empty())
                {
                    scopedEnvironments.back().localValueNames.insert(node->text());
                }
                activeEnvironment = &scopedEnvironments.back();
            }
            if (genericArgumentPrepass_ && !node->genericParameters().empty())
            {
                scopedEnvironments.push_back(activeEnvironment->nestedScope());
                auto& parameters = scopedEnvironments.back().openConstraintParameters;
                parameters.insert(parameters.end(), node->genericParameters().begin(), node->genericParameters().end());
                activeEnvironment = &scopedEnvironments.back();
            }
            const LookupEnvironment& scope = *activeEnvironment;
            if (genericArgumentPrepass_)
            {
                // Inference can originate at an authored local or parameter type rather than
                // at an explicit type argument. Capture only successful lexical bindings here;
                // the regular pass remains responsible for diagnostics.
                // A field type or a `new` expression also writes generic arguments that are
                // substituted into a specialization (`PtrVector<SavedGPKart, ...> m_karts`), and
                // a nested type among them is visible only from this lexical scope.
                if ((node->kind() == ast::AstNodeKind::VariableDeclarationStatement ||
                     node->kind() == ast::AstNodeKind::ParameterDeclaration ||
                     node->kind() == ast::AstNodeKind::FieldDeclaration ||
                     node->kind() == ast::AstNodeKind::ObjectCreationExpression) &&
                    node->typeSyntax() != nullptr &&
                    !dependsOnOpenGenericParameter(node->typeSyntax(), scope.openConstraintParameters))
                {
                    diagnostics::DiagnosticEngine localDiagnostics(diagnostics.errorLimit());
                    UnitBindingIndex localIndex;
                    bindTypeSyntax(unit, node->typeSyntax(), namespaceSegments, scope, localDiagnostics, localIndex);
                    if (!localDiagnostics.hasErrors())
                    {
                        for (TypeNameBinding& binding : localIndex.bindings)
                        {
                            if (binding.syntax == nullptr || index.bindingBySyntax.contains(binding.syntax))
                            {
                                continue;
                            }
                            index.bindingBySyntax.emplace(binding.syntax, index.bindings.size());
                            index.bindings.push_back(std::move(binding));
                        }
                    }
                }
                if (node->kind() == ast::AstNodeKind::CallExpression && genericModel_ != nullptr &&
                    genericModel_->genericCallCloneSource(node) == nullptr &&
                    !genericModel_->genericCallArgumentsWereInferred(node))
                {
                    for (const ast::TypeSyntax* argument : genericModel_->rewrittenCallTypeArguments(node))
                    {
                        bindTypeSyntax(unit, argument, namespaceSegments, scope, diagnostics, index);
                    }
                    // Original open templates are not themselves checked eagerly: retain only
                    // positively resolved concrete arguments, without emitting diagnostics until
                    // an instantiated call is actually analyzed.
                    if (!scope.openConstraintParameters.empty())
                    {
                        for (const ast::TypeSyntax* argument : node->typeSyntaxes())
                        {
                            if (dependsOnOpenGenericParameter(argument, scope.openConstraintParameters))
                            {
                                continue;
                            }
                            diagnostics::DiagnosticEngine localDiagnostics(diagnostics.errorLimit());
                            UnitBindingIndex localIndex;
                            bindTypeSyntax(unit, argument, namespaceSegments, scope, localDiagnostics, localIndex);
                            if (localDiagnostics.hasErrors())
                            {
                                continue;
                            }
                            for (TypeNameBinding& binding : localIndex.bindings)
                            {
                                if (binding.syntax == nullptr || index.bindingBySyntax.contains(binding.syntax))
                                {
                                    continue;
                                }
                                index.bindingBySyntax.emplace(binding.syntax, index.bindings.size());
                                index.bindings.push_back(std::move(binding));
                            }
                        }
                    }
                }
                const auto children = node->children();
                for (auto iterator = children.rbegin(); iterator != children.rend(); ++iterator)
                {
                    frames.push_back(Frame{*iterator, activeEnvironment, Stage::Enter});
                }
                frames.push_back(Frame{node->third(), activeEnvironment, Stage::Enter});
                frames.push_back(Frame{node->second(), activeEnvironment, Stage::Enter});
                frames.push_back(Frame{node->first(), activeEnvironment, Stage::Enter});
                continue;
            }
            bindSpecialNodeTypeReferences(unit, node, namespaceSegments, scope, diagnostics, index);

            if (node->typeSyntax() != nullptr && node->kind() != ast::AstNodeKind::NameOfExpression)
            {
                if (node->kind() == ast::AstNodeKind::CastExpression)
                {
                    LookupEnvironment castScope = scope.nestedScope();
                    castScope.inCastType = true;
                    bindTypeSyntax(unit, node->typeSyntax(), namespaceSegments, castScope, diagnostics, index);
                }
                else
                {
                    bindTypeSyntax(unit, node->typeSyntax(), namespaceSegments, scope, diagnostics, index);
                }
                if ((node->kind() == ast::AstNodeKind::ParameterDeclaration ||
                     node->kind() == ast::AstNodeKind::VariableDeclarationStatement) &&
                    !node->text().empty() && activeEnvironment != &environment)
                {
                    const_cast<LookupEnvironment*>(activeEnvironment)->localValueNames.insert(node->text());
                }
                std::vector<const ast::AstNode*> arrayCounts;
                for (const ast::TypeModifierSyntax& modifier : node->typeSyntax()->modifiers())
                {
                    if (modifier.arrayCount != nullptr)
                    {
                        arrayCounts.push_back(modifier.arrayCount);
                    }
                }
                if (!arrayCounts.empty())
                {
                    frames.push_back(Frame{node, activeEnvironment, Stage::AfterArrayCounts});
                    for (auto iterator = arrayCounts.rbegin(); iterator != arrayCounts.rend(); ++iterator)
                    {
                        frames.push_back(Frame{*iterator, activeEnvironment, Stage::Enter});
                    }
                    continue;
                }
            }
        }

        const LookupEnvironment& scope = *activeEnvironment;
        if (node->throwsTypeSyntax() != nullptr)
        {
            bindTypeSyntax(unit, node->throwsTypeSyntax(), namespaceSegments, scope, diagnostics, index);
        }
        for (const ast::TypeSyntax* syntax : node->typeSyntaxes())
        {
            bindTypeSyntax(unit, syntax, namespaceSegments, scope, diagnostics, index);
        }
        bindConstraintTypeReferences(unit, node, namespaceSegments, scope, diagnostics, index);

        const std::span<ast::AstNode* const> children = node->children();
        for (auto iterator = children.rbegin(); iterator != children.rend(); ++iterator)
        {
            frames.push_back(Frame{*iterator, activeEnvironment, Stage::Enter});
        }
        frames.push_back(Frame{node->third(), activeEnvironment, Stage::Enter});
        frames.push_back(Frame{node->second(), activeEnvironment, Stage::Enter});
        frames.push_back(Frame{node->first(), activeEnvironment, Stage::Enter});
    }
}

void ProjectNameLookup::copyFunctionTypeAlias(ast::TypeSyntax& destination, const ast::TypeSyntax& source)
{
    destination.setFunction();
    destination.setFunctionCarrier(source.functionCarrier());
    destination.setFunctionCallingConvention(source.functionCallingConvention());
    destination.setFunctionReturnType(source.functionReturnType());
    destination.setFunctionErrorType(source.functionErrorType());
    destination.setFunctionVariadic(source.functionIsVariadic());
    destination.setFunctionUnsafe(source.functionIsUnsafe());
    destination.setFunctionNoHeap(source.functionIsNoHeap());
    destination.setFunctionAsync(source.functionIsAsync());
    destination.setFunctionNullable(source.functionIsNullable());
    destination.setFunctionLifetimeName(source.functionLifetimeName());
    destination.clearTypeArguments();
    for (ast::TypeSyntax* parameter : source.typeArguments())
    {
        destination.addTypeArgument(parameter);
    }
}

void ProjectNameLookup::expandTypeAlias(const ast::TypeSyntax* syntax, const LookupEnvironment& environment,
                                        diagnostics::DiagnosticEngine& diagnostics)
{
    // C3 "FFI aliases": expand a type alias INTO this node before anything else looks at it.
    // After this, the AST says what the alias said -- `DWORD` has literally become `uint`,
    // `HANDLE` has become `void*` -- so canonical type keys, object layout, the C ABI rules, HIR
    // and the backend never learn that aliases exist. That is exactly what a typedef means: an
    // alias is not a distinct type, it is another spelling.
    //
    // Chaining falls out of the loop (`using LPDWORD = PDWORD;` where `PDWORD = uint*`), and the
    // loop is bounded so a cycle (`using A = B; using B = A;`) is reported instead of hanging.
    // Modifiers written at the USE site stay outermost: `PDWORD*` is `uint**`, never `uint*`.
    ast::TypeSyntax* mutableSyntax = const_cast<ast::TypeSyntax*>(syntax);
    constexpr int kMaxAliasDepth = 64;
    int depth = 0;
    while (!mutableSyntax->isFunction() && !lexer::isBuiltinTypeKeyword(mutableSyntax->baseTokenKind()) &&
           mutableSyntax->typeArguments().empty())
    {
        const auto alias = environment.typeAliases.find(mutableSyntax->baseName());
        if (alias == environment.typeAliases.end() || alias->second == nullptr)
        {
            break;
        }
        if (++depth > kMaxAliasDepth)
        {
            diagnostics.report(diagnostics::DiagnosticId::InvalidUsingTarget, diagnostics::DiagnosticSeverity::Error,
                               mutableSyntax->range(),
                               "using alias '" + mutableSyntax->baseName() + "' expands cyclically");
            break;
        }
        const ast::TypeSyntax* target = alias->second;
        if (target == mutableSyntax)
        {
            break;
        }
        mutableSyntax->setBaseTokenKind(target->baseTokenKind());
        mutableSyntax->setBaseName(target->baseName());
        if (target->isFunction())
        {
            copyFunctionTypeAlias(*mutableSyntax, *target);
        }
        mutableSyntax->setDynamicTrait(mutableSyntax->isDynamicTrait() || target->isDynamicTrait());
        mutableSyntax->setOpaqueResult(mutableSyntax->isOpaqueResult() || target->isOpaqueResult());
        if (mutableSyntax->opaqueResultTraitName().empty())
        {
            mutableSyntax->setOpaqueResultTraitName(target->opaqueResultTraitName());
        }
        mutableSyntax->prependModifiers(target->modifiers());
    }
}

void ProjectNameLookup::bindChildTypeSyntaxes(const ProjectSyntaxUnit& unit, const ast::TypeSyntax* syntax,
                                              const std::vector<std::string>& namespaceSegments,
                                              const LookupEnvironment& environment,
                                              diagnostics::DiagnosticEngine& diagnostics, UnitBindingIndex& index)
{
    for (const ast::TypeSyntax* argument : syntax->typeArguments())
    {
        bindTypeSyntax(unit, argument, namespaceSegments, environment, diagnostics, index);
    }
    // A specialized generic type (`PtrVector<SavedGPKart, ...>` rewritten to its specialization)
    // no longer lists its written arguments. The prepass still binds them here, in the lexical
    // scope where they were written, so that their clones inside the specialization resolve to
    // the same type: a nested type of an enclosing class is only visible from this scope.
    if (genericArgumentPrepass_ && genericModel_ != nullptr)
    {
        for (const ast::TypeSyntax* argument : genericModel_->rewrittenTypeArguments(syntax))
        {
            bindTypeSyntax(unit, argument, namespaceSegments, environment, diagnostics, index);
        }
    }
    // EN: LKF-388: a tuple element has no ownership contract, so `(owned P, int)` dropped `owned`
    //     silently and the object was never destroyed.
    // ES: LKF-388: un elemento de tupla no tiene contrato de propiedad, así que `(owned P, int)`
    //     descartaba `owned` en silencio y el objeto nunca se destruía.
    if (syntax->isTuple())
    {
        for (const ast::TypeSyntax* argument : syntax->typeArguments())
        {
            if (argument != nullptr && argument->ownershipQualifier() == ast::OwnershipQualifierSyntaxKind::Owned)
            {
                diagnostics.report(diagnostics::DiagnosticId::InvalidType, diagnostics::DiagnosticSeverity::Error,
                                   argument->range(),
                                   "a tuple element cannot be owned: a tuple does not destroy the objects its elements "
                                   "refer to; declare a struct with an owned field instead");
            }
        }
    }
    if (!syntax->isFunction())
    {
        return;
    }
    // EN: LKF-286: a function type has no ownership contract; `owned` on a parameter or the result
    //     used to be dropped silently, so the written contract was not the one applied.
    // ES: LKF-286: un tipo función no tiene contrato de propiedad; `owned` en un parámetro o en el
    //     resultado se descartaba en silencio, así que el contrato escrito no era el aplicado.
    for (const ast::TypeSyntax* argument : syntax->typeArguments())
    {
        if (argument == nullptr || argument->ownershipQualifier() != ast::OwnershipQualifierSyntaxKind::Owned)
        {
            continue;
        }
        diagnostics.report(
            diagnostics::DiagnosticId::InvalidType, diagnostics::DiagnosticSeverity::Error, argument->range(),
            "a function type parameter cannot be owned: a function type lends every parameter; declare a "
            "delegate with an owned parameter instead");
    }
    if (syntax->functionReturnType() != nullptr &&
        syntax->functionReturnType()->ownershipQualifier() == ast::OwnershipQualifierSyntaxKind::Owned)
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidType, diagnostics::DiagnosticSeverity::Error,
                           syntax->functionReturnType()->range(),
                           "a function type cannot return an owner; declare a delegate with an owned return instead");
    }
    bindTypeSyntax(unit, syntax->functionReturnType(), namespaceSegments, environment, diagnostics, index);
    bindTypeSyntax(unit, syntax->functionErrorType(), namespaceSegments, environment, diagnostics, index);
}

// NSC-LIMIT-007/009. La escritura COMPLETA de cada tipo contenedor del sitio, de fuera adentro.
// Es la mitad textual de `enclosingTypeOrdinals`, y existe para poder darsela a
// `qualifiedNameLadder` -- que no conoce ordinales a proposito: la fase generica, que usa la misma
// escala, no tiene modelo de nombres del que sacarlos.
std::vector<std::string> ProjectNameLookup::enclosingTypeSpellings(const LookupEnvironment& environment) const
{
    std::vector<std::string> spellings;
    spellings.reserve(environment.enclosingTypeOrdinals.size());
    const auto spell = [&](std::size_t ordinal)
    {
        const compilation::TypeIdentity& identity = namedTypes_[ordinal].identity;
        std::string candidate;
        for (const std::string& segment : identity.namespaceSegments())
        {
            if (!candidate.empty())
            {
                candidate.push_back('.');
            }
            candidate += segment;
        }
        for (const compilation::TypeNameSegment& segment : identity.containingTypes())
        {
            if (!candidate.empty())
            {
                candidate.push_back('.');
            }
            candidate += segment.name;
        }
        if (!candidate.empty())
        {
            candidate.push_back('.');
        }
        candidate += identity.name();
        return candidate;
    };
    for (const std::size_t enclosing : environment.enclosingTypeOrdinals)
    {
        if (enclosing >= namedTypes_.size())
        {
            continue;
        }
        // IB1: the base chain of the enclosing type, searched right after the type itself (the ladder reads this
        //     list from the end): the direct base last, its own base before it.
        std::vector<std::size_t> bases;
        std::unordered_set<std::size_t> seen{enclosing};
        for (std::size_t current = enclosing;;)
        {
            const auto declared = declaredBaseOrdinals_.find(current);
            if (declared == declaredBaseOrdinals_.end())
            {
                break;
            }
            std::optional<std::size_t> next;
            for (const std::size_t base : declared->second)
            {
                if (base < namedTypes_.size() && namedTypes_[base].kind == NamedTypeDeclarationKind::Class &&
                    seen.insert(base).second)
                {
                    next = base;
                    break;
                }
            }
            if (!next)
            {
                break;
            }
            bases.push_back(*next);
            current = *next;
        }
        for (auto base = bases.rbegin(); base != bases.rend(); ++base)
        {
            spellings.push_back(spell(*base));
        }
        spellings.push_back(spell(enclosing));
    }
    return spellings;
}

std::vector<std::size_t> ProjectNameLookup::resolveExpressionTypeCandidates(
    std::size_t projectOrdinal, const std::vector<std::string>& namespaceSegments, const LookupEnvironment& environment,
    const std::string& writtenName) const
{
    if (writtenName.find('.') == std::string::npos)
    {
        const auto alias = environment.typeAliases.find(writtenName);
        if (alias != environment.typeAliases.end() && alias->second != nullptr)
        {
            const ast::TypeSyntax* target = alias->second;
            std::unordered_set<std::string> visitedAliases;
            visitedAliases.insert(writtenName);
            while (target != nullptr && !lexer::isBuiltinTypeKeyword(target->baseTokenKind()) &&
                   target->typeArguments().empty() && target->modifiers().empty())
            {
                const std::string& targetName = target->baseName();
                if (!visitedAliases.insert(targetName).second)
                {
                    return {};
                }

                const auto chainedAlias = environment.typeAliases.find(targetName);
                if (chainedAlias == environment.typeAliases.end())
                {
                    return resolveTypeCandidates(projectOrdinal, namespaceSegments, environment, targetName);
                }
                target = chainedAlias->second;
            }
            return {};
        }
    }
    std::vector<std::size_t> candidates =
        resolveTypeCandidates(projectOrdinal, namespaceSegments, environment, writtenName);
    if (!candidates.empty() || writtenName.find('.') == std::string::npos || cppAliasesByDottedName_.empty() ||
        projectOrdinal >= modules_.size())
    {
        return candidates;
    }

    // EN: T19-005. A qualified receiver such as `A.E` in `A.E.b` may name an imported C/C++ type alias (the
    //     inventory adds `A::E` for `namespace A = B;`). Type positions expand it in expandCppTypeAlias; here the
    //     receiver binds to the enum or record that alias names, with the same identity rules (owner or visible
    //     project, no anonymous namespace, MSVC target, compatible USR, unique imported declaration). Any
    //     disagreement leaves the receiver unbound, so the existing diagnostic remains.
    // ES: T19-005. Un receptor calificado como `A.E` en `A.E.b` puede nombrar un alias de tipo C/C++ importado (el
    //     inventario agrega `A::E` para `namespace A = B;`). Las posiciones de tipo lo expanden en
    //     expandCppTypeAlias; aqui el receptor se liga al enum o record que nombra el alias, con las mismas reglas
    //     de identidad (proyecto duenio o visible, sin namespace anonimo, destino MSVC, USR compatible, declaracion
    //     importada unica). Cualquier discrepancia deja el receptor sin ligar y se conserva el diagnostico actual.
    const auto compatibleUsr = [](const auto& left, const auto& right)
    {
        return !left || !right || left == right;
    };
    const auto aliasTarget = [&](const CppImportedTypeAlias& alias) -> std::optional<std::size_t>
    {
        if (alias.targetTriple != "x86_64-pc-windows-msvc")
        {
            return std::nullopt;
        }
        const auto record = cppAliasRecordType(alias.declaration.underlyingType);
        const auto enumeration = cppAliasEnumType(alias.declaration.underlyingType);
        const bool plainRecord = record && record->pointerDepth == 0 && !record->pointeeConst;
        const bool plainEnum = enumeration && enumeration->pointerDepth == 0 && !enumeration->pointeeConst;
        if (!plainEnum && !plainRecord)
        {
            return std::nullopt;
        }
        const std::string& targetFqn = plainEnum ? enumeration->name : record->canonicalName;
        const CppImportedTypeDeclaration* target = nullptr;
        if (const auto byFqn = cppImportedTypesByFqn_.find(targetFqn); byFqn != cppImportedTypesByFqn_.end())
        {
            for (const std::size_t idx : byFqn->second)
            {
                const auto& imported = cppImportedTypes_[idx];
                if (imported.projectOrdinal != alias.projectOrdinal)
                {
                    continue;
                }
                const bool matches = plainEnum ? imported.enumBase &&
                                                     compatibleUsr(enumeration->clangUsr, imported.clangUsr) &&
                                                     imported.enumBase->token == enumeration->base.token
                                               : compatibleUsr(record->clangUsr, imported.clangUsr);
                if (!matches)
                {
                    continue;
                }
                if (target != nullptr)
                {
                    return std::nullopt;
                }
                target = &imported;
            }
        }
        if (target == nullptr)
        {
            return std::nullopt;
        }
        const auto ordinals =
            findExactTypeCandidates(alias.projectOrdinal, target->identity.fullyQualifiedName(), true);
        if (ordinals.size() != 1)
        {
            return std::nullopt;
        }
        if (alias.projectOrdinal != projectOrdinal && !typeIsVisibleTo(projectOrdinal, ordinals.front()))
        {
            return std::nullopt;
        }
        return ordinals.front();
    };
    QualifiedNameSite site;
    site.namespaceSegments = namespaceSegments;
    // EN: The site keeps a span: the spellings live in a local for the lookup, not in a temporary.
    // ES: El sitio guarda un span: las ortografias viven en una local durante la busqueda, no en un temporal.
    const auto enclosingTypes = enclosingTypeSpellings(environment);
    site.enclosingTypeNames = enclosingTypes;
    site.importedNamespaces = environment.importedNamespaces;
    site.aliases = &environment.aliases;
    for (const auto& rung : qualifiedNameLadder(site, writtenName))
    {
        std::optional<std::size_t> selected;
        bool matched = false;
        for (const auto& spelling : rung.spellings)
        {
            if (!findExactTypeCandidates(projectOrdinal, spelling, false).empty())
            {
                return {};
            }
            const auto bucket = cppAliasesByDottedName_.find(spelling);
            if (bucket == cppAliasesByDottedName_.end())
            {
                continue;
            }
            for (const std::size_t aliasIndex : bucket->second)
            {
                const auto& alias = cppImportedTypeAliases_[aliasIndex];
                if (alias.declaration.insideAnonymousNamespace ||
                    (alias.projectOrdinal != projectOrdinal && !isProjectVisible(projectOrdinal, alias.projectOrdinal)))
                {
                    continue;
                }
                matched = true;
                const std::optional<std::size_t> target = aliasTarget(alias);
                if (!target || (selected && *selected != *target))
                {
                    return {};
                }
                selected = target;
            }
        }
        if (matched)
        {
            return {*selected};
        }
    }
    return {};
}

} // namespace nativesharp::frontend
