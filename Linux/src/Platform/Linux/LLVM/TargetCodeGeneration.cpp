// EN: Linux box. The lowering emits Windows funclets; ELF objects get landing pads with an Itanium-style
//     personality instead, and the target machine gets the options of ELF objects.
// ES: Caja Linux. El lowering emite funclets de Windows; los objetos ELF reciben en su lugar landing pads con una
//     personalidad al estilo Itanium, y la maquina destino recibe las opciones de los objetos ELF.
#include "../../../LLVM/Internal/TargetCodeGeneration.h"

#include "../../../LLVM/Internal/WinEhCatchSwitchPhiLegalization.h"
#include "Internal/ElfExceptionLowering.h"
#include "Internal/ElfTargetMachineOptions.h"

namespace nativesharp::llvm_backend
{
void TargetCodeGeneration::configureMachine(void* machine) noexcept
{
    ElfTargetMachineOptions::apply(machine);
}

bool TargetCodeGeneration::prepareModule(void* module, std::string& error)
{
    // EN: Landing pads replace funclets before optimization and code generation. A module without funclets is
    //     left as it is, so preparing twice is harmless.
    // ES: Los landing pads reemplazan a los funclets antes de la optimizacion y la generacion de codigo. Un
    //     modulo sin funclets queda igual, asi que prepararlo dos veces no hace dano.
    return ElfExceptionLowering::apply(module, error);
}

bool TargetCodeGeneration::prepareEmission(void* module, std::string& error)
{
    legalizeWinEhCatchSwitchPhiUses(module);
    // EN: A module emitted without being configured (emitPrepared) still gets landing pads.
    // ES: Un modulo emitido sin configurar (emitPrepared) tambien recibe landing pads.
    return ElfExceptionLowering::apply(module, error);
}

bool TargetCodeGeneration::finishObject(const std::filesystem::path& object, std::string& error)
{
    (void)object;
    (void)error;
    return true;
}
}
