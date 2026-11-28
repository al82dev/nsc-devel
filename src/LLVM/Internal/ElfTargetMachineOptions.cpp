#include "ElfTargetMachineOptions.h"

#include "llvm/Target/TargetMachine.h"

namespace nativesharp::llvm_backend
{
void ElfTargetMachineOptions::apply(void* targetMachine) noexcept
{
    llvm::TargetMachine* machine = static_cast<llvm::TargetMachine*>(targetMachine);
    machine->Options.UseInitArray = true;
}
}
