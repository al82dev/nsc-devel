#pragma once

#include "nativesharp/LLVM/LlvmOptimizationLevel.h"
#include "nativesharp/Platform/Linux/Linker/ElfExecutableInfo.h"
#include "nativesharp/Platform/Linux/Linker/LinuxLinkMode.h"

#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace nativesharp::linker
{
// Builds a static linux-x64 executable from the program objects: the runtime module of
// LinuxRuntimeBuilder (support functions and entry for `mainSymbol`) is emitted as an ELF object at the
// program's optimization level and linked in the nsc process with the program objects, the NativeSharp
// libraries and the files of LinuxToolchain. The result is verified before it is reported.
class LinuxExecutableBuilder final
{
public:
    // The entry method receives the command-line arguments (string[]).
    void setMainArguments(bool enabled) noexcept;
    // Static libraries (ELF archives) linked after the program objects.
    void setLinkLibraries(std::vector<std::filesystem::path> libraries);
    void setLinkMode(LinuxLinkMode mode) noexcept;
    // The folder of the published executable, where a dynamic executable finds the runtime library ($ORIGIN).
    void setRuntimeLibraryDirectory(std::filesystem::path directory);
    // Records the identity of the link inputs beside the output (`<output>.nslinc`); a later build with the same
    // inputs keeps the verified executable instead of linking it again.
    void setIncrementalLink(bool enabled) noexcept;

    bool buildObjects(
        std::span<const std::filesystem::path> programObjects,
        const std::filesystem::path& outputPath,
        llvm_backend::LlvmOptimizationLevel optimizationLevel,
        std::string_view mainSymbol,
        std::string& error);

    const ElfExecutableInfo& info() const noexcept;
    // Warnings the linker reported for the last successful build.
    const std::string& linkerMessages() const noexcept;
    // The last build kept the executable of an earlier incremental link.
    bool reusedIncrementalLink() const noexcept;

private:
    bool emitRuntimeObject(
        const std::filesystem::path& objectPath,
        llvm_backend::LlvmOptimizationLevel optimizationLevel,
        std::string_view mainSymbol,
        std::string& error) const;

    std::vector<std::filesystem::path> linkLibraries_;
    ElfExecutableInfo info_;
    std::string linkerMessages_;
    bool mainArguments_ = false;
    LinuxLinkMode linkMode_ = LinuxLinkMode::Dynamic;
    std::filesystem::path runtimeLibraryDirectory_;
    bool incrementalLink_ = false;
    bool reusedIncrementalLink_ = false;
};
}
