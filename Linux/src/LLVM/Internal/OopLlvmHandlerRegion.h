#pragma once

#include "OopLlvmHandlerRegionKind.h"
#include "../LlvmCApi.h"

#include <cstddef>

namespace nativesharp::llvm_backend
{
using namespace llvm_api;

// The handler or cleanup code being lowered: `dispatch` is the {exception object, selector} pair of the exception
// dispatch it belongs to (ExceptionDispatch), and an exception raised inside it continues at `unwindDestination`.
struct HandlerRegion final
{
    LLVMValueRef dispatch = nullptr;
    HandlerRegionKind kind = HandlerRegionKind::Catch;
    std::size_t cleanupDepthAtEntry = 0;
    LLVMValueRef caughtException = nullptr;
    LLVMBasicBlockRef unwindDestination = nullptr;
};
}
