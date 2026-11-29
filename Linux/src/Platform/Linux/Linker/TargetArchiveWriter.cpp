// EN: Linux box. Archives are GNU archives written by LLVM inside nsc.
// ES: Caja Linux. Los archivos son archivos GNU escritos por LLVM dentro de nsc.
#include "nativesharp/Linker/TargetArchiveWriter.h"

#include "Internal/ElfArchiveWriter.h"

namespace nativesharp::linker
{
bool TargetArchiveWriter::write(
    const std::vector<std::filesystem::path>& objects,
    const std::filesystem::path& outputPath,
    std::string& error)
{
    return ElfArchiveWriter::write(objects, outputPath, error);
}
}
