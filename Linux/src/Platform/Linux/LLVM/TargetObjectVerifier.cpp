// EN: Linux box. Objects of the default target are ELF objects for x86-64.
// ES: Caja Linux. Los objetos del destino por defecto son objetos ELF para x86-64.
#include "nativesharp/LLVM/TargetObjectVerifier.h"

#include "nativesharp/Platform/Linux/LLVM/ElfObjectVerifier.h"

namespace nativesharp::llvm_backend
{
bool TargetObjectVerifier::verify(const std::filesystem::path& path)
{
    ElfObjectVerifier verifier;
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
    return "ELF";
}

std::string_view TargetObjectVerifier::machineName() const noexcept
{
    return "x86-64 (62)";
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
