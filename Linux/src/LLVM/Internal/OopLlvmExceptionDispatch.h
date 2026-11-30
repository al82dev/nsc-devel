#pragma once

#include "../LlvmCApi.h"

#include <vector>

namespace nativesharp::llvm_backend
{
using namespace llvm_api;

// One place of a function where an exception in flight arrives (Itanium unwinding).
//
// The block starts with `value`, a phi of the {exception object, selector} pair the landing pads produce. A
// cleanup runs its code and continues at `next` (another dispatch of the function) or resumes unwinding in the
// caller. A catch dispatch compares the selector with the type id of each handler filter in order, enters the
// first handler that matches and otherwise continues at `next` or in the caller. Every invoke that unwinds to the
// block gets a landing pad of its own when the module is complete (LandingPadCompletion).
struct ExceptionDispatch final
{
    LLVMBasicBlockRef block = nullptr;
    LLVMValueRef value = nullptr;
    bool cleanup = false;
    std::vector<LLVMBasicBlockRef> handlers;
    std::vector<LLVMValueRef> filters;
    LLVMBasicBlockRef next = nullptr;
    bool nextKnown = false;
};
}
