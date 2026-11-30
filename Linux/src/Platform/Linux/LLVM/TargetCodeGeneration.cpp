// EN: Linux box. The lowering emits Itanium landing pads itself, so modules need no target preparation; the target
//     machine gets the options of ELF objects.
// ES: Caja Linux. El lowering emite por si mismo landing pads de Itanium, asi que los modulos no necesitan
//     preparacion del destino; la maquina destino recibe las opciones de los objetos ELF.
#include "../../../LLVM/Internal/TargetCodeGeneration.h"

#include "Internal/ElfTargetMachineOptions.h"

namespace nativesharp::llvm_backend
{
void TargetCodeGeneration::configureMachine(void* machine) noexcept
{
    ElfTargetMachineOptions::apply(machine);
}

bool TargetCodeGeneration::prepareModule(void* module, std::string& error)
{
    (void)module;
    error.clear();
    return true;
}

bool TargetCodeGeneration::prepareEmission(void* module, std::string& error)
{
    (void)module;
    error.clear();
    return true;
}

bool TargetCodeGeneration::finishObject(const std::filesystem::path& object, std::string& error)
{
    (void)object;
    (void)error;
    return true;
}
}
