// EN: Windows box. Archives are written by the configured librarian (NSLink or lld-link).
// ES: Caja Windows. Los archivos los escribe el bibliotecario configurado (NSLink o lld-link).
#include "nativesharp/Linker/TargetArchiveWriter.h"

#include "nativesharp/Linker/LldLinker.h"

#include <memory>

namespace nativesharp::linker
{
bool TargetArchiveWriter::write(
    const std::vector<std::filesystem::path>& objects,
    const std::filesystem::path& outputPath,
    std::string& error)
{
    std::unique_ptr<LldLinker> librarian = LldLinker::discover(error);
    return librarian != nullptr && librarian->createStaticLibrary(objects, outputPath, error);
}
}
