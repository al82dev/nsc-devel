// EN: Linux box. A linkable library of the default target is a GNU archive of ELF objects or an ELF shared library;
//     its symbols are those of the archive index or the ones the shared library exports.
// ES: Caja Linux. Una biblioteca enlazable del destino por defecto es un archivo GNU de objetos ELF o una
//     biblioteca compartida ELF; sus simbolos son los del indice del archivo o los que exporta la biblioteca.
#include "nativesharp/Linker/TargetArchiveVerifier.h"

#include "nativesharp/Platform/Linux/Linker/ElfArchiveVerifier.h"
#include "nativesharp/Platform/Linux/Linker/ElfDynamicSymbols.h"

namespace nativesharp::linker
{
bool TargetArchiveVerifier::verify(const std::filesystem::path& path)
{
    if (ElfDynamicSymbols::isSharedLibrary(path))
    {
        ElfDynamicSymbols symbols;
        const bool read = symbols.read(path);
        info_.memberCount = 1;
        info_.symbolNames = symbols.definedSymbols();
        error_ = symbols.error();
        return read;
    }
    ElfArchiveVerifier verifier;
    const bool verified = verifier.verify(path);
    info_.memberCount = verifier.info().memberCount;
    info_.symbolNames = verifier.info().symbolNames;
    error_ = verifier.error();
    return verified;
}

const TargetArchiveInfo& TargetArchiveVerifier::info() const noexcept
{
    return info_;
}

const std::string& TargetArchiveVerifier::error() const noexcept
{
    return error_;
}

std::string_view TargetArchiveVerifier::formatName() const noexcept
{
    return "ELF";
}
}
