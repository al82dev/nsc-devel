#pragma once

#include "nativesharp/Platform/Linux/Linker/LinuxLinkMode.h"

#include <filesystem>
#include <span>
#include <string>
#include <vector>

namespace nativesharp::linker
{
// The files of the system and of the compiler runtime that a linux-x64 link needs, and the LLD arguments of each
// product. A dynamic executable is a PIE started by Scrt1.o, crtbeginS.o and crtendS.o, linked against the C
// library of the system and its compiler support library; a static executable keeps the C library archives, the
// compiler runtime and the unwinder of the configured Clang. A shared library uses the dynamic set without the
// program start file.
class LinuxToolchain final
{
public:
    bool locate(LinuxLinkMode mode, std::string& error);

    std::vector<std::string> linkArguments(
        LinuxLinkMode mode,
        const std::filesystem::path& output,
        std::span<const std::filesystem::path> objects,
        std::span<const std::filesystem::path> libraries) const;

    // A shared library: position-independent objects linked with -shared, its soname, and a version script that
    // keeps every symbol local except the exported ones.
    std::vector<std::string> sharedLibraryArguments(
        const std::filesystem::path& output,
        const std::string& soname,
        const std::filesystem::path& versionScript,
        std::span<const std::filesystem::path> objects,
        std::span<const std::filesystem::path> libraries) const;

    std::vector<std::filesystem::path> inputFiles(LinuxLinkMode mode) const;

    // The program interpreter of dynamic executables.
    static const char* programInterpreter() noexcept;

private:
    void appendDynamicStart(std::vector<std::string>& arguments) const;
    void appendDynamicEnd(std::vector<std::string>& arguments) const;
    void appendStaticStart(std::vector<std::string>& arguments) const;
    void appendStaticEnd(std::vector<std::string>& arguments) const;

    std::filesystem::path libcDirectory_;
    std::filesystem::path compilerRtDirectory_;
    std::filesystem::path unwindDirectory_;
    std::filesystem::path gccDirectory_;
};
}
