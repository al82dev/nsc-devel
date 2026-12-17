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

std::optional<LoopBlockAdvance> ProjectOopHirModel::initializeScheduledCoreFrame(
    [[maybe_unused]] IterativeExpressionFrame& frame, [[maybe_unused]] IterativeExpressionKind currentKind,
    [[maybe_unused]] std::vector<IterativeExpressionFrame>& frames, [[maybe_unused]] const ast::AstNode*& current,
    [[maybe_unused]] std::size_t& currentMemberOrdinal, [[maybe_unused]] bool& currentAddressContext,
    [[maybe_unused]] IterativeInputKind& currentInputKind, [[maybe_unused]] std::unique_ptr<ProjectOopHirNode>& lowered,
    [[maybe_unused]] std::string& error, [[maybe_unused]] std::size_t rootCleanupDepth,
    [[maybe_unused]] std::size_t rootExceptionHandlerDepth)
{
    if (currentKind == IterativeExpressionKind::AssertionCore)
    {
        return initializeScheduledAssertionCoreFrame(frame, currentKind, frames, current, currentMemberOrdinal,
                                                     currentAddressContext, currentInputKind, lowered, error,
                                                     rootCleanupDepth, rootExceptionHandlerDepth);
    }
    else if (currentKind == IterativeExpressionKind::IteratorCoreCall)
    {
        return initializeScheduledIteratorCoreCallFrame(frame, currentKind, frames, current, currentMemberOrdinal,
                                                        currentAddressContext, currentInputKind, lowered, error,
                                                        rootCleanupDepth, rootExceptionHandlerDepth);
    }
    else if (currentKind == IterativeExpressionKind::CoreOperandCall)
    {
        return initializeScheduledCoreOperandCallFrame(frame, currentKind, frames, current, currentMemberOrdinal,
                                                       currentAddressContext, currentInputKind, lowered, error,
                                                       rootCleanupDepth, rootExceptionHandlerDepth);
    }
    else if (currentKind == IterativeExpressionKind::AtomicCoreCall)
    {
        return initializeScheduledAtomicCoreCallFrame(frame, currentKind, frames, current, currentMemberOrdinal,
                                                      currentAddressContext, currentInputKind, lowered, error,
                                                      rootCleanupDepth, rootExceptionHandlerDepth);
    }
    else if (currentKind == IterativeExpressionKind::MonitorCoreCall)
    {
        return initializeScheduledMonitorCoreCallFrame(frame, currentKind, frames, current, currentMemberOrdinal,
                                                       currentAddressContext, currentInputKind, lowered, error,
                                                       rootCleanupDepth, rootExceptionHandlerDepth);
    }
    else if (currentKind == IterativeExpressionKind::ConsoleOutputCall)
    {
        return initializeScheduledConsoleOutputCallFrame(frame, currentKind, frames, current, currentMemberOrdinal,
                                                         currentAddressContext, currentInputKind, lowered, error,
                                                         rootCleanupDepth, rootExceptionHandlerDepth);
    }
    else if (currentKind == IterativeExpressionKind::ConsoleReadLineCall)
    {
        return initializeScheduledConsoleReadLineCallFrame(frame, currentKind, frames, current, currentMemberOrdinal,
                                                           currentAddressContext, currentInputKind, lowered, error,
                                                           rootCleanupDepth, rootExceptionHandlerDepth);
    }
    else if (currentKind == IterativeExpressionKind::EnumToStringCall)
    {
        return initializeScheduledEnumToStringCallFrame(frame, currentKind, frames, current, currentMemberOrdinal,
                                                        currentAddressContext, currentInputKind, lowered, error,
                                                        rootCleanupDepth, rootExceptionHandlerDepth);
    }
    return std::nullopt;
}

LoopBlockAdvance ProjectOopHirModel::initializeScheduledAssertionCoreFrame(
    [[maybe_unused]] IterativeExpressionFrame& frame, [[maybe_unused]] IterativeExpressionKind currentKind,
    [[maybe_unused]] std::vector<IterativeExpressionFrame>& frames, [[maybe_unused]] const ast::AstNode*& current,
    [[maybe_unused]] std::size_t& currentMemberOrdinal, [[maybe_unused]] bool& currentAddressContext,
    [[maybe_unused]] IterativeInputKind& currentInputKind, [[maybe_unused]] std::unique_ptr<ProjectOopHirNode>& lowered,
    [[maybe_unused]] std::string& error, [[maybe_unused]] std::size_t rootCleanupDepth,
    [[maybe_unused]] std::size_t rootExceptionHandlerDepth)
{
    if (!initializeAssertionCoreFrame(frame, error))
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

LoopBlockAdvance ProjectOopHirModel::initializeScheduledIteratorCoreCallFrame(
    [[maybe_unused]] IterativeExpressionFrame& frame, [[maybe_unused]] IterativeExpressionKind currentKind,
    [[maybe_unused]] std::vector<IterativeExpressionFrame>& frames, [[maybe_unused]] const ast::AstNode*& current,
    [[maybe_unused]] std::size_t& currentMemberOrdinal, [[maybe_unused]] bool& currentAddressContext,
    [[maybe_unused]] IterativeInputKind& currentInputKind, [[maybe_unused]] std::unique_ptr<ProjectOopHirNode>& lowered,
    [[maybe_unused]] std::string& error, [[maybe_unused]] std::size_t rootCleanupDepth,
    [[maybe_unused]] std::size_t rootExceptionHandlerDepth)
{
    if (!initializeIteratorCoreCallFrame(frame, error))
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

LoopBlockAdvance ProjectOopHirModel::initializeScheduledCoreOperandCallFrame(
    [[maybe_unused]] IterativeExpressionFrame& frame, [[maybe_unused]] IterativeExpressionKind currentKind,
    [[maybe_unused]] std::vector<IterativeExpressionFrame>& frames, [[maybe_unused]] const ast::AstNode*& current,
    [[maybe_unused]] std::size_t& currentMemberOrdinal, [[maybe_unused]] bool& currentAddressContext,
    [[maybe_unused]] IterativeInputKind& currentInputKind, [[maybe_unused]] std::unique_ptr<ProjectOopHirNode>& lowered,
    [[maybe_unused]] std::string& error, [[maybe_unused]] std::size_t rootCleanupDepth,
    [[maybe_unused]] std::size_t rootExceptionHandlerDepth)
{
    if (!initializeCoreOperandCallFrame(frame, error))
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

LoopBlockAdvance ProjectOopHirModel::initializeScheduledAtomicCoreCallFrame(
    [[maybe_unused]] IterativeExpressionFrame& frame, [[maybe_unused]] IterativeExpressionKind currentKind,
    [[maybe_unused]] std::vector<IterativeExpressionFrame>& frames, [[maybe_unused]] const ast::AstNode*& current,
    [[maybe_unused]] std::size_t& currentMemberOrdinal, [[maybe_unused]] bool& currentAddressContext,
    [[maybe_unused]] IterativeInputKind& currentInputKind, [[maybe_unused]] std::unique_ptr<ProjectOopHirNode>& lowered,
    [[maybe_unused]] std::string& error, [[maybe_unused]] std::size_t rootCleanupDepth,
    [[maybe_unused]] std::size_t rootExceptionHandlerDepth)
{
    if (!initializeAtomicCoreCallFrame(frame, error))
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

LoopBlockAdvance ProjectOopHirModel::initializeScheduledMonitorCoreCallFrame(
    [[maybe_unused]] IterativeExpressionFrame& frame, [[maybe_unused]] IterativeExpressionKind currentKind,
    [[maybe_unused]] std::vector<IterativeExpressionFrame>& frames, [[maybe_unused]] const ast::AstNode*& current,
    [[maybe_unused]] std::size_t& currentMemberOrdinal, [[maybe_unused]] bool& currentAddressContext,
    [[maybe_unused]] IterativeInputKind& currentInputKind, [[maybe_unused]] std::unique_ptr<ProjectOopHirNode>& lowered,
    [[maybe_unused]] std::string& error, [[maybe_unused]] std::size_t rootCleanupDepth,
    [[maybe_unused]] std::size_t rootExceptionHandlerDepth)
{
    if (!initializeMonitorCoreCallFrame(frame, error))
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

LoopBlockAdvance ProjectOopHirModel::initializeScheduledConsoleOutputCallFrame(
    [[maybe_unused]] IterativeExpressionFrame& frame, [[maybe_unused]] IterativeExpressionKind currentKind,
    [[maybe_unused]] std::vector<IterativeExpressionFrame>& frames, [[maybe_unused]] const ast::AstNode*& current,
    [[maybe_unused]] std::size_t& currentMemberOrdinal, [[maybe_unused]] bool& currentAddressContext,
    [[maybe_unused]] IterativeInputKind& currentInputKind, [[maybe_unused]] std::unique_ptr<ProjectOopHirNode>& lowered,
    [[maybe_unused]] std::string& error, [[maybe_unused]] std::size_t rootCleanupDepth,
    [[maybe_unused]] std::size_t rootExceptionHandlerDepth)
{
    if (!initializeConsoleOutputCallFrame(frame, error))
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

LoopBlockAdvance ProjectOopHirModel::initializeScheduledConsoleReadLineCallFrame(
    [[maybe_unused]] IterativeExpressionFrame& frame, [[maybe_unused]] IterativeExpressionKind currentKind,
    [[maybe_unused]] std::vector<IterativeExpressionFrame>& frames, [[maybe_unused]] const ast::AstNode*& current,
    [[maybe_unused]] std::size_t& currentMemberOrdinal, [[maybe_unused]] bool& currentAddressContext,
    [[maybe_unused]] IterativeInputKind& currentInputKind, [[maybe_unused]] std::unique_ptr<ProjectOopHirNode>& lowered,
    [[maybe_unused]] std::string& error, [[maybe_unused]] std::size_t rootCleanupDepth,
    [[maybe_unused]] std::size_t rootExceptionHandlerDepth)
{
    if (!initializeConsoleReadLineCallFrame(frame, error))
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

LoopBlockAdvance ProjectOopHirModel::initializeScheduledEnumToStringCallFrame(
    [[maybe_unused]] IterativeExpressionFrame& frame, [[maybe_unused]] IterativeExpressionKind currentKind,
    [[maybe_unused]] std::vector<IterativeExpressionFrame>& frames, [[maybe_unused]] const ast::AstNode*& current,
    [[maybe_unused]] std::size_t& currentMemberOrdinal, [[maybe_unused]] bool& currentAddressContext,
    [[maybe_unused]] IterativeInputKind& currentInputKind, [[maybe_unused]] std::unique_ptr<ProjectOopHirNode>& lowered,
    [[maybe_unused]] std::string& error, [[maybe_unused]] std::size_t rootCleanupDepth,
    [[maybe_unused]] std::size_t rootExceptionHandlerDepth)
{
    if (!initializeEnumToStringCallFrame(frame, error))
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
