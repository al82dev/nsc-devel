// EN: Windows box. Static libraries of the default target are COFF archives.
// ES: Caja Windows. Las bibliotecas estaticas del destino por defecto son archivos COFF.
#include "nativesharp/Linker/TargetArchiveVerifier.h"

#include "nativesharp/Linker/CoffArchiveVerifier.h"

namespace nativesharp::linker
{
bool TargetArchiveVerifier::verify(const std::filesystem::path& path)
{
    CoffArchiveVerifier verifier;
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
    return "COFF";
}
}
