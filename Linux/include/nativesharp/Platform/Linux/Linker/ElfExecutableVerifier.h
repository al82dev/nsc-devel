#pragma once

#include "nativesharp/Platform/Linux/Linker/ElfExecutableInfo.h"

#include <filesystem>
#include <string>

namespace nativesharp::linker
{
// Checks that a file is a 64-bit little-endian x86-64 ELF executable (ET_EXEC) linked statically: its
// program headers hold no interpreter (PT_INTERP) and no dynamic section (PT_DYNAMIC).
class ElfExecutableVerifier final
{
public:
    bool verify(const std::filesystem::path& path);
    const ElfExecutableInfo& info() const noexcept;
    const std::string& error() const noexcept;

private:
    ElfExecutableInfo info_;
    std::string error_;
};
}
