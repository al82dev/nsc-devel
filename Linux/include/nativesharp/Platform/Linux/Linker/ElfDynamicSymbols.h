#pragma once

#include <filesystem>
#include <string>
#include <vector>

namespace nativesharp::linker
{
// Reads an ELF shared library: whether the file is one, and the names of the symbols its dynamic symbol table
// defines (global or weak), which are the symbols the library exports. `read` accepts only a 64-bit
// little-endian x86-64 shared object (type DYN).
class ElfDynamicSymbols final
{
public:
    static bool isSharedLibrary(const std::filesystem::path& path);
    bool read(const std::filesystem::path& path);
    const std::vector<std::string>& definedSymbols() const noexcept;
    const std::string& error() const noexcept;

private:
    std::vector<std::string> definedSymbols_;
    std::string error_;
};
}
