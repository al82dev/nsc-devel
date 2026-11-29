#pragma once

#include "nativesharp/Platform/Linux/Linker/ElfArchiveInfo.h"

#include <filesystem>
#include <span>
#include <string>

namespace nativesharp::linker
{
// Builds the static library of a linux-x64 NativeSharp library: a GNU archive with a symbol table whose
// members are the ELF objects of the program. The runtime is not part of the archive; the executable that
// links the library adds it once (LinuxExecutableBuilder).
class LinuxLibraryBuilder final
{
public:
    bool buildStaticObjects(
        std::span<const std::filesystem::path> programObjects,
        const std::filesystem::path& outputPath,
        std::string& error);

    const ElfArchiveInfo& archiveInfo() const noexcept;

private:
    ElfArchiveInfo archiveInfo_;
};
}
