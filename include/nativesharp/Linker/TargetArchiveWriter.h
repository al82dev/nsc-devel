#pragma once

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace nativesharp::linker
{
// EN: Writes a static library archive of the default target from object files. The platform box the build
//     selects defines it (src/Platform/<Box>/Linker/TargetArchiveWriter.cpp).
// ES: Escribe un archivo de biblioteca estatica del destino por defecto a partir de archivos objeto. Lo define
//     la caja de plataforma que elige el build (src/Platform/<Caja>/Linker/TargetArchiveWriter.cpp).
class TargetArchiveWriter final
{
public:
    static bool write(
        const std::vector<std::filesystem::path>& objects,
        const std::filesystem::path& outputPath,
        std::string& error);
};
}
