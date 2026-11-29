#pragma once

#include <string>

namespace nativesharp::llvm_backend
{
// Rewrites the Windows funclet exception handling of a module (catchswitch, catchpad, cleanuppad and the
// __C_specific_handler personality) into Itanium landing pads for an ELF target, where LLVM has no funclets.
//
// - Every invoke that unwinds to a funclet pad gets a landing pad of its own. Its clauses are the catch
//   filters of every catchswitch the exception can reach in the function, in the order they are tested, and
//   `cleanup` when a cleanup funclet lies on the way. The filter functions are the clause type information,
//   so the personality of the Linux runtime evaluates them in the search phase, as SEH evaluates them.
// - A catchswitch becomes a dispatch on the selector (llvm.eh.typeid.for of each filter); its handlers end the
//   unwinder's exception (__nsrt_end_catch) and continue at the catchret target.
// - cleanupret continues at the next pad of the function or resumes unwinding in the caller.
// - Funclet operand bundles are dropped and the personality becomes __nsrt_personality_v0.
// - Calls to the Win64 RaiseException (panics) call __nsrt_raise_exception of the Linux runtime instead.
//
// Functions without the funclet personality are not changed. The module is verified afterwards.
class ElfExceptionLowering final
{
public:
    // `module` is an LLVMModuleRef.
    static bool apply(void* module, std::string& error);
};
}
