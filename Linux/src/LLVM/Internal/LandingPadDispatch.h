#pragma once

#include <vector>

namespace nativesharp::llvm_backend
{
// The dispatch of an exception at one block, as LandingPadCompletion reads it (see ExceptionDispatch). The
// pointers are the LLVM objects of the module: `block`, `handlers` and `next` are basic blocks, `value` is the
// phi at the start of `block` and `filters` are the filter functions of the handlers.
struct LandingPadDispatch final
{
    void* block = nullptr;
    void* value = nullptr;
    bool cleanup = false;
    std::vector<void*> handlers;
    std::vector<void*> filters;
    void* next = nullptr;
};
}
