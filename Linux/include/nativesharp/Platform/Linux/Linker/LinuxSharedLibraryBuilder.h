#pragma once

#include "nativesharp/LLVM/LlvmOptimizationLevel.h"
#include "nativesharp/Platform/Linux/Linker/ElfExecutableInfo.h"

#include <filesystem>
#include <span>
#include <string>
#include <vector>

namespace nativesharp::linker
{
// Builds a linux-x64 shared library (.so) from position-independent program objects: the runtime support module
// without a program entry is linked in, the soname is the file name of the output, and a version script exports
// only the given symbols (the `export extern C` functions); everything else, the runtime included, stays local.
class LinuxSharedLibraryBuilder final
{
public:
    void setLinkLibraries(std::vector<std::filesystem::path> libraries);
    void setExports(std::vector<std::string> symbols);

    bool buildObjects(
        std::span<const std::filesystem::path> programObjects,
        const std::filesystem::path& outputPath,
        llvm_backend::LlvmOptimizationLevel optimizationLevel,
        std::string& error);

    const ElfExecutableInfo& info() const noexcept;

private:
    bool emitRuntimeObject(
        const std::filesystem::path& objectPath,
        llvm_backend::LlvmOptimizationLevel optimizationLevel,
        std::string& error) const;
    bool writeVersionScript(const std::filesystem::path& path, std::string& error) const;

    std::vector<std::filesystem::path> linkLibraries_;
    std::vector<std::string> exports_;
    ElfExecutableInfo info_;
};
}
