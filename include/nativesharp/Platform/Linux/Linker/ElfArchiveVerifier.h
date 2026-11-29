#pragma once

#include "nativesharp/Platform/Linux/Linker/ElfArchiveInfo.h"

#include <filesystem>
#include <string>

namespace nativesharp::linker
{
// Checks that a file is a GNU archive (`!<arch>`) with a symbol table whose object members are 64-bit
// little-endian x86-64 ELF relocatable objects, and reads the names of its symbol table.
class ElfArchiveVerifier final
{
public:
    bool verify(const std::filesystem::path& path);
    const ElfArchiveInfo& info() const noexcept;
    const std::string& error() const noexcept;

private:
    ElfArchiveInfo info_;
    std::string error_;
};
}
