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

std::optional<LoopBlockAdvance> ProjectOopHirModel::initializeScheduledCallFrame(
    [[maybe_unused]] IterativeExpressionFrame& frame, [[maybe_unused]] IterativeExpressionKind currentKind,
    [[maybe_unused]] std::vector<IterativeExpressionFrame>& frames, [[maybe_unused]] const ast::AstNode*& current,
    [[maybe_unused]] std::size_t& currentMemberOrdinal, [[maybe_unused]] bool& currentAddressContext,
    [[maybe_unused]] IterativeInputKind& currentInputKind, [[maybe_unused]] std::unique_ptr<ProjectOopHirNode>& lowered,
    [[maybe_unused]] std::string& error, [[maybe_unused]] std::size_t rootCleanupDepth,
    [[maybe_unused]] std::size_t rootExceptionHandlerDepth)
{
    if (currentKind == IterativeExpressionKind::StructCloneCall)
    {
        return initializeScheduledStructCloneCallFrame(frame, currentKind, frames, current, currentMemberOrdinal,
                                                       currentAddressContext, currentInputKind, lowered, error,
                                                       rootCleanupDepth, rootExceptionHandlerDepth);
    }
    else if (currentKind == IterativeExpressionKind::StructAggregateCall)
    {
        return initializeScheduledStructAggregateCallFrame(frame, currentKind, frames, current, currentMemberOrdinal,
                                                           currentAddressContext, currentInputKind, lowered, error,
                                                           rootCleanupDepth, rootExceptionHandlerDepth);
    }
    else if (currentKind == IterativeExpressionKind::EnvironmentExitCall)
    {
        return initializeScheduledEnvironmentExitCallFrame(frame, currentKind, frames, current, currentMemberOrdinal,
                                                           currentAddressContext, currentInputKind, lowered, error,
                                                           rootCleanupDepth, rootExceptionHandlerDepth);
    }
    else if (currentKind == IterativeExpressionKind::OrdinaryCall)
    {
        return initializeScheduledOrdinaryCallFrame(frame, currentKind, frames, current, currentMemberOrdinal,
                                                    currentAddressContext, currentInputKind, lowered, error,
                                                    rootCleanupDepth, rootExceptionHandlerDepth);
    }
    else if (currentKind == IterativeExpressionKind::AggregateCrossLowering)
    {
        return initializeScheduledAggregateCrossLoweringFrame(frame, currentKind, frames, current, currentMemberOrdinal,
                                                              currentAddressContext, currentInputKind, lowered, error,
                                                              rootCleanupDepth, rootExceptionHandlerDepth);
    }
    else if (currentKind == IterativeExpressionKind::OrdinaryConstruction)
    {
        return initializeScheduledOrdinaryConstructionFrame(frame, currentKind, frames, current, currentMemberOrdinal,
                                                            currentAddressContext, currentInputKind, lowered, error,
                                                            rootCleanupDepth, rootExceptionHandlerDepth);
    }
    else if (currentKind == IterativeExpressionKind::AllocatorConstruction)
    {
        return initializeScheduledAllocatorConstructionFrame(frame, currentKind, frames, current, currentMemberOrdinal,
                                                             currentAddressContext, currentInputKind, lowered, error,
                                                             rootCleanupDepth, rootExceptionHandlerDepth);
    }
    else if (currentKind == IterativeExpressionKind::PropertyGetter)
    {
        return initializeScheduledPropertyGetterFrame(frame, currentKind, frames, current, currentMemberOrdinal,
                                                      currentAddressContext, currentInputKind, lowered, error,
                                                      rootCleanupDepth, rootExceptionHandlerDepth);
    }
    return std::nullopt;
}

LoopBlockAdvance ProjectOopHirModel::initializeScheduledStructCloneCallFrame(
    [[maybe_unused]] IterativeExpressionFrame& frame, [[maybe_unused]] IterativeExpressionKind currentKind,
    [[maybe_unused]] std::vector<IterativeExpressionFrame>& frames, [[maybe_unused]] const ast::AstNode*& current,
    [[maybe_unused]] std::size_t& currentMemberOrdinal, [[maybe_unused]] bool& currentAddressContext,
    [[maybe_unused]] IterativeInputKind& currentInputKind, [[maybe_unused]] std::unique_ptr<ProjectOopHirNode>& lowered,
    [[maybe_unused]] std::string& error, [[maybe_unused]] std::size_t rootCleanupDepth,
    [[maybe_unused]] std::size_t rootExceptionHandlerDepth)
{
    if (!initializeStructCloneCallFrame(frame, error))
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

LoopBlockAdvance ProjectOopHirModel::initializeScheduledStructAggregateCallFrame(
    [[maybe_unused]] IterativeExpressionFrame& frame, [[maybe_unused]] IterativeExpressionKind currentKind,
    [[maybe_unused]] std::vector<IterativeExpressionFrame>& frames, [[maybe_unused]] const ast::AstNode*& current,
    [[maybe_unused]] std::size_t& currentMemberOrdinal, [[maybe_unused]] bool& currentAddressContext,
    [[maybe_unused]] IterativeInputKind& currentInputKind, [[maybe_unused]] std::unique_ptr<ProjectOopHirNode>& lowered,
    [[maybe_unused]] std::string& error, [[maybe_unused]] std::size_t rootCleanupDepth,
    [[maybe_unused]] std::size_t rootExceptionHandlerDepth)
{
    if (!initializeStructAggregateCallFrame(frame, error))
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

LoopBlockAdvance ProjectOopHirModel::initializeScheduledEnvironmentExitCallFrame(
    [[maybe_unused]] IterativeExpressionFrame& frame, [[maybe_unused]] IterativeExpressionKind currentKind,
    [[maybe_unused]] std::vector<IterativeExpressionFrame>& frames, [[maybe_unused]] const ast::AstNode*& current,
    [[maybe_unused]] std::size_t& currentMemberOrdinal, [[maybe_unused]] bool& currentAddressContext,
    [[maybe_unused]] IterativeInputKind& currentInputKind, [[maybe_unused]] std::unique_ptr<ProjectOopHirNode>& lowered,
    [[maybe_unused]] std::string& error, [[maybe_unused]] std::size_t rootCleanupDepth,
    [[maybe_unused]] std::size_t rootExceptionHandlerDepth)
{
    if (!initializeEnvironmentExitCallFrame(frame, error))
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

LoopBlockAdvance ProjectOopHirModel::initializeScheduledOrdinaryCallFrame(
    [[maybe_unused]] IterativeExpressionFrame& frame, [[maybe_unused]] IterativeExpressionKind currentKind,
    [[maybe_unused]] std::vector<IterativeExpressionFrame>& frames, [[maybe_unused]] const ast::AstNode*& current,
    [[maybe_unused]] std::size_t& currentMemberOrdinal, [[maybe_unused]] bool& currentAddressContext,
    [[maybe_unused]] IterativeInputKind& currentInputKind, [[maybe_unused]] std::unique_ptr<ProjectOopHirNode>& lowered,
    [[maybe_unused]] std::string& error, [[maybe_unused]] std::size_t rootCleanupDepth,
    [[maybe_unused]] std::size_t rootExceptionHandlerDepth)
{
    if (!initializeOrdinaryCallFrame(frame, error))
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

LoopBlockAdvance ProjectOopHirModel::initializeScheduledAggregateCrossLoweringFrame(
    [[maybe_unused]] IterativeExpressionFrame& frame, [[maybe_unused]] IterativeExpressionKind currentKind,
    [[maybe_unused]] std::vector<IterativeExpressionFrame>& frames, [[maybe_unused]] const ast::AstNode*& current,
    [[maybe_unused]] std::size_t& currentMemberOrdinal, [[maybe_unused]] bool& currentAddressContext,
    [[maybe_unused]] IterativeInputKind& currentInputKind, [[maybe_unused]] std::unique_ptr<ProjectOopHirNode>& lowered,
    [[maybe_unused]] std::string& error, [[maybe_unused]] std::size_t rootCleanupDepth,
    [[maybe_unused]] std::size_t rootExceptionHandlerDepth)
{
    if (!initializeAggregateCrossFrame(frame, error))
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

LoopBlockAdvance ProjectOopHirModel::initializeScheduledOrdinaryConstructionFrame(
    [[maybe_unused]] IterativeExpressionFrame& frame, [[maybe_unused]] IterativeExpressionKind currentKind,
    [[maybe_unused]] std::vector<IterativeExpressionFrame>& frames, [[maybe_unused]] const ast::AstNode*& current,
    [[maybe_unused]] std::size_t& currentMemberOrdinal, [[maybe_unused]] bool& currentAddressContext,
    [[maybe_unused]] IterativeInputKind& currentInputKind, [[maybe_unused]] std::unique_ptr<ProjectOopHirNode>& lowered,
    [[maybe_unused]] std::string& error, [[maybe_unused]] std::size_t rootCleanupDepth,
    [[maybe_unused]] std::size_t rootExceptionHandlerDepth)
{
    if (!initializeOrdinaryConstructionFrame(frame, error))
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

LoopBlockAdvance ProjectOopHirModel::initializeScheduledAllocatorConstructionFrame(
    [[maybe_unused]] IterativeExpressionFrame& frame, [[maybe_unused]] IterativeExpressionKind currentKind,
    [[maybe_unused]] std::vector<IterativeExpressionFrame>& frames, [[maybe_unused]] const ast::AstNode*& current,
    [[maybe_unused]] std::size_t& currentMemberOrdinal, [[maybe_unused]] bool& currentAddressContext,
    [[maybe_unused]] IterativeInputKind& currentInputKind, [[maybe_unused]] std::unique_ptr<ProjectOopHirNode>& lowered,
    [[maybe_unused]] std::string& error, [[maybe_unused]] std::size_t rootCleanupDepth,
    [[maybe_unused]] std::size_t rootExceptionHandlerDepth)
{
    if (!initializeAllocatorConstructionFrame(frame, error))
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

LoopBlockAdvance ProjectOopHirModel::initializeScheduledPropertyGetterFrame(
    [[maybe_unused]] IterativeExpressionFrame& frame, [[maybe_unused]] IterativeExpressionKind currentKind,
    [[maybe_unused]] std::vector<IterativeExpressionFrame>& frames, [[maybe_unused]] const ast::AstNode*& current,
    [[maybe_unused]] std::size_t& currentMemberOrdinal, [[maybe_unused]] bool& currentAddressContext,
    [[maybe_unused]] IterativeInputKind& currentInputKind, [[maybe_unused]] std::unique_ptr<ProjectOopHirNode>& lowered,
    [[maybe_unused]] std::string& error, [[maybe_unused]] std::size_t rootCleanupDepth,
    [[maybe_unused]] std::size_t rootExceptionHandlerDepth)
{
    frame.nullConditionalCall = current->kind() == ast::AstNodeKind::NullConditionalMemberExpression;
    const MethodExpressionTypeBinding* receiverFlow =
        frame.nullConditionalCall ? expressionType(current->first()) : nullptr;
    frame.flowProvenNonNull = receiverFlow != nullptr && receiverFlow->flowProvenNonNull;
    if (!initializeBoundCallFrame(frame, accessorGetterBinding(current), {},
                                  frame.nullConditionalCall && !frame.flowProvenNonNull, error))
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
