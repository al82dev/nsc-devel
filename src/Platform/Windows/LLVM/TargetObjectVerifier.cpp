// EN: Windows box. Objects of the default target are COFF objects for AMD64.
// ES: Caja Windows. Los objetos del destino por defecto son objetos COFF para AMD64.
#include "nativesharp/LLVM/TargetObjectVerifier.h"

#include "nativesharp/LLVM/CoffObjectVerifier.h"

namespace nativesharp::llvm_backend
{
bool TargetObjectVerifier::verify(const std::filesystem::path& path)
{
    CoffObjectVerifier verifier;
    const bool verified = verifier.verify(path);
    machine_ = verifier.info().machine;
    sectionCount_ = verifier.info().sectionCount;
    error_ = verifier.error();
    return verified;
}

const std::string& TargetObjectVerifier::error() const noexcept
{
    return error_;
}

std::string_view TargetObjectVerifier::formatName() const noexcept
{
    return "COFF";
}

std::string_view TargetObjectVerifier::machineName() const noexcept
{
    return "AMD64 (0x8664)";
}

std::uint32_t TargetObjectVerifier::machine() const noexcept
{
    return machine_;
}

std::uint32_t TargetObjectVerifier::sectionCount() const noexcept
{
    return sectionCount_;
}
}
