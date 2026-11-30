#pragma once

#include "../LlvmCApi.h"

namespace nativesharp::llvm_backend
{
using namespace llvm_api;

// A cleanup region (a RAII local's scope-exit, a `using`, an owned-parameter destroy, or a
// `finally` body) can be reached by more than one exceptional unwind chain within the same
// method -- for example a local declared before two sibling try blocks is unwound both by
// "no catch in try #1 matched" and, independently, by "try #2 itself needs to unwind past
// it". Caching by ordinal makes emitExceptionalCleanupChain() lower each cleanup region once,
// as one cleanup dispatch reused by every chain that needs it, matching its real (unique,
// static) position in the source's scope nesting. This is correctness hygiene, not the fix of
// any known bug. `parentPad` (the dispatch of the enclosing handler region, or null at top
// level) is stored alongside the block because the same ordinal COULD be reached from two
// different handler regions (a cleanup call made from inside a handler's own body unwinds
// differently than the same ordinal reached from top-level code) -- the cache is only reused
// when the parent and `next` match, so a genuinely different context still falls back to
// lowering fresh rather than reusing an incompatible cleanup dispatch.
struct CachedCleanup final
{
    LLVMValueRef parentPad = nullptr;
    LLVMBasicBlockRef next = nullptr;
    LLVMBasicBlockRef block = nullptr;
};
}
