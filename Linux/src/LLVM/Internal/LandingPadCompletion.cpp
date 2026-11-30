#include "LandingPadCompletion.h"

#include "llvm/IR/BasicBlock.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/DerivedTypes.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/Intrinsics.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Module.h"
#include "llvm/Transforms/Utils/Local.h"

#include <map>
#include <set>
#include <vector>

namespace nativesharp::llvm_backend
{
namespace
{
using DispatchMap = std::map<llvm::BasicBlock*, const LandingPadDispatch*>;

llvm::BasicBlock* asBlock(void* pointer)
{
    return static_cast<llvm::BasicBlock*>(pointer);
}

llvm::PHINode* valueOf(const LandingPadDispatch& dispatch)
{
    return static_cast<llvm::PHINode*>(static_cast<llvm::Value*>(dispatch.value));
}

// The clauses of a landing pad that unwinds to `block`: the filters of every dispatch the exception reaches from
// there, in test order, and whether one of them is a cleanup.
struct Clauses final
{
    std::vector<llvm::Constant*> filters;
    bool cleanup = false;
};

bool collectClauses(
    llvm::BasicBlock* block,
    const DispatchMap& dispatches,
    std::map<llvm::BasicBlock*, Clauses>& done,
    std::set<llvm::BasicBlock*>& visiting,
    std::string& error)
{
    if (done.count(block) != 0)
    {
        return true;
    }
    DispatchMap::const_iterator found = dispatches.find(block);
    if (found == dispatches.end())
    {
        error = "an exception dispatch continues at a block that is not a dispatch";
        return false;
    }
    if (!visiting.insert(block).second)
    {
        error = "the exception dispatches of a function continue in a cycle";
        return false;
    }
    const LandingPadDispatch& dispatch = *found->second;
    Clauses clauses;
    clauses.cleanup = dispatch.cleanup;
    for (void* filter : dispatch.filters)
    {
        clauses.filters.push_back(static_cast<llvm::Constant*>(static_cast<llvm::Value*>(filter)));
    }
    if (dispatch.next != nullptr)
    {
        llvm::BasicBlock* next = asBlock(dispatch.next);
        if (!collectClauses(next, dispatches, done, visiting, error))
        {
            return false;
        }
        const Clauses& outer = done[next];
        clauses.filters.insert(clauses.filters.end(), outer.filters.begin(), outer.filters.end());
        if (outer.cleanup)
        {
            clauses.cleanup = true;
        }
    }
    visiting.erase(block);
    done[block] = clauses;
    return true;
}

// The phi of the dispatch at `block`, used to record the edges added here.
llvm::PHINode* dispatchValue(llvm::BasicBlock* block, const DispatchMap& dispatches)
{
    DispatchMap::const_iterator found = dispatches.find(block);
    if (found == dispatches.end())
    {
        return nullptr;
    }
    return valueOf(*found->second);
}

// The selector tests of a catch dispatch, appended to its block.
bool emitSelectorTests(
    llvm::Module& module,
    const LandingPadDispatch& dispatch,
    llvm::PHINode* nextValue,
    std::string& error)
{
    llvm::BasicBlock* block = asBlock(dispatch.block);
    if (block->hasTerminator())
    {
        error = "the catch dispatch '" + block->getName().str() + "' of '" + block->getParent()->getName().str() +
            "' already ends with a terminator";
        return false;
    }
    if (dispatch.handlers.size() != dispatch.filters.size())
    {
        error = "a handler of a catch dispatch has no filter";
        return false;
    }
    llvm::LLVMContext& context = module.getContext();
    llvm::Function* function = block->getParent();
    llvm::Type* pointerType = llvm::PointerType::get(context, 0);
    llvm::Function* typeId = llvm::Intrinsic::getOrInsertDeclaration(
        &module, llvm::Intrinsic::eh_typeid_for, {pointerType});
    llvm::PHINode* value = valueOf(dispatch);
    llvm::IRBuilder<> builder(block);
    llvm::Value* selector = builder.CreateExtractValue(value, 1, "eh.selector");
    for (std::size_t index = 0; index < dispatch.handlers.size(); ++index)
    {
        llvm::BasicBlock* handler = asBlock(dispatch.handlers[index]);
        if (!handler->phis().empty())
        {
            error = "a handler of a catch dispatch starts with phi nodes";
            return false;
        }
        llvm::Value* filter = static_cast<llvm::Value*>(dispatch.filters[index]);
        llvm::Value* handlerId = builder.CreateCall(typeId, {filter}, "eh.filter.id");
        llvm::Value* matches = builder.CreateICmpEQ(selector, handlerId, "eh.filter.matches");
        llvm::BasicBlock* next = llvm::BasicBlock::Create(context, "eh.dispatch.next", function, handler);
        builder.CreateCondBr(matches, handler, next);
        builder.SetInsertPoint(next);
    }
    if (dispatch.next == nullptr)
    {
        builder.CreateResume(value);
        return true;
    }
    if (nextValue == nullptr)
    {
        error = "a catch dispatch continues at a block that is not a dispatch";
        return false;
    }
    nextValue->addIncoming(value, builder.GetInsertBlock());
    builder.CreateBr(asBlock(dispatch.next));
    return true;
}

void addLandingPad(
    llvm::InvokeInst* invoke,
    llvm::PHINode* value,
    const Clauses& clauses,
    llvm::StructType* landingPadType)
{
    llvm::BasicBlock* destination = invoke->getUnwindDest();
    llvm::BasicBlock* source = invoke->getParent();
    llvm::LLVMContext& context = destination->getContext();
    llvm::BasicBlock* landing = llvm::BasicBlock::Create(
        context, "eh.landing", destination->getParent(), destination);
    llvm::IRBuilder<> builder(landing);
    llvm::LandingPadInst* landingPad = builder.CreateLandingPad(
        landingPadType, static_cast<unsigned>(clauses.filters.size()), "eh.landing.value");
    for (llvm::Constant* filter : clauses.filters)
    {
        landingPad->addClause(filter);
    }
    if (clauses.cleanup)
    {
        landingPad->setCleanup(true);
    }
    if (clauses.filters.empty())
    {
        landingPad->setCleanup(true);
    }
    builder.CreateBr(destination);
    for (llvm::PHINode& phi : destination->phis())
    {
        if (&phi == value)
        {
            continue;
        }
        int index = phi.getBasicBlockIndex(source);
        if (index >= 0)
        {
            phi.setIncomingBlock(static_cast<unsigned>(index), landing);
        }
    }
    value->addIncoming(landingPad, landing);
    invoke->setUnwindDest(landing);
}
}

bool LandingPadCompletion::apply(
    void* module,
    void* personality,
    const std::vector<LandingPadDispatch>& dispatches,
    const std::vector<LandingPadCall>& calls,
    std::string& error)
{
    error.clear();
    if (dispatches.empty())
    {
        if (!calls.empty())
        {
            error = "a call into C code unwinds to an exception dispatch that does not exist";
            return false;
        }
        return true;
    }
    llvm::Module& llvmModule = *static_cast<llvm::Module*>(module);
    llvm::LLVMContext& context = llvmModule.getContext();
    llvm::Constant* personalityFunction = static_cast<llvm::Constant*>(static_cast<llvm::Value*>(personality));
    DispatchMap byBlock;
    std::set<llvm::Function*> functions;
    for (const LandingPadDispatch& dispatch : dispatches)
    {
        llvm::BasicBlock* block = asBlock(dispatch.block);
        byBlock[block] = &dispatch;
        functions.insert(block->getParent());
    }
    for (const LandingPadCall& entry : calls)
    {
        llvm::CallInst* call = llvm::dyn_cast<llvm::CallInst>(static_cast<llvm::Value*>(entry.call));
        llvm::BasicBlock* destination = asBlock(entry.unwindDestination);
        if (call == nullptr)
        {
            error = "a recorded call into C code is not a call instruction";
            return false;
        }
        if (byBlock.count(destination) == 0)
        {
            error = "a call into C code unwinds to a block that is not an exception dispatch";
            return false;
        }
        llvm::changeToInvokeAndSplitBasicBlock(call, destination);
    }
    std::map<llvm::BasicBlock*, Clauses> clauses;
    std::set<llvm::BasicBlock*> visiting;
    for (const LandingPadDispatch& dispatch : dispatches)
    {
        if (!collectClauses(asBlock(dispatch.block), byBlock, clauses, visiting, error))
        {
            return false;
        }
    }
    // The edges from a catch dispatch to its next dispatch are added with the selector tests.
    for (const LandingPadDispatch& dispatch : dispatches)
    {
        if (dispatch.handlers.empty())
        {
            continue;
        }
        llvm::PHINode* nextValue = nullptr;
        if (dispatch.next != nullptr)
        {
            nextValue = dispatchValue(asBlock(dispatch.next), byBlock);
        }
        if (!emitSelectorTests(llvmModule, dispatch, nextValue, error))
        {
            return false;
        }
    }
    llvm::Type* pointerType = llvm::PointerType::get(context, 0);
    llvm::StructType* landingPadType = llvm::StructType::get(context, {pointerType, llvm::Type::getInt32Ty(context)});
    for (llvm::Function* function : functions)
    {
        std::vector<llvm::InvokeInst*> invokes;
        for (llvm::BasicBlock& block : *function)
        {
            llvm::InvokeInst* invoke = llvm::dyn_cast_or_null<llvm::InvokeInst>(block.getTerminatorOrNull());
            if (invoke != nullptr)
            {
                invokes.push_back(invoke);
            }
        }
        for (llvm::InvokeInst* invoke : invokes)
        {
            llvm::BasicBlock* destination = invoke->getUnwindDest();
            if (destination->isLandingPad())
            {
                continue;
            }
            llvm::PHINode* value = dispatchValue(destination, byBlock);
            if (value == nullptr)
            {
                error = "an invoke of '" + function->getName().str() + "' unwinds to a block that is not an exception "
                    "dispatch";
                return false;
            }
            addLandingPad(invoke, value, clauses[destination], landingPadType);
        }
        function->setPersonalityFn(personalityFunction);
    }
    return true;
}
}
