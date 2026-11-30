#include "../Internal/OopLlvmImplementation.h"
#include "../Internal/LandingPadCall.h"
#include "../Internal/LandingPadCompletion.h"
#include "../Internal/LandingPadDispatch.h"
#include "OopLlvmSupport.h"

// EN: Exception dispatch of the lowering, written for Itanium unwinding. A block where an exception arrives starts
//     with a phi of the {exception object, selector} pair; cleanups and handlers are ordinary code that branches
//     to the next dispatch or resumes unwinding. Landing pads and selector tests are added when the module is
//     complete, because the dispatches an exception reaches are only known then.
// ES: Despacho de excepciones del lowering, escrito para el desenrollado Itanium. Un bloque al que llega una
//     excepcion empieza con una phi del par {objeto de la excepcion, selector}; las limpiezas y los manejadores son
//     codigo ordinario que salta al siguiente despacho o reanuda el desenrollado. Los landing pads y las pruebas
//     del selector se agregan cuando el modulo esta completo, porque solo entonces se conocen los despachos que
//     alcanza una excepcion.
namespace nativesharp::llvm_backend
{
using namespace llvm_api;

std::size_t OopLlvmImplementation::exceptionDispatchIndex(LLVMBasicBlockRef block)
{
    const auto found = exceptionDispatchIndices_.find(block);
    if (found != exceptionDispatchIndices_.end())
    {
        return found->second;
    }
    LLVMTypeRef fields[] = {LLVMPointerTypeInContext(context_, 0), LLVMInt32TypeInContext(context_)};
    LLVMTypeRef pairType = LLVMStructTypeInContext(context_, fields, 2, 0);
    LLVMBuilderRef helper = LLVMCreateBuilderInContext(context_);
    LLVMValueRef first = LLVMGetFirstInstruction(block);
    if (first != nullptr)
    {
        LLVMPositionBuilderBefore(helper, first);
    }
    else
    {
        LLVMPositionBuilderAtEnd(helper, block);
    }
    LLVMValueRef value = LLVMBuildPhi(helper, pairType, "eh.value");
    LLVMDisposeBuilder(helper);
    ExceptionDispatch dispatch;
    dispatch.block = block;
    dispatch.value = value;
    exceptionDispatches_.push_back(dispatch);
    const std::size_t index = exceptionDispatches_.size() - 1U;
    exceptionDispatchIndices_[block] = index;
    return index;
}

LLVMValueRef OopLlvmImplementation::exceptionDispatchValue(LLVMBasicBlockRef block)
{
    return exceptionDispatches_[exceptionDispatchIndex(block)].value;
}

LLVMValueRef OopLlvmImplementation::beginCleanupLanding(LLVMBuilderRef builder, const char* name)
{
    (void)name;
    const std::size_t index = exceptionDispatchIndex(LLVMGetInsertBlock(builder));
    exceptionDispatches_[index].cleanup = true;
    return exceptionDispatches_[index].value;
}

void OopLlvmImplementation::endCleanupLanding(
    LLVMBuilderRef builder,
    LLVMValueRef dispatch,
    LLVMBasicBlockRef next)
{
    const std::size_t index = exceptionDispatchIndex(LLVMGetInstructionParent(dispatch));
    exceptionDispatches_[index].next = next;
    exceptionDispatches_[index].nextKnown = true;
    if (next == nullptr)
    {
        LLVMBuildResume(builder, dispatch);
        return;
    }
    LLVMBasicBlockRef source = LLVMGetInsertBlock(builder);
    LLVMValueRef nextValue = exceptionDispatchValue(next);
    LLVMValueRef incomingValues[] = {dispatch};
    LLVMBasicBlockRef incomingBlocks[] = {source};
    LLVMAddIncoming(nextValue, incomingValues, incomingBlocks, 1);
    LLVMBuildBr(builder, next);
}

LLVMValueRef OopLlvmImplementation::beginCatchDispatch(
    LLVMBuilderRef builder,
    LLVMBasicBlockRef unmatched,
    const char* name)
{
    (void)name;
    const std::size_t index = exceptionDispatchIndex(LLVMGetInsertBlock(builder));
    exceptionDispatches_[index].next = unmatched;
    exceptionDispatches_[index].nextKnown = true;
    if (unmatched != nullptr)
    {
        exceptionDispatchIndex(unmatched);
    }
    return exceptionDispatches_[index].value;
}

void OopLlvmImplementation::addCatchHandler(LLVMValueRef dispatch, LLVMBasicBlockRef handler)
{
    const std::size_t index = exceptionDispatchIndex(LLVMGetInstructionParent(dispatch));
    exceptionDispatches_[index].handlers.push_back(handler);
    exceptionDispatches_[index].filters.push_back(nullptr);
}

LLVMValueRef OopLlvmImplementation::beginCatchHandler(
    LLVMBuilderRef builder,
    LLVMValueRef dispatch,
    LLVMValueRef filter)
{
    const std::size_t index = exceptionDispatchIndex(LLVMGetInstructionParent(dispatch));
    ExceptionDispatch& entry = exceptionDispatches_[index];
    LLVMBasicBlockRef handler = LLVMGetInsertBlock(builder);
    for (std::size_t position = 0; position < entry.handlers.size(); ++position)
    {
        if (entry.handlers[position] == handler)
        {
            entry.filters[position] = filter;
        }
    }
    if (endCatchFunction_ == nullptr)
    {
        endCatchFunction_ = LLVMGetNamedFunction(module_, kEndCatchFunctionName);
    }
    if (endCatchFunction_ == nullptr)
    {
        LLVMTypeRef parameters[] = {LLVMPointerTypeInContext(context_, 0)};
        endCatchFunctionType_ = LLVMFunctionType(LLVMVoidTypeInContext(context_), parameters, 1, 0);
        endCatchFunction_ = LLVMAddFunction(module_, kEndCatchFunctionName, endCatchFunctionType_);
    }
    if (endCatchFunctionType_ == nullptr)
    {
        LLVMTypeRef parameters[] = {LLVMPointerTypeInContext(context_, 0)};
        endCatchFunctionType_ = LLVMFunctionType(LLVMVoidTypeInContext(context_), parameters, 1, 0);
    }
    LLVMValueRef exception = LLVMBuildExtractValue(builder, dispatch, 0, "eh.exception");
    LLVMValueRef arguments[] = {exception};
    LLVMBuildCall2(builder, endCatchFunctionType_, endCatchFunction_, arguments, 1, "");
    return dispatch;
}

void OopLlvmImplementation::leaveCatchHandler(LLVMBuilderRef builder, LLVMBasicBlockRef target)
{
    LLVMBuildBr(builder, target);
}

LLVMValueRef OopLlvmImplementation::recordForeignCall(LLVMValueRef call, std::string& error)
{
    if (call == nullptr)
    {
        return nullptr;
    }
    // NSC-NEW-005: the finally code that only foreign exceptions reach is lowered without unwinding calls.
    if (foreignFinallyFallback_)
    {
        return call;
    }
    LLVMBasicBlockRef unwindBlock = buildCurrentUnwindDestination(error, nullptr);
    if (!error.empty())
    {
        return nullptr;
    }
    if (unwindBlock == nullptr)
    {
        return call;
    }
    exceptionDispatchIndex(unwindBlock);
    if (currentFunction_ != nullptr)
    {
        LLVMSetPersonalityFn(currentFunction_, personalityFunction_);
    }
    foreignCalls_.push_back(std::make_pair(call, unwindBlock));
    return call;
}

bool OopLlvmImplementation::completeExceptionDispatch(std::string& error)
{
    std::vector<LandingPadDispatch> dispatches;
    dispatches.reserve(exceptionDispatches_.size());
    for (const ExceptionDispatch& entry : exceptionDispatches_)
    {
        LandingPadDispatch dispatch;
        dispatch.block = entry.block;
        dispatch.value = entry.value;
        dispatch.cleanup = entry.cleanup;
        dispatch.next = entry.next;
        for (LLVMBasicBlockRef handler : entry.handlers)
        {
            dispatch.handlers.push_back(handler);
        }
        for (LLVMValueRef filter : entry.filters)
        {
            if (filter == nullptr)
            {
                error = "a catch handler of the exception dispatch has no filter";
                return false;
            }
            dispatch.filters.push_back(filter);
        }
        dispatches.push_back(dispatch);
    }
    std::vector<LandingPadCall> calls;
    calls.reserve(foreignCalls_.size());
    for (const std::pair<LLVMValueRef, LLVMBasicBlockRef>& entry : foreignCalls_)
    {
        LandingPadCall call;
        call.call = entry.first;
        call.unwindDestination = entry.second;
        calls.push_back(call);
    }
    const bool completed = LandingPadCompletion::apply(module_, personalityFunction_, dispatches, calls, error);
    exceptionDispatches_.clear();
    exceptionDispatchIndices_.clear();
    foreignCalls_.clear();
    return completed;
}
}
