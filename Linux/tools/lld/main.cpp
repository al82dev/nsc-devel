// Static ELF linker built from the LLD libraries of the configured LLVM toolchain. It links the Linux compiler
// itself, so the build does not depend on a shared ld.lld of the toolchain.

#include "lld/Common/Driver.h"
#include "llvm/ADT/ArrayRef.h"
#include "llvm/Support/InitLLVM.h"
#include "llvm/Support/raw_ostream.h"

#include <vector>

LLD_HAS_DRIVER(elf)

int main(int argc, const char** argv)
{
    llvm::InitLLVM initialization(argc, argv);
    std::vector<const char*> arguments(argv, argv + argc);
    // LLD selects its flavor from the program name; this tool is the ELF linker whatever its file is called.
    arguments[0] = "ld.lld";
    const lld::DriverDef drivers[] = {{lld::Gnu, &lld::elf::link}};
    const lld::Result result = lld::lldMain(arguments, llvm::outs(), llvm::errs(), drivers);
    return result.retCode;
}
