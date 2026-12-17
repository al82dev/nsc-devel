#pragma once

#include "../LlvmCApi.h"

#include <cstddef>
#include <cstdint>
#include <string>

namespace nativesharp::frontend
{
struct ProjectOopMirNode;
}

namespace nativesharp::llvm_backend
{
using namespace llvm_api;

struct LlvmExpressionFrame final
{
    const frontend::ProjectOopMirNode* node = nullptr;
    std::size_t phase = 0;           // 0 = evaluate the operand, 1 = compute.
    LLVMValueRef lhs = nullptr;      // the left operand (binary) / the retained depth (cleanup).
    std::size_t retainedDepth = 0;   // the cleanup depth before the wrapped child.
    std::string overflowPolicy = {}; // the saved overflow policy (OverflowPolicy).
    LLVMValueRef auxiliary = nullptr;
    LLVMTypeRef resultType = nullptr;
    LLVMBasicBlockRef nullBlock = nullptr;
    LLVMBasicBlockRef endBlock = nullptr;
    // EN: Freeze D-01: a marker that closes the replay slot of `node` once it is evaluated.
    // ES: Congelamiento D-01: un marcador que cierra el slot de repeticion de `node` al
    //     terminar de evaluarlo.
    bool replayJoin = false;
    LLVMValueRef replaySlot = nullptr;
    LLVMBasicBlockRef replayLoad = nullptr;
    LLVMBasicBlockRef replayCompute = nullptr;
    // X2-05: destination storage captured for an in-place constructed C++ call/construction
    // so evaluating nested temporary subexpressions cannot clobber cppResultDestination_.
    LLVMValueRef cppDestination = nullptr;
};
} // namespace nativesharp::llvm_backend
