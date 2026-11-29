// EN: Windows box. Code generation keeps the funclet exception model and CodeView debug information.
// ES: Caja Windows. La generacion de codigo conserva el modelo de excepciones con funclets y la informacion de
//     depuracion CodeView.
#include "../../../LLVM/Internal/TargetCodeGeneration.h"

#include "../../../LLVM/Internal/WinEhCatchSwitchPhiLegalization.h"
#include "Internal/CodeViewProcedureRanges.h"

namespace nativesharp::llvm_backend
{
void TargetCodeGeneration::configureMachine(void* machine) noexcept
{
    (void)machine;
}

bool TargetCodeGeneration::prepareModule(void* module, std::string& error)
{
    (void)module;
    (void)error;
    return true;
}

bool TargetCodeGeneration::prepareEmission(void* module, std::string& error)
{
    (void)error;
    // EN: Last IR step before code generation: LLVM's WinEHPrepare loses the value of a catchswitch phi that
    //     reaches a cleanup funclet through a catch body (see WinEhCatchSwitchPhiLegalization.h).
    // ES: Ultimo paso sobre el IR antes de generar codigo: WinEHPrepare de LLVM pierde el valor de una phi de
    //     catchswitch que llega a un funclet de limpieza por el cuerpo de un catch (ver
    //     WinEhCatchSwitchPhiLegalization.h).
    legalizeWinEhCatchSwitchPhiUses(module);
    return true;
}

bool TargetCodeGeneration::finishObject(const std::filesystem::path& object, std::string& error)
{
    // EN: LLVM leaves DbgStart and DbgEnd at 0 in CodeView procedures; they are written here.
    // ES: LLVM deja DbgStart y DbgEnd en 0 en los procedimientos CodeView; se escriben aqui.
    std::string rangesError;
    if (CodeViewProcedureRanges::apply(object, rangesError)) return true;
    error = "cannot write CodeView procedure ranges: " + rangesError;
    return false;
}
}
