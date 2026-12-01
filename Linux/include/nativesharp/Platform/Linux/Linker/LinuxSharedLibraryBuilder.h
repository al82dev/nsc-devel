#pragma once

#include "nativesharp/LLVM/LlvmOptimizationLevel.h"
#include "nativesharp/Platform/Linux/Linker/ElfExecutableInfo.h"

#include <filesystem>
#include <span>
#include <string>
#include <vector>

namespace nativesharp::linker
{
// Builds a linux-x64 NativeSharp shared library from position-independent program objects. The library needs the
// runtime library (LinuxRuntimeLibrary, one per process), published next to it. A version script exports only the
// given symbols (the public NativeSharp surface and the `export extern C` functions). For an output named
// lib<name>.so and version M.m.p, the file is lib<name>.so.M.m.p, its soname lib<name>.so.M, and lib<name>.so.M and
// lib<name>.so are symbolic links to it.
class LinuxSharedLibraryBuilder final
{
public:
    void setLinkLibraries(std::vector<std::filesystem::path> libraries);
    void setExports(std::vector<std::string> symbols);
    // major.minor.patch
    void setVersion(std::string version);

    bool buildObjects(
        std::span<const std::filesystem::path> programObjects,
        const std::filesystem::path& outputPath,
        llvm_backend::LlvmOptimizationLevel optimizationLevel,
        std::string& error);

    const ElfExecutableInfo& info() const noexcept;

private:
    bool writeVersionScript(const std::filesystem::path& path, std::string& error) const;

    std::vector<std::filesystem::path> linkLibraries_;
    std::vector<std::string> exports_;
    std::string version_ = "1.0.0";
    ElfExecutableInfo info_;
};
}
