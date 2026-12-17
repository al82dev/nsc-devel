#include "nativesharp/Frontend/CppImportedEnumNumeric.h"
#include "nativesharp/Frontend/ProjectMethodBodyModel.h"
#include "Support/FnOnceCreationCandidateStorage.h"
#include "nativesharp/Frontend/ClassLocalScalarField.h"
#include "MethodBodyInternals.h"
#include "Internal/BlockFrame.h"
#include "Internal/IfStage.h"
#include "Internal/IfFrame.h"
#include "Internal/LoopStage.h"
#include "Internal/LoopFrame.h"
#include "Internal/ForStage.h"
#include "Internal/ForFrame.h"
#include "Internal/ForeachStage.h"
#include "Internal/ForeachFrame.h"
#include "Internal/UsingStage.h"
#include "Internal/UsingFrame.h"
#include "Internal/SwitchStage.h"
#include "Internal/SwitchFrame.h"
#include "Internal/TryStage.h"
#include "Internal/TryFrame.h"
#include "Internal/PatternWork.h"

#include "nativesharp/Diagnostics/DiagnosticEngine.h"
#include "nativesharp/Diagnostics/DiagnosticId.h"
#include "nativesharp/Diagnostics/DiagnosticSeverity.h"
#include "nativesharp/Frontend/EnumUnderlyingType.h"
#include "nativesharp/Frontend/IntegerLiteralTyping.h"
#include "nativesharp/Frontend/ReadonlyReferenceReturn.h"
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
#include <variant>
#include <vector>

namespace nativesharp::frontend
{
using lexer::TokenKind;
using method_body_detail::pointerContract;

namespace
{
constexpr std::uint8_t kLocalMoved = 1U << 0U;
constexpr std::uint8_t kLocalMaybeMoved = 1U << 1U;
constexpr std::uint8_t kParameterMoved = 1U << 0U;
constexpr std::uint8_t kParameterMaybeMoved = 1U << 1U;

std::optional<std::size_t> snapshotLocalIndex(const OwnershipFlowSnapshot& snapshot,
                                              std::size_t globalLocalOrdinal) noexcept
{
    if (globalLocalOrdinal < snapshot.localBaseOrdinal || globalLocalOrdinal >= snapshot.localCount)
    {
        return std::nullopt;
    }
    const std::size_t index = globalLocalOrdinal - snapshot.localBaseOrdinal;
    return index < snapshot.localFlags.size() ? std::optional<std::size_t>(index) : std::nullopt;
}

bool snapshotLocalHasAnyFlag(const OwnershipFlowSnapshot& snapshot, std::size_t localOrdinal,
                             std::uint8_t flags) noexcept
{
    const std::optional<std::size_t> index = snapshotLocalIndex(snapshot, localOrdinal);
    return index.has_value() && (snapshot.localFlags[*index] & flags) != 0U;
}

bool snapshotParameterHasAnyFlag(const OwnershipFlowSnapshot& snapshot, std::size_t parameterOrdinal,
                                 std::uint8_t flags) noexcept
{
    return parameterOrdinal < snapshot.parameterFlags.size() &&
           (snapshot.parameterFlags[parameterOrdinal] & flags) != 0U;
}

bool isErrorType(std::string_view key) noexcept
{
    return key.empty() || key == "<error>";
}

// ES: Verdadero si `initializer` es un inicializador inferido de array (`new T[] { ... }` o
// `[ ... ]`) que guarda al menos un literal de cadena. El literal dura todo el proceso: el array
// no es dueño de ese slot y `delete[]` no debe liberarlo.
// EN: True when `initializer` is an inferred array initializer (`new T[] { ... }` or `[ ... ]`)
// that stores at least one string literal. The literal lasts for the whole process: the array
// does not own that slot and `delete[]` must not release it.
bool initializerStoresStringLiterals(const ast::AstNode* initializer) noexcept
{
    if (initializer == nullptr || initializer->auxiliaryText() != "inferred-array-initializer")
    {
        return false;
    }
    if (initializer->kind() != ast::AstNodeKind::NewExpression &&
        initializer->kind() != ast::AstNodeKind::CollectionExpression)
    {
        return false;
    }
    for (const ast::AstNode* element : initializer->children())
    {
        if (element != nullptr && element->kind() == ast::AstNodeKind::StringLiteralExpression)
        {
            return true;
        }
    }
    return false;
}

sema::OwnershipKind ownershipKindFromSyntax(const ast::TypeSyntax* syntax) noexcept
{
    if (syntax == nullptr)
    {
        return sema::OwnershipKind::None;
    }

    switch (syntax->ownershipQualifier())
    {
    case ast::OwnershipQualifierSyntaxKind::None:
        return sema::OwnershipKind::None;
    case ast::OwnershipQualifierSyntaxKind::Owned:
        return sema::OwnershipKind::Owned;
    case ast::OwnershipQualifierSyntaxKind::Borrowed:
        return sema::OwnershipKind::Borrowed;
    }
    return sema::OwnershipKind::None;
}

language::PointerContract pointerContractFromSyntax(const ast::TypeSyntax* syntax) noexcept
{
    language::PointerContract contract;
    if (syntax == nullptr)
    {
        return contract;
    }
    contract.mutablePointee = !syntax->isPointeeConst();
    for (auto modifier = syntax->modifiers().rbegin(); modifier != syntax->modifiers().rend(); ++modifier)
    {
        if (modifier->kind != ast::TypeModifierSyntaxKind::Pointer)
        {
            continue;
        }
        contract.nullable = modifier->pointerNullability != ast::PointerNullabilitySyntaxKind::NonNull;
        contract.hasProvenance = modifier->pointerHasProvenance;
        contract.knownAlignment = modifier->pointerKnownAlignment;
        contract.addressSpace = modifier->pointerAddressSpace;
        break;
    }
    return contract;
}
} // namespace

std::optional<ProjectMethodBodyModel::UsingAnalysisState>
ProjectMethodBodyModel::beginUsing(const ast::AstNode* statement, std::size_t methodMemberOrdinal,
                                   std::size_t scopeOrdinal, diagnostics::DiagnosticEngine& diagnostics)
{
    if (statement == nullptr || memberModel_ == nullptr || nameLookup_ == nullptr || inheritanceModel_ == nullptr ||
        interfaceModel_ == nullptr)
    {
        return std::nullopt;
    }
    const std::size_t usingScope = createScope(MethodScopeKind::Using, methodMemberOrdinal, scopeOrdinal);
    const std::string resourceTypeKey = memberModel_->canonicalTypeKey(statement->typeSyntax(), *nameLookup_);
    const bool freshResource =
        validateUsingInitializer(statement, resourceTypeKey, methodMemberOrdinal, usingScope, diagnostics);
    const std::size_t localOrdinal =
        addUsingLocal(statement, resourceTypeKey, methodMemberOrdinal, usingScope, diagnostics);
    // EN: Freeze C-01: `using (T x = new T())` creates the resource, so nothing else could
    //     ever destroy it. The using local becomes its owner; its UsingDispose cleanup then runs
    //     Dispose and the destructor right after it (HIR marks the region automaticDestruction).
    // ES: Congelamiento C-01: `using (T x = new T())` crea el recurso, asi que nadie mas
    //     podria destruirlo. El local del using pasa a ser su dueno; su cleanup UsingDispose
    //     corre Dispose y justo despues el destructor (HIR marca la region automaticDestruction).
    if (freshResource && localOrdinal != static_cast<std::size_t>(-1))
    {
        locals_[localOrdinal].isRaii = true;
    }
    std::optional<std::size_t> disposableOrdinal;
    std::optional<std::size_t> disposeContract;
    std::optional<std::size_t> resourceTypeOrdinal;
    std::optional<std::size_t> implementation;
    bool interfaceDispatch = false;
    if (!resolveUsingDispose(statement, resourceTypeKey, disposableOrdinal, disposeContract, resourceTypeOrdinal,
                             implementation, interfaceDispatch, diagnostics))
    {
        return UsingAnalysisState{statement->second(), usingScope, false};
    }
    if (localOrdinal == static_cast<std::size_t>(-1) || !resourceTypeOrdinal.has_value())
    {
        return UsingAnalysisState{statement->second(), usingScope, false};
    }
    recordUsingCleanup(statement, resourceTypeKey, methodMemberOrdinal, usingScope, localOrdinal, *resourceTypeOrdinal,
                       *disposableOrdinal, *disposeContract, implementation, interfaceDispatch);
    return UsingAnalysisState{statement->second(), usingScope, true};
}

bool ProjectMethodBodyModel::validateUsingInitializer(const ast::AstNode* statement, std::string_view resourceTypeKey,
                                                      std::size_t methodMemberOrdinal, std::size_t usingScope,
                                                      diagnostics::DiagnosticEngine& diagnostics)
{
    if (statement->first() == nullptr)
    {
        return false;
    }
    const ExpressionResult initializer =
        analyzeExpression(statement->first(), methodMemberOrdinal, usingScope, diagnostics);
    if (!initializer.valid)
    {
        return false;
    }
    const ProjectImplicitConversion conversion =
        classifyImplicit(initializer.typeKey, resourceTypeKey, initializer.integerConstant);
    if (!conversion.exists())
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidConversion, diagnostics::DiagnosticSeverity::Error,
                           statement->first()->range(),
                           "cannot initialize using resource '" + statement->text() + "' of type '" +
                               std::string(resourceTypeKey) + "' from '" + initializer.typeKey + "'");
        return false;
    }
    return isFreshObjectCreation(statement->first(), initializer);
}

bool ProjectMethodBodyModel::resolveUsingDispose(const ast::AstNode* statement, std::string_view resourceTypeKey,
                                                 std::optional<std::size_t>& disposableOrdinal,
                                                 std::optional<std::size_t>& disposeContract,
                                                 std::optional<std::size_t>& resourceTypeOrdinal,
                                                 std::optional<std::size_t>& implementation, bool& interfaceDispatch,
                                                 diagnostics::DiagnosticEngine& diagnostics) const
{
    disposableOrdinal = disposableTypeOrdinal();
    if (!disposableOrdinal.has_value())
    {
        diagnostics.report(
            diagnostics::DiagnosticId::InvalidType, diagnostics::DiagnosticSeverity::Error, statement->range(),
            "NativeSharp.Core.IDisposable must be declared as an interface before using semantics can be used");
        return false;
    }
    disposeContract = disposableContractMemberOrdinal(*disposableOrdinal);
    if (!disposeContract.has_value())
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidType, diagnostics::DiagnosticSeverity::Error,
                           statement->range(),
                           "NativeSharp.Core.IDisposable must declare exactly one instance 'void Dispose()' contract");
        return false;
    }
    resourceTypeOrdinal = inheritanceModel_->typeOrdinalForTypeKey(resourceTypeKey);
    bool disposable = false;
    if (resourceTypeOrdinal.has_value() && *resourceTypeOrdinal < nameLookup_->namedTypes().size())
    {
        const NamedTypeDeclarationKind kind = nameLookup_->namedTypes()[*resourceTypeOrdinal].kind;
        if (kind == NamedTypeDeclarationKind::Class)
        {
            disposable = interfaceModel_->classImplementsInterface(*resourceTypeOrdinal, *disposableOrdinal);
            if (disposable)
            {
                const ClassInterfaceTablePlan* plan =
                    interfaceModel_->tablePlan(*resourceTypeOrdinal, *disposableOrdinal);
                if (plan != nullptr)
                {
                    for (std::size_t index = 0; index < plan->interfaceMethodMemberOrdinals.size(); ++index)
                    {
                        if (plan->interfaceMethodMemberOrdinals[index] == *disposeContract &&
                            index < plan->implementationMemberOrdinals.size())
                        {
                            implementation = plan->implementationMemberOrdinals[index];
                            break;
                        }
                    }
                }
                interfaceDispatch = !implementation.has_value();
            }
        }
        else if (kind == NamedTypeDeclarationKind::Interface)
        {
            disposable = interfaceModel_->interfaceDerivesFrom(*resourceTypeOrdinal, *disposableOrdinal, true);
            interfaceDispatch = disposable;
        }
    }
    if (disposable)
    {
        return true;
    }
    diagnostics.report(diagnostics::DiagnosticId::InvalidType, diagnostics::DiagnosticSeverity::Error,
                       statement->range(),
                       "using resource type '" + std::string(resourceTypeKey) +
                           "' must implement NativeSharp.Core.IDisposable and provide instance void Dispose()");
    return false;
}

void ProjectMethodBodyModel::recordUsingCleanup(const ast::AstNode* statement, std::string_view resourceTypeKey,
                                                std::size_t methodMemberOrdinal, std::size_t usingScope,
                                                std::size_t localOrdinal, std::size_t resourceTypeOrdinal,
                                                std::size_t disposableOrdinal, std::size_t disposeContract,
                                                std::optional<std::size_t> implementation, bool interfaceDispatch)
{
    MethodUsingBinding binding;
    binding.syntax = statement;
    binding.methodMemberOrdinal = methodMemberOrdinal;
    binding.scopeOrdinal = usingScope;
    binding.resourceLocalOrdinal = localOrdinal;
    binding.resourceTypeKey = resourceTypeKey;
    binding.resourceTypeOrdinal = resourceTypeOrdinal;
    binding.disposableTypeOrdinal = disposableOrdinal;
    binding.disposeContractMemberOrdinal = disposeContract;
    binding.disposeImplementationMemberOrdinal = implementation;
    binding.interfaceDispatch = interfaceDispatch;
    usingBindings_.push_back(binding);
    const std::size_t cleanupRegionOrdinal =
        createCleanupRegion(MethodCleanupRegionKind::UsingDispose, statement, nullptr, methodMemberOrdinal, usingScope);
    MethodCleanupRegion& region = cleanupRegions_[cleanupRegionOrdinal];
    region.resourceLocalOrdinal = localOrdinal;
    region.disposeContractMemberOrdinal = disposeContract;
    region.disposeImplementationMemberOrdinal = implementation;
    recordNormalCleanupContinuation(cleanupRegionOrdinal, statement, methodMemberOrdinal, usingScope);
    activeCleanupRegions_.push_back(cleanupRegionOrdinal);
}

void ProjectMethodBodyModel::pushBlockFrame(std::vector<StatementFrame>& frames, const ast::AstNode* nestedBlock,
                                            std::size_t parentScope, bool createScopeForBlock,
                                            std::size_t methodMemberOrdinal,
                                            std::optional<OwnershipFlowSnapshot> restoreAfterExit)
{
    std::size_t activeScope = parentScope;
    if (createScopeForBlock)
    {
        activeScope = createScope(MethodScopeKind::Block, methodMemberOrdinal, parentScope);
    }
    const bool deferCaptureBoundary = nestedBlock->auxiliaryText() == "defer-capture-boundary";
    if (deferCaptureBoundary)
    {
        DeferCaptureContext context;
        context.boundaryScopeOrdinal = activeScope;
        std::string_view names(nestedBlock->text());
        std::size_t begin = 0;
        while (begin <= names.size())
        {
            const std::size_t end = names.find(',', begin);
            const std::string_view name =
                names.substr(begin, end == std::string_view::npos ? names.size() - begin : end - begin);
            if (name == "this")
            {
                context.capturesThis = true;
            }
            else if (!name.empty())
            {
                context.allowedNames.emplace(name);
            }
            if (end == std::string_view::npos)
            {
                break;
            }
            begin = end + 1;
        }
        deferCaptureStack_.push_back(std::move(context));
    }
    frames.emplace_back(BlockFrame{nestedBlock, activeScope, 0, activeCleanupRegions_.size(), deferCaptureBoundary,
                                   std::move(restoreAfterExit), createScopeForBlock});
}

void ProjectMethodBodyModel::processIfFrame(std::vector<StatementFrame>& frames, IfFrame& frame,
                                            std::size_t methodMemberOrdinal, diagnostics::DiagnosticEngine& diagnostics)
{
    if (frame.stage == IfStage::Start)
    {
        const ExpressionResult condition =
            analyzeExpression(frame.statement->first(), methodMemberOrdinal, frame.scopeOrdinal, diagnostics);
        if (condition.valid && condition.typeKey != "builtin:bool" && condition.typeKey != "builtin:never" &&
            !classifyImportedConditionConversion(condition).exists())
        {
            diagnostics.report(diagnostics::DiagnosticId::InvalidCondition, diagnostics::DiagnosticSeverity::Error,
                               frame.statement->first()->range(), "if condition must have type bool");
        }
        const OwnershipFlowSnapshot branchEntry = captureOwnershipFlow();
        frame.thenEntry = branchEntry;
        frame.elseEntry = branchEntry;
        if (const auto flow = conditionFlowBySyntax_.find(frame.statement->first());
            flow != conditionFlowBySyntax_.end())
        {
            frame.thenEntry = flow->second.whenTrue;
            frame.elseEntry = flow->second.whenFalse;
        }
        if (arrayReferenceReplaySource_ != nullptr)
        {
            frame.thenEntry.arrayReferences.noteTrace(ArrayReferenceTraceKind::Branch, frame.statement, true);
            frame.elseEntry.arrayReferences.noteTrace(ArrayReferenceTraceKind::Branch, frame.statement, false);
            const ast::AstNode* const condNode = frame.statement->first();
            if (condNode != nullptr && condNode->kind() == ast::AstNodeKind::BooleanLiteralExpression)
            {
                if (condNode->tokenKind() == lexer::TokenKind::KwFalse)
                {
                    frame.thenEntry.arrayReferences.stopped = true;
                }
                else if (condNode->tokenKind() == lexer::TokenKind::KwTrue)
                {
                    frame.elseEntry.arrayReferences.stopped = true;
                }
            }
        }
        const ast::AstNode* const thenSyntax = frame.statement->second();
        const std::size_t branchScope = frame.scopeOrdinal;
        const OwnershipFlowSnapshot thenEntry = frame.thenEntry;
        frame.stage = IfStage::AfterThen;
        restoreOwnershipFlow(thenEntry);
        if (thenSyntax != nullptr)
        {
            pushBlockFrame(frames, thenSyntax, branchScope, true, methodMemberOrdinal);
        }
        return;
    }
    if (frame.stage == IfStage::AfterThen)
    {
        frame.thenState = captureOwnershipFlow();
        const ast::AstNode* const elseSyntax = frame.statement->third();
        const std::size_t branchScope = frame.scopeOrdinal;
        const OwnershipFlowSnapshot elseEntry = frame.elseEntry;
        frame.stage = IfStage::AfterElse;
        restoreOwnershipFlow(elseEntry);
        if (elseSyntax == nullptr)
        {
            return;
        }
        if (elseSyntax->kind() == ast::AstNodeKind::IfStatement)
        {
            frames.emplace_back(IfFrame{elseSyntax, branchScope, IfStage::Start, {}, {}, {}, std::nullopt});
        }
        else
        {
            pushBlockFrame(frames, elseSyntax, branchScope, true, methodMemberOrdinal);
        }
        return;
    }
    const ast::AstNode* const condNode = frame.statement->first();
    const bool literalFalseCond = condNode != nullptr &&
                                  condNode->kind() == ast::AstNodeKind::BooleanLiteralExpression &&
                                  condNode->tokenKind() == lexer::TokenKind::KwFalse;
    const bool literalTrueCond = condNode != nullptr &&
                                 condNode->kind() == ast::AstNodeKind::BooleanLiteralExpression &&
                                 condNode->tokenKind() == lexer::TokenKind::KwTrue;
    const OwnershipFlowSnapshot elseState = captureOwnershipFlow();
    const OwnershipFlowSnapshot thenState = std::move(frame.thenState);
    std::optional<OwnershipFlowSnapshot> restoreAfterExit = std::move(frame.restoreAfterExit);
    frames.pop_back();
    commitBranchJoin(thenState, elseState);
    if (arrayReferenceReplaySource_ != nullptr && (literalFalseCond || literalTrueCond))
    {
        arrayReferenceFlow_ = literalFalseCond ? elseState.arrayReferences : thenState.arrayReferences;
    }
    if (restoreAfterExit.has_value())
    {
        restoreOwnershipFlow(*restoreAfterExit);
    }
}

void ProjectMethodBodyModel::LoopFrame::validateViewOutputBackEdge(
    ProjectMethodBodyModel& model, const ast::AstNode* statement, std::size_t firstCall, std::size_t firstNamespaceCall,
    std::size_t firstDelegate, std::size_t firstEvent, std::size_t callable, diagnostics::DiagnosticEngine& diagnostics)
{
    std::vector<std::size_t> viewOutputCalls;
    for (std::size_t i = firstCall; i < model.calls_.size(); ++i)
    {
        const MethodCallBinding& call = model.calls_[i];
        if (model.memberModel_ == nullptr || call.callerMethodMemberOrdinal != callable ||
            call.resolution != MethodCallResolutionKind::Resolved || !call.selectedMemberOrdinal.has_value() ||
            *call.selectedMemberOrdinal >= model.memberModel_->members().size())
        {
            continue;
        }
        const ClassMemberSymbol& member = model.memberModel_->members()[*call.selectedMemberOrdinal];
        if (std::ranges::any_of(member.parameters,
                                [&](const MethodParameterSymbol& parameter)
                                {
                                    return (parameter.passKind == ParameterPassKind::Ref ||
                                            parameter.passKind == ParameterPassKind::Out) &&
                                           model.typeKeyIsViewLike(parameter.pointeeTypeKey);
                                }))
        {
            viewOutputCalls.push_back(i);
        }
    }
    std::vector<std::size_t> namespaceViewOutputCalls;
    const auto namespaceCallables = model.namespaceCallableAdapters();
    for (std::size_t i = firstNamespaceCall; i < model.namespaceFunctionCalls_.size(); ++i)
    {
        const NamespaceFunctionCallBinding& call = model.namespaceFunctionCalls_[i];
        if (call.callerCallableOrdinal != callable || call.resolution != MethodCallResolutionKind::Resolved ||
            !call.selectedFunctionOrdinal.has_value() || *call.selectedFunctionOrdinal >= namespaceCallables.size())
        {
            continue;
        }
        const ClassMemberSymbol& member = namespaceCallables[*call.selectedFunctionOrdinal];
        if (std::ranges::any_of(member.parameters,
                                [&](const MethodParameterSymbol& parameter)
                                {
                                    return (parameter.passKind == ParameterPassKind::Ref ||
                                            parameter.passKind == ParameterPassKind::Out) &&
                                           model.typeKeyIsViewLike(parameter.pointeeTypeKey);
                                }))
        {
            namespaceViewOutputCalls.push_back(i);
        }
    }

    struct IndirectViewCall final
    {
        const ast::AstNode* syntax;
        std::size_t scope;
    };

    std::vector<IndirectViewCall> indirectViewOutputCalls;
    const auto addIndirectViewOutput = [&](const ast::AstNode* syntax, std::size_t scope)
    {
        if (syntax == nullptr)
        {
            return;
        }
        for (const ast::AstNode* argument : syntax->children())
        {
            if (argument == nullptr || argument->kind() != ast::AstNodeKind::UnaryExpression ||
                (argument->auxiliaryText() != "pass:ref" && argument->auxiliaryText() != "pass:out") ||
                argument->first() == nullptr)
            {
                continue;
            }
            if (argument->first()->kind() == ast::AstNodeKind::MemberExpression &&
                model.typeKeyIsViewLike(model.recordedExpressionTypeKey(argument->first(), callable)))
            {
                indirectViewOutputCalls.push_back({syntax, scope});
                break;
            }
            if (argument->first()->kind() != ast::AstNodeKind::IdentifierExpression)
            {
                continue;
            }
            const auto target = model.lookupScopeName(scope, argument->first()->text());
            if (target.has_value() && target->kind == ScopeNameKind::Local &&
                target->semanticOrdinal < model.locals_.size() &&
                model.typeKeyIsViewLike(model.locals_[target->semanticOrdinal].typeKey))
            {
                indirectViewOutputCalls.push_back({syntax, scope});
                break;
            }
        }
    };
    for (std::size_t i = firstDelegate; i < model.delegateBindings_.size(); ++i)
    {
        const MethodDelegateBinding& binding = model.delegateBindings_[i];
        if (binding.kind == MethodDelegateOperationKind::Invoke && binding.methodMemberOrdinal == callable)
        {
            addIndirectViewOutput(binding.syntax, binding.scopeOrdinal);
        }
    }
    for (std::size_t i = firstEvent; i < model.eventBindings_.size(); ++i)
    {
        const MethodEventBinding& binding = model.eventBindings_[i];
        if (binding.kind == MethodEventOperationKind::Invoke && binding.methodMemberOrdinal == callable)
        {
            addIndirectViewOutput(binding.syntax, binding.scopeOrdinal);
        }
    }
    if (viewOutputCalls.empty() && namespaceViewOutputCalls.empty() && indirectViewOutputCalls.empty())
    {
        return;
    }
    // Revisit only analyzed assignments with a known local binding. Their
    // sources can acquire additional roots on a later loop iteration.
    std::vector<std::pair<const ast::AstNode*, std::size_t>> viewAssignments;
    std::vector<const ast::AstNode*> pending;
    std::unordered_set<const ast::AstNode*> visited;
    if (statement != nullptr)
    {
        if (statement->kind() != ast::AstNodeKind::ForStatement)
        {
            pending.push_back(statement->first());
        }
        pending.push_back(statement->second());
        pending.push_back(statement->third());
        for (const ast::AstNode* child : statement->children())
        {
            pending.push_back(child);
        }
    }
    while (!pending.empty())
    {
        const ast::AstNode* node = pending.back();
        pending.pop_back();
        if (node == nullptr || !visited.insert(node).second)
        {
            continue;
        }
        if (node->kind() == ast::AstNodeKind::AssignmentExpression && node->tokenKind() == lexer::TokenKind::Equal &&
            node->first() != nullptr)
        {
            const ast::AstNode* root = node->first();
            while (root != nullptr && root->kind() == ast::AstNodeKind::IndexExpression)
            {
                root = root->first();
            }
            const MethodNameBinding* binding = root != nullptr ? model.nameBinding(root, callable) : nullptr;
            if (binding != nullptr && binding->kind == MethodNameBindingKind::Local &&
                binding->localOrdinal.has_value() && *binding->localOrdinal < model.locals_.size())
            {
                const MethodLocalSymbol& target = model.locals_[*binding->localOrdinal];
                if (target.methodMemberOrdinal == callable &&
                    (model.typeKeyIsViewLike(target.typeKey) || model.tupleTypeKeyContainsView(target.typeKey)))
                {
                    viewAssignments.emplace_back(node, binding->scopeOrdinal);
                }
            }
        }
        pending.push_back(node->first());
        pending.push_back(node->second());
        pending.push_back(node->third());
        for (const ast::AstNode* child : node->children())
        {
            pending.push_back(child);
        }
    }

    struct ViewOrigins final
    {
        std::vector<std::string> fields;
        std::vector<ViewSourceIdentity> identities;
        std::vector<ViewUnknownOrigin> unknown;
        std::string root;
        bool operator==(const ViewOrigins&) const = default;
    };

    const auto captureOrigins = [&]
    {
        std::vector<ViewOrigins> result;
        const std::size_t base = model.currentCallableLocalBase_;
        if (base < model.locals_.size())
        {
            result.reserve(model.locals_.size() - base);
        }
        for (std::size_t localIdx = base; localIdx < model.locals_.size(); ++localIdx)
        {
            const MethodLocalSymbol& local = model.locals_[localIdx];
            result.push_back({local.viewSourceFields, local.viewSourceIdentities, local.viewUnknownOrigins,
                              local.viewRootLocalName});
        }
        return result;
    };
    // Sources are accumulated conservatively. Replaying until they stop
    // changing propagates chains longer than one iteration without recursion.
    for (;;)
    {
        const auto before = captureOrigins();
        const std::size_t errors = diagnostics.errorCount();
        for (const auto& [assignment, scope] : viewAssignments)
        {
            model.recordViewAssignmentRoot(assignment, scope, diagnostics);
            if (diagnostics.errorCount() != errors)
            {
                return;
            }
        }
        for (const std::size_t i : viewOutputCalls)
        {
            const MethodCallBinding& call = model.calls_[i];
            const ClassMemberSymbol& member = model.memberModel_->members()[*call.selectedMemberOrdinal];
            MethodCallCandidate selected;
            selected.argumentParameterOrdinals = call.selectedArgumentParameterOrdinals;
            std::vector<ExpressionResult> arguments(call.selectedArgumentSyntaxes.size());
            for (std::size_t j = 0; j < arguments.size(); ++j)
            {
                arguments[j].typeKey =
                    model.recordedExpressionTypeKey(call.selectedArgumentSyntaxes[j], call.callerMethodMemberOrdinal);
            }
            model.recordViewOutputOrigins(call.selectedArgumentSyntaxes, arguments, selected, member, call.scopeOrdinal,
                                          diagnostics, !member.isStatic ? call.receiverSyntax : nullptr);
            if (diagnostics.errorCount() != errors)
            {
                return;
            }
        }
        for (const std::size_t i : namespaceViewOutputCalls)
        {
            const NamespaceFunctionCallBinding& call = model.namespaceFunctionCalls_[i];
            const ClassMemberSymbol& member = namespaceCallables[*call.selectedFunctionOrdinal];
            MethodCallCandidate selected;
            selected.argumentParameterOrdinals = call.selectedArgumentParameterOrdinals;
            std::vector<ExpressionResult> arguments(call.selectedArgumentSyntaxes.size());
            for (std::size_t j = 0; j < arguments.size(); ++j)
            {
                arguments[j].typeKey =
                    model.recordedExpressionTypeKey(call.selectedArgumentSyntaxes[j], call.callerCallableOrdinal);
            }
            model.recordViewOutputOrigins(call.selectedArgumentSyntaxes, arguments, selected, member, call.scopeOrdinal,
                                          diagnostics);
            if (diagnostics.errorCount() != errors)
            {
                return;
            }
        }
        for (const IndirectViewCall& binding : indirectViewOutputCalls)
        {
            const auto& children = binding.syntax->children();
            const std::vector<const ast::AstNode*> syntaxes(children.begin(), children.end());
            ClassMemberSymbol member;
            MethodCallCandidate selected;
            std::vector<ExpressionResult> arguments(syntaxes.size());
            for (std::size_t j = 0; j < syntaxes.size(); ++j)
            {
                const ast::AstNode* syntax = syntaxes[j];
                arguments[j].typeKey = model.recordedExpressionTypeKey(syntax, callable);
                MethodParameterSymbol parameter;
                parameter.typeKey = arguments[j].typeKey;
                parameter.pointeeTypeKey = arguments[j].typeKey;
                if (syntax != nullptr && syntax->kind() == ast::AstNodeKind::UnaryExpression &&
                    (syntax->auxiliaryText() == "pass:ref" || syntax->auxiliaryText() == "pass:out"))
                {
                    parameter.passKind =
                        syntax->auxiliaryText() == "pass:ref" ? ParameterPassKind::Ref : ParameterPassKind::Out;
                    if (syntax->first() != nullptr && syntax->first()->kind() == ast::AstNodeKind::IdentifierExpression)
                    {
                        const auto target = model.lookupScopeName(binding.scope, syntax->first()->text());
                        if (target.has_value() && target->kind == ScopeNameKind::Local &&
                            target->semanticOrdinal < model.locals_.size())
                        {
                            parameter.pointeeTypeKey = model.locals_[target->semanticOrdinal].typeKey;
                        }
                    }
                    else if (syntax->first() != nullptr &&
                             syntax->first()->kind() == ast::AstNodeKind::MemberExpression)
                    {
                        parameter.pointeeTypeKey = model.recordedExpressionTypeKey(syntax->first(), callable);
                    }
                }
                member.parameters.push_back(std::move(parameter));
                selected.argumentParameterOrdinals.push_back(j);
            }
            model.recordViewOutputOrigins(syntaxes, arguments, selected, member, binding.scope, diagnostics);
            if (diagnostics.errorCount() != errors)
            {
                return;
            }
        }
        if (captureOrigins() == before)
        {
            return;
        }
    }
}

void ProjectMethodBodyModel::beginLoopFrame(std::vector<StatementFrame>& frames, LoopFrame& frame,
                                            std::size_t methodMemberOrdinal, diagnostics::DiagnosticEngine& diagnostics)
{
    frame.callCountAtEntry = calls_.size();
    frame.namespaceCallCountAtEntry = namespaceFunctionCalls_.size();
    frame.delegateCountAtEntry = delegateBindings_.size();
    frame.eventCountAtEntry = eventBindings_.size();
    if (arrayReferenceReplaySource_ != nullptr)
    {
        if (frame.statement->kind() == ast::AstNodeKind::WhileStatement && arrayReferenceFlow_.objects.size() <= 256 &&
            arrayReferenceFlow_.owners.size() <= 256 && arrayReferenceFlow_.slots.size() <= 256 &&
            arrayReferenceFlow_.arrays.size() <= 256 && arrayReferenceFlow_.arrayAliases.size() <= 256 &&
            arrayReferenceFlow_.deadPathEvidence.size() <= 256)
        {
            frame.arrayReferencesBeforeLoop = arrayReferenceFlow_;
        }
        arrayReferenceFlow_.markUnknown();
    }
    frame.isDoWhile = frame.statement->kind() == ast::AstNodeKind::DoWhileStatement;
    frame.conditionAlwaysTrue = frame.statement->first() != nullptr &&
                                frame.statement->first()->kind() == ast::AstNodeKind::BooleanLiteralExpression &&
                                frame.statement->first()->tokenKind() == lexer::TokenKind::KwTrue;
    if (!frame.isDoWhile)
    {
        analyzeWhileCondition(frame.statement, methodMemberOrdinal, frame.scopeOrdinal, diagnostics, false);
    }
    frame.loopEntry = captureOwnershipFlow();
    frame.localCountAtBodyEntry = locals_.size();
    frame.loopMethod = methodSymbol(methodMemberOrdinal);
    loopStack_.push_back(LoopContext{frame.scopeOrdinal,
                                     activeCleanupRegions_.size(),
                                     activeCleanupRegions_.size(),
                                     {},
                                     {},
                                     false,
                                     nullptr,
                                     {},
                                     false,
                                     {}});
    const ast::AstNode* const body = frame.statement->second();
    const std::size_t loopScope = frame.scopeOrdinal;
    frame.stage = LoopStage::AfterBody;
    if (body != nullptr)
    {
        pushBlockFrame(frames, body, loopScope, true, methodMemberOrdinal);
    }
}

void ProjectMethodBodyModel::finishLoopFrame(std::vector<StatementFrame>& frames, LoopFrame& frame,
                                             std::size_t methodMemberOrdinal,
                                             diagnostics::DiagnosticEngine& diagnostics)
{
    const OwnershipFlowSnapshot fallthroughState = captureOwnershipFlow();
    LoopContext loopContext = std::move(loopStack_.back());
    loopStack_.pop_back();
    if (frame.arrayReferencesBeforeLoop && arrayReferenceForObservations_.size() < 256)
    {
        ArrayReferenceForObservation observation;
        observation.callableOrdinal = methodMemberOrdinal;
        observation.syntax = frame.statement;
        observation.beforeLoop = std::move(*frame.arrayReferencesBeforeLoop);
        observation.identityComplete = true;
        for (const auto& [owner, identities] : observation.beforeLoop.owners)
        {
            (void)identities;
            if (owner >= locals_.size() || locals_[owner].syntax == nullptr)
            {
                observation.identityComplete = false;
                break;
            }
            observation.ownerDeclarations.emplace_back(owner, locals_[owner].syntax);
        }
        for (const auto array : observation.beforeLoop.arrays)
        {
            if (array >= locals_.size() || locals_[array].syntax == nullptr)
            {
                observation.identityComplete = false;
                break;
            }
            observation.arrayDeclarations.emplace_back(array, locals_[array].syntax);
        }
        for (const auto& [alias, root] : observation.beforeLoop.arrayAliases)
        {
            (void)root;
            if (alias >= locals_.size() || locals_[alias].syntax == nullptr)
            {
                observation.identityComplete = false;
                break;
            }
            observation.arrayDeclarations.emplace_back(alias, locals_[alias].syntax);
        }
        observation.truncated = loopContext.breakStates.size() > 16;
        for (const auto& state : loopContext.breakStates)
        {
            if (observation.breakStates.size() >= 16 || state.arrayReferences.objects.size() > 256 ||
                state.arrayReferences.owners.size() > 256 || state.arrayReferences.slots.size() > 256)
            {
                observation.truncated = true;
                break;
            }
            observation.breakStates.push_back(state.arrayReferences);
        }
        arrayReferenceForObservations_.push_back(std::move(observation));
    }
    std::vector<OwnershipFlowSnapshot> backEdgeStates = std::move(loopContext.continueStates);
    if (fallthroughState.reachable)
    {
        backEdgeStates.push_back(fallthroughState);
    }
    OwnershipFlowSnapshot noBackEdge;
    noBackEdge.reachable = false;
    const OwnershipFlowSnapshot backEdgeState = joinOwnershipFlows(noBackEdge, backEdgeStates);
    const OwnershipFlowSnapshot afterCondition =
        frame.isDoWhile ? analyzeDoWhileCondition(frame.statement, methodMemberOrdinal, frame.scopeOrdinal, diagnostics,
                                                  backEdgeState)
                        : OwnershipFlowSnapshot{};
    if (backEdgeState.reachable)
    {
        LoopFrame::validateViewOutputBackEdge(*this, frame.statement, frame.callCountAtEntry,
                                              frame.namespaceCallCountAtEntry, frame.delegateCountAtEntry,
                                              frame.eventCountAtEntry, methodMemberOrdinal, diagnostics);
        validateWhileLocalBackEdge(frame.statement, frame.loopEntry, backEdgeState, frame.localCountAtBodyEntry,
                                   diagnostics);
        validateWhileParameterBackEdge(frame.statement, frame.loopEntry, backEdgeState, frame.loopMethod, diagnostics);
        validateWhilePartialMoveBackEdge(frame.statement, frame.loopEntry, backEdgeState, diagnostics);
        validateFnOnceBackEdge(frame.statement, frame.loopEntry, backEdgeState, diagnostics);
    }
    const OwnershipFlowSnapshot postLoop = completeWhileFlow(
        frame.isDoWhile, frame.conditionAlwaysTrue, frame.loopEntry, backEdgeState, afterCondition, loopContext);
    std::optional<OwnershipFlowSnapshot> restoreAfterExit = std::move(frame.restoreAfterExit);
    frames.pop_back();
    restoreOwnershipFlow(postLoop);
    if (restoreAfterExit.has_value())
    {
        restoreOwnershipFlow(*restoreAfterExit);
    }
}

void ProjectMethodBodyModel::processLoopFrame(std::vector<StatementFrame>& frames, LoopFrame& frame,
                                              std::size_t methodMemberOrdinal,
                                              diagnostics::DiagnosticEngine& diagnostics)
{
    if (frame.stage == LoopStage::Start)
    {
        beginLoopFrame(frames, frame, methodMemberOrdinal, diagnostics);
    }
    else
    {
        finishLoopFrame(frames, frame, methodMemberOrdinal, diagnostics);
    }
}

void ProjectMethodBodyModel::beginForFrame(std::vector<StatementFrame>& frames, ForFrame& frame,
                                           std::size_t methodMemberOrdinal, diagnostics::DiagnosticEngine& diagnostics)
{
    if (arrayReferenceReplaySource_ != nullptr)
    {
        // Preserve a bounded snapshot for the later path proof; ordinary loop
        // flow remains Unknown unless that proof establishes a concrete path.
        if (arrayReferenceFlow_.objects.size() <= 256 && arrayReferenceFlow_.owners.size() <= 256 &&
            arrayReferenceFlow_.slots.size() <= 256 && arrayReferenceFlow_.arrays.size() <= 256 &&
            arrayReferenceFlow_.arrayAliases.size() <= 256 && arrayReferenceFlow_.deadPathEvidence.size() <= 256)
        {
            frame.experimentalBeforeLoop = arrayReferenceFlow_;
        }
        arrayReferenceFlow_.markUnknown();
    }
    frame.forScope = createScope(MethodScopeKind::For, methodMemberOrdinal, frame.parentScopeOrdinal);
    frame.breakCleanupDepth = activeCleanupRegions_.size();
    analyzeForInitializer(frame.statement, methodMemberOrdinal, frame.forScope, diagnostics);
    frame.callCountAtEntry = calls_.size();
    frame.namespaceCallCountAtEntry = namespaceFunctionCalls_.size();
    frame.delegateCountAtEntry = delegateBindings_.size();
    frame.eventCountAtEntry = eventBindings_.size();
    frame.conditionAlwaysTrue = analyzeForCondition(frame.statement, methodMemberOrdinal, frame.forScope, diagnostics);
    frame.loopEntry = captureOwnershipFlow();
    frame.localCountAtBodyEntry = locals_.size();
    frame.loopMethod = methodSymbol(methodMemberOrdinal);
    const std::size_t continueCleanupDepth = activeCleanupRegions_.size();
    loopStack_.push_back(LoopContext{
        frame.forScope, frame.breakCleanupDepth, continueCleanupDepth, {}, {}, false, nullptr, {}, false, {}});
    const ast::AstNode* const body =
        frame.statement->children().empty() ? nullptr : frame.statement->children().front();
    const std::size_t forScope = frame.forScope;
    frame.stage = ForStage::AfterBody;
    if (body != nullptr)
    {
        pushBlockFrame(frames, body, forScope, true, methodMemberOrdinal);
    }
}

void ProjectMethodBodyModel::finishForFrame(std::vector<StatementFrame>& frames, ForFrame& frame,
                                            std::size_t methodMemberOrdinal, diagnostics::DiagnosticEngine& diagnostics)
{
    const OwnershipFlowSnapshot bodyFallthroughState = captureOwnershipFlow();
    LoopContext loopContext = std::move(loopStack_.back());
    loopStack_.pop_back();
    if (frame.experimentalBeforeLoop && arrayReferenceForObservations_.size() < 256)
    {
        ArrayReferenceForObservation observation;
        observation.callableOrdinal = methodMemberOrdinal;
        observation.syntax = frame.statement;
        observation.beforeLoop = std::move(*frame.experimentalBeforeLoop);
        observation.identityComplete = true;
        for (const auto& [owner, identities] : observation.beforeLoop.owners)
        {
            (void)identities;
            if (owner >= locals_.size() || locals_[owner].syntax == nullptr)
            {
                observation.identityComplete = false;
                break;
            }
            observation.ownerDeclarations.emplace_back(owner, locals_[owner].syntax);
        }
        for (const auto array : observation.beforeLoop.arrays)
        {
            if (array >= locals_.size() || locals_[array].syntax == nullptr)
            {
                observation.identityComplete = false;
                break;
            }
            observation.arrayDeclarations.emplace_back(array, locals_[array].syntax);
        }
        for (const auto& [alias, root] : observation.beforeLoop.arrayAliases)
        {
            (void)root;
            if (alias >= locals_.size() || locals_[alias].syntax == nullptr)
            {
                observation.identityComplete = false;
                break;
            }
            observation.arrayDeclarations.emplace_back(alias, locals_[alias].syntax);
        }
        observation.truncated = loopContext.breakStates.size() > 16;
        for (const auto& state : loopContext.breakStates)
        {
            if (observation.breakStates.size() >= 16 || state.arrayReferences.objects.size() > 256 ||
                state.arrayReferences.owners.size() > 256 || state.arrayReferences.slots.size() > 256)
            {
                observation.truncated = true;
                break;
            }
            observation.breakStates.push_back(state.arrayReferences);
        }
        arrayReferenceForObservations_.push_back(std::move(observation));
    }
    std::vector<OwnershipFlowSnapshot> updateEntryStates = std::move(loopContext.continueStates);
    if (bodyFallthroughState.reachable)
    {
        updateEntryStates.push_back(bodyFallthroughState);
    }
    OwnershipFlowSnapshot noUpdateEntry;
    noUpdateEntry.reachable = false;
    OwnershipFlowSnapshot backEdgeState = joinOwnershipFlows(noUpdateEntry, updateEntryStates);
    backEdgeState = analyzeForUpdate(frame.statement, std::move(backEdgeState), frame.loopEntry, methodMemberOrdinal,
                                     frame.forScope, diagnostics);
    if (backEdgeState.reachable)
    {
        LoopFrame::validateViewOutputBackEdge(*this, frame.statement, frame.callCountAtEntry,
                                              frame.namespaceCallCountAtEntry, frame.delegateCountAtEntry,
                                              frame.eventCountAtEntry, methodMemberOrdinal, diagnostics);
        validateForBackEdgeLocals(frame.statement, frame.loopEntry, backEdgeState, frame.localCountAtBodyEntry,
                                  diagnostics);
        validateForBackEdgeParameters(frame.statement, frame.loopMethod, frame.loopEntry, backEdgeState, diagnostics);
        validateForBackEdgePartialMoves(frame.statement, frame.loopEntry, backEdgeState, diagnostics);
        validateFnOnceBackEdge(frame.statement, frame.loopEntry, backEdgeState, diagnostics);
    }
    OwnershipFlowSnapshot postLoop;
    postLoop.reachable = false;
    if (!frame.conditionAlwaysTrue)
    {
        postLoop = frame.loopEntry;
    }
    postLoop = joinOwnershipFlows(postLoop, loopContext.breakStates);
    if (!frame.conditionAlwaysTrue && backEdgeState.reachable)
    {
        postLoop = joinOwnershipFlow(postLoop, backEdgeState);
    }
    restoreOwnershipFlow(postLoop);
    for (std::size_t index = activeCleanupRegions_.size(); index > frame.breakCleanupDepth; --index)
    {
        recordNormalCleanupContinuation(activeCleanupRegions_[index - 1], frame.statement, methodMemberOrdinal,
                                        frame.forScope);
    }
    activeCleanupRegions_.resize(frame.breakCleanupDepth);
    std::optional<OwnershipFlowSnapshot> restoreAfterExit = std::move(frame.restoreAfterExit);
    frames.pop_back();
    if (restoreAfterExit.has_value())
    {
        restoreOwnershipFlow(*restoreAfterExit);
    }
}

void ProjectMethodBodyModel::processForFrame(std::vector<StatementFrame>& frames, ForFrame& frame,
                                             std::size_t methodMemberOrdinal,
                                             diagnostics::DiagnosticEngine& diagnostics)
{
    if (frame.stage == ForStage::Start)
    {
        beginForFrame(frames, frame, methodMemberOrdinal, diagnostics);
    }
    else
    {
        finishForFrame(frames, frame, methodMemberOrdinal, diagnostics);
    }
}

void ProjectMethodBodyModel::processForeachFrame(std::vector<StatementFrame>& frames, ForeachFrame& frame,
                                                 std::size_t methodMemberOrdinal,
                                                 diagnostics::DiagnosticEngine& diagnostics)
{
    if (frame.stage == ForeachStage::Start)
    {
        frame.state = beginForeach(frame.statement, methodMemberOrdinal, frame.parentScopeOrdinal, diagnostics);
        if (!frame.state.has_value())
        {
            std::optional<OwnershipFlowSnapshot> restoreAfterExit = std::move(frame.restoreAfterExit);
            frames.pop_back();
            if (restoreAfterExit.has_value())
            {
                restoreOwnershipFlow(*restoreAfterExit);
            }
            return;
        }
        const ast::AstNode* const candidate = frame.state->chosenCandidate;
        const std::size_t foreachScope = frame.state->foreachScope;
        frame.stage = ForeachStage::AfterCandidate;
        if (candidate != nullptr)
        {
            pushBlockFrame(frames, candidate, foreachScope, true, methodMemberOrdinal);
        }
        return;
    }
    const ForeachAnalysisState state = std::move(*frame.state);
    std::optional<OwnershipFlowSnapshot> restoreAfterExit = std::move(frame.restoreAfterExit);
    frames.pop_back();
    finishForeach(state, methodMemberOrdinal);
    if (restoreAfterExit.has_value())
    {
        restoreOwnershipFlow(*restoreAfterExit);
    }
}

void ProjectMethodBodyModel::processUsingFrame(std::vector<StatementFrame>& frames, UsingFrame& frame,
                                               std::size_t methodMemberOrdinal,
                                               diagnostics::DiagnosticEngine& diagnostics)
{
    if (frame.stage == UsingStage::Start)
    {
        frame.state = beginUsing(frame.statement, methodMemberOrdinal, frame.parentScopeOrdinal, diagnostics);
        if (!frame.state.has_value())
        {
            std::optional<OwnershipFlowSnapshot> restoreAfterExit = std::move(frame.restoreAfterExit);
            frames.pop_back();
            if (restoreAfterExit.has_value())
            {
                restoreOwnershipFlow(*restoreAfterExit);
            }
            return;
        }
        const ast::AstNode* const body = frame.state->body;
        const std::size_t usingScope = frame.state->usingScope;
        frame.stage = UsingStage::AfterBody;
        if (body != nullptr)
        {
            pushBlockFrame(frames, body, usingScope, false, methodMemberOrdinal);
        }
        return;
    }
    const UsingAnalysisState state = std::move(*frame.state);
    std::optional<OwnershipFlowSnapshot> restoreAfterExit = std::move(frame.restoreAfterExit);
    frames.pop_back();
    finishUsing(state);
    if (restoreAfterExit.has_value())
    {
        restoreOwnershipFlow(*restoreAfterExit);
    }
}

void ProjectMethodBodyModel::processSwitchFrame(std::vector<StatementFrame>& frames, SwitchFrame& frame,
                                                std::size_t methodMemberOrdinal,
                                                diagnostics::DiagnosticEngine& diagnostics)
{
    if (frame.stage == SwitchStage::Start)
    {
        frame.state = beginSwitch(frame.statement, methodMemberOrdinal, frame.scopeOrdinal, diagnostics);
        if (!frame.state.has_value())
        {
            std::optional<OwnershipFlowSnapshot> restoreAfterExit = std::move(frame.restoreAfterExit);
            frames.pop_back();
            if (restoreAfterExit.has_value())
            {
                restoreOwnershipFlow(*restoreAfterExit);
            }
            return;
        }
        frame.stage = SwitchStage::NextSection;
        return;
    }
    if (frame.stage == SwitchStage::AfterSection)
    {
        OwnershipFlowSnapshot exitState = captureOwnershipFlow();
        if (exitState.reachable)
        {
            frame.state->sectionExitStates.push_back(std::move(exitState));
        }
        frame.stage = SwitchStage::NextSection;
        return;
    }
    const ast::AstNode* section = nullptr;
    while (frame.state->nextChild < frame.statement->children().size())
    {
        const ast::AstNode* candidate = frame.statement->children()[frame.state->nextChild++];
        if (candidate != nullptr && candidate->kind() == ast::AstNodeKind::SwitchSection)
        {
            section = candidate;
            break;
        }
    }
    if (section != nullptr)
    {
        const OwnershipFlowSnapshot switchEntry = frame.state->switchEntry;
        const std::size_t switchScope = frame.scopeOrdinal;
        frame.stage = SwitchStage::AfterSection;
        restoreOwnershipFlow(switchEntry);
        pushBlockFrame(frames, section, switchScope, true, methodMemberOrdinal);
        return;
    }
    SwitchAnalysisState state = std::move(*frame.state);
    std::optional<OwnershipFlowSnapshot> restoreAfterExit = std::move(frame.restoreAfterExit);
    frames.pop_back();
    finishSwitch(std::move(state));
    if (restoreAfterExit.has_value())
    {
        restoreOwnershipFlow(*restoreAfterExit);
    }
}

void ProjectMethodBodyModel::processTryFrame(std::vector<StatementFrame>& frames, TryFrame& frame,
                                             std::size_t methodMemberOrdinal,
                                             diagnostics::DiagnosticEngine& diagnostics)
{
    if (frame.stage == TryStage::Start)
    {
        frame.state = beginTry(frame.statement, methodMemberOrdinal, frame.scopeOrdinal, diagnostics);
        if (!frame.state.has_value())
        {
            std::optional<OwnershipFlowSnapshot> restoreAfterExit = std::move(frame.restoreAfterExit);
            frames.pop_back();
            if (restoreAfterExit.has_value())
            {
                restoreOwnershipFlow(*restoreAfterExit);
            }
            return;
        }
        const ast::AstNode* const tryBody = frame.statement->first();
        const std::size_t tryScope = frame.scopeOrdinal;
        frame.stage = TryStage::AfterTryBody;
        if (tryBody != nullptr)
        {
            pushBlockFrame(frames, tryBody, tryScope, true, methodMemberOrdinal);
        }
        return;
    }
    if (frame.stage == TryStage::AfterTryBody)
    {
        completeTryBody(*frame.state);
        frame.stage = TryStage::NextCatch;
        return;
    }
    if (frame.stage == TryStage::NextCatch)
    {
        const ast::AstNode* catchBody = nullptr;
        if (prepareNextCatch(*frame.state, catchBody, methodMemberOrdinal, diagnostics))
        {
            frame.stage = TryStage::AfterCatch;
            if (catchBody != nullptr)
            {
                pushBlockFrame(frames, catchBody, frame.state->currentCatchScope, false, methodMemberOrdinal);
            }
            return;
        }
        const ast::AstNode* finallyBody = nullptr;
        if (prepareFinally(*frame.state, finallyBody))
        {
            frame.stage = TryStage::AfterFinally;
            if (finallyBody != nullptr)
            {
                pushBlockFrame(frames, finallyBody, frame.scopeOrdinal, true, methodMemberOrdinal);
            }
            return;
        }
    }
    else if (frame.stage == TryStage::AfterCatch)
    {
        finishCurrentCatch(*frame.state);
        frame.stage = TryStage::NextCatch;
        return;
    }
    else
    {
        finishFinally(*frame.state);
    }
    std::optional<OwnershipFlowSnapshot> restoreAfterExit = std::move(frame.restoreAfterExit);
    frames.pop_back();
    if (restoreAfterExit.has_value())
    {
        restoreOwnershipFlow(*restoreAfterExit);
    }
}

void ProjectMethodBodyModel::processBlockStatement(std::vector<StatementFrame>& frames, BlockFrame& frame,
                                                   const ast::AstNode* statement, std::size_t methodMemberOrdinal,
                                                   diagnostics::DiagnosticEngine& diagnostics)
{
    // A switch section keeps its labels in the same child list as its statements, and the
    // labels were already analyzed and folded by analyzeSwitch before this runs. Skipping
    // them here is what lets a section reuse this routine wholesale -- nested scope, cleanup
    // continuations and the unreachable-code probe included -- instead of growing a second,
    // slightly-different copy of it.
    if (statement != nullptr && statement->kind() == ast::AstNodeKind::SwitchLabel)
    {
        return;
    }
    std::optional<OwnershipFlowSnapshot> restoreAfterStatement;
    if (!ownershipFlowReachable_)
    {
        // Unreachable source still needs semantic/type binding because later HIR/MIR
        // construction walks the full AST. Analyze it in a disposable reachable probe,
        // then restore the terminated ownership state so dead code never contributes to
        // a subsequent control-flow join. A nested block keeps that restoration on its
        // heap frame until every descendant has been processed.
        restoreAfterStatement = captureOwnershipFlow();
        if (arrayReferenceReplaySource_ != nullptr)
        {
            restoreAfterStatement->discardReplayObservationsAfter = arrayReferenceReplayObservations_.size();
        }
        OwnershipFlowSnapshot probeState = *restoreAfterStatement;
        probeState.reachable = true;
        probeState.discardReplayObservationsAfter.reset();
        restoreOwnershipFlow(probeState);
    }
    if (statement != nullptr && statement->kind() == ast::AstNodeKind::IfStatement)
    {
        frames.emplace_back(
            IfFrame{statement, frame.activeScope, IfStage::Start, {}, {}, {}, std::move(restoreAfterStatement)});
        return;
    }
    if (statement != nullptr && (statement->kind() == ast::AstNodeKind::WhileStatement ||
                                 statement->kind() == ast::AstNodeKind::DoWhileStatement))
    {
        frames.emplace_back(LoopFrame{statement,
                                      frame.activeScope,
                                      LoopStage::Start,
                                      false,
                                      false,
                                      {},
                                      0,
                                      0,
                                      0,
                                      0,
                                      0,
                                      nullptr,
                                      std::move(restoreAfterStatement),
                                      {}});
        return;
    }
    if (statement != nullptr && statement->kind() == ast::AstNodeKind::ForStatement)
    {
        frames.emplace_back(ForFrame{statement,
                                     frame.activeScope,
                                     ForStage::Start,
                                     0,
                                     0,
                                     false,
                                     {},
                                     0,
                                     0,
                                     0,
                                     0,
                                     0,
                                     nullptr,
                                     std::move(restoreAfterStatement),
                                     {}});
        return;
    }
    if (statement != nullptr && statement->kind() == ast::AstNodeKind::ForeachStatement)
    {
        frames.emplace_back(ForeachFrame{statement, frame.activeScope, ForeachStage::Start, std::nullopt,
                                         std::move(restoreAfterStatement)});
        return;
    }
    if (statement != nullptr && statement->kind() == ast::AstNodeKind::UsingStatement)
    {
        frames.emplace_back(UsingFrame{statement, frame.activeScope, UsingStage::Start, std::nullopt,
                                       std::move(restoreAfterStatement)});
        return;
    }
    if (statement != nullptr && statement->kind() == ast::AstNodeKind::SwitchStatement)
    {
        frames.emplace_back(SwitchFrame{statement, frame.activeScope, SwitchStage::Start, std::nullopt,
                                        std::move(restoreAfterStatement)});
        return;
    }
    if (statement != nullptr && statement->kind() == ast::AstNodeKind::TryStatement)
    {
        frames.emplace_back(
            TryFrame{statement, frame.activeScope, TryStage::Start, std::nullopt, std::move(restoreAfterStatement)});
        return;
    }
    if (statement != nullptr && statement->kind() == ast::AstNodeKind::BlockStatement)
    {
        const bool createScopeForBlock = statement->auxiliaryText() != "declaration-list";
        pushBlockFrame(frames, statement, frame.activeScope, createScopeForBlock, methodMemberOrdinal,
                       std::move(restoreAfterStatement));
        return;
    }
    const std::size_t firstCandidate = fnOnceCreationCandidates_.size();
    const auto enclosingLambda = currentLambdaOrdinal_;
    analyzeStatement(statement, methodMemberOrdinal, frame.activeScope, diagnostics);
    if (restoreAfterStatement.has_value())
    {
        restoreOwnershipFlow(*restoreAfterStatement);
        for (std::size_t i = firstCandidate; i < fnOnceCreationCandidates_.size(); ++i)
        {
            auto& candidate = fnOnceCreationCandidates_[i];
            if (candidate.declarationSyntax == statement && candidate.methodMemberOrdinal == methodMemberOrdinal &&
                candidate.parentLambdaOrdinal == enclosingLambda)
            {
                candidate.visit = FnOnceCandidateVisit::DuringDiscardedStatementProbe;
            }
        }
    }
}

void ProjectMethodBodyModel::validateBlockScopedBorrowExit(const ast::AstNode* block, std::size_t activeScope,
                                                           diagnostics::DiagnosticEngine& diagnostics) const
{
    // NS304-T07-F06: a scoped child borrow of a local that dies here (block exit) is a dangling
    // Future. Reject it unless a Join already discharged the borrow.
    if (scopedChildBorrows_.empty())
    {
        return;
    }
    const std::span<const MethodLocalSymbol> frameLocals = locals();
    for (std::size_t ordinal = 0; ordinal < frameLocals.size(); ++ordinal)
    {
        if (frameLocals[ordinal].scopeOrdinal != activeScope || !scopedChildBorrows_.contains(ordinal))
        {
            continue;
        }
        diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                           block->range(),
                           "scoped child borrow outlives its source; join or cancel the TaskScope "
                           "before leaving the source lifetime");
        break;
    }
}

std::vector<language::MatchArmCoverage> ProjectMethodBodyModel::parseBlockMatchCoverage(const ast::AstNode* block) const
{
    constexpr std::string_view matchCoveragePrefix = "match-coverage:v1:";
    std::vector<language::MatchArmCoverage> arms;
    std::string_view encoded(block->auxiliaryText());
    encoded.remove_prefix(matchCoveragePrefix.size());
    std::size_t begin = 0;
    while (begin <= encoded.size())
    {
        const std::size_t end = encoded.find(';', begin);
        const std::string_view armText =
            encoded.substr(begin, end == std::string_view::npos ? encoded.size() - begin : end - begin);
        language::MatchArmCoverage arm;
        std::string_view casesText = armText;
        if (!casesText.empty() && casesText.front() == '~')
        {
            arm.hasGuard = true;
            casesText.remove_prefix(1);
        }
        arm.wildcard = casesText == "*";
        if (!arm.wildcard && casesText != "?" && !casesText.empty() && casesText.front() == '#')
        {
            std::size_t lengthBegin = 0;
            while (lengthBegin <= casesText.size())
            {
                const std::size_t lengthEnd = casesText.find('|', lengthBegin);
                std::string_view item =
                    casesText.substr(lengthBegin, lengthEnd == std::string_view::npos ? casesText.size() - lengthBegin
                                                                                      : lengthEnd - lengthBegin);
                if (!item.empty() && item.front() == '#')
                {
                    item.remove_prefix(1);
                }
                const bool hasRest = !item.empty() && item.back() == '+';
                if (hasRest)
                {
                    item.remove_suffix(1);
                }
                arm.listLengths.push_back({static_cast<std::size_t>(std::stoull(std::string(item))), hasRest});
                if (lengthEnd == std::string_view::npos)
                {
                    break;
                }
                lengthBegin = lengthEnd + 1;
            }
        }
        else if (!arm.wildcard && casesText != "?")
        {
            std::size_t caseBegin = 0;
            while (caseBegin <= casesText.size())
            {
                const std::size_t caseEnd = casesText.find('|', caseBegin);
                const std::string_view name = casesText.substr(
                    caseBegin, caseEnd == std::string_view::npos ? casesText.size() - caseBegin : caseEnd - caseBegin);
                if (!name.empty())
                {
                    arm.cases.emplace_back(name);
                }
                if (caseEnd == std::string_view::npos)
                {
                    break;
                }
                caseBegin = caseEnd + 1;
            }
        }
        arms.push_back(std::move(arm));
        if (end == std::string_view::npos)
        {
            break;
        }
        begin = end + 1;
    }
    return arms;
}

std::vector<std::string> ProjectMethodBodyModel::blockMatchCoverageDomain(const ast::AstNode* block,
                                                                          std::size_t activeScope) const
{
    std::vector<std::string> domain;
    const std::optional<ScopeName> source = lookupScopeNameInScope(activeScope, block->text());
    if (!source.has_value() || source->kind != ScopeNameKind::Local || source->semanticOrdinal >= locals_.size() ||
        nameLookup_ == nullptr)
    {
        return domain;
    }
    const std::optional<std::size_t> typeOrdinal = namedTypeOrdinalForTypeKey(locals_[source->semanticOrdinal].typeKey);
    if (!typeOrdinal.has_value() || *typeOrdinal >= nameLookup_->namedTypes().size())
    {
        return domain;
    }
    const ast::AstNode* declaration = nameLookup_->namedTypes()[*typeOrdinal].syntax;
    constexpr std::string_view casesMarker = "cases=";
    if (declaration != nullptr && declaration->auxiliaryText().starts_with("variant,"))
    {
        const std::string_view metadata(declaration->auxiliaryText());
        const std::size_t casesBegin = metadata.find(casesMarker);
        if (casesBegin != std::string_view::npos)
        {
            std::string_view cases = metadata.substr(casesBegin + casesMarker.size());
            std::size_t caseBegin = 0;
            while (caseBegin <= cases.size())
            {
                const std::size_t caseEnd = cases.find('|', caseBegin);
                std::string_view item = cases.substr(
                    caseBegin, caseEnd == std::string_view::npos ? cases.size() - caseBegin : caseEnd - caseBegin);
                if (const std::size_t payload = item.find(':'); payload != std::string_view::npos)
                {
                    item = item.substr(0, payload);
                }
                if (!item.empty())
                {
                    domain.emplace_back(item);
                }
                if (caseEnd == std::string_view::npos)
                {
                    break;
                }
                caseBegin = caseEnd + 1;
            }
        }
    }
    // Closed generic variants and NSMETA-rehydrated declarations may expose their
    // concrete API through generated members even when the aggregate syntax attached
    // to the specialized type no longer carries the original compact marker. The
    // factory marker is part of the same compiler-owned contract used by metadata.
    if (!domain.empty() || memberModel_ == nullptr)
    {
        return domain;
    }
    constexpr std::string_view factoryPrefix = "variant-case-factory:";
    for (const std::size_t memberOrdinal : memberModel_->membersOfType(*typeOrdinal))
    {
        if (memberOrdinal >= memberModel_->members().size())
        {
            continue;
        }
        const ClassMemberSymbol& member = memberModel_->members()[memberOrdinal];
        if (member.syntax == nullptr || !member.syntax->auxiliaryText().starts_with(factoryPrefix))
        {
            continue;
        }
        std::string_view marker(member.syntax->auxiliaryText());
        marker.remove_prefix(factoryPrefix.size());
        if (const std::size_t tag = marker.rfind(':'); tag != std::string_view::npos)
        {
            marker = marker.substr(0, tag);
        }
        if (!marker.empty() && std::ranges::find(domain, marker) == domain.end())
        {
            domain.emplace_back(marker);
        }
    }
    return domain;
}

bool ProjectMethodBodyModel::matchCoverageHasListLength(const std::vector<language::MatchArmCoverage>& arms) noexcept
{
    for (const language::MatchArmCoverage& arm : arms)
    {
        if (!arm.listLengths.empty())
        {
            return true;
        }
    }
    return false;
}

bool ProjectMethodBodyModel::matchCoverageHasUnguardedWildcard(
    const std::vector<language::MatchArmCoverage>& arms) noexcept
{
    for (const language::MatchArmCoverage& arm : arms)
    {
        if (arm.wildcard && !arm.hasGuard)
        {
            return true;
        }
    }
    return false;
}

void ProjectMethodBodyModel::reportOpenBlockMatchCoverage(const ast::AstNode* block,
                                                          const std::vector<language::MatchArmCoverage>& arms,
                                                          diagnostics::DiagnosticEngine& diagnostics) const
{
    if (!matchCoverageHasListLength(arms))
    {
        if (!matchCoverageHasUnguardedWildcard(arms))
        {
            diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                               block->range(),
                               "match over an open or unresolved domain requires a final wildcard or "
                               "binding arm");
        }
        return;
    }
    const language::ExhaustivenessResult result = language::analyzeListMatch(arms);
    for (const std::size_t arm : result.unreachableArms)
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                           block->range(),
                           "match arm #" + std::to_string(arm + 1) + " is unreachable for the list-length domain");
    }
    if (result.exhaustive)
    {
        return;
    }
    std::string message = "non-exhaustive match; missing list length";
    if (result.missingCases.empty())
    {
        message += ": a list pattern needs a rest or wildcard arm to cover "
                   "unbounded lengths";
    }
    else
    {
        message += result.missingCases.size() == 1 ? ": " : "s: ";
        for (std::size_t index = 0; index < result.missingCases.size(); ++index)
        {
            if (index != 0)
            {
                message += ", ";
            }
            message += result.missingCases[index];
        }
    }
    diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                       block->range(), message);
}

void ProjectMethodBodyModel::reportClosedBlockMatchCoverage(const ast::AstNode* block,
                                                            const std::vector<language::MatchArmCoverage>& arms,
                                                            const std::vector<std::string>& domain,
                                                            diagnostics::DiagnosticEngine& diagnostics) const
{
    const language::ExhaustivenessResult result = language::analyzeClosedMatch(domain, arms);
    for (const std::size_t arm : result.unreachableArms)
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                           block->range(),
                           "match arm #" + std::to_string(arm + 1) + " is unreachable for the closed variant domain");
    }
    if (result.exhaustive)
    {
        return;
    }
    std::string message = "non-exhaustive match; missing variant case";
    message += result.missingCases.size() == 1 ? ": " : "s: ";
    for (std::size_t index = 0; index < result.missingCases.size(); ++index)
    {
        if (index != 0)
        {
            message += ", ";
        }
        message += result.missingCases[index];
    }
    diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                       block->range(), std::move(message));
}

void ProjectMethodBodyModel::analyzeBlockMatchCoverage(const ast::AstNode* block, std::size_t activeScope,
                                                       diagnostics::DiagnosticEngine& diagnostics) const
{
    constexpr std::string_view matchCoveragePrefix = "match-coverage:v1:";
    if (!block->auxiliaryText().starts_with(matchCoveragePrefix) || block->text().empty())
    {
        return;
    }
    const std::vector<language::MatchArmCoverage> arms = parseBlockMatchCoverage(block);
    const std::vector<std::string> domain = blockMatchCoverageDomain(block, activeScope);
    if (domain.empty())
    {
        reportOpenBlockMatchCoverage(block, arms, diagnostics);
    }
    else
    {
        reportClosedBlockMatchCoverage(block, arms, domain, diagnostics);
    }
}

// EN: Freeze C-05. The parser lowers `match` to a chain of `if (!selected)` tests, so the flow
//     analysis alone always sees a path where no arm ran. That path cannot happen when the
//     coverage check proved the match exhaustive.
// ES: Congelamiento C-05. El parser baja `match` a una cadena de pruebas `if (!selected)`, asi
//     que el analisis de flujo por si solo siempre ve una ruta donde ningun brazo corrio. Esa ruta
//     no puede ocurrir cuando la cobertura probo que el match es exhaustivo.
bool ProjectMethodBodyModel::blockMatchIsExhaustive(const ast::AstNode* block, std::size_t activeScope) const
{
    const std::vector<language::MatchArmCoverage> arms = parseBlockMatchCoverage(block);
    const std::vector<std::string> domain = blockMatchCoverageDomain(block, activeScope);
    if (!domain.empty())
    {
        return language::analyzeClosedMatch(domain, arms).exhaustive;
    }
    if (!matchCoverageHasListLength(arms))
    {
        return matchCoverageHasUnguardedWildcard(arms);
    }
    return language::analyzeListMatch(arms).exhaustive;
}

// EN: An arm body is the block whose first statement is `$__nsc_match_N_selected = true`.
// ES: Un cuerpo de brazo es el bloque cuya primera sentencia es `$__nsc_match_N_selected = true`.
void ProjectMethodBodyModel::recordMatchArmExit(const ast::AstNode* block)
{
    if (block->children().empty())
    {
        return;
    }
    const ast::AstNode* first = block->children().front();
    if (first == nullptr || first->kind() != ast::AstNodeKind::ExpressionStatement)
    {
        return;
    }
    const ast::AstNode* assignment = first->first();
    if (assignment == nullptr || assignment->kind() != ast::AstNodeKind::AssignmentExpression ||
        assignment->first() == nullptr || assignment->first()->kind() != ast::AstNodeKind::IdentifierExpression)
    {
        return;
    }
    constexpr std::string_view prefix = "$__nsc_match_";
    constexpr std::string_view suffix = "_selected";
    const std::string& name = assignment->first()->text();
    if (!name.starts_with(prefix) || !name.ends_with(suffix))
    {
        return;
    }
    bool& fallsThrough = matchArmFallthrough_[name.substr(0, name.size() - suffix.size())];
    fallsThrough = fallsThrough || ownershipFlowReachable_;
}

// EN: After an exhaustive match whose every arm returned, threw or broke out, nothing follows.
// ES: Despues de un match exhaustivo cuyos brazos retornaron, lanzaron o salieron, nada sigue.
void ProjectMethodBodyModel::closeExhaustiveMatch(const ast::AstNode* block, std::size_t activeScope)
{
    constexpr std::string_view matchCoveragePrefix = "match-coverage:v1:";
    if (!block->auxiliaryText().starts_with(matchCoveragePrefix) || block->text().empty())
    {
        return;
    }
    const auto arm = matchArmFallthrough_.find(block->text());
    if (arm == matchArmFallthrough_.end())
    {
        return;
    }
    const bool everyArmExits = !arm->second;
    matchArmFallthrough_.erase(arm);
    if (everyArmExits && ownershipFlowReachable_ && blockMatchIsExhaustive(block, activeScope))
    {
        ownershipFlowReachable_ = false;
    }
}

void ProjectMethodBodyModel::finishBlockFrame(std::vector<StatementFrame>& frames, BlockFrame& frame,
                                              std::size_t methodMemberOrdinal,
                                              diagnostics::DiagnosticEngine& diagnostics)
{
    const ast::AstNode* const block = frame.block;
    const std::size_t activeScope = frame.activeScope;
    const std::size_t cleanupDepthAtEntry = frame.cleanupDepthAtEntry;
    const bool deferCaptureBoundary = frame.deferCaptureBoundary;
    validateBlockScopedBorrowExit(block, activeScope, diagnostics);
    for (std::size_t index = activeCleanupRegions_.size(); index > cleanupDepthAtEntry; --index)
    {
        recordNormalCleanupContinuation(activeCleanupRegions_[index - 1], block, methodMemberOrdinal, activeScope);
    }
    activeCleanupRegions_.resize(cleanupDepthAtEntry);
    if (deferCaptureBoundary)
    {
        deferCaptureStack_.pop_back();
    }
    analyzeBlockMatchCoverage(block, activeScope, diagnostics);
    recordMatchArmExit(block);
    closeExhaustiveMatch(block, activeScope);
    if (frame.ownsScope)
    {
        replayArrayReferenceScopeExit(block, activeScope);
    }
    std::optional<OwnershipFlowSnapshot> restoreAfterExit = std::move(frame.restoreAfterExit);
    frames.pop_back();
    if (restoreAfterExit.has_value())
    {
        restoreOwnershipFlow(*restoreAfterExit);
    }
}

// EN: Array-reference replay only. When a block that created its own scope falls through normally,
//     every `raii` local of that scope that still owns a tracked object is destroyed by the
//     language's scope cleanup. A local already moved away no longer owns an entry and is skipped;
//     a joined or possibly absent owner becomes MaybeDead inside cleanup(). Returns, breaks and
//     throws leave the block without reaching this point and keep their previous replay state.
// ES: Solo para el replay de referencias en arreglos. Cuando un bloque que creo su propio ambito
//     termina normalmente, la limpieza de ambito del lenguaje destruye todo local `raii` de ese
//     ambito que aun posee un objeto rastreado. Un local ya movido no posee entrada y se omite; un
//     dueno unido o posiblemente ausente queda MaybeDead dentro de cleanup(). return, break y throw
//     salen del bloque sin llegar aqui y conservan su estado de replay previo.
// Complexity: O(locals of the scope * log owners). Effects: arrayReferenceFlow_ and its trace.
void ProjectMethodBodyModel::replayArrayReferenceScopeExit(const ast::AstNode* block, std::size_t scope)
{
    if (arrayReferenceReplaySource_ == nullptr || !ownershipFlowReachable_ || scope >= scopes_.size() ||
        arrayReferenceNeverEntered_.contains(block))
    {
        return;
    }
    const void* previousSite = arrayReferenceEventLog_.site;
    arrayReferenceEventLog_.site = block;

    struct RestoreSite final
    {
        ArrayReferenceEventLog& log;
        const void* site;

        ~RestoreSite()
        {
            log.site = site;
        }
    } restoreSite{arrayReferenceEventLog_, previousSite};

    for (const std::size_t local : scopes_[scope].localOrdinals)
    {
        if (local >= locals_.size() || !locals_[local].isRaii || locals_[local].isStatic ||
            !arrayReferenceFlow_.owners.contains(local))
        {
            continue;
        }
        arrayReferenceFlow_.cleanup(local);
        arrayReferenceFlow_.noteTrace(ArrayReferenceTraceKind::Destruction, block, std::nullopt, locals_[local].syntax);
        // EN: A destructor chain without a normal exit stops the path at this cleanup.
        // ES: Una cadena de destructores sin salida normal detiene el camino en esta limpieza.
        const auto type = namedTypeOrdinalForTypeKey(locals_[local].typeKey);
        const ast::AstNode* creation = locals_[local].syntax != nullptr ? locals_[local].syntax->first() : nullptr;
        const auto site = creation != nullptr ? arrayReferenceReplaySource_->constructionSiteIndex_.latest(
                                                    creation, locals_[local].methodMemberOrdinal)
                                              : std::nullopt;
        const auto created = site.has_value() && *site < arrayReferenceReplaySource_->constructionSites_.size()
                                 ? arrayReferenceReplaySource_->constructionSites_[*site].targetTypeOrdinal
                                 : type;
        if (created.has_value() && arrayReferenceReplaySource_->arrayReferenceTypeDestructionStops(*created))
        {
            arrayReferenceFlow_.stopped = true;
        }
    }
}

void ProjectMethodBodyModel::processBlockFrame(std::vector<StatementFrame>& frames, BlockFrame& frame,
                                               std::size_t methodMemberOrdinal,
                                               diagnostics::DiagnosticEngine& diagnostics)
{
    if (frame.nextStatement < frame.block->children().size())
    {
        const ast::AstNode* statement = frame.block->children()[frame.nextStatement++];
        processBlockStatement(frames, frame, statement, methodMemberOrdinal, diagnostics);
        return;
    }
    finishBlockFrame(frames, frame, methodMemberOrdinal, diagnostics);
}

void ProjectMethodBodyModel::analyzeBlock(const ast::AstNode* block, std::size_t methodMemberOrdinal,
                                          std::size_t scopeOrdinal, bool createNestedScope,
                                          diagnostics::DiagnosticEngine& diagnostics)
{
    if (block == nullptr)
    {
        return;
    }

    std::vector<StatementFrame> frames;
    frames.reserve(16);
    pushBlockFrame(frames, block, scopeOrdinal, createNestedScope, methodMemberOrdinal);
    while (!frames.empty())
    {
        if (IfFrame* frame = std::get_if<IfFrame>(&frames.back()); frame != nullptr)
        {
            processIfFrame(frames, *frame, methodMemberOrdinal, diagnostics);
            continue;
        }

        if (LoopFrame* frame = std::get_if<LoopFrame>(&frames.back()); frame != nullptr)
        {
            processLoopFrame(frames, *frame, methodMemberOrdinal, diagnostics);
            continue;
        }

        if (ForFrame* frame = std::get_if<ForFrame>(&frames.back()); frame != nullptr)
        {
            processForFrame(frames, *frame, methodMemberOrdinal, diagnostics);
            continue;
        }

        if (ForeachFrame* frame = std::get_if<ForeachFrame>(&frames.back()); frame != nullptr)
        {
            processForeachFrame(frames, *frame, methodMemberOrdinal, diagnostics);
            continue;
        }

        if (UsingFrame* frame = std::get_if<UsingFrame>(&frames.back()); frame != nullptr)
        {
            processUsingFrame(frames, *frame, methodMemberOrdinal, diagnostics);
            continue;
        }

        if (SwitchFrame* frame = std::get_if<SwitchFrame>(&frames.back()); frame != nullptr)
        {
            processSwitchFrame(frames, *frame, methodMemberOrdinal, diagnostics);
            continue;
        }

        if (TryFrame* frame = std::get_if<TryFrame>(&frames.back()); frame != nullptr)
        {
            processTryFrame(frames, *frame, methodMemberOrdinal, diagnostics);
            continue;
        }

        BlockFrame& frame = std::get<BlockFrame>(frames.back());
        processBlockFrame(frames, frame, methodMemberOrdinal, diagnostics);
    }
}

bool ProjectMethodBodyModel::handleDeconstructionPatternShape(const PatternWork& work,
                                                              std::vector<PatternWork>& patternWork,
                                                              diagnostics::DiagnosticEngine& diagnostics) const
{
    const ast::AstNode* const binding = work.binding;
    if (binding == nullptr)
    {
        return true;
    }
    if (binding->kind() == ast::AstNodeKind::TupleExpression)
    {
        const std::optional<std::vector<std::string>> nested =
            ProjectTypeConversion::tupleElementTypeKeys(work.typeKey);
        if (!nested.has_value())
        {
            diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                               binding->range(),
                               "nested deconstruction pattern at " + work.path + " requires a tuple element");
            return true;
        }
        if (nested->size() != binding->children().size())
        {
            diagnostics.report(diagnostics::DiagnosticId::InvalidArgumentCount, diagnostics::DiagnosticSeverity::Error,
                               binding->range(),
                               "nested deconstruction pattern at " + work.path + " has " +
                                   std::to_string(binding->children().size()) +
                                   " binding(s), but the tuple element has " + std::to_string(nested->size()));
            return true;
        }
        for (std::size_t index = nested->size(); index > 0; --index)
        {
            const std::size_t childIndex = index - 1;
            patternWork.push_back(PatternWork{binding->children()[childIndex], (*nested)[childIndex],
                                              work.path + "." + std::to_string(childIndex)});
        }
        return true;
    }
    if (binding->kind() != ast::AstNodeKind::IdentifierExpression)
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                           binding->range(), "deconstruction declaration patterns contain only names, '_', or tuples");
        return true;
    }
    return binding->text() == "_";
}

void ProjectMethodBodyModel::declareDeconstructionPatternBinding(PatternWork& work,
                                                                 std::unordered_set<std::string>& declaredHere,
                                                                 std::size_t methodMemberOrdinal,
                                                                 std::size_t scopeOrdinal,
                                                                 diagnostics::DiagnosticEngine& diagnostics)
{
    const ast::AstNode* const binding = work.binding;
    if (!declaredHere.insert(binding->text()).second)
    {
        diagnostics.report(diagnostics::DiagnosticId::DuplicateSymbol, diagnostics::DiagnosticSeverity::Error,
                           binding->range(), "duplicate deconstruction binding '" + binding->text() + "'");
        return;
    }
    const std::optional<ScopeName> sameScope = lookupScopeNameInScope(scopeOrdinal, binding->text());
    if (sameScope.has_value())
    {
        diagnostics.report(diagnostics::DiagnosticId::DuplicateSymbol, diagnostics::DiagnosticSeverity::Error,
                           binding->range(),
                           "duplicate local/parameter name '" + binding->text() + "' in the same method scope");
        reportPrevious(sameScope->range, diagnostics, "previous declaration is here");
        return;
    }
    MethodLocalSymbol local;
    local.methodMemberOrdinal = methodMemberOrdinal;
    local.scopeOrdinal = scopeOrdinal;
    local.declarationOrdinal = scopes_[scopeOrdinal].localOrdinals.size();
    if (const ClassMemberSymbol* method = methodSymbol(methodMemberOrdinal); method != nullptr)
    {
        local.fileId = method->fileId;
    }
    local.range = binding->range();
    local.syntax = binding;
    local.name = binding->text();
    local.typeKey = std::move(work.typeKey);
    local.lambdaOrdinal = currentLambdaOrdinal_;
    if (const std::optional<ScopeName> outer = lookupScopeName(scopeOrdinal, binding->text()); outer.has_value())
    {
        MethodShadowingKind kind = outer->kind == ScopeNameKind::Parameter ? MethodShadowingKind::LocalShadowsParameter
                                                                           : MethodShadowingKind::LocalShadowsLocal;
        shadowingEvents_.push_back(
            MethodShadowingEvent{kind, methodMemberOrdinal, scopeOrdinal, binding->text(), binding->range()});
    }
    else if (!memberCandidates(methodMemberOrdinal, binding->text()).empty())
    {
        shadowingEvents_.push_back(MethodShadowingEvent{MethodShadowingKind::LocalShadowsMember, methodMemberOrdinal,
                                                        scopeOrdinal, binding->text(), binding->range()});
    }
    const std::size_t localOrdinal = locals_.size();
    locals_.push_back(std::move(local));
    scopes_[scopeOrdinal].localOrdinals.push_back(localOrdinal);
    scopeNames_[scopeOrdinal].push_back(
        ScopeName{ScopeNameKind::Local, binding->text(), localOrdinal, binding->range()});
    assignedLocals_.insert(localOrdinal);
}

void ProjectMethodBodyModel::analyzeDeconstructionDeclarationStatement(const ast::AstNode* statement,
                                                                       std::size_t methodMemberOrdinal,
                                                                       std::size_t scopeOrdinal,
                                                                       diagnostics::DiagnosticEngine& diagnostics)
{
    const ExpressionResult source =
        analyzeExpression(statement->first(), methodMemberOrdinal, scopeOrdinal, diagnostics);
    if (!source.valid)
    {
        return;
    }
    if (statement->typeSyntax() != nullptr)
    {
        if (memberModel_ == nullptr || nameLookup_ == nullptr)
        {
            return;
        }
        const std::string positionalTypeKey = memberModel_->canonicalTypeKey(statement->typeSyntax(), *nameLookup_);
        if (positionalTypeKey != source.typeKey)
        {
            diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                               statement->range(),
                               "positional pattern type '" + positionalTypeKey +
                                   "' does not match governing value type '" + source.typeKey + "'");
            return;
        }
    }
    const std::optional<MethodDeconstructionBinding> deconstruction =
        bindDeconstructionSource(statement, statement->first(), source, methodMemberOrdinal, diagnostics);
    if (!deconstruction.has_value())
    {
        return;
    }
    const std::optional<std::vector<std::string>> elements =
        ProjectTypeConversion::tupleElementTypeKeys(deconstruction->tupleTypeKey);
    if (!elements.has_value())
    {
        return;
    }
    if (elements->size() != statement->children().size())
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidArgumentCount, diagnostics::DiagnosticSeverity::Error,
                           statement->range(),
                           "deconstruction declaration has " + std::to_string(statement->children().size()) +
                               " binding(s), but the tuple has " + std::to_string(elements->size()));
        return;
    }
    if (!elementTypeHasTrivialLifetime(deconstruction->tupleTypeKey))
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                           statement->range(),
                           "deconstruction declaration of owning or move-only elements requires "
                           "per-element move bindings and drop flags; "
                           "move-only elements cannot be split out of a tuple; return them through out "
                           "parameters or keep the value whole");
        return;
    }
    deconstructionBindingBySyntax_[statement] = deconstructionBindings_.size();
    deconstructionBindings_.push_back(*deconstruction);
    const auto prototypeTupleOrigin =
        statement->first() != nullptr && statement->first()->kind() == ast::AstNodeKind::IdentifierExpression
            ? lookupScopeName(scopeOrdinal, statement->first()->text())
            : std::nullopt;
    std::unordered_set<std::string> declaredHere;
    std::vector<PatternWork> patternWork;
    patternWork.reserve(statement->children().size());
    for (std::size_t index = statement->children().size(); index > 0; --index)
    {
        const std::size_t childIndex = index - 1;
        patternWork.push_back(
            PatternWork{statement->children()[childIndex], (*elements)[childIndex], std::to_string(childIndex)});
    }
    while (!patternWork.empty())
    {
        PatternWork work = std::move(patternWork.back());
        patternWork.pop_back();
        if (handleDeconstructionPatternShape(work, patternWork, diagnostics))
        {
            continue;
        }
        const std::size_t before = locals_.size();
        declareDeconstructionPatternBinding(work, declaredHere, methodMemberOrdinal, scopeOrdinal, diagnostics);
        if (locals_.size() != before &&
            (typeKeyIsViewLike(locals_.back().typeKey) || tupleTypeKeyContainsView(locals_.back().typeKey)))
        {
            MethodLocalSymbol& local = locals_.back();
            collectViewSourceFields(local, statement->first(), scopeOrdinal);
            // Experimental direct parameter provenance; no completeness claim.
            if (prototypeTupleOrigin.has_value() && prototypeTupleOrigin->kind == ScopeNameKind::Parameter)
            {
                local.prototypeTupleViewParameter = prototypeTupleOrigin->semanticOrdinal;
            }
            if (const auto root = viewRootLocalOfExpression(statement->first(), scopeOrdinal); root.has_value())
            {
                local.viewRootLocalName = *root;
            }
        }
    }
}

void ProjectMethodBodyModel::analyzeIfStatement(const ast::AstNode* statement, std::size_t methodMemberOrdinal,
                                                std::size_t scopeOrdinal, diagnostics::DiagnosticEngine& diagnostics)
{
    // CC1-200. Este case ya hacia lo correcto a mano; ahora lo hace a traves de las dos
    // funciones compartidas. El cambio no altera su comportamiento -- es literalmente el
    // mismo capture / restore(entry) / analizar / capture / restore(join) -- y ese es el
    // punto: `?:`, `&&` y `||` estaban rotos porque tenian que ACORDARSE de repetir este
    // patron, y no se acordaron. La cadena `else if` conserva ese orden, pero guarda cada
    // thenState en heap y deshace los joins de adentro hacia afuera; no vuelve a invocar
    // analyzeStatement sobre si misma.
    const ast::AstNode* currentIf = statement;
    std::vector<OwnershipFlowSnapshot> thenStates;
    while (currentIf != nullptr)
    {
        const ExpressionResult condition =
            analyzeExpression(currentIf->first(), methodMemberOrdinal, scopeOrdinal, diagnostics);
        if (condition.valid && condition.typeKey != "builtin:bool" && condition.typeKey != "builtin:never" &&
            !classifyImportedConditionConversion(condition).exists())
        {
            diagnostics.report(diagnostics::DiagnosticId::InvalidCondition, diagnostics::DiagnosticSeverity::Error,
                               currentIf->first()->range(), "if condition must have type bool");
        }
        const OwnershipFlowSnapshot branchEntry = captureOwnershipFlow();
        OwnershipFlowSnapshot thenEntry = branchEntry;
        OwnershipFlowSnapshot elseEntry = branchEntry;
        if (const auto flow = conditionFlowBySyntax_.find(currentIf->first()); flow != conditionFlowBySyntax_.end())
        {
            thenEntry = flow->second.whenTrue;
            elseEntry = flow->second.whenFalse;
        }
        thenStates.push_back(analyzeBranchState(thenEntry,
                                                [&]
                                                {
                                                    analyzeBlock(currentIf->second(), methodMemberOrdinal, scopeOrdinal,
                                                                 true, diagnostics);
                                                }));
        const ast::AstNode* const elseSyntax = currentIf->third();
        if (elseSyntax != nullptr && elseSyntax->kind() == ast::AstNodeKind::IfStatement)
        {
            restoreOwnershipFlow(elseEntry);
            currentIf = elseSyntax;
            continue;
        }
        OwnershipFlowSnapshot elseState =
            analyzeBranchState(elseEntry,
                               [&]
                               {
                                   if (elseSyntax != nullptr)
                                   {
                                       analyzeBlock(elseSyntax, methodMemberOrdinal, scopeOrdinal, true, diagnostics);
                                   }
                               });
        for (std::size_t index = thenStates.size(); index > 0; --index)
        {
            commitBranchJoin(thenStates[index - 1], elseState);
            elseState = captureOwnershipFlow();
        }
        break;
    }
}

void ProjectMethodBodyModel::analyzeWhileCondition(const ast::AstNode* statement, std::size_t methodMemberOrdinal,
                                                   std::size_t scopeOrdinal, diagnostics::DiagnosticEngine& diagnostics,
                                                   bool isDoWhile)
{
    const ExpressionResult condition =
        analyzeExpression(statement->first(), methodMemberOrdinal, scopeOrdinal, diagnostics);
    if (condition.valid && condition.typeKey != "builtin:bool" && condition.typeKey != "builtin:never" &&
        !classifyImportedConditionConversion(condition).exists())
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidCondition, diagnostics::DiagnosticSeverity::Error,
                           statement->first()->range(),
                           isDoWhile ? "do-while condition must have type bool"
                                     : "while condition must have type bool");
    }
}

OwnershipFlowSnapshot ProjectMethodBodyModel::analyzeWhileBody(const ast::AstNode* statement,
                                                               std::size_t methodMemberOrdinal,
                                                               std::size_t scopeOrdinal,
                                                               diagnostics::DiagnosticEngine& diagnostics,
                                                               LoopContext& loopContext)
{
    loopStack_.push_back(LoopContext{scopeOrdinal,
                                     activeCleanupRegions_.size(),
                                     activeCleanupRegions_.size(),
                                     {},
                                     {},
                                     false,
                                     nullptr,
                                     {},
                                     false,
                                     {}});
    analyzeBlock(statement->second(), methodMemberOrdinal, scopeOrdinal, true, diagnostics);
    const OwnershipFlowSnapshot fallthroughState = captureOwnershipFlow();
    loopContext = std::move(loopStack_.back());
    loopStack_.pop_back();
    std::vector<OwnershipFlowSnapshot> backEdgeStates = std::move(loopContext.continueStates);
    if (fallthroughState.reachable)
    {
        backEdgeStates.push_back(fallthroughState);
    }
    OwnershipFlowSnapshot noBackEdge;
    noBackEdge.reachable = false;
    return joinOwnershipFlows(noBackEdge, backEdgeStates);
}

OwnershipFlowSnapshot ProjectMethodBodyModel::analyzeDoWhileCondition(const ast::AstNode* statement,
                                                                      std::size_t methodMemberOrdinal,
                                                                      std::size_t scopeOrdinal,
                                                                      diagnostics::DiagnosticEngine& diagnostics,
                                                                      const OwnershipFlowSnapshot& backEdgeState)
{
    OwnershipFlowSnapshot afterCondition;
    afterCondition.reachable = false;
    // CC1-212. En un do-while la condicion se evalua DESPUES del cuerpo, sobre el estado que
    // llega por el back-edge. Eso es lo que hace que la condicion pueda leer una variable
    // asignada dentro del cuerpo, que es legal y antes se rechazaba.
    if (backEdgeState.reachable)
    {
        restoreOwnershipFlow(backEdgeState);
        analyzeWhileCondition(statement, methodMemberOrdinal, scopeOrdinal, diagnostics, true);
        return captureOwnershipFlow();
    }
    // Cuerpo que nunca cae ni continua (todas sus salidas retornan o lanzan). La
    // condicion es codigo inalcanzable, pero el HIR va a recorrerla igual, asi que
    // se analiza en una sonda alcanzable desechable -- el mismo patron que usa
    // analyzeBlock para el codigo muerto -- y el estado terminado se restaura.
    const OwnershipFlowSnapshot terminated = captureOwnershipFlow();
    OwnershipFlowSnapshot probe = backEdgeState;
    probe.reachable = true;
    restoreOwnershipFlow(probe);
    analyzeWhileCondition(statement, methodMemberOrdinal, scopeOrdinal, diagnostics, true);
    restoreOwnershipFlow(terminated);
    return afterCondition;
}

void ProjectMethodBodyModel::validateWhileLocalBackEdge(const ast::AstNode* statement,
                                                        const OwnershipFlowSnapshot& loopEntry,
                                                        const OwnershipFlowSnapshot& backEdgeState,
                                                        std::size_t localCountAtBodyEntry,
                                                        diagnostics::DiagnosticEngine& diagnostics) const
{
    for (std::size_t localOrdinal = 0; localOrdinal < localCountAtBodyEntry; ++localOrdinal)
    {
        if (localOrdinal >= locals_.size() || (!locals_[localOrdinal].isRaii && !locals_[localOrdinal].isMoveOnly))
        {
            continue;
        }
        const bool aliveAtEntry = !snapshotLocalHasAnyFlag(loopEntry, localOrdinal, kLocalMoved | kLocalMaybeMoved);
        const bool movedAtBackEdge =
            snapshotLocalHasAnyFlag(backEdgeState, localOrdinal, kLocalMoved | kLocalMaybeMoved);
        if (aliveAtEntry && movedAtBackEdge)
        {
            diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                               statement->range(),
                               "RAII owner '" + locals_[localOrdinal].name +
                                   "' may remain moved across a while-loop back-edge; "
                                   "reinitialize it before the next iteration");
        }
    }
}

void ProjectMethodBodyModel::validateWhileParameterBackEdge(const ast::AstNode* statement,
                                                            const OwnershipFlowSnapshot& loopEntry,
                                                            const OwnershipFlowSnapshot& backEdgeState,
                                                            const ClassMemberSymbol* loopMethod,
                                                            diagnostics::DiagnosticEngine& diagnostics) const
{
    if (loopMethod == nullptr)
    {
        return;
    }
    for (std::size_t parameterOrdinal = 0; parameterOrdinal < loopMethod->parameters.size(); ++parameterOrdinal)
    {
        if (loopMethod->parameters[parameterOrdinal].ownership != sema::OwnershipKind::Owned)
        {
            continue;
        }
        const bool aliveAtEntry =
            !snapshotParameterHasAnyFlag(loopEntry, parameterOrdinal, kParameterMoved | kParameterMaybeMoved);
        const bool movedAtBackEdge =
            snapshotParameterHasAnyFlag(backEdgeState, parameterOrdinal, kParameterMoved | kParameterMaybeMoved);
        if (aliveAtEntry && movedAtBackEdge)
        {
            diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                               statement->range(),
                               "owned parameter '" + loopMethod->parameters[parameterOrdinal].name +
                                   "' may remain moved across a while-loop back-edge; "
                                   "transfer it only on an exiting path");
        }
    }
}

void ProjectMethodBodyModel::validateFnOnceBackEdge(const ast::AstNode* statement, const OwnershipFlowSnapshot& entry,
                                                    const OwnershipFlowSnapshot& back,
                                                    diagnostics::DiagnosticEngine& diagnostics) const
{
    std::unordered_set<std::string> mentionedNames;
    std::vector<const ast::AstNode*> pending{statement};
    std::unordered_set<const ast::AstNode*> visited;
    while (!pending.empty())
    {
        const ast::AstNode* node = pending.back();
        pending.pop_back();
        if (node == nullptr || !visited.insert(node).second)
        {
            continue;
        }
        if (node->kind() == ast::AstNodeKind::IdentifierExpression)
        {
            mentionedNames.insert(std::string(node->text()));
        }
        pending.push_back(node->first());
        pending.push_back(node->second());
        pending.push_back(node->third());
        for (const ast::AstNode* child : node->children())
        {
            pending.push_back(child);
        }
    }
    for (const auto& [local, environments] : entry.fnOnceEnvironments)
    {
        (void)local;
        for (const ast::AstNode* environment : environments)
        {
            if (!back.consumedFnOnceEnvironments.contains(environment) ||
                entry.consumedFnOnceEnvironments.contains(environment))
            {
                continue;
            }
            bool retained = false;
            for (const auto& [backLocal, backEnvironments] : back.fnOnceEnvironments)
            {
                retained |= backLocal < locals_.size() && mentionedNames.contains(locals_[backLocal].name) &&
                            backEnvironments.contains(environment);
            }
            if (!retained)
            {
                continue;
            }
            diagnostics.report(diagnostics::DiagnosticId::NS3020InvalidValueCategory,
                               diagnostics::DiagnosticSeverity::Error, statement->range(),
                               "FnOnce closure may be invoked again across a loop back-edge");
            return;
        }
    }
}

void ProjectMethodBodyModel::validateWhilePartialMoveBackEdge(const ast::AstNode* statement,
                                                              const OwnershipFlowSnapshot& loopEntry,
                                                              const OwnershipFlowSnapshot& backEdgeState,
                                                              diagnostics::DiagnosticEngine& diagnostics) const
{
    std::unordered_set<std::string> entryPartial = loopEntry.partiallyMovedPlaces;
    entryPartial.insert(loopEntry.maybePartiallyMovedPlaces.begin(), loopEntry.maybePartiallyMovedPlaces.end());
    std::unordered_set<std::string> backPartial = backEdgeState.partiallyMovedPlaces;
    backPartial.insert(backEdgeState.maybePartiallyMovedPlaces.begin(), backEdgeState.maybePartiallyMovedPlaces.end());
    for (const std::string& place : backPartial)
    {
        if (entryPartial.contains(place))
        {
            continue;
        }
        diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                           statement->range(),
                           "field path '" + place +
                               "' may remain moved across a while-loop back-edge; "
                               "reinitialize it before the next iteration");
    }
}

OwnershipFlowSnapshot ProjectMethodBodyModel::completeWhileFlow(bool isDoWhile, bool conditionAlwaysTrue,
                                                                const OwnershipFlowSnapshot& loopEntry,
                                                                const OwnershipFlowSnapshot& backEdgeState,
                                                                const OwnershipFlowSnapshot& afterCondition,
                                                                const LoopContext& loopContext) const
{
    // CC1-211. AQUI ESTA LA SEGUNDA DIFERENCIA, y es la que importa para definite
    // assignment: un while puede no ejecutar el cuerpo NI UNA VEZ, asi que su estado
    // posterior parte de `loopEntry`; un do-while SIEMPRE lo ejecuta, asi que ese camino no
    // existe y no debe entrar en el join. Como el join de un conjunto MUST es una
    // interseccion, incluir `loopEntry` en un do-while borraba toda asignacion hecha en el
    // cuerpo.
    OwnershipFlowSnapshot postLoop;
    if (isDoWhile)
    {
        postLoop.reachable = false;
        postLoop = joinOwnershipFlows(postLoop, loopContext.breakStates);
        if (afterCondition.reachable)
        {
            postLoop = joinOwnershipFlow(postLoop, afterCondition);
        }
    }
    else
    {
        // T07-F04. `while (true)` has no zero-iteration/fallthrough edge. Its only
        // reachable successor is an explicit `break`; if none exists, the statement is
        // proven divergent. Ordinary while loops retain the conservative entry edge.
        postLoop.reachable = false;
        if (!conditionAlwaysTrue)
        {
            postLoop = loopEntry;
        }
        postLoop = joinOwnershipFlows(postLoop, loopContext.breakStates);
        if (!conditionAlwaysTrue && backEdgeState.reachable)
        {
            postLoop = joinOwnershipFlow(postLoop, backEdgeState);
        }
    }
    if (isDoWhile && conditionAlwaysTrue)
    {
        OwnershipFlowSnapshot onlyBreaks;
        onlyBreaks.reachable = false;
        postLoop = joinOwnershipFlows(onlyBreaks, loopContext.breakStates);
    }
    return postLoop;
}

void ProjectMethodBodyModel::analyzeWhileStatement(const ast::AstNode* statement, std::size_t methodMemberOrdinal,
                                                   std::size_t scopeOrdinal, diagnostics::DiagnosticEngine& diagnostics)
{
    const std::size_t callCountAtEntry = calls_.size();
    const std::size_t namespaceCallCountAtEntry = namespaceFunctionCalls_.size();
    const std::size_t delegateCountAtEntry = delegateBindings_.size();
    const std::size_t eventCountAtEntry = eventBindings_.size();
    if (arrayReferenceReplaySource_ != nullptr)
    {
        arrayReferenceFlow_.markUnknown();
    }
    const bool isDoWhile = statement->kind() == ast::AstNodeKind::DoWhileStatement;
    const bool conditionAlwaysTrue = statement->first() != nullptr &&
                                     statement->first()->kind() == ast::AstNodeKind::BooleanLiteralExpression &&
                                     statement->first()->tokenKind() == lexer::TokenKind::KwTrue;
    // La condicion se analiza EXACTAMENTE UNA VEZ, aqui para un while y despues del cuerpo
    // para un do-while. Una vez y no cero: aunque el punto en que se analiza sea
    // inalcanzable, el HIR va a recorrer esa sintaxis igual y necesita su binding de tipo.
    if (!isDoWhile)
    {
        analyzeWhileCondition(statement, methodMemberOrdinal, scopeOrdinal, diagnostics, false);
    }
    const OwnershipFlowSnapshot loopEntry = captureOwnershipFlow();
    const std::size_t localCountAtBodyEntry = locals_.size();
    const ClassMemberSymbol* loopMethod = methodSymbol(methodMemberOrdinal);
    LoopContext loopContext;
    const OwnershipFlowSnapshot backEdgeState =
        analyzeWhileBody(statement, methodMemberOrdinal, scopeOrdinal, diagnostics, loopContext);
    OwnershipFlowSnapshot afterCondition;
    afterCondition.reachable = false;
    if (isDoWhile)
    {
        afterCondition =
            analyzeDoWhileCondition(statement, methodMemberOrdinal, scopeOrdinal, diagnostics, backEdgeState);
    }
    if (backEdgeState.reachable)
    {
        LoopFrame::validateViewOutputBackEdge(*this, statement, callCountAtEntry, namespaceCallCountAtEntry,
                                              delegateCountAtEntry, eventCountAtEntry, methodMemberOrdinal,
                                              diagnostics);
        validateWhileLocalBackEdge(statement, loopEntry, backEdgeState, localCountAtBodyEntry, diagnostics);
        validateWhileParameterBackEdge(statement, loopEntry, backEdgeState, loopMethod, diagnostics);
        validateWhilePartialMoveBackEdge(statement, loopEntry, backEdgeState, diagnostics);
        validateFnOnceBackEdge(statement, loopEntry, backEdgeState, diagnostics);
    }
    restoreOwnershipFlow(
        completeWhileFlow(isDoWhile, conditionAlwaysTrue, loopEntry, backEdgeState, afterCondition, loopContext));
}

void ProjectMethodBodyModel::analyzeReturnStatement(const ast::AstNode* statement, std::size_t methodMemberOrdinal,
                                                    std::size_t scopeOrdinal,
                                                    diagnostics::DiagnosticEngine& diagnostics)
{
    // NS304-T06-F02: a generator (Iterator<T> return) ends with `yield break`, not an
    // ordinary value return; reject `return v;` but allow the bare `return;`.
    // EN: Freeze C-05: a `return` inside a lambda belongs to the lambda, not to the generator
    //     that creates it.
    // ES: Congelamiento C-05: un `return` dentro de una lambda es de la lambda, no del
    //     generador que la crea.
    const ClassMemberSymbol* returnMethod = methodSymbol(methodMemberOrdinal);
    if (statement->first() != nullptr && returnMethod != nullptr && !currentLambdaOrdinal_.has_value() &&
        language::iteratorInnerTypeKey(returnMethod->declaredTypeKey).has_value())
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                           statement->first()->range(),
                           "a generator cannot return a value; use yield return or yield break (NS304-T06-F02)");
    }
    // EN: `return move(owner);` ends every local of the callable, views and borrowed locals included, so a
    //     borrow of that owner cannot be used after the move (validateLocalMoveState).
    // ES: `return move(dueno);` termina todo local del callable, vistas y locales prestados incluidos, asi
    //     que un prestamo de ese dueno no puede usarse despues del move (validateLocalMoveState).
    const ast::AstNode* previousReturnMove = directReturnMoveOperand_;
    directReturnMoveOperand_ = statement->first() != nullptr && !currentLambdaOrdinal_.has_value() &&
                                       statement->first()->kind() == ast::AstNodeKind::MoveExpression
                                   ? statement->first()
                                   : nullptr;
    // EN: HN2. `return new T(...);` of a C++ record from a callable that returns a pointer creates the object on the
    //     heap, as a pointer initializer does (HN1). / Un `return new T(...)` de un record C++ en un callable que
    //     devuelve un puntero crea el objeto en el heap (HN1).
    const std::string previousReturnTarget = activeTargetTypeKey_;
    const ast::AstNode* const previousReturnSource = targetTypedSource_;
    const bool heapReturn = statement->first() != nullptr && returnMethod != nullptr &&
                            !currentLambdaOrdinal_.has_value() &&
                            statement->first()->kind() == ast::AstNodeKind::ObjectCreationExpression &&
                            returnMethod->declaredTypeKey.ends_with('*');
    if (heapReturn)
    {
        activeTargetTypeKey_ = returnMethod->declaredTypeKey;
        targetTypedSource_ = statement->first();
    }
    analyzeReturn(statement, methodMemberOrdinal, scopeOrdinal, diagnostics);
    if (heapReturn)
    {
        activeTargetTypeKey_ = previousReturnTarget;
        targetTypedSource_ = previousReturnSource;
    }
    directReturnMoveOperand_ = previousReturnMove;
    recordRequiredConstructorNormalExit(methodMemberOrdinal);
    if (ownershipFlowReachable_)
    {
        checkOutParametersAtExit(methodMemberOrdinal, statement, diagnostics);
    }
    ownershipFlowReachable_ = false;
}

void ProjectMethodBodyModel::analyzeStaticAssertStatement(const ast::AstNode* statement,
                                                          std::size_t methodMemberOrdinal, std::size_t scopeOrdinal,
                                                          diagnostics::DiagnosticEngine& diagnostics)
{
    const ExpressionResult condition =
        analyzeExpression(statement->first(), methodMemberOrdinal, scopeOrdinal, diagnostics);
    if (condition.valid && condition.typeKey != "builtin:bool" && condition.typeKey != "builtin:never")
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidCondition, diagnostics::DiagnosticSeverity::Error,
                           statement->first()->range(), "static_assert condition must have type bool");
    }
}

void ProjectMethodBodyModel::analyzeInlineAssemblyOperand(const ast::AstNode* operand, std::size_t methodMemberOrdinal,
                                                          std::size_t scopeOrdinal,
                                                          diagnostics::DiagnosticEngine& diagnostics)
{
    if (operand->kind() == ast::AstNodeKind::InlineAssemblyInputOperand && operand->first() != nullptr)
    {
        const ExpressionResult input =
            analyzeExpression(operand->first(), methodMemberOrdinal, scopeOrdinal, diagnostics);
        if (operand->auxiliaryText() == "i" && input.valid &&
            (!ProjectTypeConversion::isIntegral(input.typeKey) || !input.integerConstant.has_value()))
        {
            diagnostics.report(diagnostics::DiagnosticId::InvalidInlineAssemblyConstraint,
                               diagnostics::DiagnosticSeverity::Error, operand->first()->range(),
                               "asm immediate input requires a compile-time integral constant");
        }
        else if (operand->auxiliaryText() == "m" && input.valid && !input.addressable)
        {
            diagnostics.report(diagnostics::DiagnosticId::InvalidInlineAssemblyConstraint,
                               diagnostics::DiagnosticSeverity::Error, operand->first()->range(),
                               "asm memory input requires an addressable storage location");
        }
        return;
    }
    if (operand->kind() != ast::AstNodeKind::InlineAssemblyOutputOperand || operand->first() == nullptr)
    {
        return;
    }
    const ast::AstNode* const previousWriteTarget = definiteAssignmentWriteTarget_;
    markAssignmentTarget(operand->first(), scopeOrdinal);
    const ExpressionResult target =
        analyzeExpression(operand->first(), methodMemberOrdinal, scopeOrdinal, diagnostics, false, true, false, true);
    definiteAssignmentWriteTarget_ = previousWriteTarget;
    if (target.valid && !target.assignable)
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidAssignmentTarget, diagnostics::DiagnosticSeverity::Error,
                           operand->first()->range(), "asm output must be a modifiable lvalue");
    }
    else if ((operand->auxiliaryText() == "=m" || operand->auxiliaryText() == "+m") && target.valid &&
             !target.addressable)
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidInlineAssemblyConstraint,
                           diagnostics::DiagnosticSeverity::Error, operand->first()->range(),
                           "asm memory output requires an addressable storage location");
    }
}

void ProjectMethodBodyModel::analyzeInlineAssemblyStatement(const ast::AstNode* statement,
                                                            std::size_t methodMemberOrdinal, std::size_t scopeOrdinal,
                                                            diagnostics::DiagnosticEngine& diagnostics)
{
    for (ast::AstNode* child : statement->children())
    {
        analyzeInlineAssemblyOperand(child, methodMemberOrdinal, scopeOrdinal, diagnostics);
    }
    // Item 298: the project pipeline now has an explicit HIR/MIR representation for the
    // complete validated contract. The standalone frontend keeps its pre-lowering
    // diagnostic until it acquires the same physical backend path.
}

void ProjectMethodBodyModel::analyzeYieldStatement(const ast::AstNode* statement, std::size_t methodMemberOrdinal,
                                                   std::size_t scopeOrdinal, diagnostics::DiagnosticEngine& diagnostics)
{
    // NS304-T06-F02: distinguish a yield inside a generator (declared `Iterator<T>` return)
    // from a yield in an ordinary callable (context error). The productive lowering to a
    // frame/state machine is still T06-F03.
    const ClassMemberSymbol* yieldMethod = methodSymbol(methodMemberOrdinal);
    auto itemInner = yieldMethod != nullptr ? language::iteratorInnerTypeKey(yieldMethod->declaredTypeKey)
                                            : std::optional<std::string_view>{};
    // NS304-T07-F02: an async generator (`AsyncIterator<T,E>`) also yields; the item is T.
    if (!itemInner.has_value() && yieldMethod != nullptr)
    {
        itemInner = language::asyncIteratorInnerTypeKey(yieldMethod->declaredTypeKey);
    }
    if (!itemInner.has_value())
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                           statement->range(),
                           "yield requires a generator whose return type is Iterator<T> (NS304-T06-F02)");
        return;
    }
    // NS304-T06-F02: unify every productive yield to the declared item type.
    if (statement->kind() == ast::AstNodeKind::YieldReturnStatement && statement->first() != nullptr)
    {
        // NS304-T07-F04: a move-only item is transferred once via `move(x)`; the yield
        // operand is a consuming context, so allow the canonical move.
        const ExpressionResult yielded =
            analyzeExpression(statement->first(), methodMemberOrdinal, scopeOrdinal, diagnostics, false, false, true);
        rejectOwnedTemporaryBorrowEscape(yielded, statement->first(), "the yield", diagnostics);
        if (yielded.valid)
        {
            // NS304-T06-F05: a `ref`/`ref mut` item (`ref:<T>`/`refmut:<T>`) yields a
            // reference to a local; the value type is the inner `<T>`.
            const std::string itemType(*itemInner);
            const bool itemByRef = itemType.starts_with("ref:");
            const bool itemByRefMut = itemType.starts_with("refmut:");
            const std::string itemValueType = itemByRef      ? itemType.substr(4)
                                              : itemByRefMut ? itemType.substr(7)
                                                             : itemType;
            if (yielded.typeKey != itemValueType)
            {
                diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                                   statement->first()->range(),
                                   "generator yields '" + yielded.typeKey + "' but its item type is '" +
                                       std::string(*itemInner) + "' (NS304-T06-F02)");
            }
        }
    }
    // NS304-T06-F03: the yield is valid; the productive state-machine lowering is the
    // HIR split (splitGeneratorFunction), no longer a semantic rejection.
}

void ProjectMethodBodyModel::analyzeSuspendStatement(const ast::AstNode* statement, std::size_t methodMemberOrdinal,
                                                     diagnostics::DiagnosticEngine& diagnostics)
{
    // NS304-T05-F09: a bare `yield;` is an explicit suspension point of the async poll.
    const ClassMemberSymbol* suspendMethod = methodSymbol(methodMemberOrdinal);
    if (suspendMethod == nullptr || !suspendMethod->effects.contains(sema::Effect::Async))
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                           statement->range(), "yield requires an async function (NS304-T05-F09)");
    }
    else
    {
        // Record the suspension point so F05 (borrow/pin across suspension) sees it too.
        awaitExpressions_.push_back(statement);
    }
}

bool ProjectMethodBodyModel::analyzeStructuredStatement(const ast::AstNode* statement, std::size_t methodMemberOrdinal,
                                                        std::size_t scopeOrdinal,
                                                        diagnostics::DiagnosticEngine& diagnostics)
{
    switch (statement->kind())
    {
    case ast::AstNodeKind::StaticFieldIterationStatement:
        if (validateStaticFieldIteration(statement, methodMemberOrdinal, diagnostics))
        {
            analyzeBlock(statement->first(), methodMemberOrdinal, scopeOrdinal, true, diagnostics);
        }
        return true;
    case ast::AstNodeKind::BlockStatement:
        analyzeBlock(statement, methodMemberOrdinal, scopeOrdinal, statement->auxiliaryText() != "declaration-list",
                     diagnostics);
        return true;
    case ast::AstNodeKind::VariableDeclarationStatement:
        analyzeVariable(statement, methodMemberOrdinal, scopeOrdinal, diagnostics);
        return true;
    case ast::AstNodeKind::DeconstructionDeclarationStatement:
        analyzeDeconstructionDeclarationStatement(statement, methodMemberOrdinal, scopeOrdinal, diagnostics);
        return true;
    case ast::AstNodeKind::IfStatement:
        analyzeIfStatement(statement, methodMemberOrdinal, scopeOrdinal, diagnostics);
        return true;
    // CC1-210/CC1-211/CC1-212. Los dos bucles COMPARTEN este case, pero ya NO comparten su
    // semantica de flujo: las dos diferencias reales estan marcadas abajo con `isDoWhile`.
    //
    // Por que un solo case y no dos: lo unico que distingue a un do-while de un while son (a)
    // el orden entre cuerpo y condicion y (b) que NO existe el camino de cero iteraciones. Todo
    // lo demas -- el LoopContext, la union de los estados de `continue`, y sobre todo la
    // comprobacion de RAII a traves del back-edge, que son sesenta lineas -- es identico.
    // Duplicarlo daria dos copias de la parte dificil que habria que mantener en paso para
    // siempre, que es exactamente el problema que este milestone existe para reducir.
    //
    // El comentario anterior afirmaba que analizar un do-while como un while era "meramente
    // conservador". Para definite assignment eso era falso en un sentido: incluir el camino de
    // cero iteraciones en una INTERSECCION hacia que una variable asignada solo en el cuerpo NO
    // contara como definitivamente asignada despues del bucle -- rechazaba codigo valido. No era
    // inseguro, pero era incorrecto, y la correccion es esta.
    case ast::AstNodeKind::DoWhileStatement:
    case ast::AstNodeKind::WhileStatement:
        analyzeWhileStatement(statement, methodMemberOrdinal, scopeOrdinal, diagnostics);
        return true;
    case ast::AstNodeKind::ForStatement:
        analyzeFor(statement, methodMemberOrdinal, scopeOrdinal, diagnostics);
        return true;
    case ast::AstNodeKind::ForeachStatement:
        analyzeForeach(statement, methodMemberOrdinal, scopeOrdinal, diagnostics);
        return true;
    case ast::AstNodeKind::SwitchStatement:
        analyzeSwitch(statement, methodMemberOrdinal, scopeOrdinal, diagnostics);
        return true;
    case ast::AstNodeKind::TryStatement:
        analyzeTry(statement, methodMemberOrdinal, scopeOrdinal, diagnostics);
        return true;
    case ast::AstNodeKind::UsingStatement:
        analyzeUsing(statement, methodMemberOrdinal, scopeOrdinal, diagnostics);
        return true;
    default:
        return false;
    }
}

bool ProjectMethodBodyModel::analyzeTerminalStatement(const ast::AstNode* statement, std::size_t methodMemberOrdinal,
                                                      std::size_t scopeOrdinal,
                                                      diagnostics::DiagnosticEngine& diagnostics)
{
    switch (statement->kind())
    {
    case ast::AstNodeKind::ReturnStatement:
        analyzeReturnStatement(statement, methodMemberOrdinal, scopeOrdinal, diagnostics);
        return true;
    case ast::AstNodeKind::ThrowStatement:
        analyzeThrow(statement, methodMemberOrdinal, scopeOrdinal, diagnostics);
        ownershipFlowReachable_ = false;
        return true;
    case ast::AstNodeKind::BreakStatement:
        if (analyzeLoopExit(statement, MethodStructuredExitKind::Break, methodMemberOrdinal, scopeOrdinal, diagnostics))
        {
            ownershipFlowReachable_ = false;
        }
        return true;
    case ast::AstNodeKind::ContinueStatement:
        if (analyzeLoopExit(statement, MethodStructuredExitKind::Continue, methodMemberOrdinal, scopeOrdinal,
                            diagnostics))
        {
            ownershipFlowReachable_ = false;
        }
        return true;
    case ast::AstNodeKind::YieldReturnStatement:
    case ast::AstNodeKind::YieldBreakStatement:
        analyzeYieldStatement(statement, methodMemberOrdinal, scopeOrdinal, diagnostics);
        return true;
    case ast::AstNodeKind::SuspendStatement:
        analyzeSuspendStatement(statement, methodMemberOrdinal, diagnostics);
        return true;
    default:
        return false;
    }
}

bool ProjectMethodBodyModel::analyzeStandaloneStatement(const ast::AstNode* statement, std::size_t methodMemberOrdinal,
                                                        std::size_t scopeOrdinal,
                                                        diagnostics::DiagnosticEngine& diagnostics)
{
    switch (statement->kind())
    {
    case ast::AstNodeKind::StaticAssertStatement:
        analyzeStaticAssertStatement(statement, methodMemberOrdinal, scopeOrdinal, diagnostics);
        return true;
    case ast::AstNodeKind::InlineAssemblyStatement:
        analyzeInlineAssemblyStatement(statement, methodMemberOrdinal, scopeOrdinal, diagnostics);
        return true;
    case ast::AstNodeKind::ExpressionStatement:
    {
        const ExpressionResult expression =
            analyzeExpression(statement->first(), methodMemberOrdinal, scopeOrdinal, diagnostics);
        if (expression.valid && expression.typeKey == "builtin:never")
        {
            ownershipFlowReachable_ = false;
        }
        if (isFreshObjectCreation(statement->first(), expression))
        {
            reportLostOwnership(statement->first(), "a discarded expression", diagnostics);
        }
        // EN: R1 (D6). An owned C/C++ result (project contract Result="Owned") cannot be discarded: it must be
        //     released with its function or kept.
        // ES: R1 (D6). Un resultado C/C++ con dueno (contrato Result="Owned") no puede descartarse: se libera
        //     con su funcion o se conserva.
        if (const auto* call = namespaceFunctionCall(statement->first());
            call != nullptr && call->selectedFunctionOrdinal && namespaceFunctionModel_ != nullptr &&
            *call->selectedFunctionOrdinal < namespaceFunctionModel_->functions().size() &&
            !namespaceFunctionModel_->functions()[*call->selectedFunctionOrdinal].cppOwnedRelease.empty())
        {
            const auto& function = namespaceFunctionModel_->functions()[*call->selectedFunctionOrdinal];
            diagnostics.report(diagnostics::DiagnosticId::InvalidCall, diagnostics::DiagnosticSeverity::Error,
                               statement->first()->range(),
                               "the result of C/C++ function '" + function.name +
                                   "' is owned (project contract Result=\"Owned\"); discarding it leaks it: keep it "
                                   "and release it with '" +
                                   function.cppOwnedRelease + "'");
        }
        return true;
    }
    case ast::AstNodeKind::FunctionDeclaration:
        // NS304-T04-F06: el parser ya produce la funcion local, pero el registro de su nombre
        // en el scope y el analisis de su cuerpo (como callable) estan pendientes.
        diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                           statement->range(),
                           "local functions are parsed but their callable registration is not yet "
                           "implemented (NS304-T04-F06)");
        return true;
    default:
        return false;
    }
}

void ProjectMethodBodyModel::analyzeStatement(const ast::AstNode* statement, std::size_t methodMemberOrdinal,
                                              std::size_t scopeOrdinal, diagnostics::DiagnosticEngine& diagnostics)
{
    if (statement == nullptr)
    {
        return;
    }
    // EN: Array-reference replay: life events and stores are logged against the innermost statement.
    // ES: Replay de referencias en arreglos: eventos de vida y guardados se registran con la sentencia
    //     mas interna.
    const void* previousSite = arrayReferenceEventLog_.site;
    arrayReferenceEventLog_.site = statement;
    if (!analyzeStructuredStatement(statement, methodMemberOrdinal, scopeOrdinal, diagnostics) &&
        !analyzeTerminalStatement(statement, methodMemberOrdinal, scopeOrdinal, diagnostics))
    {
        analyzeStandaloneStatement(statement, methodMemberOrdinal, scopeOrdinal, diagnostics);
    }
    arrayReferenceEventLog_.site = previousSite;
}

std::optional<std::size_t> ProjectMethodBodyModel::exceptionRootTypeOrdinal() const noexcept
{
    return coreExceptionTypeOrdinal_;
}

bool ProjectMethodBodyModel::isExceptionTypeOrdinal(std::size_t typeOrdinal) const noexcept
{
    if (inheritanceModel_ == nullptr)
    {
        return false;
    }
    const std::optional<std::size_t> root = exceptionRootTypeOrdinal();
    return root.has_value() && inheritanceModel_->isClass(typeOrdinal) &&
           inheritanceModel_->isDerivedFrom(typeOrdinal, *root, true);
}

std::size_t ProjectMethodBodyModel::addCatchLocal(const ast::AstNode* catchClause, std::string typeKey,
                                                  std::size_t methodMemberOrdinal, std::size_t scopeOrdinal,
                                                  diagnostics::DiagnosticEngine& diagnostics)
{
    if (catchClause == nullptr || scopeOrdinal >= scopeNames_.size())
    {
        return static_cast<std::size_t>(-1);
    }
    const std::optional<ScopeName> sameScope = lookupScopeNameInScope(scopeOrdinal, catchClause->text());
    if (sameScope.has_value())
    {
        diagnostics.report(diagnostics::DiagnosticId::DuplicateSymbol, diagnostics::DiagnosticSeverity::Error,
                           catchClause->range(),
                           "duplicate catch/local name '" + catchClause->text() + "' in the same scope");
        reportPrevious(sameScope->range, diagnostics, "previous declaration is here");
        return static_cast<std::size_t>(-1);
    }

    MethodLocalSymbol local;
    local.methodMemberOrdinal = methodMemberOrdinal;
    local.scopeOrdinal = scopeOrdinal;
    local.declarationOrdinal = scopes_[scopeOrdinal].localOrdinals.size();
    if (const ClassMemberSymbol* method = methodSymbol(methodMemberOrdinal); method != nullptr)
    {
        local.fileId = method->fileId;
    }
    local.range = catchClause->range();
    local.syntax = catchClause;
    local.name = catchClause->text();
    local.typeKey = std::move(typeKey);
    local.lambdaOrdinal = currentLambdaOrdinal_;
    local.isCatchVariable = true;
    local.caughtExceptionScopeOrdinal = scopeOrdinal;

    const std::size_t localOrdinal = locals_.size();
    const auto typeOrdinal = inheritanceModel_->typeOrdinalForTypeKey(local.typeKey);
    const auto* imported = typeOrdinal ? nameLookup_->cppImportedType(*typeOrdinal) : nullptr;
    if (imported && imported->origin == CppImportedTypeOrigin::CppRecord)
    {
        local.isReference = true;
        local.referenceMutable = true;
        local.referenceLifetimeScopeOrdinal = scopeOrdinal;
        local.referenceEscapeOrigin.kind = MethodEscapeOriginKind::CurrentFrameLocal;
        local.referenceEscapeOrigin.ordinal = localOrdinal;
        local.referenceEscapeOrigin.maximumValidScopeOrdinal = scopeOrdinal;
        local.referencePlaceKey = "L" + std::to_string(localOrdinal);
    }
    locals_.push_back(std::move(local));
    scopes_[scopeOrdinal].localOrdinals.push_back(localOrdinal);
    scopeNames_[scopeOrdinal].push_back(
        ScopeName{ScopeNameKind::Local, catchClause->text(), localOrdinal, catchClause->range()});
    // C7: the exception object is bound by the handler itself, never by user code.
    assignedLocals_.insert(localOrdinal);
    return localOrdinal;
}

std::optional<std::size_t> ProjectMethodBodyModel::disposableTypeOrdinal() const noexcept
{
    return coreDisposableTypeOrdinal_;
}

// EN: Freeze (plan item 136): the known-life classifier. A result carries the borrow of an owned temporary;
//     a local or a parameter carries what its symbol records; a value that is an identifier carries what its
//     local (any) or its parameter (only with `method`) carries.
// ES: Congelamiento (elemento 136 del plan): el clasificador de vida conocida. Un resultado lleva el prestamo
//     de un temporal owned; un local o un parametro lleva lo que registra su simbolo; un valor que es un
//     identificador lleva lo que lleva su local (cualquiera) o su parametro (solo con `method`).
ProjectMethodBodyModel::KnownLifeSources
ProjectMethodBodyModel::knownLifeSourcesOfResult(const ExpressionResult& result) const noexcept
{
    KnownLifeSources sources;
    sources.ownedTemporary = result.valid && result.borrowsOwnedTemporary;
    return sources;
}

ProjectMethodBodyModel::KnownLifeSources
ProjectMethodBodyModel::knownLifeSourcesOfLocal(const MethodLocalSymbol& local) const noexcept
{
    KnownLifeSources sources;
    sources.caughtExceptionScope = local.caughtExceptionScopeOrdinal;
    sources.exceptionLoanParameter = local.loanedExceptionParameterOrdinal;
    sources.scopeObject = local.isScope;
    sources.raiiOwner = local.isRaii;
    sources.moveOnlyOwner = local.isMoveOnly;
    sources.pinned = local.isPinned;
    return sources;
}

ProjectMethodBodyModel::KnownLifeSources
ProjectMethodBodyModel::knownLifeSourcesOfParameter(const MethodParameterSymbol& parameter,
                                                    std::size_t parameterOrdinal) const
{
    KnownLifeSources sources;
    sources.parameter = parameterOrdinal;
    if (parameterIsExceptionLoan(parameter))
    {
        sources.exceptionLoanParameter = parameterOrdinal;
    }
    sources.ownedReferenceParameter = parameter.ownership == sema::OwnershipKind::Owned &&
                                      (isReferenceTypeKey(parameter.typeKey) || parameter.typeKey == "builtin:string");
    return sources;
}

ProjectMethodBodyModel::KnownLifeSources
ProjectMethodBodyModel::knownLifeSourcesOfValue(const ast::AstNode* value, const ClassMemberSymbol* method,
                                                std::size_t scopeOrdinal) const
{
    if (value == nullptr || value->kind() != ast::AstNodeKind::IdentifierExpression)
    {
        return {};
    }
    const std::optional<ScopeName> name = lookupScopeName(scopeOrdinal, value->text());
    if (!name.has_value())
    {
        return {};
    }
    if (name->kind == ScopeNameKind::Local)
    {
        if (name->semanticOrdinal >= locals_.size())
        {
            return {};
        }
        KnownLifeSources sources = knownLifeSourcesOfLocal(locals_[name->semanticOrdinal]);
        sources.local = name->semanticOrdinal;
        return sources;
    }
    if (name->kind != ScopeNameKind::Parameter || method == nullptr ||
        name->semanticOrdinal >= method->parameters.size())
    {
        return {};
    }
    return knownLifeSourcesOfParameter(method->parameters[name->semanticOrdinal], name->semanticOrdinal);
}

std::optional<std::size_t> ProjectMethodBodyModel::caughtExceptionScopeOfValue(const ast::AstNode* value,
                                                                               std::size_t scopeOrdinal) const
{
    // EN: Freeze (plan item 136): the classifier answers.
    // ES: Congelamiento (elemento 136 del plan): responde el clasificador.
    return knownLifeSourcesOfValue(value, nullptr, scopeOrdinal).caughtExceptionScope;
}

bool ProjectMethodBodyModel::scopeIsWithin(std::size_t scope, std::size_t ancestor) const noexcept
{
    std::optional<std::size_t> current = scope;
    while (current.has_value() && *current < scopes_.size())
    {
        if (*current == ancestor)
        {
            return true;
        }
        current = scopes_[*current].parentScopeOrdinal;
    }
    return false;
}

bool ProjectMethodBodyModel::reportCaughtExceptionReturn(const ast::AstNode* value, std::size_t scopeOrdinal,
                                                         diagnostics::DiagnosticEngine& diagnostics) const
{
    if (!caughtExceptionScopeOfValue(value, scopeOrdinal).has_value())
    {
        return false;
    }
    diagnostics.report(diagnostics::DiagnosticId::InvalidReturn, diagnostics::DiagnosticSeverity::Error, value->range(),
                       "the caught exception in '" + value->text() +
                           "' belongs to its catch until the handler "
                           "ends and cannot be returned; return move(...) of the catch variable to take it out");
    return true;
}

bool ProjectMethodBodyModel::rejectCaughtExceptionAssignment(const ast::AstNode* expression,
                                                             const std::optional<std::size_t>& assignmentTargetLocal,
                                                             std::size_t scopeOrdinal,
                                                             diagnostics::DiagnosticEngine& diagnostics)
{
    const std::optional<std::size_t> handler = caughtExceptionScopeOfValue(expression->second(), scopeOrdinal);
    if (!handler.has_value())
    {
        return false;
    }
    // EN: A local of the same handler may hold it; that local is then a caught-exception local too.
    // ES: Un local del mismo handler puede guardarla; ese local tambien queda como local de la
    //     excepcion atrapada.
    if (expression->tokenKind() == TokenKind::Equal && assignmentTargetLocal.has_value() &&
        *assignmentTargetLocal < locals_.size() &&
        scopeIsWithin(locals_[*assignmentTargetLocal].scopeOrdinal, *handler))
    {
        locals_[*assignmentTargetLocal].caughtExceptionScopeOrdinal = *handler;
        return false;
    }
    diagnostics.report(
        diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
        expression->second()->range(),
        "the caught exception in '" + expression->second()->text() +
            "' belongs to its catch until the "
            "handler ends; it cannot be stored where it outlives the handler -- take it out with move(...) "
            "of the catch variable");
    return true;
}

bool ProjectMethodBodyModel::parameterIsExceptionLoan(const MethodParameterSymbol& parameter) const
{
    if (parameter.ownership == sema::OwnershipKind::Owned || inheritanceModel_ == nullptr)
    {
        return false;
    }
    const std::optional<std::size_t> type = inheritanceModel_->typeOrdinalForTypeKey(parameter.typeKey);
    return type.has_value() && isExceptionTypeOrdinal(*type);
}

std::optional<std::size_t> ProjectMethodBodyModel::loanedExceptionParameterOfValue(const ast::AstNode* value,
                                                                                   const ClassMemberSymbol* method,
                                                                                   std::size_t scopeOrdinal) const
{
    // EN: Freeze (plan item 136): the classifier answers.
    // ES: Congelamiento (elemento 136 del plan): responde el clasificador.
    return knownLifeSourcesOfValue(value, method, scopeOrdinal).exceptionLoanParameter;
}

bool ProjectMethodBodyModel::reportExceptionLoanReturn(const ast::AstNode* value, const ClassMemberSymbol& method,
                                                       std::size_t scopeOrdinal,
                                                       diagnostics::DiagnosticEngine& diagnostics) const
{
    if (!loanedExceptionParameterOfValue(value, &method, scopeOrdinal).has_value())
    {
        return false;
    }
    diagnostics.report(diagnostics::DiagnosticId::InvalidReturn, diagnostics::DiagnosticSeverity::Error, value->range(),
                       "the exception in '" + value->text() +
                           "' is a loan from the caller (it may be a caught "
                           "exception) and cannot be returned; declare the parameter owned to take it");
    return true;
}

bool ProjectMethodBodyModel::rejectExceptionLoanAssignment(const ast::AstNode* expression,
                                                           const std::optional<std::size_t>& assignmentTargetLocal,
                                                           std::size_t methodMemberOrdinal, std::size_t scopeOrdinal,
                                                           diagnostics::DiagnosticEngine& diagnostics)
{
    const std::optional<std::size_t> loan =
        loanedExceptionParameterOfValue(expression->second(), methodSymbol(methodMemberOrdinal), scopeOrdinal);
    if (!loan.has_value())
    {
        return false;
    }
    // EN: A local of the same callable may hold it (not one of an enclosing callable); it inherits the loan.
    // ES: Un local del mismo callable puede guardarlo (no uno de un callable exterior); hereda el prestamo.
    if (expression->tokenKind() == TokenKind::Equal && assignmentTargetLocal.has_value() &&
        *assignmentTargetLocal < locals_.size() &&
        locals_[*assignmentTargetLocal].lambdaOrdinal == currentLambdaOrdinal_)
    {
        locals_[*assignmentTargetLocal].loanedExceptionParameterOrdinal = *loan;
        return false;
    }
    diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                       expression->second()->range(),
                       "the exception in '" + expression->second()->text() +
                           "' is a loan from the caller (it may be "
                           "a caught exception); it cannot be stored where it outlives the call -- declare the "
                           "parameter owned to keep it");
    return true;
}

bool ProjectMethodBodyModel::reportRethrowOfMovedCatch(const ast::AstNode* statement, std::size_t scopeOrdinal,
                                                       diagnostics::DiagnosticEngine& diagnostics) const
{
    // EN: The innermost catch scope around the rethrow, and its catch variable.
    // ES: El scope de catch mas interno alrededor del rethrow, y su variable de catch.
    std::optional<std::size_t> current = scopeOrdinal;
    while (current.has_value() && *current < scopes_.size() && scopes_[*current].kind != MethodScopeKind::Catch)
    {
        current = scopes_[*current].parentScopeOrdinal;
    }
    if (!current.has_value() || *current >= scopes_.size())
    {
        return false;
    }
    for (const std::size_t localOrdinal : scopes_[*current].localOrdinals)
    {
        if (localOrdinal >= locals_.size() || !locals_[localOrdinal].isCatchVariable)
        {
            continue;
        }
        if (!movedRaiiLocals_.contains(localOrdinal) && !maybeMovedRaiiLocals_.contains(localOrdinal))
        {
            return false;
        }
        diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                           statement->range(),
                           "throw; rethrows the caught exception, but '" + locals_[localOrdinal].name +
                               "' was moved out of its catch");
        return true;
    }
    return false;
}

std::optional<std::size_t>
ProjectMethodBodyModel::disposableContractMemberOrdinal(std::size_t disposableTypeOrdinalValue) const noexcept
{
    if (interfaceModel_ == nullptr || memberModel_ == nullptr)
    {
        return std::nullopt;
    }
    const InterfaceTypeInfo* info = interfaceModel_->interfaceInfo(disposableTypeOrdinalValue);
    if (info == nullptr)
    {
        return std::nullopt;
    }

    std::optional<std::size_t> result;
    for (const std::size_t memberOrdinal : info->effectiveMethodMemberOrdinals)
    {
        if (memberOrdinal >= memberModel_->members().size())
        {
            continue;
        }
        const ClassMemberSymbol& member = memberModel_->members()[memberOrdinal];
        if (member.kind != ClassMemberKind::Method || member.name != "Dispose" || !member.parameters.empty() ||
            member.declaredTypeKey != "builtin:void" || member.isStatic)
        {
            continue;
        }
        if (result.has_value())
        {
            return std::nullopt;
        }
        result = memberOrdinal;
    }
    return result;
}

std::size_t ProjectMethodBodyModel::addUsingLocal(const ast::AstNode* statement, std::string typeKey,
                                                  std::size_t methodMemberOrdinal, std::size_t scopeOrdinal,
                                                  diagnostics::DiagnosticEngine& diagnostics)
{
    if (statement == nullptr || scopeOrdinal >= scopeNames_.size())
    {
        return static_cast<std::size_t>(-1);
    }
    const std::optional<ScopeName> sameScope = lookupScopeNameInScope(scopeOrdinal, statement->text());
    if (sameScope.has_value())
    {
        diagnostics.report(diagnostics::DiagnosticId::DuplicateSymbol, diagnostics::DiagnosticSeverity::Error,
                           statement->range(),
                           "duplicate using/local name '" + statement->text() + "' in the same scope");
        reportPrevious(sameScope->range, diagnostics, "previous declaration is here");
        return static_cast<std::size_t>(-1);
    }

    MethodLocalSymbol local;
    local.methodMemberOrdinal = methodMemberOrdinal;
    local.scopeOrdinal = scopeOrdinal;
    local.declarationOrdinal = scopes_[scopeOrdinal].localOrdinals.size();
    if (const ClassMemberSymbol* method = methodSymbol(methodMemberOrdinal); method != nullptr)
    {
        local.fileId = method->fileId;
    }
    local.range = statement->range();
    local.syntax = statement;
    local.name = statement->text();
    local.typeKey = std::move(typeKey);
    local.lambdaOrdinal = currentLambdaOrdinal_;

    const std::optional<ScopeName> outer = lookupScopeName(scopeOrdinal, statement->text());
    if (outer.has_value())
    {
        MethodShadowingKind kind = MethodShadowingKind::LocalShadowsLocal;
        if (outer->kind == ScopeNameKind::Parameter)
        {
            kind = MethodShadowingKind::LocalShadowsParameter;
        }
        shadowingEvents_.push_back(
            MethodShadowingEvent{kind, methodMemberOrdinal, scopeOrdinal, statement->text(), statement->range()});
    }
    else if (!memberCandidates(methodMemberOrdinal, statement->text()).empty())
    {
        shadowingEvents_.push_back(MethodShadowingEvent{MethodShadowingKind::LocalShadowsMember, methodMemberOrdinal,
                                                        scopeOrdinal, statement->text(), statement->range()});
    }

    const std::size_t localOrdinal = locals_.size();
    locals_.push_back(std::move(local));
    scopes_[scopeOrdinal].localOrdinals.push_back(localOrdinal);
    scopeNames_[scopeOrdinal].push_back(
        ScopeName{ScopeNameKind::Local, statement->text(), localOrdinal, statement->range()});
    // C7: the foreach element is bound by the loop itself, never by user code.
    assignedLocals_.insert(localOrdinal);
    return localOrdinal;
}

void ProjectMethodBodyModel::finishUsing(const UsingAnalysisState& state)
{
    if (state.cleanupRegionActive)
    {
        activeCleanupRegions_.pop_back();
    }
}

void ProjectMethodBodyModel::analyzeUsing(const ast::AstNode* statement, std::size_t methodMemberOrdinal,
                                          std::size_t scopeOrdinal, diagnostics::DiagnosticEngine& diagnostics)
{
    const std::optional<UsingAnalysisState> state =
        beginUsing(statement, methodMemberOrdinal, scopeOrdinal, diagnostics);
    if (!state.has_value())
    {
        return;
    }
    if (state->body != nullptr)
    {
        analyzeBlock(state->body, methodMemberOrdinal, state->usingScope, false, diagnostics);
    }
    finishUsing(*state);
}

std::optional<ProjectMethodBodyModel::TryAnalysisState>
ProjectMethodBodyModel::beginTry(const ast::AstNode* statement, std::size_t methodMemberOrdinal,
                                 std::size_t scopeOrdinal, diagnostics::DiagnosticEngine& diagnostics)
{
    if (statement == nullptr || memberModel_ == nullptr || nameLookup_ == nullptr || inheritanceModel_ == nullptr)
    {
        return std::nullopt;
    }

    if (statement->children().empty() && statement->second() == nullptr)
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                           statement->range(), "try statement requires at least one catch clause or a finally block");
    }

    std::optional<std::size_t> cleanupRegionOrdinal;
    if (statement->second() != nullptr)
    {
        cleanupRegionOrdinal = createCleanupRegion(MethodCleanupRegionKind::Finally, statement, statement->second(),
                                                   methodMemberOrdinal, scopeOrdinal);
        recordNormalCleanupContinuation(*cleanupRegionOrdinal, statement, methodMemberOrdinal, scopeOrdinal);
        activeCleanupRegions_.push_back(*cleanupRegionOrdinal);
    }

    TryAnalysisState state;
    state.statement = statement;
    state.scopeOrdinal = scopeOrdinal;
    state.cleanupRegionOrdinal = cleanupRegionOrdinal;
    state.tryEntryState = captureOwnershipFlow();
    state.throwStateBegin = throwFlowStates_.size();
    // EN: Freeze C-13: the unfiltered catches of this try cover `throws E` calls in its body
    //     until completeTryBody.
    // ES: Congelamiento C-13: los catch sin filtro de este try cubren las llamadas `throws E`
    //     de su cuerpo hasta completeTryBody.
    activeErrorHandlers_.push_back(tryErrorHandlers(statement));
    return state;
}

void ProjectMethodBodyModel::completeTryBody(TryAnalysisState& state)
{
    if (!activeErrorHandlers_.empty())
    {
        activeErrorHandlers_.pop_back();
    }
    state.tryExitState = captureOwnershipFlow();
    // A catch can observe ownership state from any explicit throw point and, conservatively,
    // from both try entry and normal try exit to account for other potentially-throwing calls.
    state.catchEntryState = joinOwnershipFlow(state.tryEntryState, state.tryExitState);
    for (std::size_t index = state.throwStateBegin; index < throwFlowStates_.size(); ++index)
    {
        state.catchEntryState = joinOwnershipFlow(state.catchEntryState, throwFlowStates_[index]);
    }
    state.joinedExitState = state.tryExitState;
    state.exceptionRoot = exceptionRootTypeOrdinal();
}

MethodExceptionBinding ProjectMethodBodyModel::initializeCatchBinding(const ast::AstNode* catchClause,
                                                                      std::size_t methodMemberOrdinal,
                                                                      std::size_t catchScope) const
{
    MethodExceptionBinding binding;
    binding.kind = MethodExceptionOperationKind::Catch;
    binding.syntax = catchClause;
    binding.methodMemberOrdinal = methodMemberOrdinal;
    binding.scopeOrdinal = catchScope;
    binding.catchAll = catchClause->flag();
    binding.hasFilter = catchClause->second() != nullptr;
    binding.filterAlwaysTrue =
        !binding.hasFilter || (catchClause->second()->kind() == ast::AstNodeKind::BooleanLiteralExpression &&
                               catchClause->second()->tokenKind() == lexer::TokenKind::KwTrue);
    return binding;
}

void ProjectMethodBodyModel::validateCatchType(TryAnalysisState& state, const ast::AstNode* catchClause,
                                               MethodExceptionBinding& binding, std::size_t methodMemberOrdinal,
                                               std::size_t catchScope, diagnostics::DiagnosticEngine& diagnostics)
{
    if (catchClause->flag())
    {
        if (binding.filterAlwaysTrue)
        {
            state.sawCatchAll = true;
        }
        binding.exceptionTypeKey = "<any-exception>";
        return;
    }
    const std::string typeKey = memberModel_->canonicalTypeKey(catchClause->typeSyntax(), *nameLookup_);
    binding.exceptionTypeKey = typeKey;
    const std::optional<std::size_t> typeOrdinal = inheritanceModel_->typeOrdinalForTypeKey(typeKey);
    binding.exceptionTypeOrdinal = typeOrdinal;
    const auto* imported = typeOrdinal ? nameLookup_->cppImportedType(*typeOrdinal) : nullptr;
    const bool cppCatch = imported && imported->origin == CppImportedTypeOrigin::CppRecord;
    if (cppCatch && (imported->isIncomplete || !imported->clangUsr || imported->clangUsr->empty()))
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidType, diagnostics::DiagnosticSeverity::Error,
                           catchClause->range(),
                           "C++ catch type '" + typeKey + "' must be complete and have a Clang identity");
    }
    else if (!cppCatch && !state.exceptionRoot.has_value())
    {
        diagnostics.report(
            diagnostics::DiagnosticId::InvalidType, diagnostics::DiagnosticSeverity::Error, catchClause->range(),
            "NativeSharp.Core.Exception must be declared before typed catch/throw semantics can be used");
    }
    else if (!cppCatch && (!typeOrdinal.has_value() || !isExceptionTypeOrdinal(*typeOrdinal)))
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidType, diagnostics::DiagnosticSeverity::Error,
                           catchClause->range(),
                           "catch type '" + typeKey + "' must be NativeSharp.Core.Exception or derive from it");
    }
    else
    {
        for (const std::size_t previous : state.previousTypedCatchOrdinals)
        {
            const auto* previousImported = nameLookup_->cppImportedType(previous);
            const bool previousCpp = previousImported && previousImported->origin == CppImportedTypeOrigin::CppRecord;
            if (cppCatch != previousCpp)
            {
                continue;
            }
            const bool sameType = *typeOrdinal == previous;
            if (!sameType && (cppCatch || !inheritanceModel_->isDerivedFrom(*typeOrdinal, previous, true)))
            {
                continue;
            }
            diagnostics.report(
                diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error, catchClause->range(),
                "catch type '" + typeKey +
                    "' is unreachable because an earlier catch handles the same or a base exception type");
            break;
        }
        if (binding.filterAlwaysTrue)
        {
            state.previousTypedCatchOrdinals.push_back(*typeOrdinal);
        }
    }
    if (!catchClause->text().empty())
    {
        addCatchLocal(catchClause, typeKey, methodMemberOrdinal, catchScope, diagnostics);
    }
}

void ProjectMethodBodyModel::analyzeCatchFilter(const ast::AstNode* catchClause, const MethodExceptionBinding& binding,
                                                std::size_t methodMemberOrdinal, std::size_t catchScope,
                                                diagnostics::DiagnosticEngine& diagnostics)
{
    if (!binding.hasFilter)
    {
        return;
    }
    const ExpressionResult filter =
        analyzeExpression(catchClause->second(), methodMemberOrdinal, catchScope, diagnostics);
    if (filter.valid && filter.typeKey != "builtin:bool" && filter.typeKey != "builtin:never")
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidCondition, diagnostics::DiagnosticSeverity::Error,
                           catchClause->second()->range(), "catch filter expression must have type bool");
    }
    if (catchClause->second()->kind() == ast::AstNodeKind::BooleanLiteralExpression &&
        catchClause->second()->tokenKind() == lexer::TokenKind::KwFalse)
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                           catchClause->second()->range(),
                           "catch filter is unreachable because its condition is always false");
    }
}

void ProjectMethodBodyModel::activateCatchContext(TryAnalysisState& state, const ast::AstNode* catchClause,
                                                  MethodExceptionBinding binding, std::size_t catchScope)
{
    exceptionBindings_.push_back(std::move(binding));
    ++currentCatchDepth_;
    currentCatchErrorTypes_.push_back(catchClause->flag()
                                          ? (state.exceptionRoot.has_value()
                                                 ? inheritanceModel_->typeKeyForOrdinal(*state.exceptionRoot)
                                                 : std::string{"<any-exception>"})
                                          : memberModel_->canonicalTypeKey(catchClause->typeSyntax(), *nameLookup_));
    state.currentCatchScope = catchScope;
    state.catchContextActive = true;
}

bool ProjectMethodBodyModel::prepareNextCatch(TryAnalysisState& state, const ast::AstNode*& body,
                                              std::size_t methodMemberOrdinal,
                                              diagnostics::DiagnosticEngine& diagnostics)
{
    body = nullptr;
    while (state.nextCatchChild < state.statement->children().size())
    {
        const ast::AstNode* catchClause = state.statement->children()[state.nextCatchChild++];
        if (catchClause == nullptr || catchClause->kind() != ast::AstNodeKind::CatchClause)
        {
            continue;
        }
        const std::size_t catchScope = createScope(MethodScopeKind::Catch, methodMemberOrdinal, state.scopeOrdinal);
        MethodExceptionBinding binding = initializeCatchBinding(catchClause, methodMemberOrdinal, catchScope);
        if (state.sawCatchAll)
        {
            diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                               catchClause->range(),
                               "catch clause is unreachable because a previous catch-all handles every exception");
        }
        validateCatchType(state, catchClause, binding, methodMemberOrdinal, catchScope, diagnostics);
        restoreOwnershipFlow(state.catchEntryState);
        analyzeCatchFilter(catchClause, binding, methodMemberOrdinal, catchScope, diagnostics);
        activateCatchContext(state, catchClause, std::move(binding), catchScope);
        body = catchClause->first();
        return true;
    }
    return false;
}

void ProjectMethodBodyModel::finishCurrentCatch(TryAnalysisState& state)
{
    if (!state.catchContextActive)
    {
        return;
    }
    currentCatchErrorTypes_.pop_back();
    --currentCatchDepth_;
    state.joinedExitState = joinOwnershipFlow(state.joinedExitState, captureOwnershipFlow());
    state.catchContextActive = false;
}

bool ProjectMethodBodyModel::prepareFinally(TryAnalysisState& state, const ast::AstNode*& body)
{
    restoreOwnershipFlow(state.joinedExitState);
    if (state.cleanupRegionOrdinal.has_value())
    {
        activeCleanupRegions_.pop_back();
    }

    body = state.statement->second();
    if (body == nullptr)
    {
        return false;
    }

    state.postTryState = captureOwnershipFlow();
    OwnershipFlowSnapshot finallyInput = state.postTryState;
    if (!finallyInput.reachable)
    {
        finallyInput = state.catchEntryState;
        finallyInput.reachable = true;
    }
    restoreOwnershipFlow(finallyInput);
    finallyStack_.push_back(FinallyContext{*state.cleanupRegionOrdinal, loopStack_.size()});
    state.finallyContextActive = true;
    return true;
}

void ProjectMethodBodyModel::finishFinally(TryAnalysisState& state)
{
    if (!state.finallyContextActive)
    {
        return;
    }
    finallyStack_.pop_back();
    const OwnershipFlowSnapshot finalState = captureOwnershipFlow();
    if (state.postTryState.reachable)
    {
        restoreOwnershipFlow(finalState);
    }
    else
    {
        restoreOwnershipFlow(state.postTryState);
    }
    state.finallyContextActive = false;
}

void ProjectMethodBodyModel::analyzeTry(const ast::AstNode* statement, std::size_t methodMemberOrdinal,
                                        std::size_t scopeOrdinal, diagnostics::DiagnosticEngine& diagnostics)
{
    std::optional<TryAnalysisState> state = beginTry(statement, methodMemberOrdinal, scopeOrdinal, diagnostics);
    if (!state.has_value())
    {
        return;
    }

    analyzeBlock(statement->first(), methodMemberOrdinal, scopeOrdinal, true, diagnostics);
    completeTryBody(*state);

    const ast::AstNode* body = nullptr;
    while (prepareNextCatch(*state, body, methodMemberOrdinal, diagnostics))
    {
        analyzeBlock(body, methodMemberOrdinal, state->currentCatchScope, false, diagnostics);
        finishCurrentCatch(*state);
    }

    if (prepareFinally(*state, body))
    {
        analyzeBlock(body, methodMemberOrdinal, scopeOrdinal, true, diagnostics);
        finishFinally(*state);
    }
}

bool ProjectMethodBodyModel::isCatchLocalExpression(const ast::AstNode* expression, std::size_t scopeOrdinal) const
{
    if (expression == nullptr || expression->kind() != ast::AstNodeKind::IdentifierExpression)
    {
        return false;
    }
    const std::optional<ScopeName> name = lookupScopeName(scopeOrdinal, expression->text());
    if (!name.has_value() || name->kind != ScopeNameKind::Local || name->semanticOrdinal >= locals_.size())
    {
        return false;
    }
    const ast::AstNode* syntax = locals_[name->semanticOrdinal].syntax;
    return syntax != nullptr && syntax->kind() == ast::AstNodeKind::CatchClause;
}

void ProjectMethodBodyModel::validateThrowOwnership(const ast::AstNode* operand, const ExpressionResult& value,
                                                    std::size_t scopeOrdinal,
                                                    diagnostics::DiagnosticEngine& diagnostics)
{
    // EN: Freeze C-01: accepted operands give the exception exactly one owner: a fresh
    //     `new`, a transfer (`move(owner)` or an owned return), or the exception this catch
    //     already owns. Anything else is a borrow, and destroying it in the catch would free an
    //     object that still belongs to someone else.
    // ES: Congelamiento C-01: los operandos aceptados dan a la excepcion un solo dueno: un
    //     `new` recien creado, una transferencia (`move(owner)` o un retorno owned) o la
    //     excepcion que este catch ya posee. Lo demas es un prestamo, y destruirlo en el catch
    //     liberaria un objeto que todavia es de alguien mas.
    if (value.ownershipFreshOwner)
    {
        return;
    }
    if (value.ownershipTransfer && value.ownership == sema::OwnershipKind::Owned)
    {
        return;
    }
    if (isCatchLocalExpression(operand, scopeOrdinal))
    {
        return;
    }
    diagnostics.report(diagnostics::DiagnosticId::LostOwnership, diagnostics::DiagnosticSeverity::Error,
                       operand->range(),
                       "throw hands the exception object to the catch that handles it, and that catch "
                       "destroys it; throw a new object, move(owner), an owned return, or the caught exception");
}

void ProjectMethodBodyModel::analyzeThrow(const ast::AstNode* statement, std::size_t methodMemberOrdinal,
                                          std::size_t scopeOrdinal, diagnostics::DiagnosticEngine& diagnostics)
{
    if (statement == nullptr)
    {
        return;
    }

    MethodExceptionBinding binding;
    binding.syntax = statement;
    binding.methodMemberOrdinal = methodMemberOrdinal;
    binding.scopeOrdinal = scopeOrdinal;

    if (statement->first() == nullptr)
    {
        binding.kind = MethodExceptionOperationKind::Rethrow;
        if (currentCatchDepth_ == 0)
        {
            diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                               statement->range(), "throw; is only valid within a catch block");
        }
        else if (!currentCatchErrorTypes_.empty())
        {
            binding.exceptionTypeKey = currentCatchErrorTypes_.back();
            requireThrownErrorHandled(statement, binding.exceptionTypeKey, methodMemberOrdinal, diagnostics);
        }
        if (currentCatchDepth_ != 0)
        {
            reportRethrowOfMovedCatch(statement, scopeOrdinal, diagnostics);
        }
        exceptionBindings_.push_back(std::move(binding));
        throwFlowStates_.push_back(captureOwnershipFlow());
        return;
    }

    binding.kind = MethodExceptionOperationKind::Throw;
    // EN: Freeze C-01: the throw operand is a consuming context. The catch that handles
    //     the exception owns it and destroys it, so `throw move(owner)` is the way to hand a
    //     raii owner over.
    // ES: Congelamiento C-01: el operando de throw es un contexto que consume. El catch que
    //     maneja la excepcion es su dueno y la destruye, asi que `throw move(owner)` es la forma
    //     de entregar un owner raii.
    const ExpressionResult value =
        analyzeExpression(statement->first(), methodMemberOrdinal, scopeOrdinal, diagnostics,
                          /*allowMethodGroup=*/false, /*allowEvent=*/false, /*allowMove=*/true);
    if (value.valid)
    {
        binding.exceptionTypeKey = value.typeKey;
        if (inheritanceModel_ != nullptr)
        {
            const std::optional<std::size_t> ordinal = inheritanceModel_->typeOrdinalForTypeKey(value.typeKey);
            binding.exceptionTypeOrdinal = ordinal;
            const auto* imported = ordinal && nameLookup_ ? nameLookup_->cppImportedType(*ordinal) : nullptr;
            const bool cppRecord = imported && imported->origin == CppImportedTypeOrigin::CppRecord;
            if (cppRecord)
            {
                if (imported->isIncomplete || !imported->clangUsr || imported->clangUsr->empty())
                {
                    diagnostics.report(diagnostics::DiagnosticId::InvalidType, diagnostics::DiagnosticSeverity::Error,
                                       statement->first()->range(),
                                       "C++ throw value requires a complete imported type with a Clang identity");
                }
                else if (!value.addressable)
                {
                    diagnostics.report(
                        diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                        statement->first()->range(),
                        "throwing a C++ temporary is not yet supported; an addressable value is required");
                }
                else
                {
                    binding.cppThrowValue = true;
                    binding.cppThrowReadonly = value.readonlyReceiver || value.readonlyBorrowedObject;
                }
            }
            else if (!exceptionRootTypeOrdinal().has_value())
            {
                diagnostics.report(diagnostics::DiagnosticId::InvalidType, diagnostics::DiagnosticSeverity::Error,
                                   statement->first()->range(),
                                   "NativeSharp.Core.Exception must be declared before throw semantics can be used");
            }
            else if (!ordinal.has_value() || !isExceptionTypeOrdinal(*ordinal))
            {
                diagnostics.report(diagnostics::DiagnosticId::InvalidType, diagnostics::DiagnosticSeverity::Error,
                                   statement->first()->range(),
                                   "throw operand type '" + value.typeKey +
                                       "' must be NativeSharp.Core.Exception or derive from it");
            }
            // Ownership is only meaningful once the operand is an exception object.
            // La propiedad solo tiene sentido cuando el operando ya es una excepcion.
            else
            {
                validateThrowOwnership(statement->first(), value, scopeOrdinal, diagnostics);
                requireThrownErrorHandled(statement, value.typeKey, methodMemberOrdinal, diagnostics);
            }
        }
    }
    exceptionBindings_.push_back(std::move(binding));
    throwFlowStates_.push_back(captureOwnershipFlow());
}

std::string ProjectMethodBodyModel::delegateErrorTypeKey(std::string_view delegateTypeKey) const
{
    if (const std::optional<language::AnonymousLambdaType> lambdaType =
            language::parseAnonymousLambdaTypeIdentity(delegateTypeKey))
    {
        return lambdaType->signature.errorType;
    }
    if (const std::optional<language::FunctionType> functionType = language::parseFunctionTypeIdentity(delegateTypeKey))
    {
        return functionType->errorType;
    }
    const std::optional<std::size_t> ordinal = delegateTypeOrdinalForTypeKey(delegateTypeKey);
    if (!ordinal.has_value() || nameLookup_ == nullptr || memberModel_ == nullptr ||
        *ordinal >= nameLookup_->namedTypes().size())
    {
        return {};
    }
    const ast::AstNode* syntax = nameLookup_->namedTypes()[*ordinal].syntax;
    return syntax == nullptr || syntax->throwsTypeSyntax() == nullptr
               ? std::string{}
               : memberModel_->canonicalTypeKey(syntax->throwsTypeSyntax(), *nameLookup_);
}

namespace
{
// EN: T08-D13. C volatile contract of the last initializer analyzed for a declared (non-`var`) local; set when the
//     initializer's analysis is complete, so nested declarations inside it cannot overwrite it. Per thread because
//     method bodies are analyzed in parallel waves.
// ES: T08-D13. Contrato C volatile del ultimo inicializador analizado para un local declarado (sin `var`); se fija
//     al terminar su analisis, asi que las declaraciones anidadas no lo pisan. Por hilo, porque los cuerpos se
//     analizan en ondas paralelas.
struct DeclaredInitializerCppVolatile
{
    bool contract = false;
    std::optional<bool> microsoft;
    std::size_t alignment = 0;
};

thread_local DeclaredInitializerCppVolatile declaredInitializerCppVolatile;

// EN: T08-002: copies the volatile pointees of a method signature into its natural `fn*` type. The
//     implicit receiver slot, when present, is never qualified. Effects: fills
//     `signature.parameterPointeeVolatile` (aligned with `signature.parameters`) and
//     `signature.resultPointeeVolatile`. Complexity: O(parameter count).
// ES: T08-002: copia los datos apuntados volatile de la firma de un método a su tipo natural `fn*`.
//     La ranura del receptor implícito, si existe, nunca está calificada. Efectos: llena
//     `signature.parameterPointeeVolatile` (alineado con `signature.parameters`) y
//     `signature.resultPointeeVolatile`. Complejidad: O(número de parámetros).
void appendMethodPointeeVolatileFlags(language::FunctionType& signature, const ClassMemberSymbol& method)
{
    if (method.hasImplicitThis)
    {
        signature.parameterPointeeVolatile.push_back(false);
    }
    for (const MethodParameterSymbol& parameter : method.parameters)
    {
        signature.parameterPointeeVolatile.push_back(parameter.pointerPointeeVolatile);
    }
    signature.resultPointeeVolatile = method.declaredPointerPointeeVolatile;
    // EN: `const` pointees are copied the same way (T08-002). ES: Los `const` se copian igual (T08-002).
    if (method.hasImplicitThis)
    {
        signature.parameterPointeeReadonly.push_back(false);
    }
    for (const MethodParameterSymbol& parameter : method.parameters)
    {
        signature.parameterPointeeReadonly.push_back(parameter.pointerPointeeReadonly);
    }
    signature.resultPointeeReadonly = method.declaredPointerPointeeReadonly;
}
} // namespace

bool ProjectMethodBodyModel::inferVariableType(std::optional<ExpressionResult>& precomputedVarInitializer,
                                               std::string& varInferredTypeKey, const ast::AstNode* variable,
                                               std::size_t methodMemberOrdinal, std::size_t scopeOrdinal,
                                               diagnostics::DiagnosticEngine& diagnostics, bool isVarInferred)
{
    // `var`: the parser bypasses parseType() entirely for this keyword and hands us a marker
    // TypeSyntax (baseTokenKind() == TokenKind::KwVar) instead -- see Parser::parseVariableDeclaration.
    // Infer the real typeKey from the initializer's own resolved type, analyzed here (before any
    // of the diagnostics below, which all need a real typeKey) with no delegate-target-typing --
    // matching real C#'s restriction that `var` cannot bind a bare lambda or method group, since
    // there is no declared delegate type to bind it against. The resulting ExpressionResult is
    // reused later in this function instead of being re-analyzed.
    if (!isVarInferred)
    {
        return true;
    }
    if (variable->first() == nullptr)
    {
        diagnostics.report(diagnostics::DiagnosticId::ExpectedToken, diagnostics::DiagnosticSeverity::Error,
                           variable->range(), "'var' requires an initializer");
        return false;
    }
    // Pattern lowering is the one compiler-owned producer of `ref var`: it cannot spell the
    // element type before semantic analysis, but it still passes through the ordinary exact-
    // type, mutable-address and escape checks below. Source declarations continue to require
    // `ref <Type> name = ref storage` in the parser, so this inference does not widen syntax.
    //
    // C7 "aggregate initializer": a braced initializer is filled AGAINST a declared type; it
    // has no type of its own to infer from, exactly like a bare lambda or a method group.
    if (variable->first()->kind() == ast::AstNodeKind::AggregateInitializerExpression)
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidType, diagnostics::DiagnosticSeverity::Error,
                           variable->first()->range(),
                           "'var' cannot infer a type from an aggregate initializer; name the struct or "
                           "fixed-array type");
        return false;
    }
    ExpressionResult varInit = analyzeExpression(variable->first(), methodMemberOrdinal, scopeOrdinal, diagnostics,
                                                 /*allowMethodGroup=*/true, /*allowEvent=*/false, /*allowMove=*/true);
    if (!varInit.valid)
    {
        return false;
    }
    // NS304-T04-F07: tipo natural de method group. Un overload UNICO infiere su `fn*`. El
    // typeKey de un method group esta vacio, asi que se comprueba ANTES del chequeo de tipo.
    if (varInit.methodGroup)
    {
        if (varInit.methodCandidates.size() != 1U)
        {
            diagnostics.report(diagnostics::DiagnosticId::InvalidType, diagnostics::DiagnosticSeverity::Error,
                               variable->first()->range(),
                               "a method group with multiple overloads cannot infer a natural callable type; "
                               "use an explicit fn* target");
            return false;
        }
        const ClassMemberSymbol* candidate = methodSymbol(varInit.methodCandidates[0]);
        if (candidate == nullptr || candidate->kind != ClassMemberKind::Method)
        {
            return false;
        }
        language::FunctionType signature;
        if (candidate->hasImplicitThis)
        {
            signature.parameters.emplace_back("abi:this");
        }
        for (const MethodParameterSymbol& parameter : candidate->parameters)
        {
            signature.parameters.push_back(parameter.typeKey);
        }
        signature.result = candidate->declaredTypeKey;
        appendMethodPointeeVolatileFlags(signature, *candidate);
        signature.carrier = language::FunctionCarrier::Pointer;
        signature.callingConvention =
            candidate->isExternC ? language::CallingConvention::C : language::CallingConvention::NativeSharp;
        signature.errorType = candidate->declaredErrorTypeKey;
        signature.lifetime = candidate->returnLifetimeName;
        signature.variadic = candidate->isVariadic;
        signature.isUnsafe = candidate->isUnsafe;
        signature.isNoHeap = candidate->isNoHeap;
        varInferredTypeKey = language::functionTypeIdentity(signature);
        precomputedVarInitializer = std::move(varInit);
        return true;
    }
    if (varInit.typeKey.empty() || varInit.typeKey == "<error>")
    {
        return false;
    }
    if (varInit.typeKey == "builtin:void")
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidType, diagnostics::DiagnosticSeverity::Error,
                           variable->first()->range(), "'var' cannot infer a type from a void-returning expression");
        return false;
    }
    if (varInit.cppFlexibleArrayMember)
    {
        const auto element = ProjectMemberModel::flexibleArrayElementTypeKey(varInit.typeKey);
        if (!varInit.cppFlexibleArrayDecaySafe || !element)
        {
            diagnostics.report(diagnostics::DiagnosticId::InvalidConversion, diagnostics::DiagnosticSeverity::Error,
                               variable->first()->range(), "cannot infer a pointer from this C flexible array member");
            return false;
        }
        varInferredTypeKey = *element + "*";
    }
    else
    {
        varInferredTypeKey = varInit.typeKey;
    }
    precomputedVarInitializer = std::move(varInit);
    return true;
}

bool ProjectMethodBodyModel::inspectVariableLengthArrayModifiers(std::size_t& fixedArrayModifierCount,
                                                                 bool& hasRuntimeExtent, const ast::AstNode* variable,
                                                                 diagnostics::DiagnosticEngine& diagnostics) const
{
    const auto& modifiers = variable->typeSyntax()->modifiers();
    if (std::ranges::any_of(modifiers,
                            [](const ast::TypeModifierSyntax& modifier)
                            {
                                return modifier.kind == ast::TypeModifierSyntaxKind::FlexibleArray;
                            }))
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidType, diagnostics::DiagnosticSeverity::Error,
                           variable->typeSyntax()->range(),
                           "a flexible array is incomplete trailing struct storage and cannot be a local variable");
        return false;
    }
    for (const ast::TypeModifierSyntax& modifier : modifiers)
    {
        if (modifier.kind != ast::TypeModifierSyntaxKind::Array)
        {
            continue;
        }
        ++fixedArrayModifierCount;
        const auto count = ProjectMemberModel::evaluateConstantArrayCount(modifier.arrayCount);
        if (!count.has_value())
        {
            hasRuntimeExtent = true;
        }
        // EN: LKF-505. A constant extent of zero has no storage; it reached LLVM lowering as an
        //     unmappable `T[0]` type instead of a diagnostic, like the field rule gives.
        // ES: LKF-505. Una extension constante cero no tiene almacenamiento; llegaba al lowering
        //     LLVM como tipo `T[0]` no representable en lugar de un diagnostico, como el de campos.
        else if (*count == 0U)
        {
            diagnostics.report(
                diagnostics::DiagnosticId::InvalidArrayCount, diagnostics::DiagnosticSeverity::Error,
                variable->typeSyntax()->range(),
                "a fixed-size array local must have a positive length; a zero-length array has no storage");
            return false;
        }
    }
    return true;
}

bool ProjectMethodBodyModel::resolveVariableLengthArrayShape(std::string& elementTypeKey,
                                                             std::vector<const ast::AstNode*>& extentSyntaxes,
                                                             const ast::AstNode* variable,
                                                             std::size_t fixedArrayModifierCount,
                                                             diagnostics::DiagnosticEngine& diagnostics) const
{
    const auto& modifiers = variable->typeSyntax()->modifiers();
    const bool supportedShape =
        fixedArrayModifierCount != 0 && modifiers.size() >= fixedArrayModifierCount &&
        std::all_of(modifiers.end() - static_cast<std::ptrdiff_t>(fixedArrayModifierCount), modifiers.end(),
                    [](const ast::TypeModifierSyntax& modifier)
                    {
                        return modifier.kind == ast::TypeModifierSyntaxKind::Array;
                    });
    if (!supportedShape)
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidArrayCount, diagnostics::DiagnosticSeverity::Error,
                           variable->typeSyntax()->range(),
                           "a local variable-length array requires its runtime dimensions to be the "
                           "outermost type modifiers");
        return false;
    }
    const std::string declaredKey = memberModel_->canonicalTypeKey(variable->typeSyntax(), *nameLookup_);
    std::size_t elementEnd = declaredKey.size();
    for (std::size_t dimension = 0; dimension < fixedArrayModifierCount; ++dimension)
    {
        const std::size_t extentStart = declaredKey.rfind('[', elementEnd - 1);
        if (extentStart == std::string::npos)
        {
            diagnostics.report(diagnostics::DiagnosticId::InvalidType, diagnostics::DiagnosticSeverity::Error,
                               variable->typeSyntax()->range(),
                               "cannot determine the element type of the variable-length array");
            return false;
        }
        elementEnd = extentStart;
    }
    elementTypeKey = declaredKey.substr(0, elementEnd);
    // Parser stores fixed-array modifiers inside-out so canonical layout is
    // nested correctly. Reverse them back here: runtime evaluation and row-major
    // indexing must follow the dimensions as the programmer wrote them.
    for (auto modifier = modifiers.rbegin(); modifier != modifiers.rend(); ++modifier)
    {
        if (modifier->kind != ast::TypeModifierSyntaxKind::Array)
        {
            break;
        }
        extentSyntaxes.push_back(modifier->arrayCount);
    }
    return true;
}

void ProjectMethodBodyModel::validateVariableLengthArrayElements(
    std::vector<std::string>& extentTypeKeys, const std::string& elementTypeKey,
    const std::vector<const ast::AstNode*>& extentSyntaxes, const ast::AstNode* variable,
    std::size_t methodMemberOrdinal, std::size_t scopeOrdinal, diagnostics::DiagnosticEngine& diagnostics)
{
    for (const ast::AstNode* extentSyntax : extentSyntaxes)
    {
        const ExpressionResult count = analyzeExpression(extentSyntax, methodMemberOrdinal, scopeOrdinal, diagnostics);
        extentTypeKeys.push_back(count.typeKey);
        if (!count.valid || !ProjectTypeConversion::isIntegral(count.typeKey) || count.typeKey == "builtin:bool")
        {
            diagnostics.report(diagnostics::DiagnosticId::InvalidArrayCount, diagnostics::DiagnosticSeverity::Error,
                               extentSyntax != nullptr ? extentSyntax->range() : variable->range(),
                               "every variable-length array dimension must have an integral type");
        }
    }
    if (elementTypeKey == "builtin:void")
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidStackalloc, diagnostics::DiagnosticSeverity::Error,
                           variable->typeSyntax()->range(),
                           "a variable-length array requires an element type with a size; void has none");
    }
    else if (!isErrorType(elementTypeKey) && !elementTypeHasTrivialLifetime(elementTypeKey))
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidStackalloc, diagnostics::DiagnosticSeverity::Error,
                           variable->typeSyntax()->range(),
                           "a variable-length array requires an element type with no destructor and no owned "
                           "fields; '" +
                               elementTypeKey + "' owns a lifetime that raw stack storage cannot discharge");
    }
    if (variable->first() != nullptr)
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                           variable->first()->range(),
                           "a variable-length array declaration cannot have an initializer; initialize its "
                           "elements explicitly");
    }
}

bool ProjectMethodBodyModel::analyzeVariableLengthArray(bool& isVariableLengthArray, std::string& elementTypeKey,
                                                        const ast::AstNode*& countSyntax,
                                                        std::vector<const ast::AstNode*>& extentSyntaxes,
                                                        std::vector<std::string>& extentTypeKeys,
                                                        const ast::AstNode* variable, std::size_t methodMemberOrdinal,
                                                        std::size_t scopeOrdinal,
                                                        diagnostics::DiagnosticEngine& diagnostics, bool isVarInferred)
{
    // NativeSharp item 269 -- a non-constant array extent is meaningful only on a local
    // declaration: `T[length] values;` reserves raw, contiguous storage in the current stack
    // frame.  Constant extents retain the fixed inline-array semantics implemented by item 267.
    //
    // Internally the local is pointer-shaped because the existing raw-indexing and stackalloc
    // pipeline already define precisely the ABI we need.  The explicit VLA marker kept on the
    // local prevents this representation choice from leaking into the source grammar or from
    // enabling variable extents on fields and callable signatures.
    if (isVarInferred || variable->typeSyntax() == nullptr)
    {
        return true;
    }
    std::size_t fixedArrayModifierCount = 0;
    bool hasRuntimeExtent = false;
    if (!inspectVariableLengthArrayModifiers(fixedArrayModifierCount, hasRuntimeExtent, variable, diagnostics))
    {
        return false;
    }
    if (!hasRuntimeExtent)
    {
        return true;
    }
    if (!resolveVariableLengthArrayShape(elementTypeKey, extentSyntaxes, variable, fixedArrayModifierCount,
                                         diagnostics))
    {
        return true;
    }
    countSyntax = extentSyntaxes.front();
    isVariableLengthArray = true;
    validateVariableLengthArrayElements(extentTypeKeys, elementTypeKey, extentSyntaxes, variable, methodMemberOrdinal,
                                        scopeOrdinal, diagnostics);
    return true;
}

bool ProjectMethodBodyModel::classifyVariableReferenceLocal(bool& isPinnedReferenceLocal, bool& isReadonlyReference,
                                                            bool& isPinnedLocal, const ast::AstNode* variable) const
{
    // EN: L-166. A declared `ref readonly T x = ref place;` is the written form of the readonly reference
    //     the foreach and pattern bindings already produce: the local reads the place and the body model
    //     rejects every write through it. Its pinned spelling keeps the pinned behaviour as well.
    // ES: L-166. Un `ref readonly T x = ref lugar;` escrito es la forma declarada de la referencia readonly
    //     que ya producen los enlaces de foreach y de patron: el local lee el lugar y el modelo del cuerpo
    //     rechaza toda escritura por el. Su forma anclada conserva ademas el comportamiento de anclaje.
    const bool isReadonlyDeclaredReference = variable->auxiliaryText() == "local:ref-readonly";
    const bool isPinnedReadonlyDeclaredReference = variable->auxiliaryText() == "local:pinned-ref-readonly";
    isPinnedReferenceLocal = variable->auxiliaryText() == "local:pinned-ref" || isPinnedReadonlyDeclaredReference;
    const bool isReadonlyForeachReference = variable->auxiliaryText() == "local:foreach-ref";
    const bool isMutableForeachReference = variable->auxiliaryText() == "local:foreach-ref-mut";
    const bool isReadonlyPatternReference = variable->auxiliaryText() == "local:pattern-ref";
    const bool isMutablePatternReference = variable->auxiliaryText() == "local:pattern-ref-mut";
    isReadonlyReference = isReadonlyForeachReference || isReadonlyPatternReference || isReadonlyDeclaredReference ||
                          isPinnedReadonlyDeclaredReference;
    isPinnedLocal = variable->auxiliaryText() == "local:pinned" || isPinnedReferenceLocal;
    return variable->auxiliaryText() == "local:ref" || isPinnedReferenceLocal || isReadonlyDeclaredReference ||
           isReadonlyForeachReference || isMutableForeachReference || isReadonlyPatternReference ||
           isMutablePatternReference;
}

bool ProjectMethodBodyModel::analyzeVariablePreamble(
    std::optional<ExpressionResult>& precomputedVarInitializer, std::string& varInferredTypeKey,
    bool& isVariableLengthArray, std::string& variableLengthArrayElementTypeKey,
    const ast::AstNode*& variableLengthArrayCountSyntax,
    std::vector<const ast::AstNode*>& variableLengthArrayExtentSyntaxes,
    std::vector<std::string>& variableLengthArrayExtentTypeKeys, const ast::AstNode* variable,
    std::size_t methodMemberOrdinal, std::size_t scopeOrdinal, diagnostics::DiagnosticEngine& diagnostics,
    bool isVarInferred)
{
    if (!inferVariableType(precomputedVarInitializer, varInferredTypeKey, variable, methodMemberOrdinal, scopeOrdinal,
                           diagnostics, isVarInferred))
    {
        return false;
    }
    return analyzeVariableLengthArray(isVariableLengthArray, variableLengthArrayElementTypeKey,
                                      variableLengthArrayCountSyntax, variableLengthArrayExtentSyntaxes,
                                      variableLengthArrayExtentTypeKeys, variable, methodMemberOrdinal, scopeOrdinal,
                                      diagnostics, isVarInferred);
}

void ProjectMethodBodyModel::validateVariableStorage(const ast::AstNode* variable,
                                                     diagnostics::DiagnosticEngine& diagnostics, bool isStaticLocal,
                                                     bool isReferenceLocal, bool isVariableLengthArray) const
{
    if (isStaticLocal && isReferenceLocal)
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidType, diagnostics::DiagnosticSeverity::Error,
                           variable->range(),
                           "static local cannot be a reference local because its referent may not outlive the module");
    }
    if (isStaticLocal && isVariableLengthArray)
    {
        diagnostics.report(
            diagnostics::DiagnosticId::InvalidType, diagnostics::DiagnosticSeverity::Error, variable->range(),
            "static local cannot be a variable-length array because module storage requires a fixed extent");
    }
}

bool ProjectMethodBodyModel::variableRequiresRaii(const ast::AstNode* variable, std::string_view typeKey,
                                                  bool isForeachEnumerator, bool isDeferValueCapture,
                                                  bool ownedQualifierOwnsStorage, bool managedDelegate) const
{
    // A foreach enumerator has an automatic lifetime whose representation follows the inferred
    // GetEnumerator() result. Reference-shaped results retain the established RAII cleanup path;
    // value-shaped results are ordinary stack locals and therefore allocate nothing.
    // NS304-T06-F07: an iterator enumerator is RAII too (it carries a Drop function pointer).
    const bool foreachEnumeratorNeedsRaii =
        isForeachEnumerator && (isReferenceTypeKey(typeKey) || typeKey == "builtin:string" || managedDelegate ||
                                typeKey.starts_with("iterator:") || typeKey.starts_with("async-iterator:"));
    const bool deferCaptureNeedsRaii =
        isDeferValueCapture && (isReferenceTypeKey(typeKey) || typeKey == "builtin:string" || managedDelegate);
    // RC1: a local of C++ record type holds the object itself; its construction, ownership and single destruction
    //     at the end of its scope do not depend on `raii`, so the keyword is redundant there and does not make the
    //     local an owner of a separate allocation (which would destroy it a second time).
    bool cppRecordValue = false;
    if (nameLookup_ != nullptr && typeKey.starts_with("type:") && !typeKey.ends_with('*'))
    {
        if (const auto ordinal = nameLookup_->typeOrdinalForIdentity(typeKey.substr(5)))
        {
            if (const auto* imported = nameLookup_->cppImportedType(*ordinal))
            {
                cppRecordValue = imported->origin == CppImportedTypeOrigin::CppRecord;
            }
        }
    }
    const bool raiiKeyword = variable->hasModifier(TokenKind::KwRaii) && !cppRecordValue;
    return raiiKeyword || ownedQualifierOwnsStorage || foreachEnumeratorNeedsRaii || deferCaptureNeedsRaii;
}

// CC1: the copy constructor C++ selects for `T x = place;` of a C++ record: `T(T&)` for a modifiable place when
//     the record declares one, else `T(const T&)`. Deleted, factory and inaccessible constructors are not selected;
//     the reason names what makes the copy invalid.
ProjectMethodBodyModel::CppCopyConstructorSelection
ProjectMethodBodyModel::selectCppCopyConstructor(std::string_view typeKey, bool modifiablePlace) const
{
    CppCopyConstructorSelection result;
    result.reason = "C++ type '" + std::string(typeKey.substr(5)) + "' declares no copy constructor";
    if (memberModel_ == nullptr || nameLookup_ == nullptr || !typeKey.starts_with("type:"))
    {
        return result;
    }
    const auto ordinal = nameLookup_->typeOrdinalForIdentity(typeKey.substr(5));
    if (!ordinal)
    {
        return result;
    }
    std::optional<std::size_t> constReference;
    std::optional<std::size_t> mutableReference;
    bool deleted = false;
    bool inaccessible = false;
    for (const std::size_t member : memberModel_->findMembers(*ordinal, ".ctor"))
    {
        if (member >= memberModel_->members().size())
        {
            continue;
        }
        const ClassMemberSymbol& constructor = memberModel_->members()[member];
        if (!constructor.isCppExternal || constructor.cppFactoryConstructor || constructor.parameters.size() != 1)
        {
            continue;
        }
        const MethodParameterSymbol& parameter = constructor.parameters[0];
        if (parameter.pointeeTypeKey != typeKey || parameter.cppRvalueReference)
        {
            continue;
        }
        const bool byConst = parameter.passKind == ParameterPassKind::In;
        const bool byMutable = parameter.passKind == ParameterPassKind::Ref;
        if (!byConst && !byMutable)
        {
            continue;
        }
        if (constructor.cppDeleted)
        {
            deleted = true;
            continue;
        }
        if (constructor.accessibility != ClassMemberAccessibility::Public)
        {
            inaccessible = true;
            continue;
        }
        if (byConst)
        {
            constReference = member;
        }
        else
        {
            mutableReference = member;
        }
    }
    if (modifiablePlace && mutableReference.has_value())
    {
        result.ordinal = mutableReference;
    }
    else if (constReference.has_value())
    {
        result.ordinal = constReference;
    }
    if (result.ordinal.has_value())
    {
        return result;
    }
    if (deleted)
    {
        result.reason = "the copy constructor of C++ type '" + std::string(typeKey.substr(5)) + "' is deleted";
    }
    else if (inaccessible)
    {
        result.reason = "the copy constructor of C++ type '" + std::string(typeKey.substr(5)) + "' is not public";
    }
    else if (mutableReference.has_value())
    {
        result.reason = "the copy constructor of C++ type '" + std::string(typeKey.substr(5)) +
                        "' takes a non-const reference and the source is read-only";
    }
    return result;
}

bool ProjectMethodBodyModel::variableInfersRaiiOwner(const ast::AstNode* variable, std::string_view typeKey,
                                                     sema::OwnershipKind declaredOwnership, bool isStaticLocal,
                                                     bool isReferenceLocal, bool isVariableLengthArray) const
{
    // EN: Freeze (item 141). A fresh class allocation bound directly to an ordinary lexical
    //     local has exactly one natural owner: that local. Give it the established RAII behavior
    //     instead of requiring a keyword whose only purpose would be to repeat the initializer.
    // ES: Congelamiento (elemento 141). Una asignacion nueva de clase ligada directamente a
    //     un local lexico ordinario tiene un unico dueno natural: ese local. Se le da la conducta
    //     RAII existente en vez de exigir una palabra que solo repetiria lo que dice el inicializador.
    if (variable == nullptr || variable->first() == nullptr || declaredOwnership != sema::OwnershipKind::None ||
        isStaticLocal || isReferenceLocal || isVariableLengthArray || variable->hasModifier(TokenKind::KwRaii) ||
        variable->auxiliaryText() == "local:scope" || variable->text().starts_with("$"))
    {
        return false;
    }
    // EN: X2-05. A call that initializes a local of a non-trivial C++ record constructs it in place (a factory
    //     function): the local owns it as it owns `new T(...)`.
    // ES: X2-05. Una llamada que inicializa un local de un record C++ no trivial lo construye en sitio (una funcion
    //     fabrica): el local es su dueno como lo es de `new T(...)`.
    if (variable->first()->kind() == ast::AstNodeKind::CallExpression && cppRecordTypeKey(typeKey) &&
        nameLookup_ != nullptr)
    {
        if (const auto ordinal = nameLookup_->typeOrdinalForIdentity(typeKey.substr(5));
            ordinal && nameLookup_->cppImportedType(*ordinal) != nullptr &&
            // CO2: cppRecordTypeKey is true for any imported type; only a C++ record is constructed in place.
            nameLookup_->cppImportedType(*ordinal)->origin == CppImportedTypeOrigin::CppRecord &&
            !nameLookup_->cppTrivialValueEligible(*ordinal))
        {
            return typeKeyIsOwnable(typeKey);
        }
    }
    return variable->first()->kind() == ast::AstNodeKind::ObjectCreationExpression && typeKeyIsOwnable(typeKey);
}

void ProjectMethodBodyModel::validateVariableQualifiers(const ast::AstNode* variable, std::string_view typeKey,
                                                        diagnostics::DiagnosticEngine& diagnostics,
                                                        sema::OwnershipKind declaredOwnership, bool isReferenceLocal,
                                                        bool isReadonlyReference, bool isForeachEnumerator, bool isRaii,
                                                        bool isBorrowed, bool isVolatile, bool managedDelegate,
                                                        bool raiiOwnsNativeArrayBuffer, const char* ownerSpelling) const
{
    validateVariableStorageQualifiers(variable, typeKey, diagnostics, declaredOwnership, isReferenceLocal,
                                      isReadonlyReference, isRaii, isBorrowed, isVolatile);
    validateVariableLifetimeQualifiers(variable, typeKey, diagnostics, isForeachEnumerator, isRaii, isBorrowed,
                                       managedDelegate, raiiOwnsNativeArrayBuffer, ownerSpelling);
}

void ProjectMethodBodyModel::validateVariableStorageQualifiers(const ast::AstNode* variable, std::string_view typeKey,
                                                               diagnostics::DiagnosticEngine& diagnostics,
                                                               sema::OwnershipKind declaredOwnership,
                                                               bool isReferenceLocal, bool isReadonlyReference,
                                                               bool isRaii, bool isBorrowed, bool isVolatile) const
{
    if (isVolatile && (!ProjectTypeConversion::isNumeric(typeKey) && !ProjectTypeConversion::isPointer(typeKey) &&
                       !isEnumTypeKey(typeKey)))
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidType, diagnostics::DiagnosticSeverity::Error,
                           variable->range(),
                           "volatile local must be a native scalar, enum, or raw pointer; volatile does not "
                           "define aggregate-copy or managed-reference semantics");
    }
    if (isVolatile && (variable->flag() || isRaii || isBorrowed || isReferenceLocal))
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidType, diagnostics::DiagnosticSeverity::Error,
                           variable->range(),
                           "volatile local cannot also be const, raii, owned, borrowed, or a reference local");
    }
    if (isReferenceLocal && ((!isReadonlyReference && variable->flag()) || variable->hasModifier(TokenKind::KwRaii) ||
                             declaredOwnership != sema::OwnershipKind::None))
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidType, diagnostics::DiagnosticSeverity::Error,
                           variable->range(),
                           "a mutable reference local cannot be const, raii, owned, or borrowed; it aliases "
                           "storage without ownership");
    }
    if (isReferenceLocal && variable->first() == nullptr)
    {
        diagnostics.report(
            diagnostics::DiagnosticId::ExpectedToken, diagnostics::DiagnosticSeverity::Error, variable->range(),
            isReadonlyReference ? "readonly reference local requires an initializer naming addressable storage"
                                : "reference local requires an initializer naming mutable addressable storage");
    }
}

void ProjectMethodBodyModel::validateVariableLifetimeQualifiers(const ast::AstNode* variable, std::string_view typeKey,
                                                                diagnostics::DiagnosticEngine& diagnostics,
                                                                bool isForeachEnumerator, bool isRaii, bool isBorrowed,
                                                                bool managedDelegate, bool raiiOwnsNativeArrayBuffer,
                                                                const char* ownerSpelling) const
{
    // T16: a C++ record local holds the object itself and its scope destroys it, so the qualifier names nothing
    //     to own; the diagnostic says so instead of only listing what an owner may be.
    bool cppRecordValue = false;
    if (isRaii && nameLookup_ != nullptr && typeKey.starts_with("type:") && !typeKey.ends_with('*'))
    {
        if (const auto ordinal = nameLookup_->typeOrdinalForIdentity(typeKey.substr(5)))
        {
            if (const auto* imported = nameLookup_->cppImportedType(*ordinal))
            {
                cppRecordValue = imported->origin == CppImportedTypeOrigin::CppRecord;
            }
        }
    }
    if (isRaii && !isReferenceTypeKey(typeKey) && typeKey != "builtin:string" && !managedDelegate &&
        !raiiOwnsNativeArrayBuffer && !typeKey.starts_with("iterator:") && !typeKey.starts_with("async-iterator:"))
    {
        diagnostics.report(
            diagnostics::DiagnosticId::InvalidType, diagnostics::DiagnosticSeverity::Error, variable->range(),
            cppRecordValue ? std::string(ownerSpelling) +
                                 " cannot own a C++ record: a local of C++ record type holds the "
                                 "object itself and the end of its scope destroys it; remove the ownership qualifier"
                           : std::string(ownerSpelling) +
                                 " requires a NativeSharp class/interface reference, managed delegate, native "
                                 "string, or native array buffer");
    }
    // EN: Freeze C-11: a struct enumerator with a non-trivial lifetime is an ordinary value
    //     local of the lowered loop; its scope destroys it on every exit, like any value local.
    // ES: Congelamiento C-11: un enumerador struct con lifetime no trivial es un local de
    //     valor comun del ciclo bajado; su scope lo destruye en cada salida, como a cualquier
    //     local de valor.
    (void)isForeachEnumerator;
    if (isRaii && variable->first() == nullptr)
    {
        diagnostics.report(diagnostics::DiagnosticId::ExpectedToken, diagnostics::DiagnosticSeverity::Error,
                           variable->range(),
                           std::string(ownerSpelling) + " requires an initializer: new T(...), null, or move(other)");
    }
    if (isBorrowed && variable->first() == nullptr)
    {
        diagnostics.report(diagnostics::DiagnosticId::ExpectedToken, diagnostics::DiagnosticSeverity::Error,
                           variable->range(), "borrowed local requires an initializer naming a live owner or borrow");
    }
}

ProjectMethodBodyModel::ExpressionResult ProjectMethodBodyModel::evaluateVariableInitializer(
    std::optional<ExpressionResult>& precomputedVarInitializer, const ast::AstNode* variable, std::string_view typeKey,
    std::size_t methodMemberOrdinal, std::size_t scopeOrdinal, diagnostics::DiagnosticEngine& diagnostics,
    bool isVarInferred, bool isRaii, bool isMoveOnly)
{
    ExpressionResult initializer;
    if (isVarInferred)
    {
        // Already analyzed above (before typeKey existed, so this couldn't happen in the
        // usual typeKey-first order) -- reuse it rather than analyzing the initializer twice.
        initializer = std::move(*precomputedVarInitializer);
        // NS304-T04-F07: el method group natural ya infirio su fn*; convertirlo en un valor
        // delegado real (cell/function pointer) antes de registrar el local.
        if (initializer.methodGroup && isDelegateTypeKey(typeKey))
        {
            initializer = bindMethodGroupToDelegate(variable->first(), initializer, typeKey, methodMemberOrdinal,
                                                    scopeOrdinal, diagnostics);
        }
        return initializer;
    }
    if (variable->first()->kind() == ast::AstNodeKind::AggregateInitializerExpression)
    {
        // C7: a braced initializer has no type of its own -- it is filled AGAINST the
        // declared type, exactly like a lambda is bound against a delegate type just below.
        // LT1: with the declared pointee qualifier of its pointer elements. / Con el calificador declarado.
        const bool previousPointeeReadonly = aggregateArrayPointeeReadonly_;
        aggregateArrayPointeeReadonly_ = variable->typeSyntax() != nullptr && variable->typeSyntax()->isPointeeConst();
        ExpressionResult aggregate = bindAggregateInitializer(variable->first(), std::string(typeKey),
                                                              methodMemberOrdinal, scopeOrdinal, diagnostics, true);
        aggregateArrayPointeeReadonly_ = previousPointeeReadonly;
        return aggregate;
    }
    if (variable->first()->kind() == ast::AstNodeKind::LambdaExpression && isDelegateTypeKey(typeKey))
    {
        return bindLambdaToDelegate(variable->first(), typeKey, methodMemberOrdinal, scopeOrdinal, diagnostics);
    }
    // NS304-T09-F07: expone el tipo declarado al `new()` target-typed del inicializador.
    const std::string previousTargetTypeKey = activeTargetTypeKey_;
    const ast::AstNode* const previousTargetTypedConditional = targetTypedConditional_;
    const ast::AstNode* const previousTargetTypedSource = targetTypedSource_;
    activeTargetTypeKey_ = typeKey;
    targetTypedSource_ = variable->first();
    targetTypedConditional_ =
        variable->first()->kind() == ast::AstNodeKind::ConditionalExpression ? variable->first() : nullptr;
    initializer = analyzeExpression(variable->first(), methodMemberOrdinal, scopeOrdinal, diagnostics,
                                    isDelegateTypeKey(typeKey), false, isRaii || isMoveOnly);
    activeTargetTypeKey_ = previousTargetTypeKey;
    targetTypedConditional_ = previousTargetTypedConditional;
    targetTypedSource_ = previousTargetTypedSource;
    if (initializer.methodGroup && isDelegateTypeKey(typeKey))
    {
        initializer = bindMethodGroupToDelegate(variable->first(), initializer, typeKey, methodMemberOrdinal,
                                                scopeOrdinal, diagnostics);
    }
    declaredInitializerCppVolatile = DeclaredInitializerCppVolatile{
        initializer.pointerPointeeVolatile &&
            (initializer.cppFlexibleArrayMember || initializer.cppVolatilePointeeContract),
        initializer.cppVolatilePointeeMicrosoft, initializer.cppVolatilePointeeAlignment};
    return initializer;
}

bool ProjectMethodBodyModel::isFreshObjectCreation(const ast::AstNode* syntax, const ExpressionResult& result) const
{
    return syntax != nullptr && syntax->kind() == ast::AstNodeKind::ObjectCreationExpression && result.valid &&
           result.ownershipFreshOwner && !result.ownershipTransfer && typeKeyIsOwnable(result.typeKey);
}

void ProjectMethodBodyModel::reportLostOwnership(const ast::AstNode* syntax, std::string_view context,
                                                 diagnostics::DiagnosticEngine& diagnostics) const
{
    diagnostics.report(diagnostics::DiagnosticId::LostOwnership, diagnostics::DiagnosticSeverity::Error,
                       syntax->range(),
                       "the object created by 'new' reaches no owner through " + std::string(context) +
                           " and would leak; store it in a raii or owned local, pass it to an owned parameter, "
                           "or return it through an owned return type");
}

// EN: Freeze (plan item 131a): the value borrows the temporary of an owned-returning call, which the full
//     expression destroys; keeping it in `destination` would leave it pointing at a destroyed object.
// ES: Congelamiento (elemento 131a del plan): el valor toma prestado el temporal de una llamada con retorno
//     owned, que la expresion completa destruye; guardarlo en `destination` lo dejaria apuntando a un objeto
//     destruido.
void ProjectMethodBodyModel::rejectOwnedTemporaryBorrowEscape(const ExpressionResult& value, const ast::AstNode* syntax,
                                                              std::string_view destination,
                                                              diagnostics::DiagnosticEngine& diagnostics) const
{
    if (!knownLifeSourcesOfResult(value).ownedTemporary || syntax == nullptr)
    {
        return;
    }
    // EN: Freeze (plan item 135): a call, `?:` or `??` has no text of its own.
    // ES: Congelamiento (elemento 135 del plan): una llamada, `?:` o `??` no tiene texto propio.
    const std::string shown = syntax->text().empty() ? std::string("the value") : "'" + syntax->text() + "'";
    diagnostics.report(
        diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error, syntax->range(),
        shown +
            " borrows an owned temporary (the result of an owned-returning call or of "
            "'new'), which is destroyed at the end of the full expression, so " +
            std::string(destination) + " cannot keep it; store the temporary in a raii or owned local first");
}

// EN: Freeze C-01 (plan item 115a): `return new T();` from a callable whose return type is not `owned`
//     hands the caller a reference that owns nothing; the object would leak.
// ES: Congelamiento C-01 (elemento 115a del plan): `return new T();` desde un callable cuyo retorno no es
//     `owned` entrega al llamador una referencia que no es dueña de nada; el objeto se perdería.
void ProjectMethodBodyModel::rejectNewToNonOwnedReturn(const ast::AstNode* statement, const ClassMemberSymbol& method,
                                                       const ExpressionResult& value,
                                                       diagnostics::DiagnosticEngine& diagnostics) const
{
    if (method.declaredOwnership == sema::OwnershipKind::Owned || !isFreshObjectCreation(statement->first(), value))
    {
        return;
    }
    reportLostOwnership(statement->first(), "the return of '" + method.name + "', whose return type is not owned",
                        diagnostics);
}

bool ProjectMethodBodyModel::newReachesOrdinaryParameter(const MethodParameterSymbol& parameter,
                                                         const ast::AstNode* argumentSyntax, bool freshOwner,
                                                         bool ownershipTransfer, std::string_view argumentTypeKey) const
{
    return parameter.ownership == sema::OwnershipKind::None && parameter.passKind == ParameterPassKind::Value &&
           !parameter.isParameterPack && argumentSyntax != nullptr &&
           argumentSyntax->kind() == ast::AstNodeKind::ObjectCreationExpression && freshOwner && !ownershipTransfer &&
           typeKeyIsOwnable(argumentTypeKey);
}

void ProjectMethodBodyModel::reportNewToOrdinaryParameter(const ast::AstNode* argumentSyntax,
                                                          const MethodParameterSymbol& parameter,
                                                          std::string_view calleeName,
                                                          diagnostics::DiagnosticEngine& diagnostics) const
{
    // EN: A `__nsc_` callee is a compiler desugaring (the opaque-result factory wraps `return new T()`), not
    //     a parameter the program wrote; its ownership is the rewritten return's, not this rule's.
    // ES: Un llamado `__nsc_` es una traducción del compilador (la fábrica de resultado opaco envuelve
    //     `return new T()`), no un parámetro que escribió el programa; su ownership es el del retorno reescrito.
    if (calleeName.starts_with("__nsc_"))
    {
        return;
    }
    // EN: A generic instantiation is named <name>__g<arity>__<arguments>__h<16 hex>; the message shows <name>.
    // ES: Una instanciacion generica se llama <name>__g<arity>__<arguments>__h<16 hex>; el mensaje muestra <name>.
    const std::size_t generic = calleeName.find("__g");
    const std::size_t hash = calleeName.rfind("__h");
    if (generic != std::string_view::npos && hash != std::string_view::npos && hash > generic &&
        hash + 3U + 16U == calleeName.size())
    {
        calleeName = calleeName.substr(0, generic);
    }
    reportLostOwnership(
        argumentSyntax,
        "the parameter '" + parameter.name + "' of '" + std::string(calleeName) + "', which is not owned", diagnostics);
}

void ProjectMethodBodyModel::validateVariableOwnershipInitializer(
    const ExpressionResult& initializer, const ast::AstNode* variable, std::string_view typeKey,
    std::size_t scopeOrdinal, diagnostics::DiagnosticEngine& diagnostics, bool isMoveOnly, bool isRaii, bool isBorrowed,
    bool isForeachEnumerator, bool managedDelegate, bool raiiOwnsNativeArrayBuffer) const
{
    // Pattern matching materializes one compiler-owned, non-owning snapshot so the governing
    // expression is evaluated once.  It is deliberately not an owner and receives no cleanup;
    // rejecting that snapshot as a user copy makes every lvalue variant unmatchable.  This
    // exemption is restricted to the unspellable temporary prefix emitted by Parser.
    const bool isCompilerGeneratedMatchSnapshot =
        variable->text().starts_with("$__nsc_match_") || variable->text().starts_with("$__nsc_conditional_pattern_");
    const bool isCompilerGeneratedForeachViewSnapshot = variable->text().starts_with("$__foreach_") &&
                                                        variable->text().ends_with("_source") &&
                                                        typeKeyIsViewLike(typeKey);
    if (!variable->text().starts_with("$"))
    {
        rejectOwnedTemporaryBorrowEscape(initializer, variable->first(), "the local '" + variable->text() + "'",
                                         diagnostics);
    }
    // CQ1: also `T x = c ? a : b;` over two places of the record (conditionalOfPlaces).
    // L-100: only copy-construct when the initializer already has the same type as the local; an implicit
    //     conversion (such as `implicit operator std.map<T, U>(MapParam<T, U>)`) produces a fresh value.
    if (isMoveOnly && initializer.valid && initializer.typeKey == typeKey &&
        (initializer.addressable || initializer.conditionalOfPlaces) && !isCompilerGeneratedMatchSnapshot &&
        !isCompilerGeneratedForeachViewSnapshot && variable->first()->kind() != ast::AstNodeKind::MoveExpression)
    {
        // CC1: `T x = place;` of a non-trivial C++ record copy-constructs x from the place, as C++ does, when the
        //     record has a usable copy constructor; otherwise the diagnostic names why the copy is not valid.
        const CppCopyConstructorSelection copy = cppRecordTypeKey(typeKey)
                                                     ? selectCppCopyConstructor(typeKey, initializer.assignable)
                                                     : CppCopyConstructorSelection{};
        if (copy.ordinal.has_value())
        {
            pendingCppCopyConstructor_ = copy.ordinal;
        }
        else
        {
            const std::string remedy = !cppRecordTypeKey(typeKey)
                                           ? "; use move(source)"
                                           : "; " + copy.reason + "; transfer it with move(source)";
            diagnostics.report(diagnostics::DiagnosticId::NS3020InvalidValueCategory,
                               diagnostics::DiagnosticSeverity::Error, variable->first()->range(),
                               "move-only value of type '" + std::string(typeKey) + "' cannot be copied into local '" +
                                   variable->text() + "'" + remedy);
        }
    }
    // EN: Freeze C-01: only a local that can hold the reference copies the owner. A local
    //     of a value type (`int primitive = sum;` through a user conversion) reads it.
    // ES: Congelamiento C-01: solo un local que puede guardar la referencia copia al owner.
    //     Un local de tipo valor (`int primitive = sum;` por una conversion de usuario) lo lee.
    // LKF-005: an owned delegate cell and a native dynamic array are owners like a class reference;
    // a plain local that copies a raii one would alias storage the raii local destroys.
    const bool localHoldsReference = typeKeyIsOwnable(typeKey) || ProjectTypeConversion::isNativeArray(typeKey);
    if (!isRaii && !isBorrowed && localHoldsReference &&
        variable->first()->kind() == ast::AstNodeKind::IdentifierExpression)
    {
        // EN: Freeze (plan item 136): the classifier names the raii owner.
        // ES: Congelamiento (elemento 136 del plan): el clasificador nombra al owner raii.
        const KnownLifeSources source = knownLifeSourcesOfValue(variable->first(), nullptr, scopeOrdinal);
        if (source.raiiOwner)
        {
            diagnostics.report(
                diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                variable->first()->range(),
                "RAII owner '" + locals_[*source.local].name +
                    "' cannot be copied into a non-owning local; Stage 49 requires ownership transfer with move(...)");
        }
    }
    // Stage 52: an "owned"/"borrowed"-returning call whose declared return type is a
    // generic T closed over a plain value type (int, bool, a struct, ...) carries an
    // ownership qualifier that is structurally meaningless for that T -- there is nothing
    // to transfer or to keep alive. Requiring a raii/borrowed destination local in that
    // case would make it impossible to write `int x = list.Pop();` for a generic
    // collection. Only enforce the raii-destination / borrowed-local requirement when the
    // local's own declared type actually needs ownership tracking.
    const NamedTypeDeclaration* localValueType =
        initializer.readonlyBorrowedObject ? namedTypeForTypeKey(typeKey) : nullptr;
    const bool localTypeOwnable =
        isReferenceTypeKey(typeKey) || typeKey == "builtin:string" || managedDelegate || raiiOwnsNativeArrayBuffer ||
        (initializer.readonlyBorrowedObject &&
         (ProjectTypeConversion::isNativeArray(typeKey) ||
          (localValueType != nullptr && localValueType->kind == NamedTypeDeclarationKind::Struct)));
    // EN: Freeze item 141: a direct local initializer `T x = new T()` is an inferred owner and
    //     reaches this validation as RAII. Assignments after declaration remain non-owning.
    // ES: Congelamiento elemento 141: un inicializador local directo `T x = new T()` es un
    //     dueno inferido y llega como RAII. Las asignaciones posteriores siguen sin ser duenas.
    // A `scope` local is itself the owner: its object lives in the frame and dies with it.
    // Un local `scope` es el dueno: su objeto vive en el marco y muere con el.
    if (!isRaii && !variable->text().starts_with("$") && variable->auxiliaryText() != "local:scope" &&
        isFreshObjectCreation(variable->first(), initializer))
    {
        reportLostOwnership(variable->first(), "the non-owning local '" + variable->text() + "'", diagnostics);
    }
    if (!isRaii && initializer.valid && initializer.ownership == sema::OwnershipKind::Owned &&
        initializer.ownershipTransfer && !isBorrowed && localTypeOwnable)
    {
        // A1: as in C and C++, the variable an owned result initializes holds that result: `T x = f();` and
        //     `static T x = f();` own what f transfers, as item 141 makes `T x = new T()` own its object. The
        //     local becomes an inferred owner (raii): destroyed at the end of its scope, or at process exit for a
        //     static local (L-014), moved only with move(...). Reference, pinned, foreach, pattern, scope and
        //     compiler locals, and locals with an ownership qualifier, keep the rule.
        const std::string_view marker = variable->auxiliaryText();
        const bool ordinaryLocal = !variable->text().starts_with("$") && marker != "local:scope" &&
                                   !marker.starts_with("local:ref") && !marker.starts_with("local:pinned") &&
                                   !marker.starts_with("local:foreach") && !marker.starts_with("local:pattern") &&
                                   ownershipKindFromSyntax(variable->typeSyntax()) == sema::OwnershipKind::None;
        if (ordinaryLocal)
        {
            inferredOwnerFromOwnedInitializer_ = true;
        }
        else
        {
            diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                               variable->first()->range(),
                               "owned return value cannot initialize a non-owning local; use a raii owner destination");
        }
    }
    const bool ownedReturningInitializer =
        initializer.valid && initializer.ownership == sema::OwnershipKind::Owned && initializer.ownershipTransfer;
    if (initializer.valid && isRaii && variable->first()->kind() != ast::AstNodeKind::ObjectCreationExpression &&
        variable->first()->kind() != ast::AstNodeKind::PlacementConstructionExpression &&
        variable->first()->kind() != ast::AstNodeKind::NewExpression &&
        variable->first()->kind() != ast::AstNodeKind::MoveExpression &&
        variable->first()->kind() != ast::AstNodeKind::NullLiteralExpression && !ownedReturningInitializer &&
        !initializer.ownershipFreshOwner &&
        !(isForeachEnumerator && (typeKey.starts_with("iterator:") || typeKey.starts_with("async-iterator:"))))
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                           variable->first()->range(),
                           "RAII ownership cannot be copied or borrowed; initialize with new, null, "
                           "move(other), or an owned-returning call");
    }
}

void ProjectMethodBodyModel::analyzeReferenceVariableInitializer(
    MethodEscapeOrigin& pendingReferenceEscapeOrigin, std::string& pendingReferencePlaceKey,
    std::optional<std::size_t>& pendingReferenceReborrowSourceLocalOrdinal, const ExpressionResult& initializer,
    const ast::AstNode* variable, std::string_view typeKey, std::size_t scopeOrdinal,
    diagnostics::DiagnosticEngine& diagnostics, bool isReadonlyReference, bool isPinnedReferenceLocal) const
{
    // NS304-T06-F05/T07-F04: a `ref:`/`refmut:` item IS an addressable reference into the
    // frame (the Current core-op yields the reference, not a copy).
    const bool itemByReference = initializer.typeKey.starts_with("ref:") || initializer.typeKey.starts_with("refmut:");
    std::string initializerReferentType = initializer.typeKey;
    if (initializerReferentType.starts_with("ref:"))
    {
        initializerReferentType = initializerReferentType.substr(4);
    }
    else if (initializerReferentType.starts_with("refmut:"))
    {
        initializerReferentType = initializerReferentType.substr(7);
    }
    if ((!initializer.addressable && !itemByReference) ||
        (!isReadonlyReference && !initializer.assignable && !itemByReference))
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                           variable->first()->range(),
                           isReadonlyReference
                               ? "readonly reference initializer must be an addressable storage location"
                               : "reference-local initializer must be a mutable addressable storage location");
    }
    if (initializerReferentType != typeKey)
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidConversion, diagnostics::DiagnosticSeverity::Error,
                           variable->first()->range(),
                           "reference-local initializer type '" + initializer.typeKey +
                               "' must exactly match declared type '" + std::string(typeKey) + "'");
    }
    pendingReferenceEscapeOrigin = referenceEscapeOriginOfExpression(variable->first(), scopeOrdinal);
    if (!pendingReferenceEscapeOrigin.maximumValidScopeOrdinal.has_value())
    {
        std::size_t rootScope = scopeOrdinal;
        while (scopes_[rootScope].parentScopeOrdinal.has_value())
        {
            rootScope = *scopes_[rootScope].parentScopeOrdinal;
        }
        pendingReferenceEscapeOrigin.maximumValidScopeOrdinal = rootScope;
    }
    if (!scopeContains(*pendingReferenceEscapeOrigin.maximumValidScopeOrdinal, scopeOrdinal))
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                           variable->range(),
                           "reference local lifetime exceeds the lifetime region of its source storage");
    }
    if ((!initializer.addressable && !itemByReference) ||
        (!isReadonlyReference && !initializer.assignable && !itemByReference) || initializerReferentType != typeKey)
    {
        return;
    }
    pendingReferenceReborrowSourceLocalOrdinal = referenceRootLocalOrdinal(variable->first(), scopeOrdinal);
    if (isReadonlyReference)
    {
        return;
    }
    bool placeIsPrecise = true;
    const std::optional<std::string> place = storagePlaceKey(variable->first(), scopeOrdinal, &placeIsPrecise);
    pendingReferencePlaceKey = place.value_or("U");
    // NS304-T07-F04: a second mutable borrow of the same iterator item is rejected
    // while the first one is still live (ref mut aliasing).
    if (itemByReference && place.has_value() && conflictingMutableReference(*place, scopeOrdinal).has_value())
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                           variable->first()->range(),
                           "cannot create another reference to the iterator item while a mutable borrow is still live");
    }
    if (isPinnedReferenceLocal && (!place.has_value() || !placeIsPrecise))
    {
        diagnostics.report(diagnostics::DiagnosticId::NS3020InvalidValueCategory,
                           diagnostics::DiagnosticSeverity::Error, variable->first()->range(),
                           "pin ref requires a statically stable storage place; dynamic or "
                           "unknown projections may relocate their elements");
    }
}

void ProjectMethodBodyModel::validateVariableInitializerConversion(
    const ExpressionResult& initializer, const ast::AstNode* variable, std::string_view typeKey,
    diagnostics::DiagnosticEngine& diagnostics, const language::PointerContract& declaredPointerContract,
    bool declaredPointerPointeeReadonly, bool isVarInferred) const
{
    const ProjectImplicitConversion conversion = classifyImportedFlexibleConversion(initializer, typeKey);
    if (initializer.readonlyBorrowedObject && conversion.userDefinedMemberOrdinal.has_value())
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidConversion, diagnostics::DiagnosticSeverity::Error,
                           variable->first()->range(),
                           "readonly borrowed object cannot invoke an unchecked implicit conversion");
        return;
    }
    // L-078: `sbyte const* p = "text";` points at the literal's static bytes. / Apunta a los bytes del literal.
    if (!conversion.exists() && initializer.typeKey == "string-literal" && declaredPointerPointeeReadonly &&
        (typeKey == "builtin:sbyte*" || typeKey == "builtin:byte*" || typeKey == "builtin:char*"))
    {
        return;
    }
    // EN: BR1. Initializing a trivially copyable C++ base record local from a derived C++ record
    //     (`btVector3 bv = world_origin;` where `vec3 : btVector3`): slice the base subobject via `CppPointerUpcast`.
    // ES: BR1. Inicializar un local de record base C++ trivialmente copiable desde un record derivado copia el
    //     subobjeto base mediante `CppPointerUpcast`.
    if (!conversion.exists() && !isVarInferred && initializer.valid && nameLookup_ != nullptr &&
        typeKey.starts_with("type:") && initializer.typeKey.starts_with("type:"))
    {
        const auto targetOrdinal = nameLookup_->typeOrdinalForIdentity(typeKey.substr(5));
        const auto sourceOrdinal = nameLookup_->typeOrdinalForIdentity(std::string_view(initializer.typeKey).substr(5));
        const auto* targetImported = targetOrdinal ? nameLookup_->cppImportedType(*targetOrdinal) : nullptr;
        const auto* sourceImported = sourceOrdinal ? nameLookup_->cppImportedType(*sourceOrdinal) : nullptr;
        if (targetImported != nullptr && targetImported->origin == CppImportedTypeOrigin::CppRecord &&
            nameLookup_->cppTrivialValueEligible(*targetOrdinal) && sourceImported != nullptr &&
            sourceImported->origin == CppImportedTypeOrigin::CppRecord &&
            nameLookup_->cppTransportValueEligible(*sourceOrdinal))
        {
            const ProjectImplicitConversion upcast =
                classifyImplicit(initializer.typeKey + "*", std::string(typeKey) + "*");
            if (upcast.exists() && upcast.kind == ProjectConversionKind::CppPointerUpcast)
            {
                return;
            }
        }
    }
    // CS1: a runtime string initializes a read-only 8-bit C character pointer local (`sbyte const* p = text;`). The
    //     local owns a NUL-terminated copy of the string's bytes in the declaring frame; the copy lives as long as
    //     the local and is released with the frame (a loop iteration releases its own), as a VLA is. A null string
    //     gives a null pointer. Only the declaration makes the copy: an assignment, a static local and a suspending
    //     callable are rejected, and the copy cannot escape (return, store outside a local alias, capture).
    //     T19: every other form keeps a diagnostic that states the rule and spells the declared pointee const.
    if (!conversion.exists() && initializer.typeKey == "builtin:string" &&
        (typeKey == "builtin:sbyte*" || typeKey == "builtin:byte*" || typeKey == "builtin:char*"))
    {
        const bool byteCharacter = typeKey != "builtin:char*";
        if (byteCharacter && declaredPointerPointeeReadonly && !isVarInferred)
        {
            pendingLocalCStringCopy_ = true;
            return;
        }
        const std::string pointee = std::string(typeKey.substr(8, typeKey.size() - 9));
        const std::string spelled = pointee + (declaredPointerPointeeReadonly ? " const*" : "*");
        const std::string reason =
            !byteCharacter
                ? "the NUL-terminated copy of a string holds its UTF-8 bytes; declare 'sbyte const*' or 'byte const*'"
                : "the NUL-terminated copy of a string is read-only; declare the pointee const ('" + pointee +
                      " const*')";
        diagnostics.report(diagnostics::DiagnosticId::InvalidConversion, diagnostics::DiagnosticSeverity::Error,
                           variable->first()->range(),
                           "cannot initialize local '" + variable->text() + "' of type '" + spelled +
                               "' from a runtime string: " + reason);
        return;
    }
    if (!conversion.exists() && initializer.valid && namespaceFunctionModel_ != nullptr && nameLookup_ != nullptr &&
        typeKey.starts_with("type:") && !typeKey.ends_with('*'))
    {
        const auto ordinal = nameLookup_->typeOrdinalForIdentity(typeKey.substr(5));
        const auto* imported = ordinal ? nameLookup_->cppImportedType(*ordinal) : nullptr;
        if (imported != nullptr && imported->origin == CppImportedTypeOrigin::CppRecord &&
            imported->cppHasConstructorTemplates && imported->clangUsr)
        {
            CppTemplateDeductionRequest request;
            request.syntax = variable;
            request.range = variable->first()->range();
            request.projectOrdinal = imported->projectOrdinal;
            request.qualifiedNames = {"@constructor:" + *imported->clangUsr};
            request.argumentTypeKeys = {initializer.typeKey};
            recordCppTemplateDeductionInCallable(std::move(request));
        }
    }
    if (!conversion.exists() &&
        !reportTupleConversionFailure(initializer.typeKey, typeKey, variable->first()->range(), diagnostics))
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidConversion, diagnostics::DiagnosticSeverity::Error,
                           variable->first()->range(),
                           "cannot initialize local '" + variable->text() + "' of type '" + std::string(typeKey) +
                               "' from '" + initializer.typeKey + "'");
    }
    if (!isVarInferred && ProjectTypeConversion::isPointer(typeKey) && initializer.pointerPointeeReadonly &&
        !declaredPointerPointeeReadonly)
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidConversion, diagnostics::DiagnosticSeverity::Error,
                           variable->first()->range(),
                           "initialization of mutable-pointee pointer '" + variable->text() +
                               "' would discard pointee constness; declare 'T const*' or use const_cast explicitly");
    }
    if (!isVarInferred &&
        method_body_detail::addsNestedPointeeConst(initializer.typeKey, initializer.pointerPointeeReadonly, typeKey,
                                                   declaredPointerPointeeReadonly))
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidConversion, diagnostics::DiagnosticSeverity::Error,
                           variable->first()->range(),
                           "initialization of '" + variable->text() +
                               "': " + method_body_detail::kNestedPointeeConstMessage);
    }
    if (isVarInferred || !ProjectTypeConversion::isPointer(typeKey))
    {
        return;
    }
    const language::PointerContract source{initializer.pointerNullable, !initializer.pointerPointeeReadonly,
                                           initializer.pointerHasProvenance, initializer.pointerKnownAlignment,
                                           initializer.pointerAddressSpace};
    if (!language::pointerContractImplicitlyAssignable(source, declaredPointerContract))
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidConversion, diagnostics::DiagnosticSeverity::Error,
                           variable->first()->range(),
                           "pointer initializer does not satisfy the declared nullability, mutability, "
                           "provenance, alignment, or address-space contract");
    }
}

void ProjectMethodBodyModel::configureBorrowedVariableSource(MethodLocalBorrowBinding& borrow, const ScopeName& source,
                                                             const ast::AstNode* variable,
                                                             std::size_t methodMemberOrdinal, std::size_t scopeOrdinal,
                                                             diagnostics::DiagnosticEngine& diagnostics) const
{
    if (source.kind == ScopeNameKind::Local && source.semanticOrdinal < locals_.size())
    {
        const MethodLocalSymbol& sourceLocal = locals_[source.semanticOrdinal];
        borrow.sourceLocalOrdinal = source.semanticOrdinal;
        const auto sourceType = namedTypeOrdinalForTypeKey(sourceLocal.typeKey);
        const bool frameClassOwner = sourceLocal.isScope && !sourceLocal.isStatic && !sourceLocal.isReference &&
                                     sourceLocal.syntax != nullptr && sourceLocal.syntax->first() == nullptr &&
                                     scopeContains(sourceLocal.scopeOrdinal, scopeOrdinal) &&
                                     sourceLocal.methodMemberOrdinal == methodMemberOrdinal && nameLookup_ != nullptr &&
                                     sourceType.has_value() && *sourceType < nameLookup_->namedTypes().size() &&
                                     nameLookup_->namedTypes()[*sourceType].kind == NamedTypeDeclarationKind::Class;
        if (sourceLocal.isRaii || frameClassOwner)
        {
            borrow.sourceKind = MethodLocalBorrowSourceKind::OwnerLocal;
            borrow.sourceOwnerLocalOrdinal = source.semanticOrdinal;
            borrow.maximumValidScopeOrdinal = sourceLocal.scopeOrdinal;
        }
        else if (sourceLocal.ownership == sema::OwnershipKind::Borrowed &&
                 sourceLocal.localBorrowBindingOrdinal.has_value() &&
                 *sourceLocal.localBorrowBindingOrdinal < localBorrowBindings_.size())
        {
            const MethodLocalBorrowBinding& sourceBorrow = localBorrowBindings_[*sourceLocal.localBorrowBindingOrdinal];
            borrow.sourceKind = MethodLocalBorrowSourceKind::BorrowedLocal;
            borrow.sourceOwnerLocalOrdinal = sourceBorrow.sourceOwnerLocalOrdinal;
            borrow.sourceOwnerParameterOrdinal = sourceBorrow.sourceOwnerParameterOrdinal;
            borrow.possibleSourceOwnerLocalOrdinals = sourceBorrow.possibleSourceOwnerLocalOrdinals;
            borrow.possibleSourceOwnerParameterOrdinals = sourceBorrow.possibleSourceOwnerParameterOrdinals;
            borrow.maximumValidScopeOrdinal = sourceBorrow.maximumValidScopeOrdinal;
        }
        else
        {
            diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                               variable->first()->range(),
                               "borrowed local source '" + sourceLocal.name +
                                   "' is not a RAII owner or borrowed local");
        }
        return;
    }
    if (source.kind != ScopeNameKind::Parameter)
    {
        return;
    }
    const ClassMemberSymbol* method = methodSymbol(methodMemberOrdinal);
    if (method == nullptr || source.semanticOrdinal >= method->parameters.size())
    {
        return;
    }
    const MethodParameterSymbol& parameter = method->parameters[source.semanticOrdinal];
    borrow.sourceParameterOrdinal = source.semanticOrdinal;
    std::size_t rootScope = scopeOrdinal;
    while (scopes_[rootScope].parentScopeOrdinal.has_value())
    {
        rootScope = *scopes_[rootScope].parentScopeOrdinal;
    }
    borrow.maximumValidScopeOrdinal = rootScope;
    if (parameter.ownership == sema::OwnershipKind::Owned)
    {
        borrow.sourceKind = MethodLocalBorrowSourceKind::OwnedParameter;
        borrow.sourceOwnerParameterOrdinal = source.semanticOrdinal;
    }
    else if (parameter.ownership == sema::OwnershipKind::Borrowed)
    {
        borrow.sourceKind = MethodLocalBorrowSourceKind::BorrowedParameter;
        borrow.sourceOwnerParameterOrdinal = source.semanticOrdinal;
    }
    else
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                           variable->first()->range(),
                           "borrowed local source parameter '" + parameter.name +
                               "' must be declared owned or borrowed");
    }
}

void ProjectMethodBodyModel::analyzeBorrowedVariableInitializer(
    std::optional<MethodLocalBorrowBinding>& pendingLocalBorrow, const ExpressionResult& initializer,
    const ast::AstNode* variable, std::string_view typeKey, std::size_t methodMemberOrdinal, std::size_t scopeOrdinal,
    diagnostics::DiagnosticEngine& diagnostics, bool isRaii, bool raiiBorrowedElementArray) const
{
    if (raiiBorrowedElementArray)
    {
        return;
    }
    if (isRaii)
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                           variable->range(), "a borrowed local cannot also be declared raii");
        return;
    }
    // A single checked field argument may be the source of a borrowed result.
    // Keep the owner alive for the local; the field projection is recorded below.
    const ast::AstNode* invocation = variable->first();
    if (initializer.valid && initializer.ownership == sema::OwnershipKind::Borrowed && invocation != nullptr &&
        invocation->kind() == ast::AstNodeKind::CallExpression && invocation->children().size() == 1 &&
        memberModel_ != nullptr)
    {
        const ast::AstNode* argument = invocation->children()[0];
        const MethodCallBinding* call = callBinding(invocation, methodMemberOrdinal);
        const NamespaceFunctionCallBinding* function = namespaceFunctionCall(invocation);
        const bool receiverFree =
            (call != nullptr && call->staticCall && call->resolution == MethodCallResolutionKind::Resolved) ||
            (function != nullptr && !function->forwardedReceiver &&
             function->resolution == MethodCallResolutionKind::Resolved);
        if (receiverFree && argument != nullptr && argument->kind() == ast::AstNodeKind::MemberExpression &&
            argument->first() != nullptr && argument->first()->kind() == ast::AstNodeKind::IdentifierExpression)
        {
            const auto owner = lookupScopeName(scopeOrdinal, argument->first()->text());
            const MethodNameBinding* field = nameBinding(argument, methodMemberOrdinal);
            const MethodExpressionTypeBinding* source = expressionTypeBinding(argument, methodMemberOrdinal);
            if (owner.has_value() && owner->kind == ScopeNameKind::Local && owner->semanticOrdinal < locals_.size() &&
                locals_[owner->semanticOrdinal].isRaii &&
                scopeContains(locals_[owner->semanticOrdinal].scopeOrdinal, scopeOrdinal) && field != nullptr &&
                field->kind == MethodNameBindingKind::ExplicitObjectField &&
                field->candidateMemberOrdinals.size() == 1 &&
                field->candidateMemberOrdinals[0] < memberModel_->members().size() &&
                memberModel_->members()[field->candidateMemberOrdinals[0]].declaredOwnership ==
                    sema::OwnershipKind::Owned &&
                source != nullptr && source->ownership == sema::OwnershipKind::Borrowed &&
                source->ownershipSourceLocalOrdinal == owner->semanticOrdinal)
            {
                MethodLocalBorrowBinding borrow;
                borrow.syntax = variable;
                borrow.methodMemberOrdinal = methodMemberOrdinal;
                borrow.creationScopeOrdinal = scopeOrdinal;
                borrow.typeKey = typeKey;
                borrow.sourceKind = MethodLocalBorrowSourceKind::OwnerLocal;
                borrow.sourceLocalOrdinal = owner->semanticOrdinal;
                borrow.sourceOwnerLocalOrdinal = owner->semanticOrdinal;
                borrow.possibleSourceOwnerLocalOrdinals.push_back(owner->semanticOrdinal);
                borrow.maximumValidScopeOrdinal = locals_[owner->semanticOrdinal].scopeOrdinal;
                pendingLocalBorrow = std::move(borrow);
                return;
            }
        }
    }
    // Foreach synthesizes a source snapshot and an element binding. Preserve the
    // already-checked owner when either is derived from a readonly borrowed array.
    const bool foreachBorrow = (variable->text().starts_with("$__foreach_") && variable->text().ends_with("_source")) ||
                               variable->auxiliaryText() == "local:foreach-readonly-borrow" ||
                               variable->auxiliaryText() == "local:foreach-ref";
    const auto foreachSource = initializer.borrowedLocalOrdinal.has_value() ? initializer.borrowedLocalOrdinal
                                                                            : initializer.ownershipSourceLocalOrdinal;
    if (foreachBorrow && initializer.valid && initializer.readonlyBorrowedObject && foreachSource.has_value() &&
        *foreachSource < locals_.size())
    {
        const auto source = lookupScopeName(scopeOrdinal, locals_[*foreachSource].name);
        if (source.has_value() && source->kind == ScopeNameKind::Local && source->semanticOrdinal == *foreachSource)
        {
            MethodLocalBorrowBinding borrow;
            borrow.syntax = variable;
            borrow.methodMemberOrdinal = methodMemberOrdinal;
            borrow.creationScopeOrdinal = scopeOrdinal;
            borrow.typeKey = typeKey;
            if (locals_[*foreachSource].isMoveOnly &&
                locals_[*foreachSource].ownership != sema::OwnershipKind::Borrowed)
            {
                borrow.sourceKind = MethodLocalBorrowSourceKind::OwnerLocal;
                borrow.sourceLocalOrdinal = *foreachSource;
                borrow.sourceOwnerLocalOrdinal = *foreachSource;
                borrow.possibleSourceOwnerLocalOrdinals.push_back(*foreachSource);
                borrow.maximumValidScopeOrdinal = locals_[*foreachSource].scopeOrdinal;
            }
            else
            {
                configureBorrowedVariableSource(borrow, *source, variable, methodMemberOrdinal, scopeOrdinal,
                                                diagnostics);
            }
            if ((borrow.sourceOwnerLocalOrdinal.has_value() || borrow.sourceOwnerParameterOrdinal.has_value()) &&
                scopeContains(borrow.maximumValidScopeOrdinal, scopeOrdinal))
            {
                pendingLocalBorrow = std::move(borrow);
                return;
            }
        }
    }
    // A readonly field of a checked borrowed local retains that local's region
    // and the owner's region. Restrict this to an actual field of an identifier;
    // arbitrary calls, properties and temporaries need their own lifetime proof.
    if (initializer.valid && initializer.readonlyBorrowedObject && variable->first() != nullptr &&
        variable->first()->kind() == ast::AstNodeKind::MemberExpression && variable->first()->first() != nullptr &&
        variable->first()->first()->kind() == ast::AstNodeKind::IdentifierExpression)
    {
        const MethodNameBinding* field = nameBinding(variable->first(), methodMemberOrdinal);
        const auto source = lookupScopeName(scopeOrdinal, variable->first()->first()->text());
        const ClassMemberSymbol* caller = methodSymbol(methodMemberOrdinal);
        if (field != nullptr && field->kind == MethodNameBindingKind::ExplicitObjectField && source.has_value() &&
            source->kind == ScopeNameKind::Parameter && caller != nullptr &&
            source->semanticOrdinal < caller->parameters.size() &&
            caller->parameters[source->semanticOrdinal].passKind == ParameterPassKind::In)
        {
            MethodLocalBorrowBinding borrow;
            borrow.syntax = variable;
            borrow.methodMemberOrdinal = methodMemberOrdinal;
            borrow.creationScopeOrdinal = scopeOrdinal;
            borrow.typeKey = typeKey;
            borrow.sourceKind = MethodLocalBorrowSourceKind::BorrowedParameter;
            borrow.sourceParameterOrdinal = source->semanticOrdinal;
            borrow.sourceOwnerParameterOrdinal = source->semanticOrdinal;
            borrow.possibleSourceOwnerParameterOrdinals.push_back(source->semanticOrdinal);
            std::size_t rootScope = scopeOrdinal;
            while (scopes_[rootScope].parentScopeOrdinal.has_value())
            {
                rootScope = *scopes_[rootScope].parentScopeOrdinal;
            }
            borrow.maximumValidScopeOrdinal = rootScope;
            pendingLocalBorrow = std::move(borrow);
            return;
        }
        if (field != nullptr && field->kind == MethodNameBindingKind::ExplicitObjectField && source.has_value() &&
            source->kind == ScopeNameKind::Local && source->semanticOrdinal < locals_.size())
        {
            const MethodLocalSymbol& local = locals_[source->semanticOrdinal];
            if (local.ownership == sema::OwnershipKind::Borrowed && local.localBorrowBindingOrdinal.has_value() &&
                *local.localBorrowBindingOrdinal < localBorrowBindings_.size() &&
                scopeContains(local.scopeOrdinal, scopeOrdinal))
            {
                MethodLocalBorrowBinding borrow;
                borrow.syntax = variable;
                borrow.methodMemberOrdinal = methodMemberOrdinal;
                borrow.creationScopeOrdinal = scopeOrdinal;
                borrow.typeKey = typeKey;
                configureBorrowedVariableSource(borrow, *source, variable, methodMemberOrdinal, scopeOrdinal,
                                                diagnostics);
                if ((borrow.sourceOwnerLocalOrdinal.has_value() || borrow.sourceOwnerParameterOrdinal.has_value()) &&
                    scopeContains(borrow.maximumValidScopeOrdinal, local.scopeOrdinal))
                {
                    borrow.maximumValidScopeOrdinal = local.scopeOrdinal;
                    pendingLocalBorrow = std::move(borrow);
                    return;
                }
            }
        }
    }
    // The same field may be read directly from a reference-returning method of
    // a move-only local, when its declared result lifetime is tied to `this`.
    if (initializer.valid && initializer.readonlyBorrowedObject && variable->first() != nullptr &&
        variable->first()->kind() == ast::AstNodeKind::MemberExpression && variable->first()->first() != nullptr &&
        variable->first()->first()->kind() == ast::AstNodeKind::CallExpression &&
        (initializer.ownershipSourceLocalOrdinal.has_value() ||
         initializer.ownershipSourceParameterOrdinal.has_value()) &&
        memberModel_ != nullptr)
    {
        const MethodNameBinding* field = nameBinding(variable->first(), methodMemberOrdinal);
        const MethodCallBinding* call = callBinding(variable->first()->first(), methodMemberOrdinal);
        if (field != nullptr && field->kind == MethodNameBindingKind::ExplicitObjectField && call != nullptr &&
            call->resolution == MethodCallResolutionKind::Resolved && !call->staticCall &&
            call->receiverSyntax != nullptr && call->receiverSyntax->kind() == ast::AstNodeKind::IdentifierExpression &&
            call->selectedMemberOrdinal.has_value() && *call->selectedMemberOrdinal < memberModel_->members().size())
        {
            const ClassMemberSymbol& callee = memberModel_->members()[*call->selectedMemberOrdinal];
            const auto owner = lookupScopeName(scopeOrdinal, call->receiverSyntax->text());
            if (callee.isReferenceReturn && callee.returnLifetimeName == "this" && owner.has_value() &&
                owner->kind == ScopeNameKind::Local && initializer.ownershipSourceLocalOrdinal.has_value() &&
                owner->semanticOrdinal == *initializer.ownershipSourceLocalOrdinal &&
                owner->semanticOrdinal < locals_.size() && locals_[owner->semanticOrdinal].isMoveOnly &&
                scopeContains(locals_[owner->semanticOrdinal].scopeOrdinal, scopeOrdinal))
            {
                MethodLocalBorrowBinding borrow;
                borrow.syntax = variable;
                borrow.methodMemberOrdinal = methodMemberOrdinal;
                borrow.creationScopeOrdinal = scopeOrdinal;
                borrow.typeKey = typeKey;
                borrow.sourceKind = MethodLocalBorrowSourceKind::OwnerLocal;
                borrow.sourceLocalOrdinal = owner->semanticOrdinal;
                borrow.sourceOwnerLocalOrdinal = owner->semanticOrdinal;
                borrow.possibleSourceOwnerLocalOrdinals.push_back(owner->semanticOrdinal);
                borrow.maximumValidScopeOrdinal = locals_[owner->semanticOrdinal].scopeOrdinal;
                pendingLocalBorrow = std::move(borrow);
                return;
            }
            const ClassMemberSymbol* caller = methodSymbol(methodMemberOrdinal);
            if (callee.isReferenceReturn && callee.returnLifetimeName == "this" && owner.has_value() &&
                owner->kind == ScopeNameKind::Parameter && caller != nullptr &&
                initializer.ownershipSourceParameterOrdinal.has_value() &&
                owner->semanticOrdinal == *initializer.ownershipSourceParameterOrdinal &&
                owner->semanticOrdinal < caller->parameters.size() &&
                caller->parameters[owner->semanticOrdinal].passKind == ParameterPassKind::Value &&
                memberModel_->typeIsMoveOnly(caller->parameters[owner->semanticOrdinal].typeKey))
            {
                MethodLocalBorrowBinding borrow;
                borrow.syntax = variable;
                borrow.methodMemberOrdinal = methodMemberOrdinal;
                borrow.creationScopeOrdinal = scopeOrdinal;
                borrow.typeKey = typeKey;
                borrow.sourceKind = MethodLocalBorrowSourceKind::OwnedParameter;
                borrow.sourceParameterOrdinal = owner->semanticOrdinal;
                borrow.sourceOwnerParameterOrdinal = owner->semanticOrdinal;
                borrow.possibleSourceOwnerParameterOrdinals.push_back(owner->semanticOrdinal);
                std::size_t rootScope = scopeOrdinal;
                while (scopes_[rootScope].parentScopeOrdinal.has_value())
                {
                    rootScope = *scopes_[rootScope].parentScopeOrdinal;
                }
                borrow.maximumValidScopeOrdinal = rootScope;
                pendingLocalBorrow = std::move(borrow);
                return;
            }
            if (callee.isReferenceReturn && callee.returnLifetimeName == "this" &&
                typeKeyIsViewLike(call->receiverTypeKey) && owner.has_value() && owner->kind == ScopeNameKind::Local &&
                owner->semanticOrdinal < locals_.size())
            {
                const MethodLocalSymbol& view = locals_[owner->semanticOrdinal];
                if (!view.viewRootLocalName.empty() && !view.viewSourceFields.empty() &&
                    scopeContains(view.scopeOrdinal, scopeOrdinal))
                {
                    const auto root = lookupScopeName(view.scopeOrdinal, view.viewRootLocalName);
                    const bool rootMatches =
                        root.has_value() && ((root->kind == ScopeNameKind::Local &&
                                              initializer.ownershipSourceLocalOrdinal == root->semanticOrdinal) ||
                                             (root->kind == ScopeNameKind::Parameter &&
                                              initializer.ownershipSourceParameterOrdinal == root->semanticOrdinal));
                    if (rootMatches)
                    {
                        std::vector<std::size_t> possibleLocals;
                        std::vector<std::size_t> possibleParameters;
                        bool complete = true;
                        bool sawRoot = false;
                        for (const std::string& source : view.viewSourceFields)
                        {
                            if (source.size() <= 1U || source.front() != '@')
                            {
                                complete = false;
                                break;
                            }
                            const auto candidate =
                                lookupScopeName(view.scopeOrdinal, std::string_view(source).substr(1U));
                            if (!candidate.has_value())
                            {
                                complete = false;
                                break;
                            }
                            if (candidate->kind == root->kind && candidate->semanticOrdinal == root->semanticOrdinal)
                            {
                                sawRoot = true;
                            }
                            if (candidate->kind == ScopeNameKind::Local &&
                                candidate->semanticOrdinal < locals_.size() &&
                                locals_[candidate->semanticOrdinal].isMoveOnly &&
                                scopeContains(locals_[candidate->semanticOrdinal].scopeOrdinal, view.scopeOrdinal))
                            {
                                if (std::ranges::find(possibleLocals, candidate->semanticOrdinal) ==
                                    possibleLocals.end())
                                {
                                    possibleLocals.push_back(candidate->semanticOrdinal);
                                }
                            }
                            else if (candidate->kind == ScopeNameKind::Parameter && caller != nullptr &&
                                     candidate->semanticOrdinal < caller->parameters.size() &&
                                     caller->parameters[candidate->semanticOrdinal].passKind ==
                                         ParameterPassKind::Value &&
                                     memberModel_->typeIsMoveOnly(
                                         caller->parameters[candidate->semanticOrdinal].typeKey))
                            {
                                if (std::ranges::find(possibleParameters, candidate->semanticOrdinal) ==
                                    possibleParameters.end())
                                {
                                    possibleParameters.push_back(candidate->semanticOrdinal);
                                }
                            }
                            else
                            {
                                complete = false;
                                break;
                            }
                        }
                        if (complete && sawRoot)
                        {
                            MethodLocalBorrowBinding borrow;
                            borrow.syntax = variable;
                            borrow.methodMemberOrdinal = methodMemberOrdinal;
                            borrow.creationScopeOrdinal = scopeOrdinal;
                            borrow.typeKey = typeKey;
                            borrow.sourceLocalOrdinal = owner->semanticOrdinal;
                            if (root->kind == ScopeNameKind::Local)
                            {
                                borrow.sourceKind = MethodLocalBorrowSourceKind::OwnerLocal;
                                borrow.sourceOwnerLocalOrdinal = root->semanticOrdinal;
                            }
                            else
                            {
                                borrow.sourceKind = MethodLocalBorrowSourceKind::OwnedParameter;
                                borrow.sourceParameterOrdinal = root->semanticOrdinal;
                                borrow.sourceOwnerParameterOrdinal = root->semanticOrdinal;
                            }
                            borrow.possibleSourceOwnerLocalOrdinals = std::move(possibleLocals);
                            borrow.possibleSourceOwnerParameterOrdinals = std::move(possibleParameters);
                            borrow.maximumValidScopeOrdinal = view.scopeOrdinal;
                            pendingLocalBorrow = std::move(borrow);
                            return;
                        }
                    }
                }
            }
        }
    }
    // A readonly match reference may borrow a move-only owner in a checked local object's field.
    if (initializer.valid && variable->first() != nullptr && variable->auxiliaryText() == "local:pattern-ref" &&
        variable->text().starts_with("$__nsc_match_") &&
        variable->first()->kind() == ast::AstNodeKind::CallExpression && memberModel_ != nullptr)
    {
        const MethodCallBinding* call = callBinding(variable->first(), methodMemberOrdinal);
        const ast::AstNode* receiverRoot = call != nullptr ? call->receiverSyntax : nullptr;
        bool directFieldChain = receiverRoot != nullptr;
        bool indexedArray = false;
        while (receiverRoot != nullptr && (receiverRoot->kind() == ast::AstNodeKind::MemberExpression ||
                                           receiverRoot->kind() == ast::AstNodeKind::IndexExpression))
        {
            if (receiverRoot->kind() == ast::AstNodeKind::IndexExpression)
            {
                indexedArray = true;
                if (receiverRoot->first() == nullptr || !ProjectTypeConversion::isNativeArray(recordedExpressionTypeKey(
                                                            receiverRoot->first(), methodMemberOrdinal)))
                {
                    directFieldChain = false;
                }
            }
            else
            {
                const MethodNameBinding* component = nameBinding(receiverRoot, methodMemberOrdinal);
                if (component == nullptr || component->kind != MethodNameBindingKind::ExplicitObjectField ||
                    component->candidateMemberOrdinals.size() != 1U)
                {
                    directFieldChain = false;
                }
            }
            receiverRoot = receiverRoot->first();
        }
        if (call != nullptr && call->resolution == MethodCallResolutionKind::Resolved && !call->staticCall &&
            call->receiverSyntax != nullptr && call->receiverSyntax->kind() == ast::AstNodeKind::MemberExpression &&
            directFieldChain && receiverRoot != nullptr &&
            receiverRoot->kind() == ast::AstNodeKind::IdentifierExpression && call->selectedMemberOrdinal.has_value() &&
            *call->selectedMemberOrdinal < memberModel_->members().size())
        {
            const MethodNameBinding* field = nameBinding(call->receiverSyntax, methodMemberOrdinal);
            const ClassMemberSymbol& callee = memberModel_->members()[*call->selectedMemberOrdinal];
            const auto owner = lookupScopeName(scopeOrdinal, receiverRoot->text());
            const bool ownedReferenceField =
                field != nullptr && field->candidateMemberOrdinals.size() == 1U &&
                field->candidateMemberOrdinals.front() < memberModel_->members().size() &&
                memberModel_->members()[field->candidateMemberOrdinals.front()].kind == ClassMemberKind::Field &&
                memberModel_->members()[field->candidateMemberOrdinals.front()].declaredOwnership ==
                    sema::OwnershipKind::Owned &&
                isReferenceTypeKey(call->receiverTypeKey);
            if (field != nullptr && field->kind == MethodNameBindingKind::ExplicitObjectField &&
                (memberModel_->typeIsMoveOnly(call->receiverTypeKey) || ownedReferenceField) &&
                callee.isReferenceReturn && callee.returnLifetimeName == "this" && owner.has_value() &&
                owner->kind == ScopeNameKind::Local && owner->semanticOrdinal < locals_.size() &&
                (locals_[owner->semanticOrdinal].isRaii ||
                 (indexedArray && ProjectTypeConversion::isNativeArray(locals_[owner->semanticOrdinal].typeKey))) &&
                scopeContains(locals_[owner->semanticOrdinal].scopeOrdinal, scopeOrdinal))
            {
                MethodLocalBorrowBinding borrow;
                borrow.syntax = variable;
                borrow.methodMemberOrdinal = methodMemberOrdinal;
                borrow.creationScopeOrdinal = scopeOrdinal;
                borrow.typeKey = typeKey;
                borrow.sourceKind = MethodLocalBorrowSourceKind::OwnerLocal;
                borrow.sourceLocalOrdinal = owner->semanticOrdinal;
                borrow.sourceOwnerLocalOrdinal = owner->semanticOrdinal;
                borrow.possibleSourceOwnerLocalOrdinals.push_back(owner->semanticOrdinal);
                borrow.maximumValidScopeOrdinal = locals_[owner->semanticOrdinal].scopeOrdinal;
                pendingLocalBorrow = std::move(borrow);
                return;
            }
            const ClassMemberSymbol* method = methodSymbol(methodMemberOrdinal);
            if (field != nullptr && field->kind == MethodNameBindingKind::ExplicitObjectField &&
                (memberModel_->typeIsMoveOnly(call->receiverTypeKey) || ownedReferenceField) &&
                callee.isReferenceReturn && callee.returnLifetimeName == "this" && indexedArray && owner.has_value() &&
                owner->kind == ScopeNameKind::Parameter && method != nullptr &&
                owner->semanticOrdinal < method->parameters.size() &&
                method->parameters[owner->semanticOrdinal].passKind == ParameterPassKind::Value &&
                ProjectTypeConversion::isNativeArray(method->parameters[owner->semanticOrdinal].typeKey))
            {
                MethodLocalBorrowBinding borrow;
                borrow.syntax = variable;
                borrow.methodMemberOrdinal = methodMemberOrdinal;
                borrow.creationScopeOrdinal = scopeOrdinal;
                borrow.typeKey = typeKey;
                borrow.sourceKind = MethodLocalBorrowSourceKind::BorrowedParameter;
                borrow.sourceParameterOrdinal = owner->semanticOrdinal;
                borrow.sourceOwnerParameterOrdinal = owner->semanticOrdinal;
                borrow.possibleSourceOwnerParameterOrdinals.push_back(owner->semanticOrdinal);
                std::size_t rootScope = scopeOrdinal;
                while (scopes_[rootScope].parentScopeOrdinal.has_value())
                {
                    rootScope = *scopes_[rootScope].parentScopeOrdinal;
                }
                borrow.maximumValidScopeOrdinal = rootScope;
                pendingLocalBorrow = std::move(borrow);
                return;
            }
        }
    }
    // A match reference may also use a trivial view from a move-only field of a checked owner.
    if (initializer.valid && variable->first() != nullptr && variable->auxiliaryText() == "local:pattern-ref" &&
        variable->text().starts_with("$__nsc_match_") &&
        variable->first()->kind() == ast::AstNodeKind::CallExpression && memberModel_ != nullptr)
    {
        const MethodCallBinding* outer = callBinding(variable->first(), methodMemberOrdinal);
        const MethodCallBinding* inner = outer != nullptr && outer->receiverSyntax != nullptr &&
                                                 outer->receiverSyntax->kind() == ast::AstNodeKind::CallExpression
                                             ? callBinding(outer->receiverSyntax, methodMemberOrdinal)
                                             : nullptr;
        if (outer != nullptr && inner != nullptr && outer->resolution == MethodCallResolutionKind::Resolved &&
            inner->resolution == MethodCallResolutionKind::Resolved && !outer->staticCall && !inner->staticCall &&
            outer->selectedMemberOrdinal.has_value() && inner->selectedMemberOrdinal.has_value() &&
            *outer->selectedMemberOrdinal < memberModel_->members().size() &&
            *inner->selectedMemberOrdinal < memberModel_->members().size() &&
            typeKeyIsViewLike(outer->receiverTypeKey) && inner->resultTypeKey == outer->receiverTypeKey &&
            !memberModel_->typeRequiresValueDrop(outer->receiverTypeKey) && inner->receiverSyntax != nullptr &&
            inner->receiverSyntax->kind() == ast::AstNodeKind::MemberExpression &&
            memberModel_->typeIsMoveOnly(inner->receiverTypeKey))
        {
            const ast::AstNode* root = inner->receiverSyntax;
            bool fieldChain = true;
            while (root != nullptr && root->kind() == ast::AstNodeKind::MemberExpression)
            {
                const MethodNameBinding* field = nameBinding(root, methodMemberOrdinal);
                if (field == nullptr || field->kind != MethodNameBindingKind::ExplicitObjectField ||
                    field->candidateMemberOrdinals.size() != 1U)
                {
                    fieldChain = false;
                }
                root = root->first();
            }
            const ClassMemberSymbol& get = memberModel_->members()[*outer->selectedMemberOrdinal];
            const ClassMemberSymbol& factory = memberModel_->members()[*inner->selectedMemberOrdinal];
            if (fieldChain && root != nullptr && root->kind() == ast::AstNodeKind::IdentifierExpression &&
                get.isReferenceReturn && get.returnLifetimeName == "this" && !factory.isReferenceReturn)
            {
                const auto owner = lookupScopeName(scopeOrdinal, root->text());
                if (owner.has_value() && owner->kind == ScopeNameKind::Local &&
                    owner->semanticOrdinal < locals_.size() && locals_[owner->semanticOrdinal].isRaii &&
                    scopeContains(locals_[owner->semanticOrdinal].scopeOrdinal, scopeOrdinal))
                {
                    MethodLocalBorrowBinding borrow;
                    borrow.syntax = variable;
                    borrow.methodMemberOrdinal = methodMemberOrdinal;
                    borrow.creationScopeOrdinal = scopeOrdinal;
                    borrow.typeKey = typeKey;
                    borrow.sourceKind = MethodLocalBorrowSourceKind::OwnerLocal;
                    borrow.sourceLocalOrdinal = owner->semanticOrdinal;
                    borrow.sourceOwnerLocalOrdinal = owner->semanticOrdinal;
                    borrow.possibleSourceOwnerLocalOrdinals.push_back(owner->semanticOrdinal);
                    borrow.maximumValidScopeOrdinal = locals_[owner->semanticOrdinal].scopeOrdinal;
                    pendingLocalBorrow = std::move(borrow);
                    return;
                }
            }
        }
    }
    // A match reference may use a trivial view returned by a checked move-only owner.
    // The receiver is materialized for the match and its reference stays tied to that owner.
    if (initializer.valid && variable->first() != nullptr && variable->auxiliaryText() == "local:pattern-ref" &&
        variable->text().starts_with("$__nsc_match_") &&
        variable->first()->kind() == ast::AstNodeKind::CallExpression && memberModel_ != nullptr)
    {
        const MethodCallBinding* outer = callBinding(variable->first(), methodMemberOrdinal);
        const MethodCallBinding* inner = outer != nullptr && outer->receiverSyntax != nullptr &&
                                                 outer->receiverSyntax->kind() == ast::AstNodeKind::CallExpression
                                             ? callBinding(outer->receiverSyntax, methodMemberOrdinal)
                                             : nullptr;
        if (outer != nullptr && inner != nullptr && outer->resolution == MethodCallResolutionKind::Resolved &&
            inner->resolution == MethodCallResolutionKind::Resolved && !outer->staticCall && !inner->staticCall &&
            outer->selectedMemberOrdinal.has_value() && inner->selectedMemberOrdinal.has_value() &&
            *outer->selectedMemberOrdinal < memberModel_->members().size() &&
            *inner->selectedMemberOrdinal < memberModel_->members().size() &&
            typeKeyIsViewLike(outer->receiverTypeKey) && inner->resultTypeKey == outer->receiverTypeKey &&
            !memberModel_->typeRequiresValueDrop(outer->receiverTypeKey) && inner->receiverSyntax != nullptr &&
            inner->receiverSyntax->kind() == ast::AstNodeKind::IdentifierExpression)
        {
            const ClassMemberSymbol& get = memberModel_->members()[*outer->selectedMemberOrdinal];
            const ClassMemberSymbol& factory = memberModel_->members()[*inner->selectedMemberOrdinal];
            const auto owner = lookupScopeName(scopeOrdinal, inner->receiverSyntax->text());
            if (get.isReferenceReturn && get.returnLifetimeName == "this" && !factory.isReferenceReturn &&
                owner.has_value() && owner->kind == ScopeNameKind::Local && owner->semanticOrdinal < locals_.size() &&
                locals_[owner->semanticOrdinal].isMoveOnly &&
                scopeContains(locals_[owner->semanticOrdinal].scopeOrdinal, scopeOrdinal))
            {
                MethodLocalBorrowBinding borrow;
                borrow.syntax = variable;
                borrow.methodMemberOrdinal = methodMemberOrdinal;
                borrow.creationScopeOrdinal = scopeOrdinal;
                borrow.typeKey = typeKey;
                borrow.sourceKind = MethodLocalBorrowSourceKind::OwnerLocal;
                borrow.sourceLocalOrdinal = owner->semanticOrdinal;
                borrow.sourceOwnerLocalOrdinal = owner->semanticOrdinal;
                borrow.possibleSourceOwnerLocalOrdinals.push_back(owner->semanticOrdinal);
                borrow.maximumValidScopeOrdinal = locals_[owner->semanticOrdinal].scopeOrdinal;
                pendingLocalBorrow = std::move(borrow);
                return;
            }
            const ClassMemberSymbol* method = methodSymbol(methodMemberOrdinal);
            if (get.isReferenceReturn && get.returnLifetimeName == "this" && !factory.isReferenceReturn &&
                owner.has_value() && owner->kind == ScopeNameKind::Parameter && method != nullptr &&
                owner->semanticOrdinal < method->parameters.size() &&
                method->parameters[owner->semanticOrdinal].passKind == ParameterPassKind::Value &&
                memberModel_->typeIsMoveOnly(method->parameters[owner->semanticOrdinal].typeKey))
            {
                MethodLocalBorrowBinding borrow;
                borrow.syntax = variable;
                borrow.methodMemberOrdinal = methodMemberOrdinal;
                borrow.creationScopeOrdinal = scopeOrdinal;
                borrow.typeKey = typeKey;
                borrow.sourceKind = MethodLocalBorrowSourceKind::OwnedParameter;
                borrow.sourceParameterOrdinal = owner->semanticOrdinal;
                borrow.sourceOwnerParameterOrdinal = owner->semanticOrdinal;
                borrow.possibleSourceOwnerParameterOrdinals.push_back(owner->semanticOrdinal);
                std::size_t rootScope = scopeOrdinal;
                while (scopes_[rootScope].parentScopeOrdinal.has_value())
                {
                    rootScope = *scopes_[rootScope].parentScopeOrdinal;
                }
                borrow.maximumValidScopeOrdinal = rootScope;
                pendingLocalBorrow = std::move(borrow);
                return;
            }
        }
    }
    // A class extracted from a checked local view retains the view and owner region.
    if (initializer.valid &&
        (initializer.ownership == sema::OwnershipKind::Borrowed ||
         (variable->auxiliaryText() == "local:pattern-ref" && variable->text().starts_with("$__nsc_match_"))) &&
        variable->first()->kind() == ast::AstNodeKind::CallExpression)
    {
        const MethodCallBinding* call = callBinding(variable->first(), methodMemberOrdinal);
        if (call != nullptr && call->resolution == MethodCallResolutionKind::Resolved && !call->staticCall &&
            call->receiverSyntax != nullptr && call->receiverSyntax->kind() == ast::AstNodeKind::IdentifierExpression &&
            typeKeyIsViewLike(call->receiverTypeKey))
        {
            const auto view = lookupScopeName(scopeOrdinal, call->receiverSyntax->text());
            if (view.has_value() && view->kind == ScopeNameKind::Local && view->semanticOrdinal < locals_.size())
            {
                const auto& viewLocal = locals_[view->semanticOrdinal];
                const auto owner = lookupScopeName(scopeOrdinal, viewLocal.viewRootLocalName);
                if (!viewLocal.viewRootLocalName.empty() && owner.has_value() && owner->kind == ScopeNameKind::Local &&
                    owner->semanticOrdinal < locals_.size() &&
                    scopeContains(locals_[owner->semanticOrdinal].scopeOrdinal, viewLocal.scopeOrdinal) &&
                    scopeContains(viewLocal.scopeOrdinal, scopeOrdinal))
                {
                    MethodLocalBorrowBinding borrow;
                    borrow.syntax = variable;
                    borrow.methodMemberOrdinal = methodMemberOrdinal;
                    borrow.creationScopeOrdinal = scopeOrdinal;
                    borrow.typeKey = typeKey;
                    borrow.sourceKind = MethodLocalBorrowSourceKind::OwnerLocal;
                    borrow.sourceLocalOrdinal = view->semanticOrdinal;
                    borrow.sourceOwnerLocalOrdinal = owner->semanticOrdinal;
                    borrow.possibleSourceOwnerLocalOrdinals.push_back(owner->semanticOrdinal);
                    borrow.maximumValidScopeOrdinal = viewLocal.scopeOrdinal;
                    pendingLocalBorrow = std::move(borrow);
                    return;
                }
                const auto parameter = lookupScopeName(viewLocal.scopeOrdinal, viewLocal.viewRootLocalName);
                const ClassMemberSymbol* method = methodSymbol(methodMemberOrdinal);
                if (!viewLocal.viewRootLocalName.empty() && parameter.has_value() &&
                    parameter->kind == ScopeNameKind::Parameter && method != nullptr &&
                    parameter->semanticOrdinal < method->parameters.size() && memberModel_ != nullptr &&
                    method->parameters[parameter->semanticOrdinal].passKind == ParameterPassKind::Value &&
                    memberModel_->typeIsMoveOnly(method->parameters[parameter->semanticOrdinal].typeKey) &&
                    scopeContains(viewLocal.scopeOrdinal, scopeOrdinal))
                {
                    MethodLocalBorrowBinding borrow;
                    borrow.syntax = variable;
                    borrow.methodMemberOrdinal = methodMemberOrdinal;
                    borrow.creationScopeOrdinal = scopeOrdinal;
                    borrow.typeKey = typeKey;
                    borrow.sourceKind = MethodLocalBorrowSourceKind::OwnedParameter;
                    borrow.sourceLocalOrdinal = view->semanticOrdinal;
                    borrow.sourceParameterOrdinal = parameter->semanticOrdinal;
                    borrow.sourceOwnerParameterOrdinal = parameter->semanticOrdinal;
                    borrow.possibleSourceOwnerParameterOrdinals.push_back(parameter->semanticOrdinal);
                    borrow.maximumValidScopeOrdinal = viewLocal.scopeOrdinal;
                    pendingLocalBorrow = std::move(borrow);
                    return;
                }
            }
        }
        // A class read through a reference return tied to a move-only receiver
        // borrows that receiver for the local's lifetime.
        if (call != nullptr && call->resolution == MethodCallResolutionKind::Resolved && !call->staticCall &&
            call->receiverSyntax != nullptr && memberModel_ != nullptr &&
            call->receiverSyntax->kind() == ast::AstNodeKind::IdentifierExpression &&
            call->selectedMemberOrdinal.has_value() && *call->selectedMemberOrdinal < memberModel_->members().size())
        {
            const ClassMemberSymbol& callee = memberModel_->members()[*call->selectedMemberOrdinal];
            const auto owner = lookupScopeName(scopeOrdinal, call->receiverSyntax->text());
            if (callee.isReferenceReturn && callee.returnLifetimeName == "this" && owner.has_value() &&
                owner->kind == ScopeNameKind::Local && owner->semanticOrdinal < locals_.size() &&
                locals_[owner->semanticOrdinal].isMoveOnly &&
                scopeContains(locals_[owner->semanticOrdinal].scopeOrdinal, scopeOrdinal))
            {
                MethodLocalBorrowBinding borrow;
                borrow.syntax = variable;
                borrow.methodMemberOrdinal = methodMemberOrdinal;
                borrow.creationScopeOrdinal = scopeOrdinal;
                borrow.typeKey = typeKey;
                borrow.sourceKind = MethodLocalBorrowSourceKind::OwnerLocal;
                borrow.sourceLocalOrdinal = owner->semanticOrdinal;
                borrow.sourceOwnerLocalOrdinal = owner->semanticOrdinal;
                borrow.possibleSourceOwnerLocalOrdinals.push_back(owner->semanticOrdinal);
                borrow.maximumValidScopeOrdinal = locals_[owner->semanticOrdinal].scopeOrdinal;
                pendingLocalBorrow = std::move(borrow);
                return;
            }
            const ClassMemberSymbol* method = methodSymbol(methodMemberOrdinal);
            if (callee.isReferenceReturn && callee.returnLifetimeName == "this" && owner.has_value() &&
                owner->kind == ScopeNameKind::Parameter && method != nullptr &&
                owner->semanticOrdinal < method->parameters.size() &&
                method->parameters[owner->semanticOrdinal].passKind == ParameterPassKind::Value &&
                memberModel_->typeIsMoveOnly(method->parameters[owner->semanticOrdinal].typeKey))
            {
                MethodLocalBorrowBinding borrow;
                borrow.syntax = variable;
                borrow.methodMemberOrdinal = methodMemberOrdinal;
                borrow.creationScopeOrdinal = scopeOrdinal;
                borrow.typeKey = typeKey;
                borrow.sourceKind = MethodLocalBorrowSourceKind::OwnedParameter;
                borrow.sourceParameterOrdinal = owner->semanticOrdinal;
                borrow.sourceOwnerParameterOrdinal = owner->semanticOrdinal;
                borrow.possibleSourceOwnerParameterOrdinals.push_back(owner->semanticOrdinal);
                std::size_t rootScope = scopeOrdinal;
                while (scopes_[rootScope].parentScopeOrdinal.has_value())
                {
                    rootScope = *scopes_[rootScope].parentScopeOrdinal;
                }
                borrow.maximumValidScopeOrdinal = rootScope;
                pendingLocalBorrow = std::move(borrow);
                return;
            }
        }
    }
    if (initializer.valid && initializer.ownership == sema::OwnershipKind::Borrowed &&
        initializer.ownsStorageDestination && initializer.ownershipSourceLocalOrdinal.has_value() &&
        variable->first() != nullptr && variable->first()->kind() == ast::AstNodeKind::UnaryExpression &&
        variable->first()->first() != nullptr &&
        variable->first()->first()->kind() == ast::AstNodeKind::MemberExpression &&
        variable->first()->first()->first() != nullptr &&
        variable->first()->first()->first()->kind() == ast::AstNodeKind::CallExpression)
    {
        const std::size_t ordinal = *initializer.ownershipSourceLocalOrdinal;
        if (ordinal < locals_.size() && locals_[ordinal].isRaii &&
            scopeContains(locals_[ordinal].scopeOrdinal, scopeOrdinal))
        {
            MethodLocalBorrowBinding borrow;
            borrow.syntax = variable;
            borrow.methodMemberOrdinal = methodMemberOrdinal;
            borrow.creationScopeOrdinal = scopeOrdinal;
            borrow.typeKey = typeKey;
            borrow.sourceKind = MethodLocalBorrowSourceKind::OwnerLocal;
            borrow.sourceLocalOrdinal = ordinal;
            borrow.sourceOwnerLocalOrdinal = ordinal;
            borrow.possibleSourceOwnerLocalOrdinals.push_back(ordinal);
            borrow.maximumValidScopeOrdinal = locals_[ordinal].scopeOrdinal;
            pendingLocalBorrow = std::move(borrow);
            return;
        }
    }
    if (initializer.valid && initializer.ownership == sema::OwnershipKind::Borrowed &&
        initializer.ownsStorageDestination && initializer.ownershipSourceParameterOrdinal.has_value() &&
        variable->first() != nullptr && variable->first()->kind() == ast::AstNodeKind::UnaryExpression &&
        variable->first()->first() != nullptr &&
        variable->first()->first()->kind() == ast::AstNodeKind::MemberExpression &&
        variable->first()->first()->first() != nullptr &&
        variable->first()->first()->first()->kind() == ast::AstNodeKind::IdentifierExpression)
    {
        const std::size_t ordinal = *initializer.ownershipSourceParameterOrdinal;
        const auto source = lookupScopeName(scopeOrdinal, variable->first()->first()->first()->text());
        const bool directParameter =
            source.has_value() && source->kind == ScopeNameKind::Parameter && source->semanticOrdinal == ordinal;
        const bool localAlias =
            source.has_value() && source->kind == ScopeNameKind::Local && source->semanticOrdinal < locals_.size();
        if (directParameter || localAlias)
        {
            MethodLocalBorrowBinding borrow;
            borrow.syntax = variable;
            borrow.methodMemberOrdinal = methodMemberOrdinal;
            borrow.creationScopeOrdinal = scopeOrdinal;
            borrow.typeKey = typeKey;
            borrow.sourceKind = localAlias ? MethodLocalBorrowSourceKind::BorrowedLocal
                                           : MethodLocalBorrowSourceKind::BorrowedParameter;
            if (localAlias)
            {
                borrow.sourceLocalOrdinal = source->semanticOrdinal;
            }
            borrow.sourceParameterOrdinal = ordinal;
            borrow.sourceOwnerParameterOrdinal = ordinal;
            borrow.possibleSourceOwnerParameterOrdinals.push_back(ordinal);
            if (initializer.ownershipSourceLocalOrdinal.has_value())
            {
                borrow.sourceOwnerLocalOrdinal = initializer.ownershipSourceLocalOrdinal;
                borrow.possibleSourceOwnerLocalOrdinals.push_back(*initializer.ownershipSourceLocalOrdinal);
            }
            if (localAlias && locals_[source->semanticOrdinal].localBorrowBindingOrdinal.has_value())
            {
                const std::size_t binding = *locals_[source->semanticOrdinal].localBorrowBindingOrdinal;
                if (binding < localBorrowBindings_.size())
                {
                    const MethodLocalBorrowBinding& sourceBorrow = localBorrowBindings_[binding];
                    for (const std::size_t possible : sourceBorrow.possibleSourceOwnerLocalOrdinals)
                    {
                        if (std::ranges::find(borrow.possibleSourceOwnerLocalOrdinals, possible) ==
                            borrow.possibleSourceOwnerLocalOrdinals.end())
                        {
                            borrow.possibleSourceOwnerLocalOrdinals.push_back(possible);
                        }
                    }
                    for (const std::size_t possible : sourceBorrow.possibleSourceOwnerParameterOrdinals)
                    {
                        if (std::ranges::find(borrow.possibleSourceOwnerParameterOrdinals, possible) ==
                            borrow.possibleSourceOwnerParameterOrdinals.end())
                        {
                            borrow.possibleSourceOwnerParameterOrdinals.push_back(possible);
                        }
                    }
                }
            }
            borrow.maximumValidScopeOrdinal = localAlias ? locals_[source->semanticOrdinal].scopeOrdinal : scopeOrdinal;
            pendingLocalBorrow = std::move(borrow);
            return;
        }
    }
    if (initializer.valid && initializer.ownership == sema::OwnershipKind::Borrowed &&
        initializer.ownsStorageDestination && initializer.ownershipSourceLocalOrdinal.has_value() &&
        variable->first() != nullptr && variable->first()->kind() == ast::AstNodeKind::UnaryExpression &&
        variable->first()->first() != nullptr &&
        variable->first()->first()->kind() == ast::AstNodeKind::MemberExpression &&
        variable->first()->first()->first() != nullptr &&
        variable->first()->first()->first()->kind() == ast::AstNodeKind::IdentifierExpression)
    {
        const std::size_t ordinal = *initializer.ownershipSourceLocalOrdinal;
        const auto source = lookupScopeName(scopeOrdinal, variable->first()->first()->first()->text());
        if (source.has_value() && source->kind == ScopeNameKind::Local && source->semanticOrdinal < locals_.size() &&
            ordinal < locals_.size() && locals_[ordinal].isRaii &&
            scopeContains(locals_[ordinal].scopeOrdinal, scopeOrdinal))
        {
            MethodLocalBorrowBinding borrow;
            borrow.syntax = variable;
            borrow.methodMemberOrdinal = methodMemberOrdinal;
            borrow.creationScopeOrdinal = scopeOrdinal;
            borrow.typeKey = typeKey;
            borrow.sourceKind = MethodLocalBorrowSourceKind::OwnerLocal;
            borrow.sourceLocalOrdinal = source->semanticOrdinal;
            borrow.sourceOwnerLocalOrdinal = ordinal;
            borrow.possibleSourceOwnerLocalOrdinals.push_back(ordinal);
            const MethodLocalSymbol& sourceLocal = locals_[source->semanticOrdinal];
            if (sourceLocal.localBorrowBindingOrdinal.has_value() &&
                *sourceLocal.localBorrowBindingOrdinal < localBorrowBindings_.size())
            {
                const MethodLocalBorrowBinding& sourceBorrow =
                    localBorrowBindings_[*sourceLocal.localBorrowBindingOrdinal];
                for (const std::size_t possible : sourceBorrow.possibleSourceOwnerLocalOrdinals)
                {
                    if (std::ranges::find(borrow.possibleSourceOwnerLocalOrdinals, possible) ==
                        borrow.possibleSourceOwnerLocalOrdinals.end())
                    {
                        borrow.possibleSourceOwnerLocalOrdinals.push_back(possible);
                    }
                }
            }
            borrow.maximumValidScopeOrdinal = locals_[source->semanticOrdinal].scopeOrdinal;
            pendingLocalBorrow = std::move(borrow);
            return;
        }
    }
    if (initializer.valid && initializer.ownership == sema::OwnershipKind::Borrowed &&
        initializer.ownershipSourceLocalOrdinal.has_value() && variable->first() != nullptr &&
        variable->first()->kind() == ast::AstNodeKind::UnaryExpression &&
        (variable->first()->tokenKind() == TokenKind::PlusPlus ||
         variable->first()->tokenKind() == TokenKind::MinusMinus) &&
        variable->first()->first() != nullptr &&
        variable->first()->first()->kind() == ast::AstNodeKind::IdentifierExpression)
    {
        const std::size_t ordinal = *initializer.ownershipSourceLocalOrdinal;
        const auto source = lookupScopeName(scopeOrdinal, variable->first()->first()->text());
        if (source.has_value() && source->kind == ScopeNameKind::Local && source->semanticOrdinal == ordinal &&
            ordinal < locals_.size() && locals_[ordinal].isRaii &&
            scopeContains(locals_[ordinal].scopeOrdinal, scopeOrdinal))
        {
            MethodLocalBorrowBinding borrow;
            borrow.syntax = variable;
            borrow.methodMemberOrdinal = methodMemberOrdinal;
            borrow.creationScopeOrdinal = scopeOrdinal;
            borrow.typeKey = typeKey;
            borrow.sourceKind = MethodLocalBorrowSourceKind::OwnerLocal;
            borrow.sourceLocalOrdinal = ordinal;
            borrow.sourceOwnerLocalOrdinal = ordinal;
            borrow.possibleSourceOwnerLocalOrdinals.push_back(ordinal);
            borrow.maximumValidScopeOrdinal = locals_[ordinal].scopeOrdinal;
            pendingLocalBorrow = std::move(borrow);
            return;
        }
    }
    // EN: L-044, L-038. A borrowed result of an instance call (`borrowed Item found = holder.Find(0);`,
    //     `holder.items.RefAt(0)`) borrows from the owner at the root of its receiver chain: the RAII local, or the
    //     borrowed local and the owners it borrows from. The borrow lives while that owner is in scope, as any
    //     borrow of that owner does.
    // ES: L-044, L-038. Un resultado borrowed de una llamada de instancia toma prestado del dueno en la raiz de la
    //     cadena de su receptor: el local RAII, o el local borrowed y los duenos de los que toma prestado.
    if (initializer.valid && initializer.ownership == sema::OwnershipKind::Borrowed &&
        variable->first()->kind() == ast::AstNodeKind::CallExpression)
    {
        const ast::AstNode* root = variable->first()->first();
        while (root != nullptr &&
               (root->kind() == ast::AstNodeKind::MemberExpression || root->kind() == ast::AstNodeKind::CallExpression))
        {
            root = root->first();
        }
        const auto source = root != nullptr && root->kind() == ast::AstNodeKind::IdentifierExpression &&
                                    variable->first()->first() != nullptr &&
                                    variable->first()->first()->kind() == ast::AstNodeKind::MemberExpression
                                ? lookupScopeName(scopeOrdinal, root->text())
                                : std::nullopt;
        if (source.has_value() && source->kind == ScopeNameKind::Local && source->semanticOrdinal < locals_.size() &&
            scopeContains(locals_[source->semanticOrdinal].scopeOrdinal, scopeOrdinal))
        {
            const MethodLocalSymbol& sourceLocal = locals_[source->semanticOrdinal];
            const MethodLocalBorrowBinding* sourceBorrow =
                sourceLocal.localBorrowBindingOrdinal.has_value() &&
                        *sourceLocal.localBorrowBindingOrdinal < localBorrowBindings_.size()
                    ? &localBorrowBindings_[*sourceLocal.localBorrowBindingOrdinal]
                    : nullptr;
            if (sourceLocal.isRaii || sourceBorrow != nullptr)
            {
                MethodLocalBorrowBinding borrow;
                borrow.syntax = variable;
                borrow.methodMemberOrdinal = methodMemberOrdinal;
                borrow.creationScopeOrdinal = scopeOrdinal;
                borrow.typeKey = typeKey;
                borrow.sourceLocalOrdinal = source->semanticOrdinal;
                if (sourceLocal.isRaii)
                {
                    borrow.sourceKind = MethodLocalBorrowSourceKind::OwnerLocal;
                    borrow.sourceOwnerLocalOrdinal = source->semanticOrdinal;
                    borrow.possibleSourceOwnerLocalOrdinals.push_back(source->semanticOrdinal);
                }
                else
                {
                    borrow.sourceKind = sourceBorrow->sourceKind;
                    borrow.sourceOwnerLocalOrdinal = sourceBorrow->sourceOwnerLocalOrdinal;
                    borrow.sourceParameterOrdinal = sourceBorrow->sourceParameterOrdinal;
                    borrow.sourceOwnerParameterOrdinal = sourceBorrow->sourceOwnerParameterOrdinal;
                    borrow.possibleSourceOwnerLocalOrdinals = sourceBorrow->possibleSourceOwnerLocalOrdinals;
                    borrow.possibleSourceOwnerParameterOrdinals = sourceBorrow->possibleSourceOwnerParameterOrdinals;
                }
                borrow.maximumValidScopeOrdinal = sourceLocal.scopeOrdinal;
                borrow.fromInstanceCall = true;
                pendingLocalBorrow = std::move(borrow);
                return;
            }
        }
    }
    if (variable->first()->kind() != ast::AstNodeKind::IdentifierExpression)
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                           variable->first()->range(),
                           "borrowed local requires a direct live owner or borrowed identifier source");
        return;
    }
    if (!initializer.valid)
    {
        return;
    }
    const std::optional<ScopeName> source = lookupScopeName(scopeOrdinal, variable->first()->text());
    if (!source.has_value())
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                           variable->first()->range(), "borrowed local requires a checked owner or borrowed source");
        return;
    }
    MethodLocalBorrowBinding borrow;
    borrow.syntax = variable;
    borrow.methodMemberOrdinal = methodMemberOrdinal;
    borrow.creationScopeOrdinal = scopeOrdinal;
    borrow.typeKey = typeKey;
    configureBorrowedVariableSource(borrow, *source, variable, methodMemberOrdinal, scopeOrdinal, diagnostics);
    if (borrow.sourceOwnerLocalOrdinal.has_value())
    {
        borrow.possibleSourceOwnerLocalOrdinals.push_back(*borrow.sourceOwnerLocalOrdinal);
    }
    if (borrow.sourceOwnerParameterOrdinal.has_value())
    {
        borrow.possibleSourceOwnerParameterOrdinals.push_back(*borrow.sourceOwnerParameterOrdinal);
    }
    const bool hasRootOwner =
        borrow.sourceOwnerLocalOrdinal.has_value() || borrow.sourceOwnerParameterOrdinal.has_value();
    if (hasRootOwner && scopeContains(borrow.maximumValidScopeOrdinal, borrow.creationScopeOrdinal))
    {
        pendingLocalBorrow = std::move(borrow);
    }
    else if (hasRootOwner)
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                           variable->range(),
                           "borrowed local lifetime exceeds the lifetime region of its source owner");
    }
}

void ProjectMethodBodyModel::analyzeVariableInitializer(
    std::optional<ExpressionResult>& precomputedVarInitializer,
    std::optional<MethodLocalBorrowBinding>& pendingLocalBorrow, MethodEscapeOrigin& pendingReferenceEscapeOrigin,
    std::string& pendingReferencePlaceKey, std::optional<std::size_t>& pendingReferenceReborrowSourceLocalOrdinal,
    sema::OwnershipKind& pendingObjectLifetimeOwnership, sema::OwnershipKind& pendingStorageOwnership,
    std::optional<language::CallableTrait>& pendingCallableTrait, bool& pendingReadonlyBorrowedObject,
    bool& pendingOnePastEndPointer, bool& pendingPointerPointeeReadonly, bool& pendingPointerPointeeVolatile,
    bool& pendingPointerNullable, bool& pendingPointerHasProvenance, std::size_t& pendingPointerKnownAlignment,
    unsigned& pendingPointerAddressSpace, const ast::AstNode* variable, std::string_view typeKey,
    std::size_t methodMemberOrdinal, std::size_t scopeOrdinal, diagnostics::DiagnosticEngine& diagnostics,
    const language::PointerContract& declaredPointerContract, bool declaredPointerPointeeReadonly,
    bool declaredPointerPointeeVolatile, bool isVarInferred, bool isReferenceLocal, bool isReadonlyReference,
    bool isPinnedReferenceLocal, bool isMoveOnly, bool isRaii, bool isBorrowed, bool isForeachEnumerator,
    bool managedDelegate, bool raiiOwnsNativeArrayBuffer, bool raiiBorrowedElementArray)
{
    if (variable->first() == nullptr)
    {
        return;
    }
    const ExpressionResult initializer =
        evaluateVariableInitializer(precomputedVarInitializer, variable, typeKey, methodMemberOrdinal, scopeOrdinal,
                                    diagnostics, isVarInferred, isRaii, isMoveOnly);
    pendingCallableTrait = initializer.callableTrait;
    const bool checkedReadonlyReference =
        isReferenceLocal && isReadonlyReference &&
        (variable->auxiliaryText() == "local:foreach-ref" || variable->auxiliaryText() == "local:pattern-ref") &&
        initializer.readonlyBorrowedObject;
    bool patternReceiverReference = false;
    if (isReferenceLocal && isReadonlyReference && variable->auxiliaryText() == "local:pattern-ref" &&
        variable->text().starts_with("$__nsc_match_") && variable->first()->kind() == ast::AstNodeKind::CallExpression)
    {
        const MethodCallBinding* call = callBinding(variable->first(), methodMemberOrdinal);
        const MethodNameBinding* field = call != nullptr && call->receiverSyntax != nullptr &&
                                                 call->receiverSyntax->kind() == ast::AstNodeKind::MemberExpression
                                             ? nameBinding(call->receiverSyntax, methodMemberOrdinal)
                                             : nullptr;
        const auto fieldRoot = call != nullptr && call->receiverSyntax != nullptr &&
                                       call->receiverSyntax->first() != nullptr &&
                                       call->receiverSyntax->first()->kind() == ast::AstNodeKind::IdentifierExpression
                                   ? lookupScopeName(scopeOrdinal, call->receiverSyntax->first()->text())
                                   : std::nullopt;
        const bool ownedReferenceField =
            field != nullptr && memberModel_ != nullptr && field->kind == MethodNameBindingKind::ExplicitObjectField &&
            fieldRoot.has_value() && fieldRoot->kind == ScopeNameKind::Local &&
            fieldRoot->semanticOrdinal < locals_.size() && locals_[fieldRoot->semanticOrdinal].isRaii &&
            field->candidateMemberOrdinals.size() == 1U &&
            field->candidateMemberOrdinals.front() < memberModel_->members().size() &&
            memberModel_->members()[field->candidateMemberOrdinals.front()].kind == ClassMemberKind::Field &&
            memberModel_->members()[field->candidateMemberOrdinals.front()].declaredOwnership ==
                sema::OwnershipKind::Owned &&
            isReferenceTypeKey(call->receiverTypeKey);
        if (call != nullptr && call->resolution == MethodCallResolutionKind::Resolved && !call->staticCall &&
            call->selectedMemberOrdinal.has_value() && memberModel_ != nullptr &&
            (memberModel_->typeIsMoveOnly(call->receiverTypeKey) || typeKeyIsViewLike(call->receiverTypeKey) ||
             ownedReferenceField) &&
            *call->selectedMemberOrdinal < memberModel_->members().size())
        {
            const ClassMemberSymbol& callee = memberModel_->members()[*call->selectedMemberOrdinal];
            patternReceiverReference = callee.isReferenceReturn && callee.returnLifetimeName == "this";
        }
    }
    pendingReadonlyBorrowedObject = (isBorrowed || checkedReadonlyReference) && initializer.readonlyBorrowedObject;
    validateVariableOwnershipInitializer(initializer, variable, typeKey, scopeOrdinal, diagnostics, isMoveOnly, isRaii,
                                         isBorrowed, isForeachEnumerator, managedDelegate, raiiOwnsNativeArrayBuffer);
    if (isReferenceLocal && initializer.valid)
    {
        analyzeReferenceVariableInitializer(pendingReferenceEscapeOrigin, pendingReferencePlaceKey,
                                            pendingReferenceReborrowSourceLocalOrdinal, initializer, variable, typeKey,
                                            scopeOrdinal, diagnostics, isReadonlyReference, isPinnedReferenceLocal);
    }
    else if (initializer.valid)
    {
        validateVariableInitializerConversion(initializer, variable, typeKey, diagnostics, declaredPointerContract,
                                              declaredPointerPointeeReadonly, isVarInferred);
    }
    const NamedTypeDeclaration* localValueType =
        initializer.readonlyBorrowedObject ? namedTypeForTypeKey(typeKey) : nullptr;
    const bool localTypeOwnable =
        isReferenceTypeKey(typeKey) || typeKey == "builtin:string" || managedDelegate || raiiOwnsNativeArrayBuffer ||
        (initializer.readonlyBorrowedObject &&
         (ProjectTypeConversion::isNativeArray(typeKey) ||
          (localValueType != nullptr && localValueType->kind == NamedTypeDeclarationKind::Struct)));
    if (!isBorrowed && !isRaii && !checkedReadonlyReference && initializer.valid &&
        initializer.ownership == sema::OwnershipKind::Borrowed && localTypeOwnable)
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                           variable->first()->range(),
                           "borrowed value cannot be stored in unqualified local '" + variable->text() +
                               "'; declare the local borrowed so its lifetime remains checked");
    }
    if (isBorrowed || checkedReadonlyReference || patternReceiverReference)
    {
        analyzeBorrowedVariableInitializer(pendingLocalBorrow, initializer, variable, typeKey, methodMemberOrdinal,
                                           scopeOrdinal, diagnostics, isRaii, raiiBorrowedElementArray);
    }
    pendingObjectLifetimeOwnership = initializer.objectLifetimeOwnership;
    pendingStorageOwnership = initializer.storageOwnership;
    pendingOnePastEndPointer = initializer.onePastEndPointer;
    pendingPointerPointeeReadonly = declaredPointerPointeeReadonly || initializer.pointerPointeeReadonly;
    pendingPointerPointeeVolatile = declaredPointerPointeeVolatile || initializer.pointerPointeeVolatile;
    if (!isVarInferred && initializer.pointerPointeeVolatile && !declaredPointerPointeeVolatile &&
        ProjectTypeConversion::isPointer(typeKey))
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidConversion, diagnostics::DiagnosticSeverity::Error,
                           variable->first()->range(),
                           "initialization would discard pointer pointee volatile qualification");
    }
    if (!isVarInferred)
    {
        if (const char* error = method_body_detail::nestedPointerQualificationError(
                initializer.typeKey, initializer.pointerLevelQualifiers, initializer.pointerPointeeReadonly,
                initializer.pointerPointeeVolatile, typeKey,
                variable->typeSyntax() != nullptr ? variable->typeSyntax()->pointerLevelQualifiers() : std::uint8_t{0},
                declaredPointerPointeeReadonly, declaredPointerPointeeVolatile);
            error != nullptr && error != method_body_detail::kNestedPointeeConstMessage)
        {
            diagnostics.report(diagnostics::DiagnosticId::InvalidConversion, diagnostics::DiagnosticSeverity::Error,
                               variable->first()->range(), "initialization of '" + variable->text() + "': " + error);
        }
    }
    // EN: T19-002. A pointer to C atomic storage has no NativeSharp spelling; only `var` keeps its atomic pointee.
    // ES: T19-002. Un puntero a almacenamiento C atomico no tiene escritura NativeSharp; solo `var` conserva su
    //     apuntado atomico.
    if (!isVarInferred && initializer.valid && initializer.cppPointerPointeeAtomic &&
        ProjectTypeConversion::isPointer(typeKey) && typeKey != "builtin:void*")
    {
        diagnostics.report(
            diagnostics::DiagnosticId::InvalidConversion, diagnostics::DiagnosticSeverity::Error,
            variable->first()->range(),
            "initialization would discard pointer pointee atomic qualification; declare the local with 'var'");
    }
    if (!isVarInferred)
    {
        return;
    }
    pendingPointerNullable = initializer.pointerNullable;
    pendingPointerHasProvenance = initializer.pointerHasProvenance;
    pendingPointerKnownAlignment = initializer.pointerKnownAlignment;
    pendingPointerAddressSpace = initializer.pointerAddressSpace;
}

bool ProjectMethodBodyModel::rejectDuplicateVariable(const ast::AstNode* variable, std::size_t scopeOrdinal,
                                                     diagnostics::DiagnosticEngine& diagnostics) const
{
    const std::optional<ScopeName> sameScope = lookupScopeNameInScope(scopeOrdinal, variable->text());
    if (!sameScope.has_value())
    {
        return false;
    }
    diagnostics.report(diagnostics::DiagnosticId::DuplicateSymbol, diagnostics::DiagnosticSeverity::Error,
                       variable->range(),
                       "duplicate local/parameter name '" + variable->text() + "' in the same method scope");
    reportPrevious(sameScope->range, diagnostics, "previous declaration is here");
    return true;
}

void ProjectMethodBodyModel::configureVariableLocalConstant(MethodLocalSymbol& local, const ast::AstNode* variable,
                                                            std::string_view typeKey,
                                                            std::size_t methodMemberOrdinal) const
{
    // El valor de un `const` entero, plegado aqui. Ver el comentario del campo: sirve para
    // contestar "¿el divisor es cero?" y para nada mas.
    if (!local.isConst || variable->first() == nullptr || !ProjectIntegerEvaluator::isIntegerType(typeKey))
    {
        return;
    }
    const std::optional<ProjectIntegerValue> folded =
        foldIntegerConstant(variable->first(), std::nullopt, methodMemberOrdinal);
    if (folded.has_value())
    {
        local.constantIntegerValue =
            static_cast<std::int64_t>(ProjectIntegerEvaluator::normalize(folded->bits, typeKey));
    }
}

void ProjectMethodBodyModel::configureVariableLocalView(MethodLocalSymbol& local, const ast::AstNode* variable,
                                                        std::string_view typeKey, std::size_t methodMemberOrdinal,
                                                        std::size_t scopeOrdinal) const
{
    // SHR-013: de que local presta esta vista, si presta de alguno. Se graba AQUI, al declarar,
    // y no se recalcula al usarla: la expresion que la creo es la unica que lo sabe, y para
    // cuando alguien la devuelve ya no esta a la vista.
    if (!typeKeyIsViewLike(typeKey) && !tupleTypeKeyContainsView(typeKey))
    {
        const ast::AstNode* expression = variable->first();
        const MethodExpressionTypeBinding* value =
            expression != nullptr ? expressionTypeBinding(expression, methodMemberOrdinal) : nullptr;
        if (local.ownership == sema::OwnershipKind::Borrowed && local.localBorrowBindingOrdinal.has_value() &&
            value != nullptr && value->ownsStorageDestination && value->ownershipSourceLocalOrdinal.has_value() &&
            *value->ownershipSourceLocalOrdinal < locals_.size() &&
            expression->kind() == ast::AstNodeKind::UnaryExpression && expression->first() != nullptr &&
            expression->first()->kind() == ast::AstNodeKind::MemberExpression &&
            expression->first()->first() != nullptr &&
            expression->first()->first()->kind() == ast::AstNodeKind::CallExpression)
        {
            const std::size_t ordinal = *value->ownershipSourceLocalOrdinal;
            const std::string& owner = locals_[ordinal].name;
            local.viewSourceFields.push_back("@" + owner);
            local.viewSourceIdentities.push_back({owner, ViewSourceIdentityKind::Local, ordinal});
            local.viewSourceFields.push_back(expression->first()->text());
            local.viewRootLocalName = owner;
            return;
        }
        if (local.ownership == sema::OwnershipKind::Borrowed && local.localBorrowBindingOrdinal.has_value() &&
            value != nullptr && value->ownsStorageDestination &&
            expression->kind() == ast::AstNodeKind::UnaryExpression && expression->first() != nullptr &&
            expression->first()->kind() == ast::AstNodeKind::MemberExpression &&
            expression->first()->first() != nullptr &&
            expression->first()->first()->kind() == ast::AstNodeKind::IdentifierExpression)
        {
            const ast::AstNode* field = expression->first();
            local.viewSourceFields.push_back("@" + field->first()->text());
            local.viewSourceIdentities.push_back({field->first()->text(), ViewSourceIdentityKind::Unknown, 0});
            local.viewSourceFields.push_back(field->text());
            local.viewRootLocalName = field->first()->text();
            return;
        }
        if (local.ownership == sema::OwnershipKind::Borrowed && local.localBorrowBindingOrdinal.has_value() &&
            variable->first() != nullptr && variable->first()->kind() == ast::AstNodeKind::CallExpression &&
            variable->first()->children().size() == 1)
        {
            const ast::AstNode* field = variable->first()->children()[0];
            if (field != nullptr && field->kind() == ast::AstNodeKind::MemberExpression && field->first() != nullptr &&
                field->first()->kind() == ast::AstNodeKind::IdentifierExpression)
            {
                const auto owner = lookupScopeName(scopeOrdinal, field->first()->text());
                const MethodExpressionTypeBinding* source = expressionTypeBinding(field, methodMemberOrdinal);
                if (owner.has_value() && owner->kind == ScopeNameKind::Local && source != nullptr &&
                    source->ownership == sema::OwnershipKind::Borrowed &&
                    source->ownershipSourceLocalOrdinal == owner->semanticOrdinal)
                {
                    local.viewSourceFields.push_back("@" + field->first()->text());
                    local.viewSourceIdentities.push_back({field->first()->text(), ViewSourceIdentityKind::Unknown, 0});
                    local.viewSourceFields.push_back(field->text());
                    local.viewRootLocalName = field->first()->text();
                    return;
                }
            }
        }
        if (variable->auxiliaryText() != "local:pattern-ref" || !variable->text().starts_with("$__nsc_match_") ||
            variable->first() == nullptr || variable->first()->kind() != ast::AstNodeKind::CallExpression ||
            !local.localBorrowBindingOrdinal.has_value())
        {
            return;
        }
        const MethodCallBinding* call = callBinding(variable->first(), methodMemberOrdinal);
        if (call == nullptr || call->receiverSyntax == nullptr)
        {
            return;
        }
        const ast::AstNode* source = variable->first();
        const ast::AstNode* receiver = call->receiverSyntax;
        if (receiver->kind() == ast::AstNodeKind::CallExpression)
        {
            const MethodCallBinding* inner = callBinding(receiver, methodMemberOrdinal);
            if (inner == nullptr || inner->receiverSyntax == nullptr)
            {
                return;
            }
            source = receiver;
            receiver = inner->receiverSyntax;
        }
        if (receiver->kind() != ast::AstNodeKind::MemberExpression)
        {
            return;
        }
        const ast::AstNode* root = receiver;
        while (root != nullptr && (root->kind() == ast::AstNodeKind::MemberExpression ||
                                   root->kind() == ast::AstNodeKind::IndexExpression))
        {
            root = root->first();
        }
        if (root == nullptr || root->kind() != ast::AstNodeKind::IdentifierExpression)
        {
            return;
        }
        collectViewSourceFields(local, source, scopeOrdinal);
        local.viewRootLocalName = root->text();
        return;
    }
    collectViewSourceFields(local, variable->first(), scopeOrdinal);
    const std::optional<std::string> root = viewRootLocalOfExpression(variable->first(), scopeOrdinal);
    if (root.has_value())
    {
        local.viewRootLocalName = *root;
    }
    else if (expressionUsesExpandedParameterPack(variable->first(), methodMemberOrdinal))
    {
        // The backing array is an alloca in this method. Naming the view local as its own
        // root reuses the ordinary SHR-013 return check and gives the user a useful name.
        local.viewRootLocalName = local.name;
    }
}

void ProjectMethodBodyModel::initializeVariableLocal(
    MethodLocalSymbol& local, const ast::AstNode* variable, std::string_view typeKey, std::size_t methodMemberOrdinal,
    std::size_t scopeOrdinal, const MethodEscapeOrigin& pendingReferenceEscapeOrigin,
    std::string pendingReferencePlaceKey, std::optional<std::size_t> pendingReferenceReborrowSourceLocalOrdinal,
    sema::OwnershipKind pendingObjectLifetimeOwnership, sema::OwnershipKind pendingStorageOwnership,
    std::optional<language::CallableTrait> pendingCallableTrait,
    const std::vector<const ast::AstNode*>& variableLengthArrayExtentSyntaxes,
    const std::vector<std::string>& variableLengthArrayExtentTypeKeys,
    std::string_view variableLengthArrayElementTypeKey, const ast::AstNode* variableLengthArrayCountSyntax,
    bool pendingOnePastEndPointer, bool pendingPointerPointeeReadonly, bool pendingPointerPointeeVolatile,
    bool pendingPointerNullable, bool pendingPointerHasProvenance, std::size_t pendingPointerKnownAlignment,
    unsigned pendingPointerAddressSpace, bool isStaticLocal, bool isReferenceLocal, bool isReadonlyReference,
    bool isVariableLengthArray, bool isVolatile, bool isRaii, bool isScope, bool isMoveOnly, bool isPinnedLocal,
    bool isBorrowed, bool hasPendingLocalBorrow)
{
    local.methodMemberOrdinal = methodMemberOrdinal;
    local.scopeOrdinal = scopeOrdinal;
    local.declarationOrdinal = scopes_[scopeOrdinal].localOrdinals.size();
    const ClassMemberSymbol* method = methodSymbol(methodMemberOrdinal);
    if (method != nullptr)
    {
        local.fileId = method->fileId;
    }
    local.range = variable->range();
    local.syntax = variable;
    local.name = variable->text();
    local.typeKey = typeKey;
    // EN: Freeze DEC-10: `T alias = e;` inside a handler names the caught exception too.
    // ES: Congelamiento DEC-10: `T alias = e;` dentro de un handler tambien nombra la excepcion
    //     atrapada.
    local.caughtExceptionScopeOrdinal = caughtExceptionScopeOfValue(variable->first(), scopeOrdinal);
    // EN: Freeze P10: `T alias = e;` of an exception parameter loan inherits the loan.
    // ES: Congelamiento P10: `T alias = e;` de un prestamo de parametro de excepcion lo hereda.
    local.loanedExceptionParameterOrdinal =
        loanedExceptionParameterOfValue(variable->first(), methodSymbol(methodMemberOrdinal), scopeOrdinal);
    local.isStatic = isStaticLocal;
    local.isThreadLocal = isStaticLocal && variable->auxiliaryText() == "local:thread-local"; // L-103
    local.isReference = isReferenceLocal;
    local.referenceMutable = isReferenceLocal && !isReadonlyReference;
    local.referenceEscapeOrigin = pendingReferenceEscapeOrigin;
    if (isReferenceLocal)
    {
        local.referenceLifetimeScopeOrdinal = scopeOrdinal;
        local.referencePlaceKey = std::move(pendingReferencePlaceKey);
        local.referenceReborrowSourceLocalOrdinal = pendingReferenceReborrowSourceLocalOrdinal;
    }
    local.isVariableLengthArray = isVariableLengthArray;
    local.variableLengthArrayElementTypeKey = variableLengthArrayElementTypeKey;
    local.variableLengthArrayCountSyntax = variableLengthArrayCountSyntax;
    local.variableLengthArrayExtentSyntaxes = variableLengthArrayExtentSyntaxes;
    local.variableLengthArrayExtentTypeKeys = variableLengthArrayExtentTypeKeys;
    if (!isVariableLengthArray && variable->first() != nullptr && typeKey.ends_with("*"))
    {
        local.variableLengthArrayRootLocalOrdinal = variableArrayRootLocalOfExpression(variable->first(), scopeOrdinal);
    }
    if (!isReferenceLocal && !isVariableLengthArray && variable->first() != nullptr && typeKey.ends_with("*"))
    {
        local.pointerValueOrigin = pointerValueEscapeOriginOfExpression(variable->first(), scopeOrdinal);
    }
    local.isConst = variable->flag();
    local.isVolatile = isVolatile;
    local.onePastEndPointer = pendingOnePastEndPointer;
    local.pointerPointeeReadonly = pendingPointerPointeeReadonly;
    local.pointerPointeeVolatile = pendingPointerPointeeVolatile;
    local.pointerNullable = pendingPointerNullable;
    local.pointerHasProvenance = pendingPointerHasProvenance;
    local.pointerKnownAlignment = pendingPointerKnownAlignment;
    local.pointerAddressSpace = pendingPointerAddressSpace;
    configureVariableLocalConstant(local, variable, typeKey, methodMemberOrdinal);
    local.isRaii = isRaii;
    local.isScope = isScope;
    local.isMoveOnly = isMoveOnly;
    local.callableTrait = pendingCallableTrait;
    // EN: Freeze P3: a `ref` local aliases storage that some other owner destroys.
    // ES: Congelamiento P3: un local `ref` es alias de almacenamiento que destruye otro dueno.
    local.requiresValueDrop = !local.isReference && memberModel_->typeRequiresValueDrop(typeKey);
    local.isPinned = isPinnedLocal;
    local.ownership = isBorrowed ? sema::OwnershipKind::Borrowed : sema::OwnershipKind::None;
    local.objectLifetimeOwnership = pendingObjectLifetimeOwnership;
    local.storageOwnership = pendingStorageOwnership;
    local.borrowedElementSlots = initializerStoresStringLiterals(variable->first());
    // EN: LKF-325: `int[] b = a;` shares a's storage, but only assignments recorded the alias, so a
    //     declaration left b unrelated to a: deleting b while a reference into a was alive passed.
    //     A native-array initializer that names a local or a parameter, also through a conditional,
    //     now records it as a possible source, as the assignment does.
    // ES: LKF-325: `int[] b = a;` comparte el almacenamiento de a, pero solo las asignaciones
    //     registraban el alias, así que una declaración dejaba b sin relación con a: borrar b con
    //     una referencia viva dentro de a se aceptaba. Un inicializador de arreglo nativo que nombra
    //     un local o un parámetro, también en un condicional, lo registra ahora como posible origen.
    if (!isReferenceLocal && ProjectTypeConversion::isNativeArray(typeKey) && variable->first() != nullptr)
    {
        std::vector<const ast::AstNode*> pending{variable->first()};
        while (!pending.empty())
        {
            const ast::AstNode* current = pending.back();
            pending.pop_back();
            if (current == nullptr)
            {
                continue;
            }
            if (current->kind() == ast::AstNodeKind::ConditionalExpression)
            {
                pending.push_back(current->second());
                pending.push_back(current->third());
                continue;
            }
            if (current->kind() != ast::AstNodeKind::IdentifierExpression)
            {
                continue;
            }
            const MethodNameBinding* source = nameBinding(current, methodMemberOrdinal);
            if (source == nullptr)
            {
                continue;
            }
            if (source->kind == MethodNameBindingKind::Local && source->localOrdinal.has_value() &&
                std::ranges::find(local.possibleReferenceSourceLocals, *source->localOrdinal) ==
                    local.possibleReferenceSourceLocals.end())
            {
                local.possibleReferenceSourceLocals.push_back(*source->localOrdinal);
            }
            else if (source->kind == MethodNameBindingKind::Parameter && source->parameterOrdinal.has_value() &&
                     std::ranges::find(local.possibleReferenceSourceParameters, *source->parameterOrdinal) ==
                         local.possibleReferenceSourceParameters.end())
            {
                local.possibleReferenceSourceParameters.push_back(*source->parameterOrdinal);
            }
        }
    }
    // NS304-T13-F03: the frame object owns object destruction (exactly once at scope exit) while its
    // storage is the frame itself, so there is no heap deallocator to call.
    if (isScope)
    {
        local.objectLifetimeOwnership = sema::OwnershipKind::Owned;
        local.storageOwnership = sema::OwnershipKind::None;
    }
    if (hasPendingLocalBorrow)
    {
        local.localBorrowBindingOrdinal = localBorrowBindings_.size();
    }
    local.lambdaOrdinal = currentLambdaOrdinal_;
    configureVariableLocalView(local, variable, typeKey, methodMemberOrdinal, scopeOrdinal);
}

void ProjectMethodBodyModel::recordVariableShadowing(const ast::AstNode* variable, std::size_t methodMemberOrdinal,
                                                     std::size_t scopeOrdinal)
{
    const std::optional<ScopeName> outer = lookupScopeName(scopeOrdinal, variable->text());
    if (outer.has_value())
    {
        MethodShadowingKind kind = MethodShadowingKind::LocalShadowsLocal;
        if (outer->kind == ScopeNameKind::Parameter)
        {
            kind = MethodShadowingKind::LocalShadowsParameter;
        }
        shadowingEvents_.push_back(
            MethodShadowingEvent{kind, methodMemberOrdinal, scopeOrdinal, variable->text(), variable->range()});
    }
    else if (!memberCandidates(methodMemberOrdinal, variable->text()).empty())
    {
        shadowingEvents_.push_back(MethodShadowingEvent{MethodShadowingKind::LocalShadowsMember, methodMemberOrdinal,
                                                        scopeOrdinal, variable->text(), variable->range()});
    }
}

std::size_t ProjectMethodBodyModel::registerVariableLocal(MethodLocalSymbol local, const ast::AstNode* variable,
                                                          std::size_t scopeOrdinal, bool isVariableLengthArray)
{
    const std::size_t localOrdinal = locals_.size();
    locals_.push_back(std::move(local));
    // EN: PC1. A pointer local whose initializer gave it storage the program only borrows -- a placement
    //     construction into storage somebody else owns -- starts with the flow fact set, so `delete` on it is
    //     refused from here on and a later assignment of another provenance can clear it. The symbol keeps the
    //     ownership as a MAY property, which is what a declaration copied from this local reads.
    // ES: PC1. Un local puntero cuyo inicializador le dio almacenamiento prestado arranca con el hecho de
    //     flujo puesto, asi que `delete` queda rechazado desde aqui y una asignacion posterior con otra
    //     procedencia puede limpiarlo. El simbolo conserva la propiedad como MAY, que es lo que lee una
    //     declaracion copiada de este local.
    if (locals_[localOrdinal].storageOwnership == sema::OwnershipKind::Borrowed &&
        ProjectTypeConversion::isPointer(locals_[localOrdinal].typeKey))
    {
        borrowedStorages_.insert(localOrdinal * 2U);
    }
    if (isVariableLengthArray)
    {
        locals_[localOrdinal].variableLengthArrayRootLocalOrdinal = localOrdinal;
    }
    scopes_[scopeOrdinal].localOrdinals.push_back(localOrdinal);
    scopeNames_[scopeOrdinal].push_back(
        ScopeName{ScopeNameKind::Local, variable->text(), localOrdinal, variable->range()});
    return localOrdinal;
}

void ProjectMethodBodyModel::createVariableLengthArrayExtentLocals(
    const ast::AstNode* variable, const std::vector<const ast::AstNode*>& extentSyntaxes,
    const std::vector<std::string>& extentTypeKeys, std::size_t methodMemberOrdinal, std::size_t scopeOrdinal,
    std::size_t localOrdinal)
{
    // Item 270: multidimensional extents are values, not aliases for their source expressions.
    // Snapshot them in hidden nuint locals in source order so side effects happen once and later
    // assignments to a variable used as an extent cannot silently reshape the array's strides.
    if (extentSyntaxes.size() <= 1)
    {
        return;
    }
    for (std::size_t dimension = 0; dimension < extentSyntaxes.size(); ++dimension)
    {
        MethodLocalSymbol extentLocal;
        extentLocal.methodMemberOrdinal = methodMemberOrdinal;
        extentLocal.scopeOrdinal = scopeOrdinal;
        extentLocal.declarationOrdinal = scopes_[scopeOrdinal].localOrdinals.size();
        extentLocal.fileId = locals_[localOrdinal].fileId;
        extentLocal.range =
            extentSyntaxes[dimension] != nullptr ? extentSyntaxes[dimension]->range() : variable->range();
        extentLocal.syntax = extentSyntaxes[dimension];
        extentLocal.name = "__vla_extent_" + std::to_string(localOrdinal) + "_" + std::to_string(dimension);
        extentLocal.typeKey = dimension < extentTypeKeys.size() ? extentTypeKeys[dimension] : "builtin:nuint";
        extentLocal.lambdaOrdinal = currentLambdaOrdinal_;
        const std::size_t extentOrdinal = locals_.size();
        locals_.push_back(std::move(extentLocal));
        scopes_[scopeOrdinal].localOrdinals.push_back(extentOrdinal);
        assignedLocals_.insert(extentOrdinal);
        locals_[localOrdinal].variableLengthArrayExtentLocalOrdinals.push_back(extentOrdinal);
    }
}

void ProjectMethodBodyModel::updateVariableAssignmentState(const ast::AstNode* variable, std::size_t localOrdinal,
                                                           bool isVariableLengthArray)
{
    // C7 "definite assignment": a declaration with an initializer assigns the local, full stop.
    // Without one, only the types the analysis does not track (aggregates, which the backend
    // zeroes) start out assigned; everything else must be written before it is read. A local
    // re-entering scope on a later loop iteration is re-declared through this same path, so its
    // assigned state is correctly reset rather than inherited from the previous iteration.
    if (variable->first() != nullptr || isVariableLengthArray ||
        (locals_[localOrdinal].isScope &&
         constructionSiteIndex_.latest(variable, locals_[localOrdinal].methodMemberOrdinal).has_value()) ||
        !definiteAssignmentTracksLocal(localOrdinal))
    {
        assignedLocals_.insert(localOrdinal);
    }
    else
    {
        assignedLocals_.erase(localOrdinal);
    }
}

void ProjectMethodBodyModel::updateVariableActiveUnionMember(const ast::AstNode* variable, std::string_view typeKey,
                                                             std::size_t scopeOrdinal, std::size_t localOrdinal)
{
    if (variable->first() != nullptr && variable->first()->kind() == ast::AstNodeKind::AggregateInitializerExpression &&
        aggregateRequiresActiveMember(typeKey))
    {
        const std::optional<std::size_t> typeOrdinal = namedTypeOrdinalForTypeKey(typeKey);
        if (!typeOrdinal.has_value())
        {
            return;
        }
        for (const std::size_t memberOrdinal : memberModel_->membersOfType(*typeOrdinal))
        {
            const ClassMemberSymbol& member = memberModel_->members()[memberOrdinal];
            if (member.kind != ClassMemberKind::Field || member.isStatic || member.isConst || member.isUnnamedBitField)
            {
                continue;
            }
            activeUnionMembers_[localOrdinal * 2U] = memberOrdinal;
            break;
        }
        return;
    }
    if (variable->first() == nullptr || variable->first()->kind() != ast::AstNodeKind::IdentifierExpression ||
        !aggregateRequiresActiveMember(typeKey))
    {
        return;
    }
    const std::optional<ScopeName> source = lookupScopeName(scopeOrdinal, variable->first()->text());
    if (!source.has_value() || (source->kind != ScopeNameKind::Local && source->kind != ScopeNameKind::Parameter))
    {
        return;
    }
    const std::size_t sourceKey = source->semanticOrdinal * 2U + (source->kind == ScopeNameKind::Parameter ? 1U : 0U);
    const auto active = activeUnionMembers_.find(sourceKey);
    if (active != activeUnionMembers_.end())
    {
        activeUnionMembers_[localOrdinal * 2U] = active->second;
    }
}

void ProjectMethodBodyModel::finalizeVariableLocal(std::optional<MethodLocalBorrowBinding>& pendingLocalBorrow,
                                                   const ast::AstNode* variable, std::size_t methodMemberOrdinal,
                                                   std::size_t scopeOrdinal, std::size_t localOrdinal,
                                                   bool isStaticLocal, bool isRaii, bool isScope, bool isMoveOnly)
{
    if (arrayReferenceReplaySource_ != nullptr && localOrdinal < locals_.size() &&
        ProjectTypeConversion::isNativeArray(locals_[localOrdinal].typeKey) && variable->first() != nullptr)
    {
        if (variable->first()->kind() == ast::AstNodeKind::NewExpression && variable->first()->flag())
        {
            arrayReferenceFlow_.arrays.insert(localOrdinal);
            arrayReferenceFlow_.noteTrace(ArrayReferenceTraceKind::Construction, variable->first());
        }
        else
        {
            const auto* initial = variable->first();
            const auto source = initial->kind() == ast::AstNodeKind::IdentifierExpression
                                    ? lookupScopeName(scopeOrdinal, initial->text())
                                    : std::optional<ScopeName>{};
            const auto root = source && source->kind == ScopeNameKind::Local
                                  ? arrayReferenceFlow_.arrayForLocal(source->semanticOrdinal)
                                  : std::nullopt;
            if (root && source->semanticOrdinal < locals_.size() && source->semanticOrdinal != localOrdinal &&
                !isStaticLocal && !isRaii && !locals_[localOrdinal].isReference &&
                locals_[localOrdinal].ownership == sema::OwnershipKind::None &&
                locals_[source->semanticOrdinal].typeKey == locals_[localOrdinal].typeKey)
            {
                arrayReferenceFlow_.arrayAliases[localOrdinal] = *root;
            }
            else
            {
                arrayReferenceFlow_.publicationUnknown = true;
                arrayReferenceFlow_.markUnknown();
            }
        }
    }
    if (arrayReferenceReplaySource_ != nullptr && isRaii && variable->first() != nullptr &&
        variable->first()->kind() == ast::AstNodeKind::ObjectCreationExpression && localOrdinal < locals_.size() &&
        isReferenceTypeKey(locals_[localOrdinal].typeKey))
    {
        arrayReferenceFlow_.create(localOrdinal, localOrdinal);
        // EN: A constructor without a normal exit stops the path at this declaration.
        // ES: Un constructor sin salida normal detiene el camino en esta declaracion.
        if (arrayReferenceReplaySource_->arrayReferenceCreationStops(variable->first(), methodMemberOrdinal))
        {
            arrayReferenceFlow_.stopped = true;
        }
        const auto type = namedTypeOrdinalForTypeKey(locals_[localOrdinal].typeKey);
        if (!type.has_value() || !arrayReferenceReplaySource_->arrayReferencePrivateDefaultConstruction(*type))
        {
            arrayReferenceFlow_.publicationUnknown = true;
            arrayReferenceFlow_.exposedObjects.insert(localOrdinal);
        }
    }
    if (arrayReferenceReplaySource_ != nullptr && variable->first() != nullptr)
    {
        const auto returned = arrayReferencePendingReturns_.find(variable->first());
        if (returned != arrayReferencePendingReturns_.end())
        {
            if (isRaii)
            {
                arrayReferenceFlow_.transfer(returned->second, localOrdinal);
            }
            else
            {
                arrayReferenceFlow_.markUnknown();
            }
            arrayReferencePendingReturns_.erase(returned);
        }
        // EN: `T local = move(owner)`: a RAII local becomes the owner; any other local does not own.
        // ES: `T local = move(dueno)`: un local RAII pasa a ser el dueno; cualquier otro local no posee.
        const ast::AstNode* initial = variable->first();
        if (initial->kind() == ast::AstNodeKind::MoveExpression && initial->first() != nullptr &&
            initial->first()->kind() == ast::AstNodeKind::IdentifierExpression)
        {
            const auto moved = lookupScopeName(scopeOrdinal, initial->first()->text());
            if (moved.has_value() && moved->kind == ScopeNameKind::Local && moved->semanticOrdinal != localOrdinal &&
                arrayReferenceFlow_.owners.contains(moved->semanticOrdinal))
            {
                if (isRaii && !isStaticLocal)
                {
                    arrayReferenceFlow_.transfer(moved->semanticOrdinal, localOrdinal);
                }
                else
                {
                    arrayReferenceFlow_.releaseUnproven(moved->semanticOrdinal);
                }
            }
        }
    }
    // EN: A non-owning reference local (a borrowed alias, a copy of an element) records what it may name, so
    //     storing it into an element later keeps the objects visible to the life rule (doc 20).
    // ES: Un local de referencia no dueno (un alias prestado, una copia de un elemento) registra lo que puede
    //     nombrar, asi guardarlo despues en un elemento mantiene los objetos visibles para la regla de vida
    //     (doc 20).
    if (arrayReferenceReplaySource_ != nullptr && variable->first() != nullptr && !isRaii && !isStaticLocal)
    {
        recordArrayReferenceValueLocal(localOrdinal, variable->first(), scopeOrdinal, methodMemberOrdinal, true);
    }
    if (pendingLocalBorrow.has_value())
    {
        pendingLocalBorrow->localOrdinal = localOrdinal;
        localBorrowBindings_.push_back(std::move(*pendingLocalBorrow));
    }
    if (!isStaticLocal && (isRaii || isScope || locals_[localOrdinal].requiresValueDrop))
    {
        const std::size_t cleanupOrdinal = createCleanupRegion(
            (isRaii || isScope) ? MethodCleanupRegionKind::RaiiDestroy : MethodCleanupRegionKind::ValueLocalDrop,
            variable, variable, methodMemberOrdinal, scopeOrdinal);
        cleanupRegions_[cleanupOrdinal].resourceLocalOrdinal = localOrdinal;
        activeCleanupRegions_.push_back(cleanupOrdinal);
        movedRaiiLocals_.erase(localOrdinal);
        maybeMovedRaiiLocals_.erase(localOrdinal);
    }
    else if (isMoveOnly)
    {
        movedRaiiLocals_.erase(localOrdinal);
        maybeMovedRaiiLocals_.erase(localOrdinal);
    }
}

void ProjectMethodBodyModel::finishVariableAnalysis(
    std::optional<ExpressionResult>& precomputedVarInitializer,
    const std::vector<const ast::AstNode*>& variableLengthArrayExtentSyntaxes,
    const std::vector<std::string>& variableLengthArrayExtentTypeKeys,
    const std::string& variableLengthArrayElementTypeKey, const ast::AstNode* variableLengthArrayCountSyntax,
    const ast::AstNode* variable, const std::string& typeKey, std::size_t methodMemberOrdinal, std::size_t scopeOrdinal,
    diagnostics::DiagnosticEngine& diagnostics, sema::OwnershipKind declaredOwnership, bool isVarInferred,
    bool isStaticLocal, bool isReferenceLocal, bool isReadonlyReference, bool isPinnedReferenceLocal,
    bool isPinnedLocal, bool isMoveOnly, bool isRaii, bool isScope, bool isBorrowed, bool isForeachEnumerator,
    bool managedDelegate, bool isVariableLengthArray, bool isVolatile, const char* ownerSpelling)
{
    std::optional<MethodLocalBorrowBinding> pendingLocalBorrow;
    MethodEscapeOrigin pendingReferenceEscapeOrigin;
    std::string pendingReferencePlaceKey;
    std::optional<std::size_t> pendingReferenceReborrowSourceLocalOrdinal;
    // EN: Freeze (owned arrays): `owned T[]` owns its buffer exactly like `raii T[]`.
    // ES: Congelamiento (arreglos owned): `owned T[]` posee su buffer igual que `raii T[]`.
    const bool raiiOwnsNativeArrayBuffer =
        (variable->hasModifier(TokenKind::KwRaii) || declaredOwnership == sema::OwnershipKind::Owned) &&
        ProjectTypeConversion::isNativeArray(typeKey);
    // T41: `raii borrowed T[]` owns the allocation that stores the slots, while every T slot is
    // an alias. The two keywords are not contradictory for an array: `raii` qualifies the
    // buffer and `borrowed` qualifies its elements. For non-arrays the old contradiction remains.
    const bool raiiBorrowedElementArray = raiiOwnsNativeArrayBuffer && isBorrowed;
    validateVariableQualifiers(variable, typeKey, diagnostics, declaredOwnership, isReferenceLocal, isReadonlyReference,
                               isForeachEnumerator, isRaii, isBorrowed, isVolatile, managedDelegate,
                               raiiOwnsNativeArrayBuffer, ownerSpelling);
    sema::OwnershipKind pendingObjectLifetimeOwnership = sema::OwnershipKind::None;
    sema::OwnershipKind pendingStorageOwnership = sema::OwnershipKind::None;
    std::optional<language::CallableTrait> pendingCallableTrait;
    bool pendingReadonlyBorrowedObject = false;
    bool pendingOnePastEndPointer = false;
    const bool declaredPointerPointeeReadonly =
        variable->typeSyntax() != nullptr && variable->typeSyntax()->isPointeeConst();
    const bool declaredPointerPointeeVolatile =
        variable->typeSyntax() != nullptr && variable->typeSyntax()->isPointeeVolatile();
    const language::PointerContract declaredPointerContract = pointerContractFromSyntax(variable->typeSyntax());
    bool pendingPointerPointeeReadonly = declaredPointerPointeeReadonly;
    bool pendingPointerPointeeVolatile = declaredPointerPointeeVolatile;
    const bool inferredCppVolatilePointeeContract =
        isVarInferred && precomputedVarInitializer && precomputedVarInitializer->pointerPointeeVolatile &&
        (precomputedVarInitializer->cppFlexibleArrayMember || precomputedVarInitializer->cppVolatilePointeeContract);
    const std::optional<bool> inferredCppVolatileMicrosoft =
        inferredCppVolatilePointeeContract ? precomputedVarInitializer->cppVolatilePointeeMicrosoft : std::nullopt;
    const std::size_t inferredCppVolatileAlignment =
        inferredCppVolatilePointeeContract ? precomputedVarInitializer->cppVolatilePointeeAlignment : 0U;
    // T19-002: `var p = &a;` keeps the atomic pointee of a C atomic global. / `var p = &a;` conserva el
    //     apuntado atomico de una global C atomica.
    const bool inferredCppPointerPointeeAtomic =
        isVarInferred && precomputedVarInitializer && precomputedVarInitializer->cppPointerPointeeAtomic;
    declaredInitializerCppVolatile = DeclaredInitializerCppVolatile{};
    bool pendingPointerNullable = declaredPointerContract.nullable;
    bool pendingPointerHasProvenance = declaredPointerContract.hasProvenance;
    std::size_t pendingPointerKnownAlignment = declaredPointerContract.knownAlignment;
    unsigned pendingPointerAddressSpace = declaredPointerContract.addressSpace;
    // A1: reset before the initializer is validated, so a flag never reaches another declaration.
    inferredOwnerFromOwnedInitializer_ = false;
    // CS1: the same for the C string copy of a pointer local.
    pendingLocalCStringCopy_ = false;
    // CC1: the same for the copy constructor of a C++ record local.
    pendingCppCopyConstructor_.reset();
    analyzeVariableInitializer(
        precomputedVarInitializer, pendingLocalBorrow, pendingReferenceEscapeOrigin, pendingReferencePlaceKey,
        pendingReferenceReborrowSourceLocalOrdinal, pendingObjectLifetimeOwnership, pendingStorageOwnership,
        pendingCallableTrait, pendingReadonlyBorrowedObject, pendingOnePastEndPointer, pendingPointerPointeeReadonly,
        pendingPointerPointeeVolatile, pendingPointerNullable, pendingPointerHasProvenance,
        pendingPointerKnownAlignment, pendingPointerAddressSpace, variable, typeKey, methodMemberOrdinal, scopeOrdinal,
        diagnostics, declaredPointerContract, declaredPointerPointeeReadonly, declaredPointerPointeeVolatile,
        isVarInferred, isReferenceLocal, isReadonlyReference, isPinnedReferenceLocal, isMoveOnly, isRaii, isBorrowed,
        isForeachEnumerator, managedDelegate, raiiOwnsNativeArrayBuffer, raiiBorrowedElementArray);
    // A1: an unqualified local initialized by an owned transfer is the inferred owner of the result.
    if (inferredOwnerFromOwnedInitializer_)
    {
        inferredOwnerFromOwnedInitializer_ = false;
        if (!isReferenceLocal && !isVariableLengthArray && !isBorrowed && !isScope)
        {
            isRaii = true;
        }
    }
    if (rejectDuplicateVariable(variable, scopeOrdinal, diagnostics))
    {
        return;
    }
    MethodLocalSymbol local;
    initializeVariableLocal(local, variable, typeKey, methodMemberOrdinal, scopeOrdinal, pendingReferenceEscapeOrigin,
                            std::move(pendingReferencePlaceKey), pendingReferenceReborrowSourceLocalOrdinal,
                            pendingObjectLifetimeOwnership, pendingStorageOwnership, pendingCallableTrait,
                            variableLengthArrayExtentSyntaxes, variableLengthArrayExtentTypeKeys,
                            variableLengthArrayElementTypeKey, variableLengthArrayCountSyntax, pendingOnePastEndPointer,
                            pendingPointerPointeeReadonly, pendingPointerPointeeVolatile, pendingPointerNullable,
                            pendingPointerHasProvenance, pendingPointerKnownAlignment, pendingPointerAddressSpace,
                            isStaticLocal, isReferenceLocal, isReadonlyReference, isVariableLengthArray, isVolatile,
                            isRaii, isScope, isMoveOnly, isPinnedLocal, isBorrowed, pendingLocalBorrow.has_value());
    local.cppVolatilePointeeContract = inferredCppVolatilePointeeContract;
    // C1-02: the levels the declaration writes, or those of the initializer of `var`. / Los niveles que escribe la
    //     declaracion, o los del inicializador de `var`.
    local.pointerLevelQualifiers =
        isVarInferred
            ? (precomputedVarInitializer ? precomputedVarInitializer->pointerLevelQualifiers : std::uint8_t{0})
        : variable->typeSyntax() != nullptr ? variable->typeSyntax()->pointerLevelQualifiers()
                                            : std::uint8_t{0};
    local.cppPointerPointeeAtomic = inferredCppPointerPointeeAtomic;
    // T19-038: `var pp = &a;` keeps what the atomic storage holds. / Conserva lo que guarda el almacenamiento.
    local.cppAtomicPointeeHoldsVolatile =
        inferredCppPointerPointeeAtomic && precomputedVarInitializer->cppAtomicPointeeHoldsVolatile;
    local.cppVolatilePointeeMicrosoft = inferredCppVolatileMicrosoft;
    local.cppVolatilePointeeAlignment = inferredCppVolatileAlignment;
    // EN: T08-D13. A local declared `T volatile*` from C volatile storage is an alias too, like one inferred by `var`.
    // ES: T08-D13. Un local declarado `T volatile*` desde almacenamiento C volatile tambien es alias, como con `var`.
    if (!isVarInferred && declaredPointerPointeeVolatile && declaredInitializerCppVolatile.contract)
    {
        local.cppVolatilePointeeContract = true;
        local.cppVolatilePointeeMicrosoft = declaredInitializerCppVolatile.microsoft;
        local.cppVolatilePointeeAlignment = declaredInitializerCppVolatile.alignment;
    }
    local.readonlyBorrowedObject = pendingReadonlyBorrowedObject;
    if (isReferenceLocal && isReadonlyReference &&
        (variable->auxiliaryText() == "local:foreach-ref" || variable->auxiliaryText() == "local:pattern-ref") &&
        pendingLocalBorrow.has_value())
    {
        local.ownership = sema::OwnershipKind::Borrowed;
    }
    recordVariableShadowing(variable, methodMemberOrdinal, scopeOrdinal);
    const std::size_t localOrdinal =
        registerVariableLocal(std::move(local), variable, scopeOrdinal, isVariableLengthArray);
    // CC1: the local is copy-constructed from its initializer place with the selected copy constructor.
    if (pendingCppCopyConstructor_.has_value())
    {
        locals_[localOrdinal].cppCopyConstructorOrdinal = pendingCppCopyConstructor_;
        pendingCppCopyConstructor_.reset();
    }
    // CS1: the pointer local owns the NUL-terminated copy of its string initializer. The copy is frame storage, so a
    //     static local (module lifetime) and a callable that suspends (its frame is rebuilt on resume) cannot hold
    //     it. Rooting the local at itself makes the frame-storage checks (return, store, capture) apply to it.
    if (pendingLocalCStringCopy_)
    {
        pendingLocalCStringCopy_ = false;
        const ClassMemberSymbol* callable = methodSymbol(methodMemberOrdinal);
        const bool suspends = callable != nullptr && (callable->effects.contains(sema::Effect::Async) ||
                                                      callable->effects.contains(sema::Effect::Generator));
        if (isStaticLocal || suspends)
        {
            diagnostics.report(
                diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                variable->first()->range(),
                std::string(isStaticLocal ? "a static local" : "a local of an async or iterator callable") +
                    " cannot hold the NUL-terminated copy of a runtime string: the copy is storage of the "
                    "current stack frame");
        }
        else
        {
            locals_[localOrdinal].ownsCStringCopy = true;
            locals_[localOrdinal].variableLengthArrayRootLocalOrdinal = localOrdinal;
        }
    }
    assignFnOnceEnvironments(localOrdinal, variable->first(), scopeOrdinal,
                             pendingCallableTrait == language::CallableTrait::FnOnce);
    if (isVariableLengthArray)
    {
        createVariableLengthArrayExtentLocals(variable, variableLengthArrayExtentSyntaxes,
                                              variableLengthArrayExtentTypeKeys, methodMemberOrdinal, scopeOrdinal,
                                              localOrdinal);
    }
    updateVariableAssignmentState(variable, localOrdinal, isVariableLengthArray);
    updateVariableActiveUnionMember(variable, typeKey, scopeOrdinal, localOrdinal);
    finalizeVariableLocal(pendingLocalBorrow, variable, methodMemberOrdinal, scopeOrdinal, localOrdinal, isStaticLocal,
                          isRaii, isScope, isMoveOnly);
    // Analysis-site observation only. Probe, failure and runtime execution are
    // deliberately not inferred; every published candidate remains Unknown.
    if (pendingCallableTrait == language::CallableTrait::FnOnce && variable->first() &&
        variable->first()->kind() == ast::AstNodeKind::LambdaExpression)
    {
        constexpr std::size_t candidateLimit = 4096;
        detail::appendFnOnceCreationCandidate(fnOnceCreationCandidates_, fnOnceCreationCandidateLimitReached_,
                                              {variable, variable->first(), methodMemberOrdinal, scopeOrdinal,
                                               localOrdinal, currentLambdaOrdinal_, FnOnceCandidateStatus::Unknown},
                                              candidateLimit);
    }
}

void ProjectMethodBodyModel::analyzeVariable(const ast::AstNode* variable, std::size_t methodMemberOrdinal,
                                             std::size_t scopeOrdinal, diagnostics::DiagnosticEngine& diagnostics)
{
    if (variable == nullptr || memberModel_ == nullptr || nameLookup_ == nullptr || scopeOrdinal >= scopeNames_.size())
    {
        return;
    }

    bool isPinnedReferenceLocal = false;
    bool isReadonlyReference = false;
    bool isPinnedLocal = false;
    const bool isReferenceLocal =
        classifyVariableReferenceLocal(isPinnedReferenceLocal, isReadonlyReference, isPinnedLocal, variable);
    const bool isDeferValueCapture = variable->auxiliaryText() == "local:defer-value-capture";
    const bool isForeachEnumerator = variable->auxiliaryText() == "local:foreach-enumerator";
    const bool isStaticLocal = variable->hasModifier(TokenKind::KwStatic);

    const bool isVarInferred =
        variable->typeSyntax() != nullptr && variable->typeSyntax()->baseTokenKind() == TokenKind::KwVar;
    std::optional<ExpressionResult> precomputedVarInitializer;
    std::string varInferredTypeKey;
    bool isVariableLengthArray = false;
    std::string variableLengthArrayElementTypeKey;
    const ast::AstNode* variableLengthArrayCountSyntax = nullptr;
    std::vector<const ast::AstNode*> variableLengthArrayExtentSyntaxes;
    std::vector<std::string> variableLengthArrayExtentTypeKeys;

    if (!analyzeVariablePreamble(precomputedVarInitializer, varInferredTypeKey, isVariableLengthArray,
                                 variableLengthArrayElementTypeKey, variableLengthArrayCountSyntax,
                                 variableLengthArrayExtentSyntaxes, variableLengthArrayExtentTypeKeys, variable,
                                 methodMemberOrdinal, scopeOrdinal, diagnostics, isVarInferred))
    {
        return;
    }

    validateVariableStorage(variable, diagnostics, isStaticLocal, isReferenceLocal, isVariableLengthArray);

    const std::string typeKey =
        isVarInferred ? varInferredTypeKey
                      : (isVariableLengthArray ? variableLengthArrayElementTypeKey + '*'
                                               : memberModel_->canonicalTypeKey(variable->typeSyntax(), *nameLookup_));
    if (!isReferenceLocal && typeKey.starts_with("type:"))
    {
        const auto ordinal = nameLookup_->typeOrdinalForIdentity(std::string_view(typeKey).substr(5));
        const auto* imported = ordinal ? nameLookup_->cppImportedType(*ordinal) : nullptr;
        if (imported && imported->isIncomplete &&
            (imported->origin == CppImportedTypeOrigin::CStruct || imported->origin == CppImportedTypeOrigin::CUnion))
        {
            diagnostics.report(
                diagnostics::DiagnosticId::IncompleteType, diagnostics::DiagnosticSeverity::Error, variable->range(),
                "C object local '" + variable->text() + "' cannot be created by value because its type is incomplete");
            return;
        }
        const bool cValue =
            imported && imported->objectLayout && !imported->isIncomplete && imported->deferredImportError.empty() &&
            (imported->origin == CppImportedTypeOrigin::CStruct || imported->origin == CppImportedTypeOrigin::CUnion ||
             ((imported->origin == CppImportedTypeOrigin::CEnum ||
               imported->origin == CppImportedTypeOrigin::CppEnum) &&
              imported->enumBase));
        const bool cppValue = ordinal && nameLookup_->cppTrivialValueEligible(*ordinal);
        if (imported && !cValue && !cppValue && !cppLocalLifetimeAnalysisForTests_)
        {
            diagnostics.report(diagnostics::DiagnosticId::IncompleteType, diagnostics::DiagnosticSeverity::Error,
                               variable->range(),
                               "C/C++ object local '" + variable->text() +
                                   "' cannot be created by value until object lifetime is implemented");
            return;
        }
    }
    if (isStaticLocal && memberModel_->typeContainsThreadLocalSharedPointer(typeKey))
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidType, diagnostics::DiagnosticSeverity::Error,
                           variable->range(),
                           "shared static storage cannot contain a thread-local shared pointer (Rc or WeakRc)");
    }
    // X2-06: a tuple or fixed array local holding a non-trivial C++ record by value would be zero-initialized and
    //     destroyed without a construction. / Un local tupla o arreglo fijo con un record C++ no trivial.
    if (!isReferenceLocal)
    {
        if (const auto held = memberModel_->aggregateHeldCppRecord(typeKey))
        {
            diagnostics.report(
                diagnostics::DiagnosticId::InvalidType, diagnostics::DiagnosticSeverity::Error, variable->range(),
                "C++ type '" + *held +
                    "' is not trivially copyable and destructible, so a NativeSharp value "
                    "(struct field, array element, tuple element or generic argument) cannot hold it; hold it in a "
                    "class field or a local, or by pointer");
        }
    }
    const sema::OwnershipKind declaredOwnership = ownershipKindFromSyntax(variable->typeSyntax());
    const bool isBorrowed = declaredOwnership == sema::OwnershipKind::Borrowed;
    // EN: Freeze P3: a `ref` local aliases its place; it neither copies nor owns a move-only value
    //     (`ref Guard r = ref a[0]`, `foreach (ref Guard g in list)`).
    // ES: Congelamiento P3: un local `ref` es alias de su lugar; no copia ni posee un valor
    //     move-only (`ref Guard r = ref a[0]`, `foreach (ref Guard g in list)`).
    const bool isMoveOnly = !isReferenceLocal && memberModel_->typeIsMoveOnly(typeKey);
    // Bloque 1 item 1/6/7 fix -- `owned T x = ...` declares an OWNING local, exactly like
    // `raii T x = ...`. Before this, the `owned` qualifier on a local was computed here (into
    // `declaredOwnership`) and then silently DISCARDED: only the Borrowed case was ever consulted,
    // so an `owned` local parsed, type-checked, compiled and ran while being treated as an
    // ordinary non-owning binding. Found by real execution, not by reading IR
    // (tests/unit/Stage50_11OwnershipExecutionTests.cpp): the object it owned was never destroyed
    // -- a silent leak of a declared language feature -- it could not be used as a `move(...)`
    // source (so the project's own Stage50_1 syntax sample
    // `owned Resource local = new Resource(); return move(local);` parsed but was rejected by
    // semantic analysis), and copying it into a second owner was accepted, which is a
    // double-ownership hole the equivalent `raii` code has always rejected.
    //
    // Routing it through the same `isRaii` flag is what makes all of that correct at once: that one
    // flag is what opens the cleanup region (destruction at scope exit), what admits a local as a
    // move source, what enables the copy-owner rejection, and what drives moved-from tracking.
    //
    // Scope of the `owned` spelling, deliberately narrower than `raii`'s: it makes the local an
    // owner only for the types that actually own a separate allocation -- a class/interface
    // reference or a native string -- and stays the no-op it always was for everything else. That
    // is not a shortcut, it is the SAME rule `owned` PARAMETERS already follow (see
    // requiresOwnedDestruction and emitOwnedParameterDestroy: "a value type owns no separate heap
    // allocation for `owned` to release"). Making the spellings disagree is what would be
    // surprising.
    //
    // It also keeps working code working. `owned T[] scratch = new T[1]` is an established idiom in
    // this project's own library (LinkedList<T>.AddFirst's real shape, covered by
    // Stage52GenericCollectionsCompilerFixesTests fix 10) used purely as a relocation buffer. An
    // array does not currently destroy its elements at all, so treating that local as an owner
    // would either reject the idiom outright or promise a destruction traversal the compiler does
    // not yet perform -- both worse than leaving it exactly as it was.
    //
    // EN: Freeze (owned arrays): an array destroys its elements now (C-12), so `owned T[]` is an
    //     owner like `raii T[]`: released at scope exit and move-only. DEC-06: unlike `raii T[]`, an
    //     explicit `delete[]` consumes it (see analyzeExpressionKindDeleteExpression), so the
    //     relocation buffers of LinkedList<T> keep their delete[].
    // ES: Congelamiento (arreglos owned): un arreglo ya destruye sus elementos (C-12), asi que
    //     `owned T[]` es dueno como `raii T[]`: se libera al salir del scope y es move-only. DEC-06: a
    //     diferencia de `raii T[]`, un `delete[]` explicito lo consume (ver
    //     analyzeExpressionKindDeleteExpression), asi los buffers de reubicacion de LinkedList<T>
    //     conservan su delete[].
    const bool isOwnedQualified = declaredOwnership == sema::OwnershipKind::Owned;
    const bool managedDelegate = isAnyDelegateTypeKey(typeKey) && !isExternCDelegateTypeKey(typeKey);
    const bool ownedQualifierOwnsStorage =
        isOwnedQualified && (isReferenceTypeKey(typeKey) || typeKey == "builtin:string" || managedDelegate ||
                             ProjectTypeConversion::isNativeArray(typeKey));
    const bool inferredRaiiOwner = variableInfersRaiiOwner(variable, typeKey, declaredOwnership, isStaticLocal,
                                                           isReferenceLocal, isVariableLengthArray);
    const bool isRaii =
        inferredRaiiOwner || variableRequiresRaii(variable, typeKey, isForeachEnumerator, isDeferValueCapture,
                                                  ownedQualifierOwnsStorage, managedDelegate);
    const std::optional<std::size_t> localClassOrdinal = namedTypeOrdinalForTypeKey(typeKey);
    bool implicitScopeObject = variable->first() == nullptr && !isStaticLocal && !isReferenceLocal &&
                               !isVariableLengthArray && !isVarInferred && !isRaii &&
                               declaredOwnership == sema::OwnershipKind::None && !variable->text().starts_with("$") &&
                               localClassOrdinal.has_value() && *localClassOrdinal < nameLookup_->namedTypes().size() &&
                               nameLookup_->namedTypes()[*localClassOrdinal].kind == NamedTypeDeclarationKind::Class;
    if (implicitScopeObject)
    {
        for (const std::size_t memberOrdinal : memberModel_->membersOfType(*localClassOrdinal))
        {
            const ClassMemberSymbol& member = memberModel_->members()[memberOrdinal];
            if (!member.isStatic)
            {
                if (member.kind == ClassMemberKind::Event)
                {
                    implicitScopeObject = false;
                }
                if (member.kind == ClassMemberKind::Field)
                {
                    const auto fieldType = namedTypeOrdinalForTypeKey(member.declaredTypeKey);
                    const bool fieldIsClass =
                        fieldType && *fieldType < nameLookup_->namedTypes().size() &&
                        nameLookup_->namedTypes()[*fieldType].kind == NamedTypeDeclarationKind::Class;
                    if (!isClassLocalScalarFieldCandidate(member) &&
                        !isClassLocalEmptyNativeArrayField(
                            member, ProjectTypeConversion::isNativeArray(member.declaredTypeKey)) &&
                        !isClassLocalEmptyClassReferenceField(member, fieldIsClass) &&
                        !isClassLocalNullOwnedClassField(member, fieldIsClass) &&
                        !isClassLocalNewOwnedClassField(member, fieldIsClass))
                    {
                        implicitScopeObject = false;
                    }
                }
            }
        }
    }
    const bool isScope = variable->auxiliaryText() == "local:scope" || implicitScopeObject;
    if (implicitScopeObject)
    {
        ProjectConstructionSite site;
        site.syntax = variable;
        site.callableOrdinal = methodMemberOrdinal;
        site.kind = ProjectConstructionSiteKind::Object;
        site.targetTypeKey = typeKey;
        site.targetTypeOrdinal = localClassOrdinal;
        site.argumentsTyped = true;
        site.activeErrorHandlers = activeErrorHandlers();
        site.enclosingErrorTypeKey = enclosingErrorTypeKey(methodMemberOrdinal);
        recordConstructionSite(std::move(site));
    }
    const bool isVolatile = variable->hasModifier(TokenKind::KwVolatile);
    // Wording helper: every owner diagnostic below has to name the spelling the user actually
    // wrote, otherwise an `owned` local reports errors about "raii local" and sends them looking at
    // the wrong keyword.
    const char* const ownerSpelling =
        inferredRaiiOwner ? "inferred owner local"
        : ownedQualifierOwnsStorage
            ? "owned local"
            : (isForeachEnumerator ? "foreach enumerator"
                                   : (isDeferValueCapture ? "defer value capture" : "raii local"));
    finishVariableAnalysis(
        precomputedVarInitializer, variableLengthArrayExtentSyntaxes, variableLengthArrayExtentTypeKeys,
        variableLengthArrayElementTypeKey, variableLengthArrayCountSyntax, variable, typeKey, methodMemberOrdinal,
        scopeOrdinal, diagnostics, declaredOwnership, isVarInferred, isStaticLocal, isReferenceLocal,
        isReadonlyReference, isPinnedReferenceLocal, isPinnedLocal, isMoveOnly, isRaii, isScope, isBorrowed,
        isForeachEnumerator, managedDelegate, isVariableLengthArray, isVolatile, ownerSpelling);
}

void ProjectMethodBodyModel::analyzeForInitializer(const ast::AstNode* statement, std::size_t methodMemberOrdinal,
                                                   std::size_t forScope, diagnostics::DiagnosticEngine& diagnostics)
{
    if (statement->first() == nullptr)
    {
        return;
    }
    if (statement->first()->kind() == ast::AstNodeKind::VariableDeclarationStatement)
    {
        analyzeVariable(statement->first(), methodMemberOrdinal, forScope, diagnostics);
    }
    else if (statement->first()->kind() == ast::AstNodeKind::BlockStatement)
    {
        if (statement->first()->auxiliaryText() == "declaration-list")
        {
            analyzeBlock(statement->first(), methodMemberOrdinal, forScope, false, diagnostics);
        }
        else
        {
            for (const ast::AstNode* expressionStatement : statement->first()->children())
            {
                if (expressionStatement != nullptr && expressionStatement->first() != nullptr)
                {
                    analyzeExpression(expressionStatement->first(), methodMemberOrdinal, forScope, diagnostics);
                }
            }
        }
    }
    else
    {
        analyzeExpression(statement->first(), methodMemberOrdinal, forScope, diagnostics);
    }
}

bool ProjectMethodBodyModel::analyzeForCondition(const ast::AstNode* statement, std::size_t methodMemberOrdinal,
                                                 std::size_t forScope, diagnostics::DiagnosticEngine& diagnostics)
{
    const bool conditionAlwaysTrue =
        statement->second() == nullptr || (statement->second()->kind() == ast::AstNodeKind::BooleanLiteralExpression &&
                                           statement->second()->tokenKind() == lexer::TokenKind::KwTrue);
    if (statement->second() == nullptr)
    {
        return conditionAlwaysTrue;
    }
    const ExpressionResult condition =
        analyzeExpression(statement->second(), methodMemberOrdinal, forScope, diagnostics);
    if (condition.valid && condition.typeKey != "builtin:bool" && condition.typeKey != "builtin:never" &&
        !classifyImportedConditionConversion(condition).exists())
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidCondition, diagnostics::DiagnosticSeverity::Error,
                           statement->second()->range(), "for condition must have type bool");
    }
    return conditionAlwaysTrue;
}

OwnershipFlowSnapshot ProjectMethodBodyModel::analyzeForUpdate(const ast::AstNode* statement,
                                                               OwnershipFlowSnapshot backEdgeState,
                                                               const OwnershipFlowSnapshot& /*loopEntry*/,
                                                               std::size_t methodMemberOrdinal, std::size_t forScope,
                                                               diagnostics::DiagnosticEngine& diagnostics)
{
    if (statement->third() == nullptr)
    {
        return backEdgeState;
    }
    const bool unreachableUpdate = !backEdgeState.reachable;
    std::optional<OwnershipFlowSnapshot> savedFlow;
    if (unreachableUpdate)
    {
        // HIR still lowers the update even if the body always exits.
        // Bind it in a disposable state without introducing a reachable back edge.
        savedFlow = captureOwnershipFlow();
        OwnershipFlowSnapshot probe = *savedFlow;
        probe.reachable = true;
        restoreOwnershipFlow(probe);
    }
    else
    {
        restoreOwnershipFlow(backEdgeState);
    }
    const auto* replaySource = arrayReferenceReplaySource_;
    if (unreachableUpdate)
    {
        arrayReferenceReplaySource_ = nullptr;
    }
    if (statement->third()->kind() == ast::AstNodeKind::BlockStatement)
    {
        for (const ast::AstNode* expressionStatement : statement->third()->children())
        {
            if (expressionStatement != nullptr && expressionStatement->first() != nullptr)
            {
                analyzeExpression(expressionStatement->first(), methodMemberOrdinal, forScope, diagnostics);
            }
        }
    }
    else
    {
        analyzeExpression(statement->third(), methodMemberOrdinal, forScope, diagnostics);
    }
    if (savedFlow.has_value())
    {
        arrayReferenceReplaySource_ = replaySource;
        restoreOwnershipFlow(*savedFlow);
        return backEdgeState;
    }
    return captureOwnershipFlow();
}

void ProjectMethodBodyModel::validateForBackEdgeLocals(const ast::AstNode* statement,
                                                       const OwnershipFlowSnapshot& loopEntry,
                                                       const OwnershipFlowSnapshot& backEdgeState,
                                                       std::size_t localCountAtBodyEntry,
                                                       diagnostics::DiagnosticEngine& diagnostics) const
{
    for (std::size_t localOrdinal = 0; localOrdinal < localCountAtBodyEntry; ++localOrdinal)
    {
        if (localOrdinal >= locals_.size() || (!locals_[localOrdinal].isRaii && !locals_[localOrdinal].isMoveOnly))
        {
            continue;
        }
        const bool aliveAtEntry = !snapshotLocalHasAnyFlag(loopEntry, localOrdinal, kLocalMoved | kLocalMaybeMoved);
        const bool movedAtBackEdge =
            snapshotLocalHasAnyFlag(backEdgeState, localOrdinal, kLocalMoved | kLocalMaybeMoved);
        if (!aliveAtEntry || !movedAtBackEdge)
        {
            continue;
        }
        diagnostics.report(
            diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error, statement->range(),
            "RAII owner '" + locals_[localOrdinal].name +
                "' may remain moved across a for-loop back-edge; reinitialize it before the next iteration");
    }
}

void ProjectMethodBodyModel::validateForBackEdgeParameters(const ast::AstNode* statement,
                                                           const ClassMemberSymbol* loopMethod,
                                                           const OwnershipFlowSnapshot& loopEntry,
                                                           const OwnershipFlowSnapshot& backEdgeState,
                                                           diagnostics::DiagnosticEngine& diagnostics) const
{
    if (loopMethod == nullptr)
    {
        return;
    }
    for (std::size_t parameterOrdinal = 0; parameterOrdinal < loopMethod->parameters.size(); ++parameterOrdinal)
    {
        if (loopMethod->parameters[parameterOrdinal].ownership != sema::OwnershipKind::Owned)
        {
            continue;
        }
        const bool aliveAtEntry =
            !snapshotParameterHasAnyFlag(loopEntry, parameterOrdinal, kParameterMoved | kParameterMaybeMoved);
        const bool movedAtBackEdge =
            snapshotParameterHasAnyFlag(backEdgeState, parameterOrdinal, kParameterMoved | kParameterMaybeMoved);
        if (!aliveAtEntry || !movedAtBackEdge)
        {
            continue;
        }
        diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                           statement->range(),
                           "owned parameter '" + loopMethod->parameters[parameterOrdinal].name +
                               "' may remain moved across a for-loop back-edge; transfer it only on an exiting path");
    }
}

void ProjectMethodBodyModel::validateForBackEdgePartialMoves(const ast::AstNode* statement,
                                                             const OwnershipFlowSnapshot& loopEntry,
                                                             const OwnershipFlowSnapshot& backEdgeState,
                                                             diagnostics::DiagnosticEngine& diagnostics) const
{
    std::unordered_set<std::string> entryPartial = loopEntry.partiallyMovedPlaces;
    entryPartial.insert(loopEntry.maybePartiallyMovedPlaces.begin(), loopEntry.maybePartiallyMovedPlaces.end());
    std::unordered_set<std::string> backPartial = backEdgeState.partiallyMovedPlaces;
    backPartial.insert(backEdgeState.maybePartiallyMovedPlaces.begin(), backEdgeState.maybePartiallyMovedPlaces.end());
    for (const std::string& place : backPartial)
    {
        if (entryPartial.contains(place))
        {
            continue;
        }
        diagnostics.report(
            diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error, statement->range(),
            "field path '" + place +
                "' may remain moved across a for-loop back-edge; reinitialize it before the next iteration");
    }
}

void ProjectMethodBodyModel::analyzeFor(const ast::AstNode* statement, std::size_t methodMemberOrdinal,
                                        std::size_t scopeOrdinal, diagnostics::DiagnosticEngine& diagnostics)
{
    if (arrayReferenceReplaySource_ != nullptr)
    {
        arrayReferenceFlow_.markUnknown();
    }
    const std::size_t forScope = createScope(MethodScopeKind::For, methodMemberOrdinal, scopeOrdinal);
    const std::size_t breakCleanupDepth = activeCleanupRegions_.size();
    analyzeForInitializer(statement, methodMemberOrdinal, forScope, diagnostics);
    const std::size_t callCountAtEntry = calls_.size();
    const std::size_t namespaceCallCountAtEntry = namespaceFunctionCalls_.size();
    const std::size_t delegateCountAtEntry = delegateBindings_.size();
    const std::size_t eventCountAtEntry = eventBindings_.size();
    const bool conditionAlwaysTrue = analyzeForCondition(statement, methodMemberOrdinal, forScope, diagnostics);

    const OwnershipFlowSnapshot loopEntry = captureOwnershipFlow();
    const std::size_t localCountAtBodyEntry = locals_.size();
    const ClassMemberSymbol* loopMethod = methodSymbol(methodMemberOrdinal);
    loopStack_.push_back(
        LoopContext{forScope, breakCleanupDepth, activeCleanupRegions_.size(), {}, {}, false, nullptr, {}, false, {}});
    if (!statement->children().empty())
    {
        analyzeBlock(statement->children().front(), methodMemberOrdinal, forScope, true, diagnostics);
    }
    const OwnershipFlowSnapshot bodyFallthroughState = captureOwnershipFlow();
    LoopContext loopContext = std::move(loopStack_.back());
    loopStack_.pop_back();

    std::vector<OwnershipFlowSnapshot> updateEntryStates = std::move(loopContext.continueStates);
    if (bodyFallthroughState.reachable)
    {
        updateEntryStates.push_back(bodyFallthroughState);
    }
    OwnershipFlowSnapshot noUpdateEntry;
    noUpdateEntry.reachable = false;
    OwnershipFlowSnapshot backEdgeState = joinOwnershipFlows(noUpdateEntry, updateEntryStates);
    backEdgeState =
        analyzeForUpdate(statement, std::move(backEdgeState), loopEntry, methodMemberOrdinal, forScope, diagnostics);
    if (backEdgeState.reachable)
    {
        LoopFrame::validateViewOutputBackEdge(*this, statement, callCountAtEntry, namespaceCallCountAtEntry,
                                              delegateCountAtEntry, eventCountAtEntry, methodMemberOrdinal,
                                              diagnostics);
        validateForBackEdgeLocals(statement, loopEntry, backEdgeState, localCountAtBodyEntry, diagnostics);
        validateForBackEdgeParameters(statement, loopMethod, loopEntry, backEdgeState, diagnostics);
        validateForBackEdgePartialMoves(statement, loopEntry, backEdgeState, diagnostics);
        validateFnOnceBackEdge(statement, loopEntry, backEdgeState, diagnostics);
    }

    // T07-F04. A conditionless `for` and `for (; true; ...)` can leave only through `break`.
    // Do not retain the fictitious zero-iteration edge used by ordinary conditional loops.
    OwnershipFlowSnapshot postLoop;
    postLoop.reachable = false;
    if (!conditionAlwaysTrue)
    {
        postLoop = loopEntry;
    }
    postLoop = joinOwnershipFlows(postLoop, loopContext.breakStates);
    if (!conditionAlwaysTrue && backEdgeState.reachable)
    {
        postLoop = joinOwnershipFlow(postLoop, backEdgeState);
    }
    restoreOwnershipFlow(postLoop);
    for (std::size_t index = activeCleanupRegions_.size(); index > breakCleanupDepth; --index)
    {
        recordNormalCleanupContinuation(activeCleanupRegions_[index - 1], statement, methodMemberOrdinal, forScope);
    }
    activeCleanupRegions_.resize(breakCleanupDepth);
}

// ---------------------------------------------------------------------------------------------
// analyzeForeach -- semantic resolution of the array-vs-enumerator-pattern desugaring.
//
// Parser::parseForeachStatement() cannot know the collection's type (parsing is a purely
// syntactic pass), so it builds BOTH possible desugarings unconditionally and stores them on the
// ForeachStatement node:
//   first()  -- `var $__foreach_<id>_source = <collection>;` -- evaluates the collection expression
//                exactly once, regardless of which candidate is chosen below. Whether this ends
//                up `raii` is decided in this function (P0.2, see below), not by the parser.
//   second() -- the array-mode candidate: an index/`.Length` while-loop.
//   third()  -- the enumerator-mode candidate: a `GetEnumerator()`/`MoveNext()`/`Current`
//                while-loop, with the enumerator held in a `raii var` local so it is destroyed
//                automatically on every exit path (break/return/exception) -- NativeSharp's
//                RAII machinery standing in for C#'s implicit `Dispose()` call in foreach's
//                generated `finally` block. `Current` is read as a plain property (P1.1), not a
//                method call.
//   children()[0] -- `collectionProbe`, a throwaway second parse of the collection expression,
//                used below (P0.2) to decide first()'s raii-ness before it is analyzed for real.
//
// This function is the ONE place that decides which candidate is "real": it analyzes first() to
// resolve the synthesized foreach source's typeKey (reusing analyzeVariable exactly as any other `var` local
// would), then dispatches on that typeKey (array types are `<element>[]`, see
// ProjectGenericModel::canonicalTypeKey) to analyze ONLY the matching candidate via analyzeBlock.
// The other candidate's AST subtree is left completely unanalyzed -- no locals are registered for
// it, no diagnostics are produced from it, and it never reaches HIR/MIR/LLVM. It is simply dead
// arena memory, reclaimed with everything else when the compilation unit's AstArena is destroyed.
//
// No new control-flow analysis is written here on purpose: both candidates are built entirely out
// of ordinary VariableDeclarationStatement/WhileStatement nodes, so delegating to analyzeBlock
// means the WhileStatement case in analyzeStatement (loopStack_ push/pop, RAII-across-back-edge
// checking, ownership-flow join, break/continue support) runs completely unmodified. foreach gets
// full loop semantics for free, with zero duplicated logic -- exactly like the HIR/MIR/LLVM
// layers below it, which likewise need no foreach-specific lowering code at all.
void ProjectMethodBodyModel::configureForeachSourceOwnership(const ast::AstNode* statement,
                                                             std::size_t methodMemberOrdinal, std::size_t foreachScope)
{
    // P0.2 of the closure review (STAGE52X_FOREACH_REVISION_TECNICA_Y_FALTANTES.md): decide
    // whether $__foreach_source needs to be `raii` BEFORE analyzing it for real below.
    // Parser::parseForeachStatement always builds sourceDecl as a plain, non-raii `var` local,
    // because at parse time the collection expression's ownership shape is unknown. But if the
    // collection expression is itself owned-returning (e.g. `foreach (var x in
    // factory.CreateList())` where CreateList() returns `owned List<T>`), analyzing it into a
    // non-raii local would hit the ordinary "owned return value cannot initialize a non-owning
    // local" diagnostic (see analyzeVariable, ~line 1738) -- exactly the P0.2 bug this probe
    // exists to avoid.
    //
    // The probe: Parser attached a throwaway, structurally-identical copy of the collection
    // expression (`collectionProbe`, parsed a second time from the same tokens) as this
    // ForeachStatement node's own extra child. Analyzing THAT copy -- rather than analyzing
    // statement->first()'s own initializer expression twice -- avoids double-registering the
    // real node's bindings in nameBindings_/locals_/etc (analyzeExpression has real side
    // effects beyond its return value). The probe's own diagnostics are deliberately discarded
    // into a scratch DiagnosticEngine: this is not real analysis, only its ExpressionResult
    // (ownership / ownershipTransfer / typeKey) is consulted, and the SAME expression is about
    // to be analyzed again for real via analyzeVariable below, whose diagnostics (if any) are
    // the ones that actually reach the user.
    if (statement->children().empty())
    {
        return;
    }
    ast::AstNode* collectionProbe = statement->children()[0];
    diagnostics::DiagnosticEngine scratchDiagnostics;
    const ExpressionResult probe =
        analyzeExpression(collectionProbe, methodMemberOrdinal, foreachScope, scratchDiagnostics);

    // EN: X2. A C++ range that is a place (a local, a field) is iterated in place, as C++'s
    //     `auto&& __range = expr;` binds it: the hidden source is a reference local, so a
    //     container that is not copied implicitly (std::vector) is not copied.
    // ES: X2. Un rango C++ que es un lugar se recorre en su sitio, como lo enlaza el
    //     `auto&& __range = expr;` de C++: la fuente oculta es un local de referencia.
    if (probe.valid && probe.addressable && memberModel_ != nullptr && memberModel_->isCppRangeType(probe.typeKey) &&
        statement->first() != nullptr && statement->first()->auxiliaryText().empty())
    {
        statement->first()->setAuxiliaryText("local:ref");
        return;
    }

    if (probe.valid && probe.readonlyBorrowedObject && ProjectTypeConversion::isNativeArray(probe.typeKey) &&
        (probe.borrowedLocalOrdinal.has_value() || probe.ownershipSourceLocalOrdinal.has_value()) &&
        statement->first()->typeSyntax() != nullptr)
    {
        statement->first()->typeSyntax()->setOwnershipQualifier(ast::OwnershipQualifierSyntaxKind::Borrowed);
        return;
    }

    // Arrays can never be raii (analyzeVariable rejects `raii` on anything but a class/
    // interface reference type or native string), so an owned-returning expression of
    // array type must stay a plain `var` -- it simply forgoes the extra owned-destructor
    // NativeSharp would otherwise emit for a raii owner, same as any other owned array
    // temporary elsewhere in this compiler (arrays are not RAII-tracked). Only
    // reference-like/class-shaped or string owned returns get the `raii` treatment here,
    // mirroring the exact `localTypeOwnable` condition analyzeVariable itself uses.
    const bool probeTypeOwnable =
        probe.valid && (isReferenceTypeKey(probe.typeKey) || probe.typeKey == "builtin:string");
    if (probe.valid && probe.ownership == sema::OwnershipKind::Owned && probe.ownershipTransfer && probeTypeOwnable)
    {
        statement->first()->addModifier(TokenKind::KwRaii);
    }
    else if (probe.valid &&
             (probe.ownership == sema::OwnershipKind::Owned || probe.ownership == sema::OwnershipKind::Borrowed) &&
             collectionProbe->kind() == ast::AstNodeKind::IdentifierExpression &&
             statement->first()->typeSyntax() != nullptr)
    {
        // A named owner is observed by foreach; it is never copied into the synthesized
        // synthesized foreach source. Mark that hidden local as borrowed so its lifetime remains
        // rooted in the original RAII owner for both array and enumerator modes.
        statement->first()->typeSyntax()->setOwnershipQualifier(ast::OwnershipQualifierSyntaxKind::Borrowed);
    }
}

ast::AstNode* ProjectMethodBodyModel::chooseForeachCandidate(const ast::AstNode* statement,
                                                             std::string_view sourceTypeKey,
                                                             diagnostics::DiagnosticEngine& diagnostics) const
{
    // L-065: a fixed-size array (`float[8] Corners`) iterates by index as a heap array does. / Un arreglo fijo
    //     itera por indice como uno de heap.
    const bool isArray = (sourceTypeKey.size() > 2 && sourceTypeKey.compare(sourceTypeKey.size() - 2, 2, "[]") == 0) ||
                         ProjectMemberModel::fixedArrayElementTypeKey(sourceTypeKey).has_value();
    const bool isWritableSpan = sourceTypeKey.starts_with("type:NativeSharp.Core.Span<") ||
                                sourceTypeKey.starts_with("type:NativeSharp.Core.Span__g") ||
                                sourceTypeKey.find("::NativeSharp.Core.Span__g") != std::string::npos;
    const bool isReadonlySpan = sourceTypeKey.starts_with("type:NativeSharp.Core.ReadOnlySpan<") ||
                                sourceTypeKey.starts_with("type:NativeSharp.Core.ReadOnlySpan__g") ||
                                sourceTypeKey.find("::NativeSharp.Core.ReadOnlySpan__g") != std::string::npos;
    const bool isSpan = isWritableSpan || isReadonlySpan;
    if (isReadonlySpan && statement->auxiliaryText() == "foreach:ref-mut")
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                           statement->range(),
                           "foreach ref mut cannot iterate ReadOnlySpan<T>; use foreach ref or value iteration");
    }
    if (isArray)
    {
        return const_cast<ast::AstNode*>(statement->second());
    }
    // X2: a C++ range. / Un rango C++.
    if (statement->children().size() > 2U && memberModel_ != nullptr && memberModel_->isCppRangeType(sourceTypeKey))
    {
        // Its element is `*it`, a value: a mutable reference to it would write a copy. / Su elemento es `*it`, un
        //     valor: una referencia mutable escribiria una copia.
        if (statement->auxiliaryText() == "foreach:ref-mut")
        {
            diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                               statement->range(),
                               "foreach ref mut cannot iterate a C++ range (begin()/end()); iterate by value, "
                               "or write through the container's own accessors");
        }
        return const_cast<ast::AstNode*>(statement->children()[2]);
    }
    if (isSpan && statement->children().size() > 1U)
    {
        return const_cast<ast::AstNode*>(statement->children()[1]);
    }
    return const_cast<ast::AstNode*>(statement->third());
}

bool ProjectMethodBodyModel::beginForeachIterationBorrow(const ast::AstNode* statement,
                                                         const ast::AstNode* chosenCandidate, std::size_t foreachScope)
{
    if (chosenCandidate == nullptr)
    {
        return false;
    }
    const bool lendingIteration =
        statement->auxiliaryText() == "foreach:ref" || statement->auxiliaryText() == "foreach:ref-mut";
    const std::optional<std::string> borrowedSourcePlace =
        lendingIteration && statement->first()->first() != nullptr
            ? storagePlaceKey(statement->first()->first(), foreachScope)
            : std::nullopt;
    if (!borrowedSourcePlace.has_value())
    {
        return false;
    }
    activeIterationBorrows_.push_back(
        ActiveIterationBorrow{*borrowedSourcePlace, statement->auxiliaryText() == "foreach:ref-mut"});
    return true;
}

std::optional<ProjectMethodBodyModel::ForeachAnalysisState>
ProjectMethodBodyModel::beginForeach(const ast::AstNode* statement, std::size_t methodMemberOrdinal,
                                     std::size_t scopeOrdinal, diagnostics::DiagnosticEngine& diagnostics)
{
    if (arrayReferenceReplaySource_ != nullptr)
    {
        arrayReferenceFlow_.markUnknown();
    }
    const std::size_t foreachScope = createScope(MethodScopeKind::Foreach, methodMemberOrdinal, scopeOrdinal);

    // Captured BEFORE the synthesized foreach source is declared below, exactly like analyzeFor captures its
    // own breakCleanupDepth before analyzing its init statement -- see the teardown block at the
    // end of this function for why this is needed (P0.2 fix, see comment there for the full
    // story: the foreach source can now become `raii`, and its cleanup region must be popped by
    // THIS function, the same way analyzeFor pops its own init-scope's cleanup regions, since
    // nothing else ever will).
    const std::size_t foreachCleanupDepth = activeCleanupRegions_.size();
    if (statement->first() == nullptr)
    {
        return std::nullopt;
    }

    configureForeachSourceOwnership(statement, methodMemberOrdinal, foreachScope);

    // Resolve the synthesized foreach source's type by analyzing its declaration exactly like any other `var`
    // local. On success this appends exactly one MethodLocalSymbol to locals_ (see
    // analyzeVariable); on failure (e.g. the collection expression itself doesn't type-check) it
    // reports its own diagnostic and appends nothing, and there is no reliable typeKey left to
    // dispatch on -- bail out rather than guess which candidate to analyze.
    const std::size_t localCountBeforeSource = locals_.size();
    analyzeVariable(statement->first(), methodMemberOrdinal, foreachScope, diagnostics);
    if (locals_.size() != localCountBeforeSource + 1)
    {
        return std::nullopt;
    }

    ast::AstNode* chosenCandidate = chooseForeachCandidate(statement, locals_.back().typeKey, diagnostics);
    if (locals_.back().readonlyBorrowedObject && ProjectTypeConversion::isNativeArray(locals_.back().typeKey) &&
        chosenCandidate != nullptr && chosenCandidate == statement->second() &&
        statement->auxiliaryText() != "foreach:ref" && statement->auxiliaryText() != "foreach:ref-mut" &&
        !chosenCandidate->children().empty())
    {
        const auto elementType = ProjectTypeConversion::nativeArrayElementType(locals_.back().typeKey);
        const NamedTypeDeclaration* namedElement =
            elementType.has_value() ? namedTypeForTypeKey(*elementType) : nullptr;
        const bool borrowedElement =
            elementType.has_value() &&
            (isReferenceTypeKey(*elementType) || ProjectTypeConversion::isNativeArray(*elementType) ||
             (namedElement != nullptr && namedElement->kind == NamedTypeDeclarationKind::Struct));
        ast::AstNode* loop = chosenCandidate->children().front();
        if (borrowedElement && loop != nullptr && !loop->children().empty() && loop->children().front() != nullptr &&
            !loop->children().front()->children().empty())
        {
            ast::AstNode* element = loop->children().front()->children().front();
            if (element != nullptr && element->typeSyntax() != nullptr)
            {
                element->typeSyntax()->setOwnershipQualifier(ast::OwnershipQualifierSyntaxKind::Borrowed);
                element->setAuxiliaryText("local:foreach-readonly-borrow");
            }
        }
    }
    const bool iterationBorrowActive = beginForeachIterationBorrow(statement, chosenCandidate, foreachScope);
    // Everything past this point is ordinary VariableDeclarationStatement/WhileStatement
    // analysis -- including, for the enumerator-mode candidate, the
    // `GetEnumerator()`/`MoveNext()`/`Current` member lookups. Those go through the SAME
    // accessible-member resolution as any other method call/property access, so a collection
    // missing one of these members (or having them with the wrong signature/shape) is
    // reported by the ordinary "no accessible member" / argument-mismatch diagnostics --
    // foreach needs no bespoke "does this type support foreach" pre-check.
    return ForeachAnalysisState{statement, chosenCandidate, foreachScope, foreachCleanupDepth, iterationBorrowActive};
}

void ProjectMethodBodyModel::finishForeach(const ForeachAnalysisState& state, std::size_t methodMemberOrdinal)
{
    if (state.iterationBorrowActive)
    {
        activeIterationBorrows_.pop_back();
    }

    // Teardown for the synthesized foreach source's OWN cleanup region, mirroring analyzeFor's end-of-forScope
    // teardown (see the last lines of analyzeFor above). This is genuinely new: before the P0.2
    // fix, the foreach source was never `raii`, so it never created a cleanup region and this
    // function never needed to pop one -- the gap was latent, not exercised by any existing test.
    // Now that the foreach source CAN be raii (an owned-returning collection source), its cleanup
    // region -- pushed by analyzeVariable above as if it were any other raii local -- must be
    // popped from activeCleanupRegions_ here, once, after the whole foreach statement (source
    // declaration AND whichever candidate was chosen) has finished analysis. Without this, the
    // region stays permanently "active" in the semantic model's bookkeeping, and the NEXT
    // structured exit analyzed anywhere later in the method (a `return`, an enclosing loop's
    // `break`/`continue`) would compute a cleanup path that includes an ordinal LLVM lowering
    // never actually enters/exits for real (foreach's own scope was never wired to do so) --
    // surfacing as "Stage 45.10 structured exit references an inactive cleanup region" in
    // ProjectOopLlvmLowerer, discovered while writing the regression test for this exact fix.
    for (std::size_t index = activeCleanupRegions_.size(); index > state.cleanupDepth; --index)
    {
        recordNormalCleanupContinuation(activeCleanupRegions_[index - 1], state.statement, methodMemberOrdinal,
                                        state.foreachScope);
    }
    activeCleanupRegions_.resize(state.cleanupDepth);
}

void ProjectMethodBodyModel::analyzeForeach(const ast::AstNode* statement, std::size_t methodMemberOrdinal,
                                            std::size_t scopeOrdinal, diagnostics::DiagnosticEngine& diagnostics)
{
    const std::optional<ForeachAnalysisState> state =
        beginForeach(statement, methodMemberOrdinal, scopeOrdinal, diagnostics);
    if (!state.has_value())
    {
        return;
    }
    if (state->chosenCandidate != nullptr)
    {
        analyzeBlock(state->chosenCandidate, methodMemberOrdinal, state->foreachScope, true, diagnostics);
    }
    finishForeach(*state, methodMemberOrdinal);
}

std::string ProjectMethodBodyModel::effectiveReturnTypeKey(const ClassMemberSymbol& method) const
{
    // NS304-T05-F03: an async method returns the future surface at the ABI level, but `return v`
    // yields the awaited inner type; the semantic return check unwraps the future.
    std::string declaredReturnTypeKey = method.declaredTypeKey;
    if (method.effects.contains(sema::Effect::Async))
    {
        const auto inner = language::futureInnerTypeKey(declaredReturnTypeKey);
        if (inner.has_value())
        {
            declaredReturnTypeKey = std::string(*inner);
        }
    }
    return declaredReturnTypeKey;
}

bool ProjectMethodBodyModel::analyzeLambdaReturn(const ast::AstNode* statement, std::size_t methodMemberOrdinal,
                                                 std::size_t scopeOrdinal, diagnostics::DiagnosticEngine& diagnostics)
{
    if (!currentLambdaOrdinal_.has_value())
    {
        return false;
    }
    if (statement->isReference())
    {
        if (statement->first() != nullptr)
        {
            analyzeExpression(statement->first(), methodMemberOrdinal, scopeOrdinal, diagnostics);
        }
        diagnostics.report(diagnostics::DiagnosticId::InvalidReturn, diagnostics::DiagnosticSeverity::Error,
                           statement->range(),
                           "lambda ref returns are not part of the item 313 callable contract; a lambda "
                           "returns by value, so declare a method with a ref return instead");
        return true;
    }
    const std::string expected = currentLambdaReturnTypeKey_;
    if (expected == "builtin:void")
    {
        if (statement->first() != nullptr)
        {
            analyzeExpression(statement->first(), methodMemberOrdinal, scopeOrdinal, diagnostics);
            diagnostics.report(diagnostics::DiagnosticId::InvalidReturn, diagnostics::DiagnosticSeverity::Error,
                               statement->range(), "void lambda cannot return a value");
        }
        return true;
    }
    if (statement->first() == nullptr)
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidReturn, diagnostics::DiagnosticSeverity::Error,
                           statement->range(), "non-void lambda must return a value");
        return true;
    }
    reportCaughtExceptionReturn(statement->first(), scopeOrdinal, diagnostics);
    if (statement->first()->kind() == ast::AstNodeKind::IdentifierExpression)
    {
        const std::optional<ScopeName> returnedName = lookupScopeName(scopeOrdinal, statement->first()->text());
        if (returnedName.has_value() && returnedName->kind == ScopeNameKind::Local &&
            returnedName->semanticOrdinal < locals_.size() && locals_[returnedName->semanticOrdinal].isRaii)
        {
            diagnostics.report(diagnostics::DiagnosticId::InvalidReturn, diagnostics::DiagnosticSeverity::Error,
                               statement->first()->range(),
                               "returning RAII owner '" + locals_[returnedName->semanticOrdinal].name +
                                   "' requires return move(owner) to transfer ownership");
        }
    }
    ExpressionResult value =
        statement->first()->kind() == ast::AstNodeKind::LambdaExpression && isDelegateTypeKey(expected)
            ? bindLambdaToDelegate(statement->first(), expected, methodMemberOrdinal, scopeOrdinal, diagnostics)
            : analyzeExpression(statement->first(), methodMemberOrdinal, scopeOrdinal, diagnostics,
                                isDelegateTypeKey(expected), false, true);
    if (value.methodGroup && isDelegateTypeKey(expected))
    {
        value = bindMethodGroupToDelegate(statement->first(), value, expected, methodMemberOrdinal, scopeOrdinal,
                                          diagnostics);
    }
    if (value.valid && !classifyImportedFlexibleConversion(value, expected).exists())
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidConversion, diagnostics::DiagnosticSeverity::Error,
                           statement->first()->range(),
                           "cannot convert lambda return expression from '" + value.typeKey + "' to '" + expected +
                               "'");
    }
    return true;
}

bool ProjectMethodBodyModel::rejectFinallyReturn(const ast::AstNode* statement, std::size_t methodMemberOrdinal,
                                                 std::size_t scopeOrdinal, diagnostics::DiagnosticEngine& diagnostics)
{
    if (finallyStack_.empty())
    {
        return false;
    }
    if (statement->first() != nullptr)
    {
        analyzeExpression(statement->first(), methodMemberOrdinal, scopeOrdinal, diagnostics);
    }
    diagnostics.report(diagnostics::DiagnosticId::InvalidReturn, diagnostics::DiagnosticSeverity::Error,
                       statement->range(), "return cannot leave a finally block");
    return true;
}

bool ProjectMethodBodyModel::analyzeSimpleReturnRestrictions(const ast::AstNode* statement,
                                                             const ClassMemberSymbol& method,
                                                             std::string_view declaredReturnTypeKey,
                                                             std::size_t methodMemberOrdinal, std::size_t scopeOrdinal,
                                                             diagnostics::DiagnosticEngine& diagnostics)
{
    if (method.kind == ClassMemberKind::Constructor || method.kind == ClassMemberKind::Destructor)
    {
        if (statement->first() != nullptr)
        {
            analyzeExpression(statement->first(), methodMemberOrdinal, scopeOrdinal, diagnostics);
            diagnostics.report(diagnostics::DiagnosticId::InvalidReturn, diagnostics::DiagnosticSeverity::Error,
                               statement->range(),
                               method.kind == ClassMemberKind::Constructor ? "constructor cannot return a value"
                                                                           : "destructor cannot return a value");
        }
        return true;
    }
    if (declaredReturnTypeKey == "builtin:void")
    {
        if (statement->first() != nullptr)
        {
            analyzeExpression(statement->first(), methodMemberOrdinal, scopeOrdinal, diagnostics);
            diagnostics.report(diagnostics::DiagnosticId::InvalidReturn, diagnostics::DiagnosticSeverity::Error,
                               statement->range(), "void instance method cannot return a value");
        }
        return true;
    }
    if (statement->first() == nullptr)
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidReturn, diagnostics::DiagnosticSeverity::Error,
                           statement->range(), "non-void instance method must return a value");
        return true;
    }
    if (!statement->isReference() || method.isReferenceReturn)
    {
        return false;
    }
    analyzeExpression(statement->first(), methodMemberOrdinal, scopeOrdinal, diagnostics);
    diagnostics.report(diagnostics::DiagnosticId::InvalidReturn, diagnostics::DiagnosticSeverity::Error,
                       statement->range(), "return ref is valid only inside a ref-returning method");
    return true;
}

bool ProjectMethodBodyModel::returnLifetimeOutlives(const ClassMemberSymbol& method, std::string_view longer,
                                                    std::string_view shorter) const
{
    if (longer == shorter || longer == "static")
    {
        return true;
    }
    std::unordered_set<std::string> visited;
    std::vector<std::string> pending{std::string(longer)};
    while (!pending.empty())
    {
        std::string current = std::move(pending.back());
        pending.pop_back();
        if (!visited.insert(current).second)
        {
            continue;
        }
        for (const auto& [declaredLonger, declaredShorter] : method.lifetimeOutlivesConstraints)
        {
            if (declaredLonger != current)
            {
                continue;
            }
            if (declaredShorter == shorter)
            {
                return true;
            }
            pending.push_back(declaredShorter);
        }
    }
    return false;
}

bool ProjectMethodBodyModel::validateReferenceReturnLifetime(const ast::AstNode* statement,
                                                             const ClassMemberSymbol& method,
                                                             const MethodEscapeOrigin& escape,
                                                             diagnostics::DiagnosticEngine& diagnostics) const
{
    const std::string_view targetLifetime = method.returnLifetimeName;
    bool lifetimeMatches = true;
    if (targetLifetime == "this")
    {
        lifetimeMatches = escape.kind == MethodEscapeOriginKind::CurrentReceiver;
    }
    else if (targetLifetime == "static")
    {
        lifetimeMatches = escape.lifetimeName.empty() || escape.lifetimeName == "static";
    }
    else if (!targetLifetime.empty() && !escape.lifetimeName.empty())
    {
        lifetimeMatches = returnLifetimeOutlives(method, escape.lifetimeName, targetLifetime);
    }
    if (lifetimeMatches)
    {
        return true;
    }
    const std::string sourceLifetime = escape.lifetimeName.empty() ? std::string("unknown") : escape.lifetimeName;
    diagnostics.report(
        diagnostics::DiagnosticId::InvalidReturn, diagnostics::DiagnosticSeverity::Error, statement->first()->range(),
        "ref return requires lifetime '" + std::string(targetLifetime) + "' but the returned storage has lifetime '" +
            sourceLifetime + "'; add or correct an outlives constraint");
    return false;
}

bool ProjectMethodBodyModel::indexesReceiverFieldStorage(const ast::AstNode* expression,
                                                         std::size_t methodMemberOrdinal,
                                                         std::size_t scopeOrdinal) const
{
    if (expression == nullptr || expression->kind() != ast::AstNodeKind::IndexExpression)
    {
        return false;
    }
    const ast::AstNode* base = expression->first();
    if (base == nullptr)
    {
        return false;
    }
    const MethodExpressionTypeBinding* type = expressionTypeBinding(base, methodMemberOrdinal);
    if (type == nullptr ||
        (!ProjectTypeConversion::isNativeArray(type->typeKey) && !ProjectTypeConversion::isPointer(type->typeKey)))
    {
        return false;
    }
    if (base->kind() == ast::AstNodeKind::MemberExpression)
    {
        return base->first() != nullptr && (base->first()->kind() == ast::AstNodeKind::ThisExpression ||
                                            base->first()->kind() == ast::AstNodeKind::BaseExpression);
    }
    if (base->kind() != ast::AstNodeKind::IdentifierExpression ||
        lookupScopeName(scopeOrdinal, base->text()).has_value())
    {
        return false;
    }
    const MethodNameBinding* binding = nameBinding(base, methodMemberOrdinal);
    return binding != nullptr && binding->kind == MethodNameBindingKind::ImplicitField;
}

bool ProjectMethodBodyModel::analyzeReferenceReturn(const ast::AstNode* statement, const ClassMemberSymbol& method,
                                                    std::size_t methodMemberOrdinal, std::size_t scopeOrdinal,
                                                    diagnostics::DiagnosticEngine& diagnostics)
{
    if (!method.isReferenceReturn)
    {
        return false;
    }
    const ExpressionResult value =
        analyzeExpression(statement->first(), methodMemberOrdinal, scopeOrdinal, diagnostics);
    if (!statement->isReference())
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidReturn, diagnostics::DiagnosticSeverity::Error,
                           statement->range(),
                           "ref-returning method must return an alias with 'return ref expression;'");
        return true;
    }
    if (!value.valid)
    {
        return true;
    }
    if (value.typeKey != method.declaredTypeKey)
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidConversion, diagnostics::DiagnosticSeverity::Error,
                           statement->first()->range(),
                           "ref return requires exact type identity; expression has '" + value.typeKey +
                               "' but method returns ref '" + method.declaredTypeKey + "'");
        return true;
    }
    // EN: Freeze P3: a `ref readonly` return may alias storage the method can only read.
    // ES: Congelamiento P3: un retorno `ref readonly` puede ser alias de almacenamiento que el
    //     metodo solo puede leer.
    const bool readonlyReference = isReadonlyReferenceReturn(method);
    if (!value.addressable || (!value.assignable && !readonlyReference))
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidReturn, diagnostics::DiagnosticSeverity::Error,
                           statement->first()->range(),
                           readonlyReference ? "ref readonly return requires an addressable storage location"
                                             : "ref return requires a mutable addressable storage location");
        return true;
    }
    const MethodEscapeOrigin escape = referenceEscapeOriginOfExpression(statement->first(), scopeOrdinal);
    if (escape.kind == MethodEscapeOriginKind::CurrentFrameLocal ||
        escape.kind == MethodEscapeOriginKind::VariableLengthArray)
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidReturn, diagnostics::DiagnosticSeverity::Error,
                           statement->first()->range(),
                           "ref return cannot expose storage owned by the current stack frame");
        return true;
    }
    if (escape.kind == MethodEscapeOriginKind::CurrentFrameParameter)
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidReturn, diagnostics::DiagnosticSeverity::Error,
                           statement->first()->range(), "ref return cannot expose a by-value or readonly parameter");
        return true;
    }
    // EN: Freeze P3: an element of an array or of a pointer the receiver keeps in a field
    //     (`return ref items[i];` in a collection, `return ref start[i];` in a span) lives while
    //     the receiver's storage does, so it may be returned with the receiver lifetime. The
    //     escape evaluator itself still reports such an element as external storage.
    // ES: Congelamiento P3: un elemento de un arreglo o de un puntero que el receptor guarda en
    //     un campo (`return ref items[i];` en una coleccion, `return ref start[i];` en un span) vive
    //     mientras vive el almacenamiento del receptor, asi que puede devolverse con la vida del
    //     receptor. El evaluador de escape sigue reportando ese elemento como almacenamiento externo.
    const bool receiverElement = method.returnLifetimeName == "this" &&
                                 escape.kind == MethodEscapeOriginKind::ExternalStorage &&
                                 escape.lifetimeName.empty() &&
                                 indexesReceiverFieldStorage(statement->first(), methodMemberOrdinal, scopeOrdinal);
    if (!receiverElement && !validateReferenceReturnLifetime(statement, method, escape, diagnostics))
    {
        return true;
    }
    if (escape.ordinal.has_value())
    {
        noteParameterEscape(methodMemberOrdinal, *escape.ordinal, language::EscapeClass::Return);
    }
    return true;
}

bool ProjectMethodBodyModel::rejectVariableArrayReturn(const ast::AstNode* statement, const ClassMemberSymbol& method,
                                                       std::size_t scopeOrdinal,
                                                       diagnostics::DiagnosticEngine& diagnostics) const
{
    const std::optional<std::size_t> vlaRoot =
        method.declaredTypeKey.ends_with("*") ? variableArrayRootLocalOfExpression(statement->first(), scopeOrdinal)
                                              : std::nullopt;
    // LKF-017: a returned pointer whose value is the address of a local or of `stackalloc`
    // storage dangles as soon as the call returns. A pointer read from elsewhere is unaffected.
    if (!vlaRoot.has_value() && method.declaredTypeKey.ends_with("*") && !method.isReferenceReturn &&
        statement->first() != nullptr)
    {
        if (!pointerExpressionAddressesCurrentFrame(statement->first(), scopeOrdinal))
        {
            return false;
        }
        diagnostics.report(
            diagnostics::DiagnosticId::InvalidReturn, diagnostics::DiagnosticSeverity::Error,
            statement->first()->range(),
            "a pointer to current-frame storage cannot be returned; its stack frame ends with this call");
        return true;
    }
    if (!vlaRoot.has_value())
    {
        return false;
    }
    const std::string name =
        *vlaRoot < locals_.size() ? locals_[*vlaRoot].name : std::string("<variable-length-array>");
    // CS1: the NUL-terminated string copy owned by a pointer local is frame storage too.
    const bool cStringCopy = *vlaRoot < locals_.size() && locals_[*vlaRoot].ownsCStringCopy;
    diagnostics.report(diagnostics::DiagnosticId::InvalidReturn, diagnostics::DiagnosticSeverity::Error,
                       statement->first()->range(),
                       (cStringCopy ? "the NUL-terminated string copy owned by local '" + name + "'"
                                    : "variable-length array storage rooted at '" + name + "'") +
                           " cannot be returned; its stack frame ends with this call");
    return true;
}

bool ProjectMethodBodyModel::reportDirectOwnerReturnWithoutMove(const ast::AstNode* statement,
                                                                const ClassMemberSymbol& method,
                                                                std::size_t scopeOrdinal,
                                                                diagnostics::DiagnosticEngine& diagnostics) const
{
    if (reportCaughtExceptionReturn(statement->first(), scopeOrdinal, diagnostics))
    {
        return true;
    }
    if (reportExceptionLoanReturn(statement->first(), method, scopeOrdinal, diagnostics))
    {
        return true;
    }
    if (method.declaredOwnership == sema::OwnershipKind::Borrowed ||
        statement->first()->kind() != ast::AstNodeKind::IdentifierExpression)
    {
        return false;
    }
    // EN: Freeze (plan item 136): the classifier names the owner local or parameter.
    // ES: Congelamiento (elemento 136 del plan): el clasificador nombra el local o parametro owner.
    const KnownLifeSources returned = knownLifeSourcesOfValue(statement->first(), &method, scopeOrdinal);
    // EN: X2-05. `return o;` of a non-trivial C++ local is C++'s implicit move: the caller's result is move-
    //     constructed (or copy-constructed) from o, which its scope then destroys.
    // ES: X2-05. `return o;` de un local C++ no trivial es el movimiento implicito de C++: el resultado del llamador
    //     se construye por movimiento (o copia) desde o, que su ambito destruye despues.
    if (returned.moveOnlyOwner && returned.local && *returned.local < locals_.size() &&
        cppNonTrivialTemporary(
            [&]
            {
                ExpressionResult probe;
                probe.typeKey = locals_[*returned.local].typeKey;
                probe.valid = true;
                return probe;
            }()))
    {
        return false;
    }
    // EN: L-014. A function-local static owner lives until process exit (its destructor runs from the module
    //     destructor table), so `return root;` from a method whose result does not own is a borrow of storage
    //     that outlives every caller, as `static std::string root; return root;` returning `std::string const&`.
    //     An owned result still requires the explicit transfer, which a static never gives.
    // ES: L-014. Un owner static local vive hasta el fin del proceso, asi que `return root;` desde un metodo cuyo
    //     resultado no es owner es un prestamo de un almacenamiento que sobrevive a todo llamador. Un resultado
    //     owned sigue exigiendo la transferencia explicita.
    if ((returned.raiiOwner || returned.moveOnlyOwner) && returned.local && *returned.local < locals_.size() &&
        locals_[*returned.local].isStatic && method.declaredOwnership != sema::OwnershipKind::Owned)
    {
        return false;
    }
    if (returned.raiiOwner || returned.moveOnlyOwner)
    {
        const MethodLocalSymbol& local = locals_[*returned.local];
        diagnostics.report(diagnostics::DiagnosticId::InvalidReturn, diagnostics::DiagnosticSeverity::Error,
                           statement->first()->range(),
                           local.isRaii ? "returning RAII owner '" + local.name +
                                              "' requires return move(owner) to transfer ownership"
                                        : "returning move-only value '" + local.name + "' requires return move(value)");
        return true;
    }
    if (!returned.parameter.has_value())
    {
        return false;
    }
    const MethodParameterSymbol& parameter = method.parameters[*returned.parameter];
    // Stage 52: an "owned T" parameter closed over a Copy value type needs no
    // ownership ceremony; a move-only value is handled by the next alternative.
    const bool ownedReference = returned.ownedReferenceParameter;
    const bool moveOnlyValue =
        parameter.passKind == ParameterPassKind::Value && memberModel_->typeIsMoveOnly(parameter.typeKey);
    if (!ownedReference && !moveOnlyValue)
    {
        return false;
    }
    diagnostics.report(
        diagnostics::DiagnosticId::InvalidReturn, diagnostics::DiagnosticSeverity::Error, statement->first()->range(),
        parameter.ownership == sema::OwnershipKind::Owned
            ? "returning owned parameter '" + parameter.name + "' requires return move(owner) to transfer ownership"
            : "returning move-only parameter '" + parameter.name + "' requires return move(value)");
    return true;
}

ProjectMethodBodyModel::ExpressionResult
ProjectMethodBodyModel::analyzeReturnValue(const ast::AstNode* statement, const ClassMemberSymbol& method,
                                           std::size_t methodMemberOrdinal, std::size_t scopeOrdinal,
                                           diagnostics::DiagnosticEngine& diagnostics)
{
    ExpressionResult value =
        statement->first()->kind() == ast::AstNodeKind::LambdaExpression && isDelegateTypeKey(method.declaredTypeKey)
            ? bindLambdaToDelegate(statement->first(), method.declaredTypeKey, methodMemberOrdinal, scopeOrdinal,
                                   diagnostics)
            : analyzeExpression(statement->first(), methodMemberOrdinal, scopeOrdinal, diagnostics,
                                isDelegateTypeKey(method.declaredTypeKey), false, true);
    if (value.methodGroup && isDelegateTypeKey(method.declaredTypeKey))
    {
        value = bindMethodGroupToDelegate(statement->first(), value, method.declaredTypeKey, methodMemberOrdinal,
                                          scopeOrdinal, diagnostics);
    }
    return value;
}

bool ProjectMethodBodyModel::rejectRefFieldReturn(const ast::AstNode* statement, const ExpressionResult& value,
                                                  diagnostics::DiagnosticEngine& diagnostics) const
{
    // NS304-T11-F07: a value struct carrying a ref field whose recorded storage is owned by the
    // current stack frame cannot be returned — the struct copy would keep the dangling pointer.
    if (memberModel_ == nullptr || inheritanceModel_ == nullptr)
    {
        return false;
    }
    const std::optional<std::size_t> returnedType = inheritanceModel_->typeOrdinalForTypeKey(value.typeKey);
    for (const auto& [fieldOrdinal, origin] : refFieldOrigins_)
    {
        if (fieldOrdinal >= memberModel_->members().size())
        {
            continue;
        }
        const ClassMemberSymbol& field = memberModel_->members()[fieldOrdinal];
        if (!field.isReferenceReturn)
        {
            continue;
        }
        if (!returnedType.has_value() || field.declaringTypeOrdinal != *returnedType)
        {
            continue;
        }
        if (origin.kind != MethodEscapeOriginKind::CurrentFrameLocal &&
            origin.kind != MethodEscapeOriginKind::VariableLengthArray)
        {
            continue;
        }
        diagnostics.report(diagnostics::DiagnosticId::InvalidReturn, diagnostics::DiagnosticSeverity::Error,
                           statement->first()->range(),
                           "cannot return a value whose ref field '" + field.name +
                               "' aliases storage owned by the current stack frame");
        return true;
    }
    return false;
}

// EN: Freeze DEC-12: returning a field, an element or any other place of a move-only type copies
//     it; the caller drops the copy and the owner drops the original (`list[i].Id` on List<Guard>
//     destroyed the element twice). Only move(...) returns such a place by value; a reference
//     return is analyzed earlier. A local or a by-value parameter is reported by
//     reportDirectOwnerReturnWithoutMove.
// ES: Congelamiento DEC-12: devolver un campo, un elemento u otro lugar de tipo move-only lo
//     copia; el llamador destruye la copia y el dueno destruye el original (`list[i].Id` sobre
//     List<Guard> destruia el elemento dos veces). Solo move(...) devuelve ese lugar por valor; el
//     retorno por referencia se analiza antes. Un local o un parametro por valor los reporta
//     reportDirectOwnerReturnWithoutMove.
bool ProjectMethodBodyModel::rejectMoveOnlyPlaceReturn(const ast::AstNode* statement, const ExpressionResult& value,
                                                       bool directOwnerReturnWithoutMove,
                                                       diagnostics::DiagnosticEngine& diagnostics) const
{
    if (directOwnerReturnWithoutMove || memberModel_ == nullptr || !value.addressable ||
        statement->first()->kind() == ast::AstNodeKind::MoveExpression || !memberModel_->typeIsMoveOnly(value.typeKey))
    {
        return false;
    }
    // X2-05: a non-trivial C++ local returned by name is moved into the result (implicit move). / Un local C++ no
    //     trivial devuelto por nombre se mueve al resultado (movimiento implicito).
    if (statement->first()->kind() == ast::AstNodeKind::IdentifierExpression && cppNonTrivialTemporary(
                                                                                    [&]
                                                                                    {
                                                                                        ExpressionResult probe;
                                                                                        probe.typeKey = value.typeKey;
                                                                                        probe.valid = true;
                                                                                        return probe;
                                                                                    }()))
    {
        return false;
    }
    diagnostics.report(diagnostics::DiagnosticId::NS3020InvalidValueCategory, diagnostics::DiagnosticSeverity::Error,
                       statement->first()->range(),
                       "move-only value of type '" + value.typeKey +
                           "' cannot be copied into the return value; use return move(source) or a ref return");
    return true;
}

bool ProjectMethodBodyModel::rejectBoundMethodReturn(const ast::AstNode* statement, const ExpressionResult& value,
                                                     diagnostics::DiagnosticEngine& diagnostics) const
{
    if (!value.boundMethodBorrowsReceiver ||
        (!value.ownershipSourceLocalOrdinal.has_value() && !value.ownershipSourceParameterOrdinal.has_value()))
    {
        return false;
    }
    diagnostics.report(diagnostics::DiagnosticId::InvalidReturn, diagnostics::DiagnosticSeverity::Error,
                       statement->first()->range(),
                       "bound method borrows its receiver and cannot escape through return; use "
                       "move(receiver.Method) to transfer receiver ownership explicitly");
    return true;
}

language::FunctionType ProjectMethodBodyModel::returnFunctionType(const ClassMemberSymbol& callable)
{
    language::FunctionType type;
    if (callable.hasImplicitThis)
    {
        type.parameters.emplace_back("abi:this");
    }
    for (const MethodParameterSymbol& parameter : callable.parameters)
    {
        type.parameters.push_back(parameter.typeKey);
    }
    type.result = callable.declaredTypeKey;
    type.callingConvention =
        callable.isExternC ? language::CallingConvention::C : language::CallingConvention::NativeSharp;
    type.errorType = callable.declaredErrorTypeKey;
    type.lifetime = callable.returnLifetimeName;
    type.variadic = callable.isVariadic;
    type.isUnsafe = callable.isUnsafe;
    type.isNoHeap = callable.isNoHeap;
    return type;
}

bool ProjectMethodBodyModel::validateMustTailReturn(const ast::AstNode* statement, const ClassMemberSymbol& method,
                                                    const ProjectImplicitConversion& conversion,
                                                    std::size_t methodMemberOrdinal,
                                                    diagnostics::DiagnosticEngine& diagnostics) const
{
    // NativeSharp T08-F06. Unlike `inline`/`noinline`, must_tail is a checked
    // source contract. It is accepted only for a direct return-call whose selected callable has
    // the same physical source signature and while no lexical cleanup remains pending.
    if (!statement->flag())
    {
        return true;
    }
    if (statement->first()->kind() != ast::AstNodeKind::CallExpression)
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidReturn, diagnostics::DiagnosticSeverity::Error,
                           statement->range(), "must_tail return requires a direct call expression");
        return false;
    }
    const ClassMemberSymbol* callee = nullptr;
    if (const NamespaceFunctionCallBinding* call = namespaceFunctionCall(statement->first());
        call != nullptr && call->resolution == MethodCallResolutionKind::Resolved &&
        call->selectedFunctionOrdinal.has_value())
    {
        callee = methodSymbol(namespaceCallableBase_ + *call->selectedFunctionOrdinal);
    }
    if (callee == nullptr)
    {
        const MethodCallBinding* call = callBinding(statement->first(), methodMemberOrdinal);
        if (call != nullptr && call->resolution == MethodCallResolutionKind::Resolved &&
            call->selectedMemberOrdinal.has_value())
        {
            callee = methodSymbol(*call->selectedMemberOrdinal);
        }
    }
    if (callee == nullptr)
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidReturn, diagnostics::DiagnosticSeverity::Error,
                           statement->range(),
                           "must_tail return requires a statically resolved function or method call");
        return false;
    }
    std::string mustTailError;
    if (conversion.kind != ProjectConversionKind::Identity)
    {
        mustTailError = "must_tail return cannot apply a result conversion after the call";
    }
    else
    {
        language::validateMustTail(returnFunctionType(method), returnFunctionType(*callee),
                                   !activeCleanupRegions_.empty(), mustTailError);
    }
    if (mustTailError.empty())
    {
        return true;
    }
    diagnostics.report(diagnostics::DiagnosticId::InvalidReturn, diagnostics::DiagnosticSeverity::Error,
                       statement->range(), std::move(mustTailError));
    return false;
}

bool ProjectMethodBodyModel::validatePointerReturn(const ast::AstNode* statement, const ClassMemberSymbol& method,
                                                   const ExpressionResult& value,
                                                   diagnostics::DiagnosticEngine& diagnostics) const
{
    if (ProjectTypeConversion::isPointer(method.declaredTypeKey) && value.pointerPointeeVolatile &&
        !method.declaredPointerPointeeVolatile)
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidConversion, diagnostics::DiagnosticSeverity::Error,
                           statement->first()->range(), "return would discard pointer pointee volatile qualification");
        return false;
    }
    if (method_body_detail::addsNestedPointeeConst(value.typeKey, value.pointerPointeeReadonly, method.declaredTypeKey,
                                                   method.declaredPointerPointeeReadonly))
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidConversion, diagnostics::DiagnosticSeverity::Error,
                           statement->first()->range(),
                           std::string("return value: ") + method_body_detail::kNestedPointeeConstMessage);
        return false;
    }
    if (const char* error = method_body_detail::nestedPointerQualificationError(
            value.typeKey, value.pointerLevelQualifiers, value.pointerPointeeReadonly, value.pointerPointeeVolatile,
            method.declaredTypeKey, method.declaredPointerLevelQualifiers, method.declaredPointerPointeeReadonly,
            method.declaredPointerPointeeVolatile))
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidConversion, diagnostics::DiagnosticSeverity::Error,
                           statement->first()->range(), std::string("return value: ") + error);
        return false;
    }
    if (!ProjectTypeConversion::isPointer(method.declaredTypeKey) ||
        language::pointerContractImplicitlyAssignable(
            pointerContract(value.pointerNullable, value.pointerPointeeReadonly, value.pointerHasProvenance,
                            value.pointerKnownAlignment, value.pointerAddressSpace),
            pointerContract(method.declaredPointerNullable, method.declaredPointerPointeeReadonly,
                            method.declaredPointerHasProvenance, method.declaredPointerKnownAlignment,
                            method.declaredPointerAddressSpace)))
    {
        return true;
    }
    diagnostics.report(diagnostics::DiagnosticId::InvalidConversion, diagnostics::DiagnosticSeverity::Error,
                       statement->first()->range(),
                       "return value does not satisfy the declared pointer nullability, mutability, provenance, "
                       "alignment, or address-space contract");
    return false;
}

void ProjectMethodBodyModel::noteReturnEscape(const ast::AstNode* statement, const ClassMemberSymbol& method,
                                              const ExpressionResult& value, std::size_t methodMemberOrdinal,
                                              std::size_t scopeOrdinal)
{
    if (typeKeyIsViewLike(method.declaredTypeKey) || tupleTypeKeyContainsView(method.declaredTypeKey))
    {
        // A view can carry several origins, including through copies, calls and
        // reassignment of a parameter whose name appears directly in the return expression.
        // Until the origin set is available, do not publish NoEscape for a possible source.
        for (std::size_t ordinal = 0; ordinal < method.parameters.size(); ++ordinal)
        {
            if (parameterMayCarryEscape(method.parameters[ordinal]) ||
                isReferenceTypeKey(method.parameters[ordinal].typeKey))
            {
                noteParameterEscape(methodMemberOrdinal, ordinal, language::EscapeClass::Return);
            }
        }
        return;
    }
    if (!method.declaredTypeKey.ends_with("*") && method.declaredOwnership != sema::OwnershipKind::Borrowed &&
        !typeKeyIsViewLike(method.declaredTypeKey))
    {
        return;
    }
    const MethodEscapeOrigin escape = method.declaredTypeKey.ends_with("*")
                                          ? pointerValueEscapeOriginOfExpression(statement->first(), scopeOrdinal)
                                          : referenceEscapeOriginOfExpression(statement->first(), scopeOrdinal);
    const bool parameterOrigin = escape.kind == MethodEscapeOriginKind::ExternalStorage ||
                                 escape.kind == MethodEscapeOriginKind::CurrentFrameParameter;
    const std::optional<std::size_t> parameterOrdinal =
        parameterOrigin && escape.ordinal.has_value() ? escape.ordinal : value.ownershipSourceParameterOrdinal;
    if (parameterOrdinal.has_value())
    {
        noteParameterEscape(methodMemberOrdinal, *parameterOrdinal, language::EscapeClass::Return);
    }
}

bool ProjectMethodBodyModel::validateViewReturn(const ast::AstNode* statement, const ClassMemberSymbol& method,
                                                std::size_t methodMemberOrdinal, std::size_t scopeOrdinal,
                                                diagnostics::DiagnosticEngine& diagnostics) const
{
    // SHR-013 "vistas y tiempo de vida" -- EL CRITERIO DEL BLOQUE 3, y esta es su linea.
    //
    // Devolver una vista enraizada en un local del propio metodo es un uso-despues-de-liberar
    // con la cara de un valor normal: el struct viaja por valor, el puntero que lleva dentro
    // apunta a memoria que acaba de morir, y nada en el tipo de retorno lo delata.
    //
    // Por que NO lo atrapaba la comprobacion de prestamo que ya existia (Stage 50.7): esa mira
    // el CALIFICATIVO `borrowed` sobre un tipo por referencia, y `returnTypeOwnable` de arriba
    // la apaga para cualquier struct por valor. Una vista es un struct por valor. El hueco era
    // exactamente ese, y no se ve leyendo la regla vieja: se ve preguntandole por un tipo nuevo
    // que hasta el Bloque 3 no existia.
    if (!typeKeyIsViewLike(method.declaredTypeKey) && !tupleTypeKeyContainsView(method.declaredTypeKey))
    {
        return true;
    }
    const std::optional<std::string> root = viewRootLocalOfExpression(statement->first(), scopeOrdinal);
    if (root.has_value())
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidReturn, diagnostics::DiagnosticSeverity::Error,
                           statement->first()->range(),
                           "view of type '" + method.declaredTypeKey + "' borrows from local '" + *root +
                               "' and cannot be returned: the local dies when the method returns. Take the "
                               "view from a parameter, a field, or return a copy that owns its storage");
        return false;
    }
    if (!expressionUsesExpandedParameterPack(statement->first(), methodMemberOrdinal))
    {
        return true;
    }
    diagnostics.report(diagnostics::DiagnosticId::InvalidReturn, diagnostics::DiagnosticSeverity::Error,
                       statement->first()->range(),
                       "view returned from an expanded parameter pack refers to temporary caller stack storage "
                       "and cannot escape the current method");
    return false;
}

bool ProjectMethodBodyModel::validateScopeReturn(const ast::AstNode* statement, std::size_t scopeOrdinal,
                                                 diagnostics::DiagnosticEngine& diagnostics) const
{
    // NS304-T13-F03: a `scope` object is frame storage and can never escape via return. Only the
    // returned value itself (a direct identifier naming the scope object) escapes; a field read or
    // a method call on it produces a copy and is legal.
    if (statement->first() == nullptr || statement->first()->kind() != ast::AstNodeKind::IdentifierExpression)
    {
        return true;
    }
    // EN: Freeze (plan item 136): the classifier names the scope object.
    // ES: Congelamiento (elemento 136 del plan): el clasificador nombra el objeto scope.
    const KnownLifeSources returned = knownLifeSourcesOfValue(statement->first(), nullptr, scopeOrdinal);
    if (!returned.scopeObject)
    {
        return true;
    }
    diagnostics.report(
        diagnostics::DiagnosticId::InvalidReturn, diagnostics::DiagnosticSeverity::Error, statement->first()->range(),
        "scope object '" + locals_[*returned.local].name + "' lives in the current frame and cannot be returned");
    return false;
}

bool ProjectMethodBodyModel::validateBorrowedReturnValue(const ast::AstNode* statement, const ClassMemberSymbol& method,
                                                         const ExpressionResult& value, bool returnTypeOwnable,
                                                         diagnostics::DiagnosticEngine& diagnostics) const
{
    // A by-value borrowed return has no readonly qualifier for the caller.
    if (value.readonlyBorrowedObject && !isReadonlyReferenceReturn(method))
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidReturn, diagnostics::DiagnosticSeverity::Error,
                           statement->first()->range(),
                           "readonly borrowed object cannot be returned through a mutable borrowed contract");
        return false;
    }
    const bool nullBorrow = statement->first()->kind() == ast::AstNodeKind::NullLiteralExpression;
    bool matchingBorrowedField = false;
    if (!method.isStatic && statement->first()->kind() == ast::AstNodeKind::IdentifierExpression &&
        value.assignmentMemberOrdinal.has_value() && memberModel_ != nullptr &&
        *value.assignmentMemberOrdinal < memberModel_->members().size())
    {
        const ClassMemberSymbol& field = memberModel_->members()[*value.assignmentMemberOrdinal];
        const std::string_view resultLifetime = method.declaredTypeSyntax != nullptr
                                                    ? std::string_view(method.declaredTypeSyntax->lifetimeName())
                                                    : std::string_view{};
        matchingBorrowedField = field.kind == ClassMemberKind::Field && !field.isStatic &&
                                field.declaringTypeOrdinal == method.declaringTypeOrdinal &&
                                field.declaredOwnership == sema::OwnershipKind::Borrowed &&
                                field.declaredTypeSyntax != nullptr && !resultLifetime.empty() &&
                                field.declaredTypeSyntax->lifetimeName() == resultLifetime;
    }
    // EN: L-044. An owned instance field of `this` (`return m_Root;`, `return this.m_Root;`) outlives the call: the
    //     receiver keeps it, and the caller's borrow of the result freezes that receiver while it is alive
    //     (rejectUseOfCallBorrowedOwner).
    // ES: L-044. Un campo owned de instancia de `this` sobrevive a la llamada: el receptor lo conserva, y el prestamo
    //     del resultado en quien llama congela ese receptor mientras vive.
    bool ownedThisField = false;
    if (!method.isStatic && value.assignmentMemberOrdinal.has_value() && memberModel_ != nullptr &&
        *value.assignmentMemberOrdinal < memberModel_->members().size() &&
        (statement->first()->kind() == ast::AstNodeKind::IdentifierExpression ||
         (statement->first()->kind() == ast::AstNodeKind::MemberExpression && statement->first()->first() != nullptr &&
          statement->first()->first()->kind() == ast::AstNodeKind::ThisExpression)))
    {
        const ClassMemberSymbol& field = memberModel_->members()[*value.assignmentMemberOrdinal];
        ownedThisField = field.kind == ClassMemberKind::Field && !field.isStatic &&
                         field.declaringTypeOrdinal == method.declaringTypeOrdinal &&
                         field.declaredOwnership == sema::OwnershipKind::Owned &&
                         !value.ownershipSourceLocalOrdinal.has_value() &&
                         !value.ownershipSourceParameterOrdinal.has_value();
    }
    if (!nullBorrow && !matchingBorrowedField && !ownedThisField && value.ownership != sema::OwnershipKind::Borrowed &&
        returnTypeOwnable)
    {
        std::string message = "borrowed return requires a borrowed value whose lifetime outlives the call";
        if (value.ownershipSourceLocalOrdinal.has_value() && *value.ownershipSourceLocalOrdinal < locals_.size())
        {
            message =
                "borrowed return value outlives local owner '" + locals_[*value.ownershipSourceLocalOrdinal].name + "'";
        }
        else if (value.ownershipSourceParameterOrdinal.has_value() &&
                 *value.ownershipSourceParameterOrdinal < method.parameters.size())
        {
            message = "borrowed return value refers to owned parameter '" +
                      method.parameters[*value.ownershipSourceParameterOrdinal].name +
                      "' whose lifetime ends when the method returns";
        }
        diagnostics.report(diagnostics::DiagnosticId::InvalidReturn, diagnostics::DiagnosticSeverity::Error,
                           statement->first()->range(), std::move(message));
        return false;
    }
    if (nullBorrow || value.borrowedLocalOrdinal.has_value() || !value.ownershipSourceLocalOrdinal.has_value())
    {
        return true;
    }
    const std::size_t ownerOrdinal = *value.ownershipSourceLocalOrdinal;
    diagnostics.report(
        diagnostics::DiagnosticId::InvalidReturn, diagnostics::DiagnosticSeverity::Error, statement->first()->range(),
        "borrowed return value outlives local owner '" +
            (ownerOrdinal < locals_.size() ? locals_[ownerOrdinal].name : std::string("<local-owner>")) + "'");
    return false;
}

bool ProjectMethodBodyModel::configureBorrowedReturnFromLocal(MethodBorrowBinding& borrow,
                                                              const ast::AstNode* statement,
                                                              const ClassMemberSymbol& method,
                                                              const ExpressionResult& value,
                                                              diagnostics::DiagnosticEngine& diagnostics) const
{
    const MethodLocalSymbol& local = locals_[*value.borrowedLocalOrdinal];
    if (!local.localBorrowBindingOrdinal.has_value() || *local.localBorrowBindingOrdinal >= localBorrowBindings_.size())
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidReturn, diagnostics::DiagnosticSeverity::Error,
                           statement->first()->range(), "borrowed return value has no valid lifetime provenance");
        return false;
    }
    const MethodLocalBorrowBinding& localBorrow = localBorrowBindings_[*local.localBorrowBindingOrdinal];
    const std::optional<std::size_t> localOwner =
        localBorrow.sourceOwnerLocalOrdinal.has_value()
            ? localBorrow.sourceOwnerLocalOrdinal
            : (!localBorrow.possibleSourceOwnerLocalOrdinals.empty()
                   ? std::optional<std::size_t>(localBorrow.possibleSourceOwnerLocalOrdinals.front())
                   : std::nullopt);
    if (localOwner.has_value())
    {
        const std::size_t ownerOrdinal = *localOwner;
        const std::string ownerName =
            ownerOrdinal < locals_.size() ? locals_[ownerOrdinal].name : std::string("<local-owner>");
        diagnostics.report(diagnostics::DiagnosticId::InvalidReturn, diagnostics::DiagnosticSeverity::Error,
                           statement->first()->range(),
                           "borrowed return value '" + local.name + "' outlives its owner '" + ownerName + "'");
        return false;
    }
    std::optional<std::size_t> parameterOwner = localBorrow.sourceOwnerParameterOrdinal;
    for (const std::size_t candidate : localBorrow.possibleSourceOwnerParameterOrdinals)
    {
        if (candidate >= method.parameters.size() ||
            method.parameters[candidate].ownership != sema::OwnershipKind::Borrowed)
        {
            parameterOwner = candidate;
            break;
        }
        if (!parameterOwner.has_value())
        {
            parameterOwner = candidate;
        }
    }
    if (parameterOwner.has_value())
    {
        const std::size_t parameterOrdinal = *parameterOwner;
        if (parameterOrdinal >= method.parameters.size() ||
            method.parameters[parameterOrdinal].ownership != sema::OwnershipKind::Borrowed)
        {
            const std::string ownerName = parameterOrdinal < method.parameters.size()
                                              ? method.parameters[parameterOrdinal].name
                                              : std::string("<owned-parameter>");
            diagnostics.report(diagnostics::DiagnosticId::InvalidReturn, diagnostics::DiagnosticSeverity::Error,
                               statement->first()->range(),
                               "borrowed return value '" + local.name + "' refers to owned parameter '" + ownerName +
                                   "' whose lifetime ends when the method returns");
            return false;
        }
        borrow.sourceParameterOrdinal = parameterOrdinal;
    }
    borrow.sourceLocalOrdinal = *value.borrowedLocalOrdinal;
    borrow.kind = MethodBorrowKind::BorrowedLocalToBorrowedReturn;
    return true;
}

bool ProjectMethodBodyModel::configureBorrowedReturnSource(MethodBorrowBinding& borrow, const ast::AstNode* statement,
                                                           const ClassMemberSymbol& method,
                                                           const ExpressionResult& value,
                                                           diagnostics::DiagnosticEngine& diagnostics) const
{
    if (value.borrowedLocalOrdinal.has_value() && *value.borrowedLocalOrdinal < locals_.size())
    {
        return configureBorrowedReturnFromLocal(borrow, statement, method, value, diagnostics);
    }
    if (value.ownershipSourceParameterOrdinal.has_value())
    {
        const std::size_t parameterOrdinal = *value.ownershipSourceParameterOrdinal;
        if (parameterOrdinal >= method.parameters.size() ||
            method.parameters[parameterOrdinal].ownership != sema::OwnershipKind::Borrowed)
        {
            const std::string ownerName = parameterOrdinal < method.parameters.size()
                                              ? method.parameters[parameterOrdinal].name
                                              : std::string("<owned-parameter>");
            diagnostics.report(diagnostics::DiagnosticId::InvalidReturn, diagnostics::DiagnosticSeverity::Error,
                               statement->first()->range(),
                               "borrowed return value refers to owned parameter '" + ownerName +
                                   "' whose lifetime ends when the method returns");
            return false;
        }
        borrow.sourceParameterOrdinal = parameterOrdinal;
        borrow.kind = MethodBorrowKind::BorrowedParameterToBorrowedReturn;
        return true;
    }
    // A borrowed-returning call is itself a lifetime contract supplied by the callee.
    // Forwarding it preserves that contract without manufacturing a new owner.
    borrow.kind = MethodBorrowKind::BorrowedReturnForward;
    return true;
}

bool ProjectMethodBodyModel::analyzeBorrowedReturn(const ast::AstNode* statement, const ClassMemberSymbol& method,
                                                   const ExpressionResult& value, std::size_t methodMemberOrdinal,
                                                   std::size_t scopeOrdinal, bool returnTypeOwnable,
                                                   diagnostics::DiagnosticEngine& diagnostics)
{
    if (method.declaredOwnership != sema::OwnershipKind::Borrowed)
    {
        return false;
    }
    const auto tracesParameterFieldUpdate = [&](std::size_t start)
    {
        std::unordered_set<std::size_t> visited;
        std::vector<std::size_t> pending{start};
        while (!pending.empty())
        {
            const std::size_t ordinal = pending.back();
            pending.pop_back();
            if (ordinal >= locals_.size() || !visited.insert(ordinal).second)
            {
                continue;
            }
            const MethodLocalSymbol& local = locals_[ordinal];
            pending.insert(pending.end(), local.possibleReferenceSourceLocals.begin(),
                           local.possibleReferenceSourceLocals.end());
            if (!local.localBorrowBindingOrdinal.has_value() ||
                *local.localBorrowBindingOrdinal >= localBorrowBindings_.size())
            {
                continue;
            }
            const MethodLocalBorrowBinding& source = localBorrowBindings_[*local.localBorrowBindingOrdinal];
            const ast::AstNode* initializer = local.syntax != nullptr ? local.syntax->first() : nullptr;
            if (initializer != nullptr && initializer->kind() == ast::AstNodeKind::UnaryExpression &&
                source.sourceOwnerParameterOrdinal.has_value() && !local.viewSourceFields.empty())
            {
                return true;
            }
            if (source.sourceKind == MethodLocalBorrowSourceKind::BorrowedLocal &&
                source.sourceLocalOrdinal.has_value())
            {
                pending.push_back(*source.sourceLocalOrdinal);
            }
        }
        return false;
    };
    if (value.ownsStorageDestination && value.ownershipSourceParameterOrdinal.has_value())
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidReturn, diagnostics::DiagnosticSeverity::Error,
                           statement->first()->range(),
                           "borrowed field update cannot be returned without a field lifetime contract");
        return true;
    }
    if (value.borrowedLocalOrdinal.has_value() && tracesParameterFieldUpdate(*value.borrowedLocalOrdinal))
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidReturn, diagnostics::DiagnosticSeverity::Error,
                           statement->first()->range(),
                           "borrowed field update cannot be returned without a field lifetime contract");
        return true;
    }
    if (value.ownership == sema::OwnershipKind::Borrowed && statement->first() != nullptr &&
        statement->first()->kind() == ast::AstNodeKind::CallExpression)
    {
        std::vector<const ast::AstNode*> pending;
        for (const ast::AstNode* argument : statement->first()->children())
        {
            pending.push_back(argument);
        }
        while (!pending.empty())
        {
            const ast::AstNode* argument = pending.back();
            pending.pop_back();
            if (argument == nullptr || argument->kind() == ast::AstNodeKind::LambdaExpression)
            {
                continue;
            }
            if (argument->kind() == ast::AstNodeKind::CallExpression)
            {
                for (const ast::AstNode* nested : argument->children())
                {
                    pending.push_back(nested);
                }
                continue;
            }
            const bool prefixUpdate =
                argument->kind() == ast::AstNodeKind::UnaryExpression &&
                (argument->tokenKind() == TokenKind::PlusPlus || argument->tokenKind() == TokenKind::MinusMinus);
            if (argument->kind() != ast::AstNodeKind::IdentifierExpression &&
                argument->kind() != ast::AstNodeKind::MemberExpression && !prefixUpdate)
            {
                continue;
            }
            const MethodExpressionTypeBinding* binding = expressionTypeBinding(argument, methodMemberOrdinal);
            if (binding == nullptr || binding->ownershipTransfer)
            {
                continue;
            }
            if (prefixUpdate && binding->ownership != sema::OwnershipKind::Borrowed)
            {
                continue;
            }
            const MethodNameBinding* localName = argument->kind() == ast::AstNodeKind::IdentifierExpression
                                                     ? nameBinding(argument, methodMemberOrdinal)
                                                     : nullptr;
            if (localName != nullptr && localName->localOrdinal.has_value() &&
                tracesParameterFieldUpdate(*localName->localOrdinal))
            {
                diagnostics.report(diagnostics::DiagnosticId::InvalidReturn, diagnostics::DiagnosticSeverity::Error,
                                   statement->first()->range(),
                                   "borrowed field update cannot be returned without a field lifetime contract");
                return true;
            }
            if (binding->ownershipSourceParameterOrdinal.has_value())
            {
                const MethodNameBinding* field = argument->kind() == ast::AstNodeKind::MemberExpression
                                                     ? nameBinding(argument, methodMemberOrdinal)
                                                     : nullptr;
                const bool ownedField = field != nullptr && field->candidateMemberOrdinals.size() == 1 &&
                                        memberModel_ != nullptr &&
                                        field->candidateMemberOrdinals[0] < memberModel_->members().size() &&
                                        memberModel_->members()[field->candidateMemberOrdinals[0]].declaredOwnership ==
                                            sema::OwnershipKind::Owned;
                if ((prefixUpdate && binding->ownsStorageDestination) || ownedField)
                {
                    diagnostics.report(
                        diagnostics::DiagnosticId::InvalidReturn, diagnostics::DiagnosticSeverity::Error,
                        statement->first()->range(),
                        ownedField ? "borrowed field cannot be returned without a field lifetime contract"
                                   : "borrowed field update cannot be returned without a field lifetime contract");
                    return true;
                }
                const std::size_t parameter = *binding->ownershipSourceParameterOrdinal;
                if (parameter < method.parameters.size() &&
                    method.parameters[parameter].ownership == sema::OwnershipKind::Owned)
                {
                    diagnostics.report(diagnostics::DiagnosticId::InvalidReturn, diagnostics::DiagnosticSeverity::Error,
                                       statement->first()->range(),
                                       "borrowed return value refers to owned parameter '" +
                                           method.parameters[parameter].name +
                                           "' whose lifetime ends when the method returns");
                    return true;
                }
            }
            if (!binding->ownershipSourceLocalOrdinal.has_value())
            {
                continue;
            }
            const std::size_t owner = *binding->ownershipSourceLocalOrdinal;
            if (owner >= locals_.size() || !locals_[owner].isRaii)
            {
                continue;
            }
            diagnostics.report(diagnostics::DiagnosticId::InvalidReturn, diagnostics::DiagnosticSeverity::Error,
                               statement->first()->range(),
                               "borrowed return value outlives local owner '" + locals_[owner].name + "'");
            return true;
        }
    }
    // Until the returned view's provenance can be expressed across the call boundary,
    // do not permit a class extracted from it to escape as a borrowed return.
    const MethodCallBinding* extracted = callBinding(statement->first(), methodMemberOrdinal);
    if (value.ownership == sema::OwnershipKind::Borrowed && extracted != nullptr &&
        extracted->resolution == MethodCallResolutionKind::Resolved && !extracted->staticCall &&
        typeKeyIsViewLike(extracted->receiverTypeKey))
    {
        diagnostics.report(
            diagnostics::DiagnosticId::InvalidReturn, diagnostics::DiagnosticSeverity::Error,
            statement->first()->range(),
            "borrowed class extracted from a view cannot be returned without proven lifetime provenance");
        return true;
    }
    if (!validateBorrowedReturnValue(statement, method, value, returnTypeOwnable, diagnostics))
    {
        return true;
    }
    const bool nullBorrow = statement->first()->kind() == ast::AstNodeKind::NullLiteralExpression;
    if (nullBorrow)
    {
        return true;
    }
    MethodBorrowBinding borrow;
    borrow.syntax = statement->first();
    borrow.methodMemberOrdinal = methodMemberOrdinal;
    borrow.scopeOrdinal = scopeOrdinal;
    borrow.targetMemberOrdinal = methodMemberOrdinal;
    borrow.typeKey = method.declaredTypeKey;
    if (!configureBorrowedReturnSource(borrow, statement, method, value, diagnostics))
    {
        return true;
    }
    borrowBindings_.push_back(std::move(borrow));
    return true;
}

bool ProjectMethodBodyModel::rejectBorrowedUnqualifiedReturn(const ast::AstNode* statement,
                                                             const ClassMemberSymbol& method,
                                                             const ExpressionResult& value,
                                                             diagnostics::DiagnosticEngine& diagnostics) const
{
    if (method.declaredOwnership != sema::OwnershipKind::None || value.ownership != sema::OwnershipKind::Borrowed)
    {
        return false;
    }
    diagnostics.report(diagnostics::DiagnosticId::InvalidReturn, diagnostics::DiagnosticSeverity::Error,
                       statement->first()->range(),
                       "borrowed value cannot escape through an unqualified return type; declare the return "
                       "type borrowed");
    return true;
}

void ProjectMethodBodyModel::analyzeOwnedReturn(const ast::AstNode* statement, const ClassMemberSymbol& method,
                                                const ExpressionResult& value, std::size_t methodMemberOrdinal,
                                                std::size_t scopeOrdinal, bool directOwnerReturnWithoutMove,
                                                bool returnTypeOwnable, diagnostics::DiagnosticEngine& diagnostics)
{
    if (method.declaredOwnership != sema::OwnershipKind::Owned)
    {
        return;
    }
    const bool freshOwnedObject = statement->first()->kind() == ast::AstNodeKind::ObjectCreationExpression;
    const bool nullOwnedValue = statement->first()->kind() == ast::AstNodeKind::NullLiteralExpression;
    const bool validOwnedTransfer = (value.ownership == sema::OwnershipKind::Owned && value.ownershipTransfer) ||
                                    value.ownershipFreshOwner || freshOwnedObject || nullOwnedValue;
    if (!validOwnedTransfer && returnTypeOwnable)
    {
        if (!directOwnerReturnWithoutMove)
        {
            diagnostics.report(diagnostics::DiagnosticId::InvalidReturn, diagnostics::DiagnosticSeverity::Error,
                               statement->first()->range(),
                               "owned return requires an ownership-transfer expression such as move(owner), "
                               "new T(...), or an owned-returning call");
        }
        return;
    }
    MethodOwnershipTransferBinding transfer;
    transfer.syntax = statement->first();
    transfer.methodMemberOrdinal = methodMemberOrdinal;
    transfer.scopeOrdinal = scopeOrdinal;
    transfer.sourceLocalOrdinal = value.ownershipSourceLocalOrdinal;
    transfer.sourceParameterOrdinal = value.ownershipSourceParameterOrdinal;
    transfer.targetMemberOrdinal = methodMemberOrdinal;
    transfer.typeKey = method.declaredTypeKey;
    if (transfer.sourceLocalOrdinal.has_value())
    {
        transfer.kind = MethodOwnershipTransferKind::MoveLocalToOwnedReturn;
    }
    else if (transfer.sourceParameterOrdinal.has_value())
    {
        transfer.kind = MethodOwnershipTransferKind::MoveParameterToOwnedReturn;
    }
    else
    {
        transfer.kind = MethodOwnershipTransferKind::OwnedReturnForward;
    }
    ownershipTransferBindings_.push_back(std::move(transfer));
}

void ProjectMethodBodyModel::analyzeReturn(const ast::AstNode* statement, std::size_t methodMemberOrdinal,
                                           std::size_t scopeOrdinal, diagnostics::DiagnosticEngine& diagnostics)
{
    const ClassMemberSymbol* method = methodSymbol(methodMemberOrdinal);
    if (method == nullptr)
    {
        return;
    }
    const std::string declaredReturnTypeKey = effectiveReturnTypeKey(*method);
    if (analyzeLambdaReturn(statement, methodMemberOrdinal, scopeOrdinal, diagnostics))
    {
        return;
    }
    if (rejectFinallyReturn(statement, methodMemberOrdinal, scopeOrdinal, diagnostics))
    {
        return;
    }
    recordStructuredExit(MethodStructuredExitKind::Return, statement, methodMemberOrdinal, scopeOrdinal, std::nullopt,
                         0);
    if (analyzeSimpleReturnRestrictions(statement, *method, declaredReturnTypeKey, methodMemberOrdinal, scopeOrdinal,
                                        diagnostics))
    {
        return;
    }
    if (analyzeReferenceReturn(statement, *method, methodMemberOrdinal, scopeOrdinal, diagnostics))
    {
        return;
    }
    if (rejectVariableArrayReturn(statement, *method, scopeOrdinal, diagnostics))
    {
        return;
    }
    const bool directOwnerReturnWithoutMove =
        reportDirectOwnerReturnWithoutMove(statement, *method, scopeOrdinal, diagnostics);
    const ExpressionResult value =
        analyzeReturnValue(statement, *method, methodMemberOrdinal, scopeOrdinal, diagnostics);
    if (!value.valid)
    {
        return;
    }
    if (rejectRefFieldReturn(statement, value, diagnostics))
    {
        return;
    }
    if (rejectBoundMethodReturn(statement, value, diagnostics))
    {
        return;
    }
    if (rejectMoveOnlyPlaceReturn(statement, value, directOwnerReturnWithoutMove, diagnostics))
    {
        return;
    }
    ProjectImplicitConversion conversion = classifyImportedFlexibleConversion(value, declaredReturnTypeKey);
    // EN: LT1. A string literal returned as a pointer to read-only 8-bit characters (`sbyte const* F()`) points at
    //     its static NUL-terminated bytes, as when it initializes such a local (L-078): the bytes live as long as the
    //     program and the declared pointee keeps callers from writing through the result.
    // ES: LT1. Un literal devuelto como puntero a caracteres de 8 bits de solo lectura apunta a sus bytes estaticos
    //     con NUL, como al inicializar un local asi: viven lo que el programa y el apuntado declarado impide escribir.
    if (!conversion.exists() && value.typeKey == "string-literal" && method->declaredPointerPointeeReadonly &&
        (declaredReturnTypeKey == "builtin:sbyte*" || declaredReturnTypeKey == "builtin:byte*" ||
         declaredReturnTypeKey == "builtin:char*"))
    {
        conversion = ProjectImplicitConversion{ProjectConversionKind::StringLiteralToCharPointer, 5, value.typeKey,
                                               declaredReturnTypeKey, std::nullopt};
    }
    if (!conversion.exists())
    {
        if (!reportTupleConversionFailure(value.typeKey, declaredReturnTypeKey, statement->first()->range(),
                                          diagnostics))
        {
            diagnostics.report(diagnostics::DiagnosticId::InvalidConversion, diagnostics::DiagnosticSeverity::Error,
                               statement->first()->range(),
                               "cannot convert return expression from '" + value.typeKey + "' to '" +
                                   declaredReturnTypeKey + "'");
        }
        return;
    }
    if (!validateMustTailReturn(statement, *method, conversion, methodMemberOrdinal, diagnostics))
    {
        return;
    }
    if (!validatePointerReturn(statement, *method, value, diagnostics))
    {
        return;
    }
    rejectNewToNonOwnedReturn(statement, *method, value, diagnostics);
    rejectOwnedTemporaryBorrowEscape(value, statement->first(), "the return of '" + method->name + "'", diagnostics);
    noteReturnEscape(statement, *method, value, methodMemberOrdinal, scopeOrdinal);
    // Stage 52: a generic method's declared "owned T"/"borrowed T" return type may monomorphize
    // to a plain value type (int, bool, a struct, ...) for a given closed T. Ownership/borrow
    // provenance tracking is meaningless there -- a value has no lifetime to escape and nothing
    // to transfer -- so the strict transfer/borrow-provenance checks below only apply when the
    // method's ACTUAL closed return type needs ownership tracking. The bookkeeping past each
    // check (registering a forwarding borrow/transfer binding) still runs unconditionally; it
    // is inert for a value-typed return since there is no RAII cleanup to suppress.
    const bool returnTypeOwnable = typeKeyIsOwnable(method->declaredTypeKey);
    if (!validateViewReturn(statement, *method, methodMemberOrdinal, scopeOrdinal, diagnostics))
    {
        return;
    }
    if (!validateScopeReturn(statement, scopeOrdinal, diagnostics))
    {
        return;
    }
    if (analyzeBorrowedReturn(statement, *method, value, methodMemberOrdinal, scopeOrdinal, returnTypeOwnable,
                              diagnostics))
    {
        return;
    }
    if (rejectBorrowedUnqualifiedReturn(statement, *method, value, diagnostics))
    {
        return;
    }
    analyzeOwnedReturn(statement, *method, value, methodMemberOrdinal, scopeOrdinal, directOwnerReturnWithoutMove,
                       returnTypeOwnable, diagnostics);
}

const MethodNameBinding* ProjectMethodBodyModel::recordedNameBinding(const ast::AstNode* syntax,
                                                                     std::size_t callableOrdinal) const noexcept
{
    return nameBinding(syntax, callableOrdinal);
}

// The constant folder for `case` labels.
//
// WHY IT EXISTS SEPARATELY. The body model already computes `ExpressionResult::integerConstant`,
// but only for the shapes that need it for overload resolution -- literals, unary minus on a
// literal, casts. A `case` label needs more than that and needs it for a different reason: two
// labels that name the same value must be REJECTED, and "the same value" cannot be decided by
// comparing syntax. `case WM_DESTROY:` and `case 2:` are the same label.
//
// WHAT IT DELIBERATELY DOES NOT DO. It is not a general constant evaluator: no floats, no strings,
// no method calls, no `sizeof`. Anything it cannot answer for comes back as std::nullopt and the
// caller reports "a case label must be a compile-time integer constant", which is a better outcome
// than a folder that quietly gets a hard case wrong.
std::optional<std::size_t> ProjectMethodBodyModel::constantMemberOfType(std::size_t typeOrdinal,
                                                                        std::string_view name) const noexcept
{
    if (memberModel_ == nullptr)
    {
        return std::nullopt;
    }
    for (const std::size_t ordinal : memberModel_->membersOfType(typeOrdinal))
    {
        if (ordinal >= memberModel_->members().size())
        {
            continue;
        }
        const ClassMemberSymbol& member = memberModel_->members()[ordinal];
        if (member.kind != ClassMemberKind::Field || member.name != name)
        {
            continue;
        }
        if (member.isConst || member.isEnumConstant)
        {
            return ordinal;
        }
    }
    return std::nullopt;
}

// CC1-105. El plegado de constantes enteras ya NO se implementa aqui.
//
// Aqui vivia un segundo evaluador de constantes, escrito para las etiquetas de `switch`, que
// operaba todo sobre `std::int64_t` sin consultar el tipo semantico del valor. Produjo cuatro
// defectos P1 de una sola vez -- casts que no normalizaban (C-001), division/modulo/shift sin
// signo evaluados con signo (C-002), minimo-con-signo entre -1 sin proteger (C-003, comportamiento
// indefinido DENTRO del compilador disparado por texto de entrada) y ancho de shift fijo a 64
// (C-004) -- y no por descuido: un evaluador que no conoce el tipo del valor que evalua no puede
// dar la respuesta correcta a ninguna de esas cuatro preguntas.
//
// Ahora esto es un adaptador: `ProjectIntegerEvaluator` hace el trabajo, y este modelo solo le
// presta su resolucion de nombres. Devuelve el par (bits, tipo) para que el llamador pueda
// normalizar al tipo gobernante antes de comparar.
std::optional<ProjectIntegerValue> ProjectMethodBodyModel::foldIntegerConstant(
    const ast::AstNode* expression, std::optional<std::size_t> declaringTypeOrdinal, std::size_t callableOrdinal) const
{
    const ConstantMemberResolver resolver(*this, callableOrdinal);
    return ProjectIntegerEvaluator(&resolver).evaluate(expression, declaringTypeOrdinal);
}

std::optional<ProjectIntegerValue>
ProjectMethodBodyModel::ConstantMemberResolver::resolveDirectInteger(const ast::AstNode* syntax) const
{
    if (!syntax || !model_.namespaceFunctionModel_)
    {
        return std::nullopt;
    }
    const MethodNameBinding* binding = model_.recordedNameBinding(syntax, callableOrdinal_);
    if (!binding || binding->kind != MethodNameBindingKind::NamespaceState ||
        binding->candidateMemberOrdinals.size() != 1)
    {
        return std::nullopt;
    }
    const auto ordinal = binding->candidateMemberOrdinals.front();
    const auto states = model_.namespaceFunctionModel_->states();
    if (ordinal >= states.size() || !states[ordinal].isCppEnumConstant || !states[ordinal].isConst ||
        states[ordinal].initializerKind != NamespaceStateInitializerKind::Integer)
    {
        return std::nullopt;
    }
    // EN: EC1. An enumerator of an unscoped C++ (or C) enum folds as its underlying integer (Item 9.9), so it is a
    //     constant `case` label (`case BOX_SHAPE_PROXYTYPE:` on the int of getShapeType()), as in C++.
    // ES: EC1. Un enumerador de un enum C++ sin ambito (o C) se pliega como su entero subyacente (Item 9.9), asi es
    //     una etiqueta `case` constante, como en C++.
    std::string typeKey = states[ordinal].declaredTypeKey;
    if (!ProjectIntegerEvaluator::isIntegerType(typeKey))
    {
        if (const auto underlying = cppImportedCEnumUnderlying(model_.nameLookup_, typeKey))
        {
            typeKey = *underlying;
        }
    }
    return ProjectIntegerValue{states[ordinal].integerValue, typeKey};
}

std::optional<std::size_t> ProjectMethodBodyModel::ConstantMemberResolver::resolveConstantMember(
    const ast::AstNode* syntax, std::optional<std::size_t> declaringTypeOrdinal) const
{
    // Dos formas llegan aqui y las dos importan: `Color.Red`, y `Messages.Destroy` (un campo
    // `const int`, que es lo que es todo identificador de mensaje de Win32). El nombre ya lo
    // resolvio analyzeExpression, asi que esto lee el binding que dejo en vez de hacer lookup una
    // segunda vez y arriesgar una respuesta distinta.
    if (syntax == nullptr)
    {
        return std::nullopt;
    }
    const MethodNameBinding* binding = model_.recordedNameBinding(syntax, callableOrdinal_);
    if (binding != nullptr && binding->kind != MethodNameBindingKind::NamespaceState &&
        binding->candidateMemberOrdinals.size() == 1)
    {
        return binding->candidateMemberOrdinals.front();
    }

    // Dentro del inicializador de un campo `const` puede no haber binding que leer: build()
    // analiza los CUERPOS DE METODO ANTES que los inicializadores de campo, asi que cuando una
    // etiqueta en un cuerpo pliega `Messages.Second`, el inicializador `First + 1` todavia no paso
    // por analyzeExpression y su `First` no tiene binding. Resolver un nombre sin calificar contra
    // el propio tipo declarante del campo es exactamente la regla bajo la que ese inicializador
    // esta escrito, y mantiene vivo el idioma de Win32 (`WM_USER + 1`) sin reordenar build().
    if (declaringTypeOrdinal.has_value() && syntax->kind() == ast::AstNodeKind::IdentifierExpression)
    {
        return model_.constantMemberOfType(*declaringTypeOrdinal, syntax->text());
    }
    return std::nullopt;
}

bool ProjectMethodBodyModel::ConstantMemberResolver::describeConstantMember(
    std::size_t memberOrdinal, bool& isEnumConstant, std::int64_t& enumConstantValue,
    std::string& enumUnderlyingTypeKey, const ast::AstNode*& initializer, std::string& declaredTypeKey,
    std::optional<std::size_t>& declaringTypeOrdinal) const
{
    if (model_.memberModel_ == nullptr || memberOrdinal >= model_.memberModel_->members().size())
    {
        return false;
    }
    const ClassMemberSymbol& member = model_.memberModel_->members()[memberOrdinal];
    if (member.kind != ClassMemberKind::Field)
    {
        return false;
    }

    isEnumConstant = member.isEnumConstant;
    enumConstantValue = member.enumConstantValue;
    enumUnderlyingTypeKey.clear();
    if (member.isEnumConstant && model_.nameLookup_ != nullptr &&
        member.declaringTypeOrdinal < model_.nameLookup_->namedTypes().size())
    {
        // Nombre completo: el parametro de salida se llama igual que la funcion y la tapa.
        enumUnderlyingTypeKey = std::string(::nativesharp::frontend::enumUnderlyingTypeKey(
            model_.nameLookup_->namedTypes()[member.declaringTypeOrdinal].syntax));
    }
    declaredTypeKey = member.declaredTypeKey;
    declaringTypeOrdinal = member.declaringTypeOrdinal;
    initializer = member.syntax != nullptr ? member.syntax->first() : nullptr;

    if (isEnumConstant)
    {
        return true;
    }
    return member.isConst && initializer != nullptr;
}

std::string ProjectMethodBodyModel::ConstantMemberResolver::resolveTypeKey(const ast::TypeSyntax* typeSyntax) const
{
    if (typeSyntax == nullptr || model_.memberModel_ == nullptr || model_.nameLookup_ == nullptr)
    {
        return {};
    }
    return model_.memberModel_->canonicalTypeKey(typeSyntax, *model_.nameLookup_);
}

// `switch (governing) { case a: ... default: ... }`
//
// THE FOUR THINGS THIS DECIDES, and why each is here rather than downstream:
//
//   1. The governing type must be INTEGRAL or an ENUM. Not `string`: a string switch is a hash
//      table and a chain of comparisons, not a jump table, and pretending otherwise in the syntax
//      would hide that cost. Not `float`: equality on floats is a trap.
//   2. Every `case` label is folded to an integer HERE. Downstream passes get numbers, so neither
//      the HIR, the MIR nor the backend needs to know what a constant expression is.
//   3. DUPLICATE LABELS ARE REJECTED. Two labels with the same value are unreachable code that
//      looks like working code, and LLVM's `switch` has undefined behaviour with a repeated case
//      value, so this is a correctness check and not a style one.
//   4. At most one `default`, in any position.
//
// A switch pushes a LoopContext with isSwitch set, so `break` leaves the switch while `continue`
// walks past it to the enclosing loop. See analyzeLoopExit.
std::optional<ProjectMethodBodyModel::SwitchAnalysisState>
ProjectMethodBodyModel::beginSwitch(const ast::AstNode* statement, std::size_t methodMemberOrdinal,
                                    std::size_t scopeOrdinal, diagnostics::DiagnosticEngine& diagnostics)
{
    if (statement == nullptr)
    {
        return std::nullopt;
    }
    const ExpressionResult governing =
        analyzeExpression(statement->first(), methodMemberOrdinal, scopeOrdinal, diagnostics);
    const bool governingIsEnum = governing.valid && isEnumTypeKey(governing.typeKey);
    const bool governingIsIntegral = governing.valid && ProjectTypeConversion::isIntegral(governing.typeKey);
    if (governing.valid && !governingIsEnum && !governingIsIntegral)
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidCondition, diagnostics::DiagnosticSeverity::Error,
                           statement->first() != nullptr ? statement->first()->range() : statement->range(),
                           "switch governing expression must have an integral or enum type; it has type '" +
                               governing.typeKey + "'");
    }

    MethodSwitchBinding binding;
    binding.syntax = statement;
    binding.methodMemberOrdinal = methodMemberOrdinal;
    binding.scopeOrdinal = scopeOrdinal;
    binding.governingTypeKey = governing.typeKey;
    // Every label value already claimed, across the whole switch -- sections do not get their own
    // namespace, so this is one flat list.
    std::vector<std::int64_t> seenValues;
    const ast::AstNode* defaultLabel = nullptr;
    for (const ast::AstNode* section : statement->children())
    {
        if (section == nullptr || section->kind() != ast::AstNodeKind::SwitchSection)
        {
            continue;
        }
        MethodSwitchSectionBinding sectionBinding;
        sectionBinding.syntax = section;
        analyzeSwitchSectionLabels(section, governing, methodMemberOrdinal, scopeOrdinal, seenValues, defaultLabel,
                                   sectionBinding, diagnostics);
        binding.sections.push_back(std::move(sectionBinding));
    }

    // Every section starts from the state at the switch, never from the previous section's exit:
    // there is no fall-through, so the previous section's effects cannot reach this one.
    const OwnershipFlowSnapshot switchEntry = captureOwnershipFlow();
    loopStack_.push_back(LoopContext{scopeOrdinal,
                                     activeCleanupRegions_.size(),
                                     activeCleanupRegions_.size(),
                                     {},
                                     {},
                                     true,
                                     nullptr,
                                     {},
                                     false,
                                     {}});
    return SwitchAnalysisState{statement, scopeOrdinal,           std::move(binding), switchEntry, {},
                               0,         defaultLabel != nullptr};
}

void ProjectMethodBodyModel::analyzeSwitchSectionLabels(const ast::AstNode* section, const ExpressionResult& governing,
                                                        std::size_t methodMemberOrdinal, std::size_t scopeOrdinal,
                                                        std::vector<std::int64_t>& seenValues,
                                                        const ast::AstNode*& defaultLabel,
                                                        MethodSwitchSectionBinding& sectionBinding,
                                                        diagnostics::DiagnosticEngine& diagnostics)
{
    const std::size_t labelCount = static_cast<std::size_t>(section->integerValue());
    for (std::size_t index = 0; index < labelCount && index < section->children().size(); ++index)
    {
        const ast::AstNode* label = section->children()[index];
        if (label == nullptr || label->kind() != ast::AstNodeKind::SwitchLabel)
        {
            continue;
        }
        if (label->flag())
        {
            if (defaultLabel != nullptr)
            {
                diagnostics.report(diagnostics::DiagnosticId::DuplicateSymbol, diagnostics::DiagnosticSeverity::Error,
                                   label->range(), "a switch may declare only one default label");
                continue;
            }
            defaultLabel = label;
            sectionBinding.hasDefault = true;
            continue;
        }
        ExpressionResult value = analyzeExpression(label->first(), methodMemberOrdinal, scopeOrdinal, diagnostics);
        // EN: L-048, L-070. A label is a constant expression: a class constant folds through the constant resolver
        //     even when the analysis did not carry its value, so `case Keys.KEY_UP:` (an `int` constant 0x65)
        //     converts to a `byte` governing type when the value fits, as C# does.
        // ES: L-048, L-070. Una etiqueta es una expresion constante: una constante de clase se pliega con el
        //     resolvedor aunque el analisis no lleve su valor, asi `case Keys.KEY_UP:` se convierte a un gobernante
        //     `byte` si el valor cabe, como en C#.
        if (value.valid && !value.integerConstant.has_value())
        {
            if (const std::optional<ProjectIntegerValue> folded =
                    foldIntegerConstant(label->first(), std::nullopt, methodMemberOrdinal);
                folded.has_value() && ProjectIntegerEvaluator::isIntegerType(folded->typeKey))
            {
                const bool isSigned =
                    ProjectIntegerEvaluator::normalize(~std::uint64_t{0}, folded->typeKey) == ~std::uint64_t{0} &&
                    folded->typeKey != "builtin:ulong" && folded->typeKey != "builtin:nuint";
                const bool negative = isSigned && static_cast<std::int64_t>(folded->bits) < 0;
                ProjectIntegerConstant constant;
                constant.isUnsigned = !isSigned;
                constant.isNegative = negative;
                constant.value =
                    negative ? static_cast<std::uint64_t>(-static_cast<std::int64_t>(folded->bits)) : folded->bits;
                value.integerConstant = constant;
            }
        }
        if (!value.valid || !validateSwitchLabelConversion(label, governing, value, diagnostics))
        {
            continue;
        }
        const std::optional<std::int64_t> canonical =
            foldSwitchLabel(label, governing, value, methodMemberOrdinal, diagnostics);
        if (canonical.has_value())
        {
            recordSwitchLabel(label, *canonical, seenValues, sectionBinding, diagnostics);
        }
    }
}

bool ProjectMethodBodyModel::validateSwitchLabelConversion(const ast::AstNode* label, const ExpressionResult& governing,
                                                           const ExpressionResult& value,
                                                           diagnostics::DiagnosticEngine& diagnostics) const
{
    if (!governing.valid)
    {
        return true;
    }
    const ProjectImplicitConversion conversion =
        classifyImplicit(value.typeKey, governing.typeKey, value.integerConstant);
    if (conversion.exists())
    {
        return true;
    }
    diagnostics.report(diagnostics::DiagnosticId::InvalidConversion, diagnostics::DiagnosticSeverity::Error,
                       label->range(),
                       "case label of type '" + value.typeKey + "' cannot be converted to the switch governing type '" +
                           governing.typeKey + "'");
    return false;
}

std::optional<std::int64_t> ProjectMethodBodyModel::foldSwitchLabel(const ast::AstNode* label,
                                                                    const ExpressionResult& governing,
                                                                    const ExpressionResult& value,
                                                                    std::size_t methodMemberOrdinal,
                                                                    diagnostics::DiagnosticEngine& diagnostics) const
{
    std::optional<ProjectIntegerValue> folded = foldIntegerConstant(label->first(), std::nullopt, methodMemberOrdinal);
    // EN: L-048. A namespace constant (`case FOURCC_DXT1:`) carries its value from the analysis (an integer constant
    //     expression), which the member constant resolver does not see.
    // ES: L-048. Una constante de namespace lleva su valor desde el analisis, que el resolvedor de miembros no ve.
    if (!folded.has_value() && value.integerConstant.has_value() &&
        ProjectIntegerEvaluator::isIntegerType(value.typeKey))
    {
        const std::uint64_t bits =
            value.integerConstant->isNegative
                ? static_cast<std::uint64_t>(-static_cast<std::int64_t>(value.integerConstant->value))
                : value.integerConstant->value;
        folded = ProjectIntegerValue{ProjectIntegerEvaluator::normalize(bits, value.typeKey), value.typeKey};
    }
    if (!folded.has_value())
    {
        diagnostics.report(diagnostics::DiagnosticId::ConstRequiresConstant, diagnostics::DiagnosticSeverity::Error,
                           label->range(), "a case label must be a compile-time integer constant");
        return std::nullopt;
    }
    // CC1-106. LA NORMALIZACION VA ANTES DE COMPARAR, y esa es toda la correccion de C-001.
    //
    // Una etiqueta se pliega en el tipo de SU PROPIA expresion, que puede ser mas ancho que
    // el tipo gobernante. El backend, en cambio, materializa la constante con el ancho del
    // gobernante. Comparar sin normalizar deja que el frontend vea dos numeros distintos
    // donde LLVM vera dos casos identicos -- y un `switch` de LLVM con un valor de caso
    // repetido es comportamiento indefinido.
    //
    // El caso concreto: gobernante `char`, `case 65:` y `case 321:`. Antes de CC1-100 la
    // conversion constante aceptaba 321 hacia `char`, el frontend los veia distintos, y el
    // backend emitia `i8 65` para los dos.
    return static_cast<std::int64_t>(governing.valid && ProjectIntegerEvaluator::isIntegerType(governing.typeKey)
                                         ? ProjectIntegerEvaluator::normalize(folded->bits, governing.typeKey)
                                         : folded->bits);
}

bool ProjectMethodBodyModel::recordSwitchLabel(const ast::AstNode* label, std::int64_t canonical,
                                               std::vector<std::int64_t>& seenValues,
                                               MethodSwitchSectionBinding& sectionBinding,
                                               diagnostics::DiagnosticEngine& diagnostics) const
{
    for (const std::int64_t seen : seenValues)
    {
        if (seen != canonical)
        {
            continue;
        }
        // No es una regla de estilo: el `switch` de LLVM tiene comportamiento indefinido con
        // un valor de caso repetido, y la segunda etiqueta es codigo muerto que se lee como
        // codigo vivo.
        diagnostics.report(diagnostics::DiagnosticId::DuplicateSymbol, diagnostics::DiagnosticSeverity::Error,
                           label->range(), "duplicate case label with value " + std::to_string(canonical));
        return false;
    }
    // CC1-107. Aguas abajo viaja el valor YA CANONICO, para que HIR, MIR y el backend
    // reciban exactamente el patron de bits que LLVM materializara. Si el binding llevara el
    // valor sin normalizar, la comprobacion de duplicados de arriba estaria protegiendo un
    // numero distinto del que acaba en la instruccion.
    seenValues.push_back(canonical);
    sectionBinding.labelValues.push_back(canonical);
    return true;
}

void ProjectMethodBodyModel::finishSwitch(SwitchAnalysisState&& state)
{

    LoopContext switchContext = std::move(loopStack_.back());
    loopStack_.pop_back();

    // Control reaches the statement after the switch three ways: off the end of a section, through
    // a `break`, or -- only when there is no `default` -- by matching nothing at all.
    std::vector<OwnershipFlowSnapshot> exitStates = std::move(switchContext.breakStates);
    for (OwnershipFlowSnapshot& sectionState : state.sectionExitStates)
    {
        exitStates.push_back(std::move(sectionState));
    }
    OwnershipFlowSnapshot seed;
    if (state.hasDefault)
    {
        seed.reachable = false;
    }
    else
    {
        seed = state.switchEntry;
    }
    restoreOwnershipFlow(joinOwnershipFlows(seed, exitStates));

    switchBindings_.push_back(std::move(state.binding));
}

void ProjectMethodBodyModel::analyzeSwitch(const ast::AstNode* statement, std::size_t methodMemberOrdinal,
                                           std::size_t scopeOrdinal, diagnostics::DiagnosticEngine& diagnostics)
{
    std::optional<SwitchAnalysisState> state = beginSwitch(statement, methodMemberOrdinal, scopeOrdinal, diagnostics);
    if (!state.has_value())
    {
        return;
    }
    for (const ast::AstNode* section : statement->children())
    {
        if (section == nullptr || section->kind() != ast::AstNodeKind::SwitchSection)
        {
            continue;
        }
        restoreOwnershipFlow(state->switchEntry);
        analyzeBlock(section, methodMemberOrdinal, scopeOrdinal, true, diagnostics);
        OwnershipFlowSnapshot exitState = captureOwnershipFlow();
        if (exitState.reachable)
        {
            state->sectionExitStates.push_back(std::move(exitState));
        }
    }
    finishSwitch(std::move(*state));
}

std::optional<std::size_t> ProjectMethodBodyModel::loopExitTargetIndex(const ast::AstNode* statement,
                                                                       MethodStructuredExitKind kind,
                                                                       diagnostics::DiagnosticEngine& diagnostics) const
{
    if (loopStack_.empty())
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                           statement != nullptr ? statement->range() : SourceRange(),
                           kind == MethodStructuredExitKind::Break ? "break is only valid within a loop or a switch"
                                                                   : "continue is only valid within a loop");
        return std::nullopt;
    }
    // `break` binds to the innermost frame, loop or switch alike -- that is what makes `break`
    // inside a case leave the switch. `continue` binds to the innermost LOOP, so it walks past
    // every switch frame on the way out: a `continue` inside a `switch` inside a `while` continues
    // the while. Getting this backwards is not a compile error anywhere downstream; it is a jump
    // to the wrong label.
    std::size_t targetLoopIndex = loopStack_.size() - 1;
    if (statement != nullptr && !statement->text().empty())
    {
        bool found = false;
        for (std::size_t index = loopStack_.size(); index > 0; --index)
        {
            const LoopContext& candidate = loopStack_[index - 1];
            if (!candidate.isSwitch && candidate.label == statement->text())
            {
                targetLoopIndex = index - 1;
                found = true;
                break;
            }
        }
        if (!found)
        {
            diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                               statement->range(),
                               std::string(kind == MethodStructuredExitKind::Break ? "break" : "continue") +
                                   " targets unknown loop label '" + statement->text() + "'");
            return std::nullopt;
        }
    }
    else if (kind == MethodStructuredExitKind::Continue)
    {
        while (loopStack_[targetLoopIndex].isSwitch)
        {
            if (targetLoopIndex == 0)
            {
                diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                                   statement != nullptr ? statement->range() : SourceRange(),
                                   "continue is only valid within a loop");
                return std::nullopt;
            }
            --targetLoopIndex;
        }
    }
    return targetLoopIndex;
}

bool ProjectMethodBodyModel::validateLoopExitAgainstFinally(const ast::AstNode* statement,
                                                            MethodStructuredExitKind kind, std::size_t targetLoopIndex,
                                                            diagnostics::DiagnosticEngine& diagnostics) const
{
    for (const FinallyContext& finallyContext : finallyStack_)
    {
        if (targetLoopIndex < finallyContext.loopDepthAtEntry)
        {
            diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                               statement != nullptr ? statement->range() : SourceRange(),
                               kind == MethodStructuredExitKind::Break ? "break cannot leave a finally block"
                                                                       : "continue cannot leave a finally block");
            return false;
        }
    }
    return true;
}

bool ProjectMethodBodyModel::recordLoopBreak(const ast::AstNode* statement, std::size_t targetLoopIndex,
                                             std::size_t methodMemberOrdinal, std::size_t scopeOrdinal,
                                             diagnostics::DiagnosticEngine& diagnostics)
{
    if (loopStack_[targetLoopIndex].isExpression)
    {
        ExpressionResult value;
        if (statement != nullptr && statement->first() != nullptr)
        {
            value = analyzeExpression(statement->first(), methodMemberOrdinal, scopeOrdinal, diagnostics, false, false,
                                      true);
        }
        else
        {
            value.typeKey = "builtin:void";
            value.valid = true;
        }
        LoopContext& targetLoop = loopStack_[targetLoopIndex];
        if (value.valid && value.ownership == sema::OwnershipKind::Borrowed)
        {
            std::optional<std::size_t> borrowedRoot = value.ownershipSourceLocalOrdinal;
            if (!borrowedRoot.has_value())
            {
                borrowedRoot = value.borrowedLocalOrdinal;
            }
            if (borrowedRoot.has_value() && *borrowedRoot < locals_.size() &&
                scopeContains(targetLoop.targetScopeOrdinal, locals_[*borrowedRoot].scopeOrdinal))
            {
                diagnostics.report(diagnostics::DiagnosticId::NS3020InvalidValueCategory,
                                   diagnostics::DiagnosticSeverity::Error, statement->range(),
                                   "loop break value borrows from local '" + locals_[*borrowedRoot].name +
                                       "' whose lifetime ends when the loop expression exits");
                value.valid = false;
            }
        }
        targetLoop.breakValues.push_back(LoopContext::BreakValue{statement, value});
        if (value.valid && value.typeKey != "builtin:never")
        {
            targetLoop.breakStates.push_back(captureOwnershipFlow());
        }
        return true;
    }
    if (statement != nullptr && statement->first() != nullptr)
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                           statement->range(), "break with a value may target only a loop expression");
        return false;
    }
    loopStack_[targetLoopIndex].breakStates.push_back(captureOwnershipFlow());
    return true;
}

bool ProjectMethodBodyModel::analyzeLoopExit(const ast::AstNode* statement, MethodStructuredExitKind kind,
                                             std::size_t methodMemberOrdinal, std::size_t scopeOrdinal,
                                             diagnostics::DiagnosticEngine& diagnostics)
{
    const std::optional<std::size_t> target = loopExitTargetIndex(statement, kind, diagnostics);
    if (!target.has_value() || !validateLoopExitAgainstFinally(statement, kind, *target, diagnostics))
    {
        return false;
    }
    if (kind == MethodStructuredExitKind::Break)
    {
        if (!recordLoopBreak(statement, *target, methodMemberOrdinal, scopeOrdinal, diagnostics))
        {
            return false;
        }
    }
    else
    {
        loopStack_[*target].continueStates.push_back(captureOwnershipFlow());
    }
    const std::size_t targetLoopIndex = *target;
    const LoopContext& loop = loopStack_[targetLoopIndex];
    recordStructuredExit(kind, statement, methodMemberOrdinal, scopeOrdinal, loop.targetScopeOrdinal,
                         kind == MethodStructuredExitKind::Break ? loop.breakCleanupDepth : loop.continueCleanupDepth);
    return true;
}

std::size_t ProjectMethodBodyModel::createCleanupRegion(MethodCleanupRegionKind kind, const ast::AstNode* syntax,
                                                        const ast::AstNode* cleanupSyntax,
                                                        std::size_t methodMemberOrdinal, std::size_t ownerScopeOrdinal)
{
    MethodCleanupRegion region;
    region.kind = kind;
    region.syntax = syntax;
    region.cleanupSyntax = cleanupSyntax;
    region.methodMemberOrdinal = methodMemberOrdinal;
    region.ownerScopeOrdinal = ownerScopeOrdinal;
    region.depth = activeCleanupRegions_.size();
    if (!activeCleanupRegions_.empty())
    {
        region.parentCleanupRegionOrdinal = activeCleanupRegions_.back();
    }

    const std::size_t ordinal = cleanupRegions_.size();
    cleanupRegions_.push_back(std::move(region));
    return ordinal;
}

std::vector<std::size_t> ProjectMethodBodyModel::cleanupPathFromDepth(std::size_t retainedDepth) const
{
    retainedDepth = std::min(retainedDepth, activeCleanupRegions_.size());
    std::vector<std::size_t> path;
    path.reserve(activeCleanupRegions_.size() - retainedDepth);
    for (std::size_t index = activeCleanupRegions_.size(); index > retainedDepth; --index)
    {
        path.push_back(activeCleanupRegions_[index - 1]);
    }
    return path;
}

void ProjectMethodBodyModel::recordStructuredExit(MethodStructuredExitKind kind, const ast::AstNode* syntax,
                                                  std::size_t methodMemberOrdinal, std::size_t sourceScopeOrdinal,
                                                  std::optional<std::size_t> targetScopeOrdinal,
                                                  std::size_t retainedCleanupDepth)
{
    MethodStructuredExitBinding binding;
    binding.kind = kind;
    binding.syntax = syntax;
    binding.methodMemberOrdinal = methodMemberOrdinal;
    binding.sourceScopeOrdinal = sourceScopeOrdinal;
    binding.targetScopeOrdinal = targetScopeOrdinal;
    binding.cleanupRegionOrdinals = cleanupPathFromDepth(retainedCleanupDepth);
    recordCleanupContinuations(binding);
    structuredExits_.push_back(std::move(binding));
}

void ProjectMethodBodyModel::recordCleanupContinuations(const MethodStructuredExitBinding& exit)
{
    MethodCleanupContinuationKind continuationKind = MethodCleanupContinuationKind::Return;
    switch (exit.kind)
    {
    case MethodStructuredExitKind::Return:
        continuationKind = MethodCleanupContinuationKind::Return;
        break;
    case MethodStructuredExitKind::Break:
        continuationKind = MethodCleanupContinuationKind::Break;
        break;
    case MethodStructuredExitKind::Continue:
        continuationKind = MethodCleanupContinuationKind::Continue;
        break;
    }

    for (std::size_t index = 0; index < exit.cleanupRegionOrdinals.size(); ++index)
    {
        MethodCleanupContinuation continuation;
        continuation.kind = continuationKind;
        continuation.syntax = exit.syntax;
        continuation.methodMemberOrdinal = exit.methodMemberOrdinal;
        continuation.sourceScopeOrdinal = exit.sourceScopeOrdinal;
        continuation.cleanupRegionOrdinal = exit.cleanupRegionOrdinals[index];
        if (index + 1 < exit.cleanupRegionOrdinals.size())
        {
            continuation.nextCleanupRegionOrdinal = exit.cleanupRegionOrdinals[index + 1];
        }
        continuation.targetScopeOrdinal = exit.targetScopeOrdinal;
        cleanupContinuations_.push_back(std::move(continuation));
    }
}

void ProjectMethodBodyModel::recordNormalCleanupContinuation(std::size_t cleanupRegionOrdinal,
                                                             const ast::AstNode* syntax,
                                                             std::size_t methodMemberOrdinal,
                                                             std::size_t sourceScopeOrdinal)
{
    MethodCleanupContinuation continuation;
    continuation.kind = MethodCleanupContinuationKind::Normal;
    continuation.syntax = syntax;
    continuation.methodMemberOrdinal = methodMemberOrdinal;
    continuation.sourceScopeOrdinal = sourceScopeOrdinal;
    continuation.cleanupRegionOrdinal = cleanupRegionOrdinal;
    cleanupContinuations_.push_back(std::move(continuation));
}
} // namespace nativesharp::frontend
