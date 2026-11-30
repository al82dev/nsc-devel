#pragma once

#include "nativesharp/Platform/Linux/Linker/ElfExecutableInfo.h"
#include "nativesharp/Platform/Linux/Linker/ElfImageKind.h"

#include <filesystem>
#include <string>

namespace nativesharp::linker
{
// Checks that a file is a 64-bit little-endian x86-64 ELF file of the expected kind:
// - a static executable (ET_EXEC) has no interpreter (PT_INTERP) and no dynamic section (PT_DYNAMIC);
// - a dynamic executable is position independent (ET_DYN), names the program interpreter of the system and needs
//   the C library of the system (DT_NEEDED);
// - a shared library is ET_DYN without an interpreter, with a dynamic section and a DT_SONAME.
class ElfExecutableVerifier final
{
public:
    bool verify(const std::filesystem::path& path, ElfImageKind kind);
    const ElfExecutableInfo& info() const noexcept;
    const std::string& error() const noexcept;

private:
    ElfExecutableInfo info_;
    std::string error_;
};
}
