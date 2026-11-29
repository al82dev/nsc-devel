#pragma once

#include <filesystem>
#include <string>

namespace nativesharp::llvm_backend
{
// EN: Steps of LLVM code generation that depend on the target. The platform box the build selects defines them
//     (src/Platform/<Box>/LLVM/TargetCodeGeneration.cpp). Module and machine are LLVM C API handles.
// ES: Pasos de la generacion de codigo LLVM que dependen del destino. Los define la caja de plataforma que elige
//     el build (src/Platform/<Caja>/LLVM/TargetCodeGeneration.cpp). Modulo y maquina son handles de la API C.
class TargetCodeGeneration final
{
public:
    // EN: Adjusts a target machine right after it is created.
    // ES: Ajusta una maquina destino justo despues de crearla.
    static void configureMachine(void* machine) noexcept;
    // EN: Last step of configuring a module for the target (triple and data layout already set).
    // ES: Ultimo paso de la configuracion de un modulo para el destino (triple y layout ya puestos).
    static bool prepareModule(void* module, std::string& error);
    // EN: Last IR step before a module is emitted.
    // ES: Ultimo paso sobre el IR antes de emitir un modulo.
    static bool prepareEmission(void* module, std::string& error);
    // EN: Runs on an object file just written by emission or ThinLTO, before the cache or the linker reads it.
    // ES: Se ejecuta sobre un archivo objeto recien escrito por la emision o ThinLTO, antes de que lo lea el
    //     cache o el enlazador.
    static bool finishObject(const std::filesystem::path& object, std::string& error);
};
}
