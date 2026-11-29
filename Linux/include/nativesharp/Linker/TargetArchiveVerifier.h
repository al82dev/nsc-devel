#pragma once

#include <cstddef>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace nativesharp::linker
{
// EN: Members and global symbols of a static library archive of the default target.
// ES: Miembros y simbolos globales de un archivo de biblioteca estatica del destino por defecto.
struct TargetArchiveInfo final
{
    std::size_t memberCount = 0;
    std::vector<std::string> symbolNames;
};

// EN: Verifies a static library archive of the default target. The platform box the build selects defines it
//     (src/Platform/<Box>/Linker/TargetArchiveVerifier.cpp) over the verifier of its archive format.
// ES: Verifica un archivo de biblioteca estatica del destino por defecto. Lo define la caja de plataforma que
//     elige el build (src/Platform/<Caja>/Linker/TargetArchiveVerifier.cpp) sobre el verificador de su formato.
class TargetArchiveVerifier final
{
public:
    bool verify(const std::filesystem::path& path);
    const TargetArchiveInfo& info() const noexcept;
    const std::string& error() const noexcept;
    // EN: Name of the archive format, as written in diagnostics ("COFF").
    // ES: Nombre del formato del archivo, como se escribe en los diagnosticos ("COFF").
    std::string_view formatName() const noexcept;

private:
    TargetArchiveInfo info_;
    std::string error_;
};
}
