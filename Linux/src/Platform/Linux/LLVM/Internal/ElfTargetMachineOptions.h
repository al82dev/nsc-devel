#pragma once

namespace nativesharp::llvm_backend
{
// Options of an LLVM target machine that only ELF targets need. The LLVM C API has no setter for them, so
// they are set through the C++ API.
//
// Static constructors (llvm.global_ctors) are placed in .init_array, the section the startup code of the
// Linux C library runs. LLVM places them in .ctors unless told otherwise, and that section is never run.
class ElfTargetMachineOptions final
{
public:
    // targetMachine is an LLVMTargetMachineRef created for an ELF triple.
    static void apply(void* targetMachine) noexcept;
};
}
