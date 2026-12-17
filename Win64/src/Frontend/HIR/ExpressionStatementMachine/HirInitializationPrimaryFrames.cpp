#include "../HirLoweringSupport.h"
#include "HirExpressionStatementMachineTypes.h"

#include "nativesharp/Compilation/TypeIdentity.h"
#include "nativesharp/Frontend/EnumUnderlyingType.h"
#include "nativesharp/Frontend/ProjectGenericConstraintModel.h"
#include "nativesharp/Frontend/ProjectMetaprogrammingModel.h"
#include "nativesharp/Frontend/ProjectOopHirModel.h"
#include "nativesharp/Language/CallableSemantics.h"
#include "nativesharp/Language/CoroutineSemantics.h"
#include "nativesharp/Language/ExpressionErgonomics.h"
#include "nativesharp/Lexer/TokenKind.h"

#include <algorithm>
#include <cstdint>
#include <functional>
#include <limits>
#include <optional>
#include <string>
#include <utility>

namespace nativesharp::frontend
{
using internal::AggregateCrossFramePhase;
using internal::AggregateCrossFrameState;
using internal::AggregateCrossSlot;
using internal::AggregateCrossStructuralFrame;
using internal::AllocatorConstructionFrameStage;
using internal::AllocatorConstructionFrameState;
using internal::AtomicCoreCallFrameStage;
using internal::AtomicCoreCallFrameState;
using internal::BoundCallFrameStage;
using internal::BoundCallFrameState;
using internal::ConsoleOutputCallFrameState;
using internal::CoreOperandCallFrameState;
using internal::CoroutineValueStatementFrameState;
using internal::DeconstructionDeclarationFrameStage;
using internal::DeconstructionDeclarationFrameState;
using internal::DelegateInvokeFrameStage;
using internal::DelegateInvokeFrameState;
using internal::EnumToStringCallFrameState;
using internal::EventInvokeFrameStage;
using internal::EventInvokeFrameState;
using internal::ExitValueStatementFrameState;
using internal::ForeachStatementFrameState;
using internal::ForStatementFrameState;
using internal::InlineAssemblyFrameState;
using internal::IterativeExpressionFrame;
using internal::IterativeExpressionKind;
using internal::IterativeInputKind;
using internal::LoopBlockAdvance;
using internal::MonitorCoreCallFrameStage;
using internal::MonitorCoreCallFrameState;
using internal::NamespaceCallFrameStage;
using internal::NamespaceCallFrameState;
using internal::OrdinaryCallFrameStage;
using internal::OrdinaryCallFrameState;
using internal::OrdinaryConstructionFrameStage;
using internal::OrdinaryConstructionFrameState;
using internal::ReceiverFrameState;
using internal::StructAggregateCallFrameStage;
using internal::StructAggregateCallFrameState;
using internal::SwitchStatementFrameState;
using internal::TryStatementFrameState;
using internal::UsingStatementFrameState;
using internal::VariableDeclarationFrameMode;
using internal::VariableDeclarationFrameState;

std::optional<LoopBlockAdvance> ProjectOopHirModel::initializeScheduledPrimaryFrame(
    [[maybe_unused]] IterativeExpressionFrame& frame, [[maybe_unused]] IterativeExpressionKind currentKind,
    [[maybe_unused]] std::vector<IterativeExpressionFrame>& frames, [[maybe_unused]] const ast::AstNode*& current,
    [[maybe_unused]] std::size_t& currentMemberOrdinal, [[maybe_unused]] bool& currentAddressContext,
    [[maybe_unused]] IterativeInputKind& currentInputKind, [[maybe_unused]] std::unique_ptr<ProjectOopHirNode>& lowered,
    [[maybe_unused]] std::string& error, [[maybe_unused]] std::size_t rootCleanupDepth,
    [[maybe_unused]] std::size_t rootExceptionHandlerDepth)
{
    if (currentKind == IterativeExpressionKind::LoopExpression)
    {
        return initializeScheduledLoopExpressionFrame(frame, currentKind, frames, current, currentMemberOrdinal,
                                                      currentAddressContext, currentInputKind, lowered, error,
                                                      rootCleanupDepth, rootExceptionHandlerDepth);
    }
    else if (currentKind == IterativeExpressionKind::AwaitExpression)
    {
        return initializeScheduledAwaitExpressionFrame(frame, currentKind, frames, current, currentMemberOrdinal,
                                                       currentAddressContext, currentInputKind, lowered, error,
                                                       rootCleanupDepth, rootExceptionHandlerDepth);
    }
    else if (currentKind == IterativeExpressionKind::UserUnaryOperator)
    {
        return initializeScheduledUserUnaryOperatorFrame(frame, currentKind, frames, current, currentMemberOrdinal,
                                                         currentAddressContext, currentInputKind, lowered, error,
                                                         rootCleanupDepth, rootExceptionHandlerDepth);
    }
    else if (currentKind == IterativeExpressionKind::UserBinaryOperator)
    {
        return initializeScheduledUserBinaryOperatorFrame(frame, currentKind, frames, current, currentMemberOrdinal,
                                                          currentAddressContext, currentInputKind, lowered, error,
                                                          rootCleanupDepth, rootExceptionHandlerDepth);
    }
    else if (currentKind == IterativeExpressionKind::UserConversion)
    {
        return initializeScheduledUserConversionFrame(frame, currentKind, frames, current, currentMemberOrdinal,
                                                      currentAddressContext, currentInputKind, lowered, error,
                                                      rootCleanupDepth, rootExceptionHandlerDepth);
    }
    else if (currentKind == IterativeExpressionKind::NamespaceCall)
    {
        return initializeScheduledNamespaceCallFrame(frame, currentKind, frames, current, currentMemberOrdinal,
                                                     currentAddressContext, currentInputKind, lowered, error,
                                                     rootCleanupDepth, rootExceptionHandlerDepth);
    }
    else if (currentKind == IterativeExpressionKind::EventInvoke)
    {
        return initializeScheduledEventInvokeFrame(frame, currentKind, frames, current, currentMemberOrdinal,
                                                   currentAddressContext, currentInputKind, lowered, error,
                                                   rootCleanupDepth, rootExceptionHandlerDepth);
    }
    else if (currentKind == IterativeExpressionKind::DelegateInvoke)
    {
        return initializeScheduledDelegateInvokeFrame(frame, currentKind, frames, current, currentMemberOrdinal,
                                                      currentAddressContext, currentInputKind, lowered, error,
                                                      rootCleanupDepth, rootExceptionHandlerDepth);
    }
    return std::nullopt;
}

LoopBlockAdvance ProjectOopHirModel::initializeScheduledLoopExpressionFrame(
    [[maybe_unused]] IterativeExpressionFrame& frame, [[maybe_unused]] IterativeExpressionKind currentKind,
    [[maybe_unused]] std::vector<IterativeExpressionFrame>& frames, [[maybe_unused]] const ast::AstNode*& current,
    [[maybe_unused]] std::size_t& currentMemberOrdinal, [[maybe_unused]] bool& currentAddressContext,
    [[maybe_unused]] IterativeInputKind& currentInputKind, [[maybe_unused]] std::unique_ptr<ProjectOopHirNode>& lowered,
    [[maybe_unused]] std::string& error, [[maybe_unused]] std::size_t rootCleanupDepth,
    [[maybe_unused]] std::size_t rootExceptionHandlerDepth)
{
    if (currentAddressContext)
    {
        error = "a loop expression produces a value, not addressable storage";
        if (!lastErrorRange_.isValid())
        {
            lastErrorRange_ = current->range();
        }
        rollbackMatchCleanups(frames, rootCleanupDepth, rootExceptionHandlerDepth);
        if (resumePendingConditionStatementAfterFailure(frames, current, currentMemberOrdinal, currentAddressContext,
                                                        currentInputKind, lowered, error))
        {
            return LoopBlockAdvance::Descend;
        }
        return LoopBlockAdvance::Error;
    }
    frame.loopExpressionBinding =
        methodBodyModel_ != nullptr ? methodBodyModel_->loopExpressionBinding(current) : nullptr;
    if (frame.loopExpressionBinding == nullptr)
    {
        error = "T07-F05 loop expression has no semantic binding";
        if (!lastErrorRange_.isValid())
        {
            lastErrorRange_ = current->range();
        }
        rollbackMatchCleanups(frames, rootCleanupDepth, rootExceptionHandlerDepth);
        if (resumePendingConditionStatementAfterFailure(frames, current, currentMemberOrdinal, currentAddressContext,
                                                        currentInputKind, lowered, error))
        {
            return LoopBlockAdvance::Descend;
        }
        return LoopBlockAdvance::Error;
    }
    frame.first = makeNode(ProjectOopHirNodeKind::LoopExpression, current, frame.loopExpressionBinding->resultTypeKey);
    frame.first->stringValue = frame.loopExpressionBinding->label;

    return LoopBlockAdvance::Complete;
}

LoopBlockAdvance ProjectOopHirModel::initializeScheduledAwaitExpressionFrame(
    [[maybe_unused]] IterativeExpressionFrame& frame, [[maybe_unused]] IterativeExpressionKind currentKind,
    [[maybe_unused]] std::vector<IterativeExpressionFrame>& frames, [[maybe_unused]] const ast::AstNode*& current,
    [[maybe_unused]] std::size_t& currentMemberOrdinal, [[maybe_unused]] bool& currentAddressContext,
    [[maybe_unused]] IterativeInputKind& currentInputKind, [[maybe_unused]] std::unique_ptr<ProjectOopHirNode>& lowered,
    [[maybe_unused]] std::string& error, [[maybe_unused]] std::size_t rootCleanupDepth,
    [[maybe_unused]] std::size_t rootExceptionHandlerDepth)
{
    const MethodCallBinding* binding = callBinding(current->first());
    if (binding != nullptr && binding->selectedMemberOrdinal.has_value() &&
        *binding->selectedMemberOrdinal < memberModel_->members().size())
    {
        frame.awaitMemberOrdinal = *binding->selectedMemberOrdinal;
        if (awaitProducerCanSuspend(*frame.awaitMemberOrdinal))
        {
            error = "await on an async function that can suspend requires the state machine "
                    "lowering (NS304-T05-F03)";
            if (!lastErrorRange_.isValid())
            {
                lastErrorRange_ = current->range();
            }
            rollbackMatchCleanups(frames, rootCleanupDepth, rootExceptionHandlerDepth);
            if (resumePendingConditionStatementAfterFailure(frames, current, currentMemberOrdinal,
                                                            currentAddressContext, currentInputKind, lowered, error))
            {
                return LoopBlockAdvance::Descend;
            }
            return LoopBlockAdvance::Error;
        }
    }
    // EN: Freeze C-13: an await inside a try of an async body also hands its error to that
    //     catch; before, only a synchronous await did, so the async catch never ran.
    // ES: Congelamiento C-13: un await dentro de un try de un cuerpo async tambien entrega su
    //     error a ese catch; antes solo lo hacia un await sincrono, y el catch async nunca corria.
    // EN: Freeze C-17: this holds for every awaited future, not only a direct async call: the
    //     future of `MoveNextAsync` or of a variable also carries its error to the catch. Without a
    //     handler the await keeps every active cleanup region, as a `throw` does, so a synchronous
    //     await that propagates the error destroys the live locals of this callable.
    // ES: Congelamiento C-17: esto vale para todo future esperado, no solo para una llamada async
    //     directa: el future de `MoveNextAsync` o de una variable tambien lleva su error al catch. Sin
    //     handler el await conserva todas las regiones de cleanup activas, como un `throw`, para que
    //     un await sincrono que propaga el error destruya los locales vivos de este callable.
    const std::size_t retainedDepth =
        activeHirExceptionHandlers_.empty() ? 0U : activeHirExceptionHandlers_.back().retainedCleanupDepth;
    for (std::size_t index = activeHirCleanupRegions_.size(); index > retainedDepth; --index)
    {
        frame.awaitCleanupRegionOrdinals.push_back(activeHirCleanupRegions_[index - 1U]);
    }
    if (!activeHirExceptionHandlers_.empty())
    {
        frame.awaitExceptionTargetRegionOrdinal = activeHirExceptionHandlers_.back().hirRegionOrdinal;
    }

    return LoopBlockAdvance::Complete;
}

LoopBlockAdvance ProjectOopHirModel::initializeScheduledUserUnaryOperatorFrame(
    [[maybe_unused]] IterativeExpressionFrame& frame, [[maybe_unused]] IterativeExpressionKind currentKind,
    [[maybe_unused]] std::vector<IterativeExpressionFrame>& frames, [[maybe_unused]] const ast::AstNode*& current,
    [[maybe_unused]] std::size_t& currentMemberOrdinal, [[maybe_unused]] bool& currentAddressContext,
    [[maybe_unused]] IterativeInputKind& currentInputKind, [[maybe_unused]] std::unique_ptr<ProjectOopHirNode>& lowered,
    [[maybe_unused]] std::string& error, [[maybe_unused]] std::size_t rootCleanupDepth,
    [[maybe_unused]] std::size_t rootExceptionHandlerDepth)
{
    if (!initializeBoundCallFrame(frame, callBinding(current), {current->first()}, false, error))
    {
        if (!lastErrorRange_.isValid())
        {
            lastErrorRange_ = current->range();
        }
        rollbackMatchCleanups(frames, rootCleanupDepth, rootExceptionHandlerDepth);
        if (resumePendingConditionStatementAfterFailure(frames, current, currentMemberOrdinal, currentAddressContext,
                                                        currentInputKind, lowered, error))
        {
            return LoopBlockAdvance::Descend;
        }
        return LoopBlockAdvance::Error;
    }

    return LoopBlockAdvance::Complete;
}

LoopBlockAdvance ProjectOopHirModel::initializeScheduledUserBinaryOperatorFrame(
    [[maybe_unused]] IterativeExpressionFrame& frame, [[maybe_unused]] IterativeExpressionKind currentKind,
    [[maybe_unused]] std::vector<IterativeExpressionFrame>& frames, [[maybe_unused]] const ast::AstNode*& current,
    [[maybe_unused]] std::size_t& currentMemberOrdinal, [[maybe_unused]] bool& currentAddressContext,
    [[maybe_unused]] IterativeInputKind& currentInputKind, [[maybe_unused]] std::unique_ptr<ProjectOopHirNode>& lowered,
    [[maybe_unused]] std::string& error, [[maybe_unused]] std::size_t rootCleanupDepth,
    [[maybe_unused]] std::size_t rootExceptionHandlerDepth)
{
    if (!initializeBoundCallFrame(frame, callBinding(current), {current->first(), current->second()}, false, error))
    {
        if (!lastErrorRange_.isValid())
        {
            lastErrorRange_ = current->range();
        }
        rollbackMatchCleanups(frames, rootCleanupDepth, rootExceptionHandlerDepth);
        if (resumePendingConditionStatementAfterFailure(frames, current, currentMemberOrdinal, currentAddressContext,
                                                        currentInputKind, lowered, error))
        {
            return LoopBlockAdvance::Descend;
        }
        return LoopBlockAdvance::Error;
    }

    return LoopBlockAdvance::Complete;
}

LoopBlockAdvance ProjectOopHirModel::initializeScheduledUserConversionFrame(
    [[maybe_unused]] IterativeExpressionFrame& frame, [[maybe_unused]] IterativeExpressionKind currentKind,
    [[maybe_unused]] std::vector<IterativeExpressionFrame>& frames, [[maybe_unused]] const ast::AstNode*& current,
    [[maybe_unused]] std::size_t& currentMemberOrdinal, [[maybe_unused]] bool& currentAddressContext,
    [[maybe_unused]] IterativeInputKind& currentInputKind, [[maybe_unused]] std::unique_ptr<ProjectOopHirNode>& lowered,
    [[maybe_unused]] std::string& error, [[maybe_unused]] std::size_t rootCleanupDepth,
    [[maybe_unused]] std::size_t rootExceptionHandlerDepth)
{
    if (!initializeBoundCallFrame(frame, callBinding(current), {current->first()}, false, error))
    {
        if (!lastErrorRange_.isValid())
        {
            lastErrorRange_ = current->range();
        }
        rollbackMatchCleanups(frames, rootCleanupDepth, rootExceptionHandlerDepth);
        if (resumePendingConditionStatementAfterFailure(frames, current, currentMemberOrdinal, currentAddressContext,
                                                        currentInputKind, lowered, error))
        {
            return LoopBlockAdvance::Descend;
        }
        return LoopBlockAdvance::Error;
    }

    return LoopBlockAdvance::Complete;
}

LoopBlockAdvance ProjectOopHirModel::initializeScheduledNamespaceCallFrame(
    [[maybe_unused]] IterativeExpressionFrame& frame, [[maybe_unused]] IterativeExpressionKind currentKind,
    [[maybe_unused]] std::vector<IterativeExpressionFrame>& frames, [[maybe_unused]] const ast::AstNode*& current,
    [[maybe_unused]] std::size_t& currentMemberOrdinal, [[maybe_unused]] bool& currentAddressContext,
    [[maybe_unused]] IterativeInputKind& currentInputKind, [[maybe_unused]] std::unique_ptr<ProjectOopHirNode>& lowered,
    [[maybe_unused]] std::string& error, [[maybe_unused]] std::size_t rootCleanupDepth,
    [[maybe_unused]] std::size_t rootExceptionHandlerDepth)
{
    if (!initializeNamespaceCallFrame(frame, error))
    {
        if (!lastErrorRange_.isValid())
        {
            lastErrorRange_ = current->range();
        }
        rollbackMatchCleanups(frames, rootCleanupDepth, rootExceptionHandlerDepth);
        if (resumePendingConditionStatementAfterFailure(frames, current, currentMemberOrdinal, currentAddressContext,
                                                        currentInputKind, lowered, error))
        {
            return LoopBlockAdvance::Descend;
        }
        return LoopBlockAdvance::Error;
    }

    return LoopBlockAdvance::Complete;
}

LoopBlockAdvance ProjectOopHirModel::initializeScheduledEventInvokeFrame(
    [[maybe_unused]] IterativeExpressionFrame& frame, [[maybe_unused]] IterativeExpressionKind currentKind,
    [[maybe_unused]] std::vector<IterativeExpressionFrame>& frames, [[maybe_unused]] const ast::AstNode*& current,
    [[maybe_unused]] std::size_t& currentMemberOrdinal, [[maybe_unused]] bool& currentAddressContext,
    [[maybe_unused]] IterativeInputKind& currentInputKind, [[maybe_unused]] std::unique_ptr<ProjectOopHirNode>& lowered,
    [[maybe_unused]] std::string& error, [[maybe_unused]] std::size_t rootCleanupDepth,
    [[maybe_unused]] std::size_t rootExceptionHandlerDepth)
{
    if (!initializeEventInvokeFrame(frame, error))
    {
        if (!lastErrorRange_.isValid())
        {
            lastErrorRange_ = current->range();
        }
        rollbackMatchCleanups(frames, rootCleanupDepth, rootExceptionHandlerDepth);
        return LoopBlockAdvance::Error;
    }

    return LoopBlockAdvance::Complete;
}

LoopBlockAdvance ProjectOopHirModel::initializeScheduledDelegateInvokeFrame(
    [[maybe_unused]] IterativeExpressionFrame& frame, [[maybe_unused]] IterativeExpressionKind currentKind,
    [[maybe_unused]] std::vector<IterativeExpressionFrame>& frames, [[maybe_unused]] const ast::AstNode*& current,
    [[maybe_unused]] std::size_t& currentMemberOrdinal, [[maybe_unused]] bool& currentAddressContext,
    [[maybe_unused]] IterativeInputKind& currentInputKind, [[maybe_unused]] std::unique_ptr<ProjectOopHirNode>& lowered,
    [[maybe_unused]] std::string& error, [[maybe_unused]] std::size_t rootCleanupDepth,
    [[maybe_unused]] std::size_t rootExceptionHandlerDepth)
{
    if (!initializeDelegateInvokeFrame(frame, error))
    {
        if (!lastErrorRange_.isValid())
        {
            lastErrorRange_ = current->range();
        }
        rollbackMatchCleanups(frames, rootCleanupDepth, rootExceptionHandlerDepth);
        return LoopBlockAdvance::Error;
    }

    return LoopBlockAdvance::Complete;
}

} // namespace nativesharp::frontend
