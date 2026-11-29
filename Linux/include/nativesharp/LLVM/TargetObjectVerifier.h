#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

namespace nativesharp::llvm_backend
{
// EN: Verifies an object file emitted for the default target. The platform box the build selects defines it
//     (src/Platform/<Box>/LLVM/TargetObjectVerifier.cpp) over the verifier of its object format.
// ES: Verifica un archivo objeto emitido para el destino por defecto. Lo define la caja de plataforma que elige
//     el build (src/Platform/<Caja>/LLVM/TargetObjectVerifier.cpp) sobre el verificador de su formato.
class TargetObjectVerifier final
{
public:
    bool verify(const std::filesystem::path& path);
    const std::string& error() const noexcept;
    // EN: Name of the object format, as written in diagnostics ("COFF").
    // ES: Nombre del formato de objeto, como se escribe en los diagnosticos ("COFF").
    std::string_view formatName() const noexcept;
    // EN: Name of the machine of the target, as written in diagnostics ("AMD64 (0x8664)").
    // ES: Nombre de la maquina del destino, como se escribe en los diagnosticos ("AMD64 (0x8664)").
    std::string_view machineName() const noexcept;
    // EN: Machine number of the object header (0x8664 for COFF AMD64).
    // ES: Numero de maquina del encabezado del objeto (0x8664 para COFF AMD64).
    std::uint32_t machine() const noexcept;
    std::uint32_t sectionCount() const noexcept;

private:
    std::uint32_t machine_ = 0;
    std::uint32_t sectionCount_ = 0;
    std::string error_;
};
}
