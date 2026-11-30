#include "ElfTargetMachineOptions.h"

#include "llvm/Support/CommandLine.h"
#include "llvm/Target/TargetMachine.h"

#include <mutex>

namespace nativesharp::llvm_backend
{
namespace
{
std::once_flag accelerationTablesOnce;

// DWARF 5 without the .debug_names index, as the system C and C++ compilers emit it by default on Linux (they add
// it only on request). The DWARF of every compilation unit stays complete; only the optional name index is left
// out.
void disableAccelerationTables()
{
    const char* arguments[] = {"nsc", "-accel-tables=Disable"};
    llvm::cl::ParseCommandLineOptions(2, arguments);
}
}

void ElfTargetMachineOptions::apply(void* targetMachine) noexcept
{
    std::call_once(accelerationTablesOnce, disableAccelerationTables);
    llvm::TargetMachine* machine = static_cast<llvm::TargetMachine*>(targetMachine);
    machine->Options.UseInitArray = true;
}
}
