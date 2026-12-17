#pragma once

#include "../LlvmCApi.h"

#include <cstddef>

namespace nativesharp::llvm_backend
{
using namespace llvm_api;

struct StaticLocalGuard final
{
    LLVMValueRef state = nullptr;
    LLVMBasicBlockRef done = nullptr;
    LLVMBasicBlockRef failed = nullptr;
    LLVMBasicBlockRef failureUnwind = nullptr;
    // SL1: the static local whose destructor is registered when its initialization completes.
    std::size_t ordinal = 0;
};
} // namespace nativesharp::llvm_backend
