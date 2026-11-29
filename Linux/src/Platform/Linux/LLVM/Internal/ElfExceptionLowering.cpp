#include "ElfExceptionLowering.h"

#include "llvm/IR/BasicBlock.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/DerivedTypes.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/InstrTypes.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/Intrinsics.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/Verifier.h"
#include "llvm/Support/raw_ostream.h"
#include "llvm/Transforms/Utils/Local.h"

#include <map>
#include <set>
#include <vector>

namespace nativesharp::llvm_backend
{
namespace
{
constexpr const char* kFuncletPersonalityName = "__C_specific_handler";
constexpr const char* kElfPersonalityName = "__nsrt_personality_v0";
constexpr const char* kEndCatchName = "__nsrt_end_catch";
// Generated code raises panics through the Win64 RaiseException; ELF targets use the Linux runtime's entry.
constexpr const char* kWindowsRaiseName = "RaiseException";
constexpr const char* kElfRaiseName = "__nsrt_raise_exception";

using BlockFilters = std::map<llvm::BasicBlock*, std::vector<llvm::Constant*>>;
using BlockFlags = std::map<llvm::BasicBlock*, bool>;
using BlockValues = std::map<llvm::BasicBlock*, llvm::PHINode*>;

llvm::Instruction* firstNonPhi(llvm::BasicBlock& block)
{
    return &*block.getFirstNonPHIIt();
}

bool isFuncletPadBlock(llvm::BasicBlock& block)
{
    llvm::Instruction* first = firstNonPhi(block);
    if (llvm::isa<llvm::CleanupPadInst>(first))
    {
        return true;
    }
    return llvm::isa<llvm::CatchSwitchInst>(first);
}

void stripFuncletBundles(llvm::Function& function)
{
    std::vector<llvm::CallBase*> calls;
    for (llvm::BasicBlock& block : function)
    {
        for (llvm::Instruction& instruction : block)
        {
            llvm::CallBase* call = llvm::dyn_cast<llvm::CallBase>(&instruction);
            if (call == nullptr)
            {
                continue;
            }
            if (call->getOperandBundle(llvm::LLVMContext::OB_funclet))
            {
                calls.push_back(call);
            }
        }
    }
    for (llvm::CallBase* call : calls)
    {
        llvm::CallBase* replacement =
            llvm::CallBase::removeOperandBundle(call, llvm::LLVMContext::OB_funclet, call->getIterator());
        replacement->takeName(call);
        call->replaceAllUsesWith(replacement);
        call->eraseFromParent();
    }
}

// The block a cleanup funclet unwinds to; nullptr when it unwinds to the caller or never returns.
bool cleanupUnwindDestination(llvm::CleanupPadInst* pad, llvm::BasicBlock*& destination, std::string& error)
{
    destination = nullptr;
    bool found = false;
    for (llvm::User* user : pad->users())
    {
        llvm::CleanupReturnInst* cleanupReturn = llvm::dyn_cast<llvm::CleanupReturnInst>(user);
        if (cleanupReturn == nullptr)
        {
            continue;
        }
        llvm::BasicBlock* candidate = cleanupReturn->getUnwindDest();
        if (!found)
        {
            destination = candidate;
            found = true;
            continue;
        }
        if (candidate != destination)
        {
            error = "a cleanup funclet unwinds to several destinations";
            return false;
        }
    }
    return true;
}

bool catchFilter(llvm::BasicBlock* handler, llvm::Constant*& filter, std::string& error)
{
    llvm::CatchPadInst* pad = llvm::dyn_cast<llvm::CatchPadInst>(firstNonPhi(*handler));
    if (pad == nullptr)
    {
        error = "a catchswitch handler does not start with a catchpad";
        return false;
    }
    if (pad->arg_size() != 1)
    {
        error = "a catchpad does not have exactly one filter argument";
        return false;
    }
    filter = llvm::dyn_cast<llvm::Constant>(pad->getArgOperand(0));
    if (filter == nullptr)
    {
        error = "a catchpad filter is not a constant";
        return false;
    }
    return true;
}

// Collects, for a pad block and the pads it unwinds to, the catch filters in test order and whether a
// cleanup runs on the way.
bool collectClauses(
    llvm::BasicBlock* block,
    BlockFilters& filters,
    BlockFlags& cleanups,
    std::set<llvm::BasicBlock*>& visiting,
    std::string& error)
{
    if (filters.count(block) != 0)
    {
        return true;
    }
    if (!visiting.insert(block).second)
    {
        error = "the funclet pads of a function unwind in a cycle";
        return false;
    }
    std::vector<llvm::Constant*> ownFilters;
    bool cleanup = false;
    llvm::BasicBlock* next = nullptr;
    llvm::Instruction* first = firstNonPhi(*block);
    llvm::CleanupPadInst* cleanupPad = llvm::dyn_cast<llvm::CleanupPadInst>(first);
    llvm::CatchSwitchInst* catchSwitch = llvm::dyn_cast<llvm::CatchSwitchInst>(first);
    if (cleanupPad != nullptr)
    {
        cleanup = true;
        if (!cleanupUnwindDestination(cleanupPad, next, error))
        {
            return false;
        }
    }
    else if (catchSwitch != nullptr)
    {
        for (llvm::BasicBlock* handler : catchSwitch->handlers())
        {
            llvm::Constant* filter = nullptr;
            if (!catchFilter(handler, filter, error))
            {
                return false;
            }
            ownFilters.push_back(filter);
        }
        next = catchSwitch->getUnwindDest();
    }
    else
    {
        error = "an unwind destination is not a cleanuppad or catchswitch block";
        return false;
    }
    if (next != nullptr)
    {
        if (!isFuncletPadBlock(*next))
        {
            error = "a funclet unwinds to a block that is not a funclet pad";
            return false;
        }
        if (!collectClauses(next, filters, cleanups, visiting, error))
        {
            return false;
        }
        const std::vector<llvm::Constant*> nextFilters = filters[next];
        ownFilters.insert(ownFilters.end(), nextFilters.begin(), nextFilters.end());
        if (cleanups[next])
        {
            cleanup = true;
        }
    }
    filters[block] = ownFilters;
    cleanups[block] = cleanup;
    visiting.erase(block);
    return true;
}

// The edge from `from` to `to` now leaves `replacement`: the phis of `to` follow it.
void moveIncomingEdge(llvm::BasicBlock* to, llvm::BasicBlock* from, llvm::BasicBlock* replacement, llvm::PHINode* skip)
{
    for (llvm::PHINode& phi : to->phis())
    {
        if (&phi == skip)
        {
            continue;
        }
        int index = phi.getBasicBlockIndex(from);
        if (index >= 0)
        {
            phi.setIncomingBlock(static_cast<unsigned>(index), replacement);
        }
    }
}

// Continues unwinding at `destination` (a pad block of the function) or in the caller.
void continueUnwinding(
    llvm::BasicBlock* destination,
    llvm::Value* value,
    BlockValues& values,
    llvm::IRBuilder<>& builder)
{
    if (destination == nullptr)
    {
        builder.CreateResume(value);
        return;
    }
    builder.CreateBr(destination);
    values[destination]->addIncoming(value, builder.GetInsertBlock());
}

bool lowerCatchSwitch(
    llvm::Function& function,
    llvm::BasicBlock* block,
    BlockValues& values,
    llvm::Function* endCatch,
    std::vector<llvm::Instruction*>& deadPads,
    std::string& error)
{
    llvm::LLVMContext& context = function.getContext();
    llvm::CatchSwitchInst* catchSwitch = llvm::cast<llvm::CatchSwitchInst>(firstNonPhi(*block));
    std::vector<llvm::BasicBlock*> handlers(catchSwitch->handlers().begin(), catchSwitch->handlers().end());
    llvm::BasicBlock* unwindDestination = catchSwitch->getUnwindDest();
    catchSwitch->replaceAllUsesWith(llvm::ConstantTokenNone::get(context));
    catchSwitch->eraseFromParent();
    llvm::PHINode* value = values[block];
    llvm::IRBuilder<> builder(block);
    llvm::Value* exception = builder.CreateExtractValue(value, 0, "eh.exception");
    llvm::Value* selector = builder.CreateExtractValue(value, 1, "eh.selector");
    llvm::Type* pointerType = llvm::PointerType::get(context, 0);
    llvm::Function* typeId = llvm::Intrinsic::getOrInsertDeclaration(
        function.getParent(), llvm::Intrinsic::eh_typeid_for, {pointerType});
    for (llvm::BasicBlock* handler : handlers)
    {
        llvm::Constant* filter = nullptr;
        if (!catchFilter(handler, filter, error))
        {
            return false;
        }
        if (!handler->phis().empty())
        {
            error = "a catchpad block has phi nodes";
            return false;
        }
        llvm::Value* handlerId = builder.CreateCall(typeId, {filter}, "eh.filter.id");
        llvm::Value* matches = builder.CreateICmpEQ(selector, handlerId, "eh.filter.matches");
        llvm::BasicBlock* next = llvm::BasicBlock::Create(context, "eh.dispatch.next", &function, handler);
        builder.CreateCondBr(matches, handler, next);
        builder.SetInsertPoint(next);
        llvm::CatchPadInst* pad = llvm::cast<llvm::CatchPadInst>(firstNonPhi(*handler));
        llvm::IRBuilder<> handlerBuilder(pad);
        handlerBuilder.CreateCall(endCatch, {exception});
        std::vector<llvm::CatchReturnInst*> returns;
        for (llvm::User* user : pad->users())
        {
            llvm::CatchReturnInst* catchReturn = llvm::dyn_cast<llvm::CatchReturnInst>(user);
            if (catchReturn != nullptr)
            {
                returns.push_back(catchReturn);
            }
        }
        for (llvm::CatchReturnInst* catchReturn : returns)
        {
            llvm::UncondBrInst::Create(catchReturn->getSuccessor(), catchReturn->getIterator());
            catchReturn->eraseFromParent();
        }
        deadPads.push_back(pad);
    }
    if (unwindDestination != nullptr)
    {
        moveIncomingEdge(unwindDestination, block, builder.GetInsertBlock(), values[unwindDestination]);
    }
    continueUnwinding(unwindDestination, value, values, builder);
    return true;
}

void lowerCleanupPad(llvm::BasicBlock* block, BlockValues& values, std::vector<llvm::Instruction*>& deadPads)
{
    llvm::CleanupPadInst* pad = llvm::cast<llvm::CleanupPadInst>(firstNonPhi(*block));
    llvm::PHINode* value = values[block];
    std::vector<llvm::CleanupReturnInst*> returns;
    for (llvm::User* user : pad->users())
    {
        llvm::CleanupReturnInst* cleanupReturn = llvm::dyn_cast<llvm::CleanupReturnInst>(user);
        if (cleanupReturn != nullptr)
        {
            returns.push_back(cleanupReturn);
        }
    }
    for (llvm::CleanupReturnInst* cleanupReturn : returns)
    {
        llvm::BasicBlock* destination = cleanupReturn->getUnwindDest();
        llvm::IRBuilder<> builder(cleanupReturn);
        continueUnwinding(destination, value, values, builder);
        cleanupReturn->eraseFromParent();
    }
    deadPads.push_back(pad);
}

bool lowerFunction(llvm::Function& function, llvm::Function* personality, llvm::Function* endCatch, std::string& error)
{
    llvm::LLVMContext& context = function.getContext();
    llvm::removeUnreachableBlocks(function);
    stripFuncletBundles(function);
    std::vector<llvm::BasicBlock*> padBlocks;
    for (llvm::BasicBlock& block : function)
    {
        if (isFuncletPadBlock(block))
        {
            padBlocks.push_back(&block);
        }
    }
    BlockFilters filters;
    BlockFlags cleanups;
    std::set<llvm::BasicBlock*> visiting;
    for (llvm::BasicBlock* block : padBlocks)
    {
        if (!collectClauses(block, filters, cleanups, visiting, error))
        {
            return false;
        }
    }
    llvm::Type* pointerType = llvm::PointerType::get(context, 0);
    llvm::StructType* landingPadType = llvm::StructType::get(context, {pointerType, llvm::Type::getInt32Ty(context)});
    BlockValues values;
    for (llvm::BasicBlock* block : padBlocks)
    {
        values[block] = llvm::PHINode::Create(landingPadType, 0, "eh.value", block->getFirstNonPHIIt());
    }
    std::vector<llvm::InvokeInst*> invokes;
    for (llvm::BasicBlock& block : function)
    {
        llvm::InvokeInst* invoke = llvm::dyn_cast<llvm::InvokeInst>(block.getTerminator());
        if (invoke != nullptr)
        {
            invokes.push_back(invoke);
        }
    }
    for (llvm::InvokeInst* invoke : invokes)
    {
        llvm::BasicBlock* destination = invoke->getUnwindDest();
        BlockValues::iterator found = values.find(destination);
        if (found == values.end())
        {
            error = "an invoke unwinds to a block that is not a funclet pad";
            return false;
        }
        llvm::BasicBlock* landing = llvm::BasicBlock::Create(context, "eh.landing", &function, destination);
        const std::vector<llvm::Constant*>& clauses = filters[destination];
        llvm::LandingPadInst* landingPad = llvm::LandingPadInst::Create(
            landingPadType, static_cast<unsigned>(clauses.size()), "eh.landing.value", landing);
        for (llvm::Constant* clause : clauses)
        {
            landingPad->addClause(clause);
        }
        landingPad->setCleanup(cleanups[destination]);
        llvm::UncondBrInst::Create(destination, landing);
        moveIncomingEdge(destination, invoke->getParent(), landing, found->second);
        invoke->setUnwindDest(landing);
        found->second->addIncoming(landingPad, landing);
    }
    std::vector<llvm::Instruction*> deadPads;
    for (llvm::BasicBlock* block : padBlocks)
    {
        if (llvm::isa<llvm::CatchSwitchInst>(firstNonPhi(*block)))
        {
            if (!lowerCatchSwitch(function, block, values, endCatch, deadPads, error))
            {
                return false;
            }
        }
    }
    for (llvm::BasicBlock* block : padBlocks)
    {
        if (llvm::isa<llvm::CleanupPadInst>(firstNonPhi(*block)))
        {
            lowerCleanupPad(block, values, deadPads);
        }
    }
    for (llvm::Instruction* pad : deadPads)
    {
        pad->replaceAllUsesWith(llvm::ConstantTokenNone::get(context));
    }
    for (llvm::Instruction* pad : deadPads)
    {
        pad->eraseFromParent();
    }
    function.setPersonalityFn(personality);
    return true;
}
}

bool ElfExceptionLowering::apply(void* module, std::string& error)
{
    error.clear();
    llvm::Module* llvmModule = static_cast<llvm::Module*>(module);
    llvm::Function* windowsRaise = llvmModule->getFunction(kWindowsRaiseName);
    if (windowsRaise != nullptr)
    {
        llvm::Function* elfRaise = llvm::cast<llvm::Function>(
            llvmModule->getOrInsertFunction(kElfRaiseName, windowsRaise->getFunctionType()).getCallee());
        windowsRaise->replaceAllUsesWith(elfRaise);
        windowsRaise->eraseFromParent();
    }
    llvm::Function* funcletPersonality = llvmModule->getFunction(kFuncletPersonalityName);
    if (funcletPersonality == nullptr)
    {
        return true;
    }
    std::vector<llvm::Function*> functions;
    for (llvm::Function& function : *llvmModule)
    {
        if (!function.hasPersonalityFn())
        {
            continue;
        }
        if (function.getPersonalityFn()->stripPointerCasts() == funcletPersonality)
        {
            functions.push_back(&function);
        }
    }
    llvm::LLVMContext& context = llvmModule->getContext();
    llvm::Type* pointerType = llvm::PointerType::get(context, 0);
    llvm::Type* int32Type = llvm::Type::getInt32Ty(context);
    llvm::FunctionType* personalityType = llvm::FunctionType::get(
        int32Type, {int32Type, int32Type, llvm::Type::getInt64Ty(context), pointerType, pointerType}, false);
    llvm::Function* personality = llvm::cast<llvm::Function>(
        llvmModule->getOrInsertFunction(kElfPersonalityName, personalityType).getCallee());
    llvm::FunctionType* endCatchType = llvm::FunctionType::get(llvm::Type::getVoidTy(context), {pointerType}, false);
    llvm::Function* endCatch = llvm::cast<llvm::Function>(
        llvmModule->getOrInsertFunction(kEndCatchName, endCatchType).getCallee());
    for (llvm::Function* function : functions)
    {
        if (!lowerFunction(*function, personality, endCatch, error))
        {
            error = "ELF exception lowering of '" + function->getName().str() + "' failed: " + error;
            return false;
        }
    }
    if (funcletPersonality->use_empty())
    {
        funcletPersonality->eraseFromParent();
    }
    std::string verification;
    llvm::raw_string_ostream stream(verification);
    if (llvm::verifyModule(*llvmModule, &stream))
    {
        stream.flush();
        error = "ELF exception lowering produced an invalid module: " + verification;
        return false;
    }
    return true;
}
}
