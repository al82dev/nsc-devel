#pragma once

#include <filesystem>
#include <span>
#include <string>

namespace nativesharp::linker
{
// Writes a deterministic GNU archive with a symbol table from object files, through LLVM's archive writer.
class ElfArchiveWriter final
{
public:
    static bool write(
        std::span<const std::filesystem::path> members,
        const std::filesystem::path& outputPath,
        std::string& error);
};
}
