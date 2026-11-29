// EN: Linux box. Static libraries of the default target are GNU archives of ELF objects.
// ES: Caja Linux. Las bibliotecas estaticas del destino por defecto son archivos GNU de objetos ELF.
#include "nativesharp/Linker/TargetArchiveVerifier.h"

#include "nativesharp/Platform/Linux/Linker/ElfArchiveVerifier.h"

namespace nativesharp::linker
{
bool TargetArchiveVerifier::verify(const std::filesystem::path& path)
{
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
