#pragma once

#include "LandingPadCall.h"
#include "LandingPadDispatch.h"

#include <string>
#include <vector>

namespace nativesharp::llvm_backend
{
// Completes the exception handling of a module whose lowering placed its exception dispatches (Itanium
// unwinding, personality __nsrt_personality_v0 of the runtime):
//
// - A catch dispatch gets its selector tests: the selector is compared with llvm.eh.typeid.for of each handler
//   filter, in order; no match continues at the next dispatch or resumes unwinding in the caller.
// - Every invoke that unwinds to a dispatch gets a landing pad of its own. Its clauses are the handler filters
//   of every dispatch the exception reaches from there, in the order they are tested, and it is a cleanup when
//   one of those dispatches is a cleanup. The filters are the type information of the clauses: the personality
//   calls them in the search phase.
// - A call into C code made inside a protected region becomes an invoke that unwinds to its dispatch, so an
//   exception thrown by foreign code runs the cleanups and finally blocks of NativeSharp frames.
// - Every function with a dispatch gets the runtime personality.
class LandingPadCompletion final
{
public:
    // `module` is an LLVMModuleRef; `personality` the personality function of the module.
    static bool apply(
        void* module,
        void* personality,
        const std::vector<LandingPadDispatch>& dispatches,
        const std::vector<LandingPadCall>& calls,
        std::string& error);
};
}
