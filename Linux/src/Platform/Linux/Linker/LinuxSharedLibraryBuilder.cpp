#include "nativesharp/Platform/Linux/Linker/LinuxSharedLibraryBuilder.h"

#include "nativesharp/Platform/Linux/Linker/ElfExecutableLinker.h"
#include "nativesharp/Platform/Linux/Linker/ElfExecutableVerifier.h"
#include "nativesharp/Platform/Linux/Linker/LinuxRuntimeLibrary.h"
#include "nativesharp/Platform/Linux/Linker/LinuxToolchain.h"

#include "../../../Linker/Internal/ScopedTemporaryDirectory.h"

#include <cstdlib>
#include <fstream>
#include <memory>
#include <system_error>
#include <utility>

namespace nativesharp::linker
{
namespace
{
std::string keepLinkTemporariesRoot()
{
    const char* value = std::getenv("NSC_KEEP_LINK_TEMPS");
    if (value == nullptr)
    {
        return {};
    }
    return value;
}
}

void LinuxSharedLibraryBuilder::setLinkLibraries(std::vector<std::filesystem::path> libraries)
{
    linkLibraries_ = std::move(libraries);
}

void LinuxSharedLibraryBuilder::setExports(std::vector<std::string> symbols)
{
    exports_ = std::move(symbols);
}

void LinuxSharedLibraryBuilder::setVersion(std::string version)
{
    version_ = std::move(version);
}

const ElfExecutableInfo& LinuxSharedLibraryBuilder::info() const noexcept
{
    return info_;
}

bool LinuxSharedLibraryBuilder::writeVersionScript(const std::filesystem::path& path, std::string& error) const
{
    std::ofstream script(path, std::ios::binary);
    if (!script)
    {
        error = "cannot write the version script '" + path.string() + "'";
        return false;
    }
    script << "{\n";
    if (!exports_.empty())
    {
        script << "  global:\n";
    }
    for (const std::string& symbol : exports_)
    {
        script << "    " << symbol << ";\n";
    }
    script << "  local:\n    *;\n};\n";
    script.close();
    if (!script)
    {
        error = "cannot write the version script '" + path.string() + "'";
        return false;
    }
    return true;
}

bool LinuxSharedLibraryBuilder::buildObjects(
    std::span<const std::filesystem::path> programObjects,
    const std::filesystem::path& outputPath,
    llvm_backend::LlvmOptimizationLevel optimizationLevel,
    std::string& error)
{
    (void)optimizationLevel;
    error.clear();
    info_ = {};
    if (outputPath.empty())
    {
        error = "linux-x64 shared library output path is empty";
        return false;
    }
    // A library whose public surface is only metadata (enums, generic types, interfaces, generic methods) exports no
    // symbol; it is still a library that NativeSharp projects reference through its metadata.
    LinuxToolchain toolchain;
    if (!toolchain.locate(LinuxLinkMode::Dynamic, error))
    {
        return false;
    }
    std::unique_ptr<ScopedTemporaryDirectory> temporary = ScopedTemporaryDirectory::create(
        "nativesharp-linux-link-", "linux-x64 link", keepLinkTemporariesRoot(), error);
    if (temporary == nullptr)
    {
        return false;
    }
    const std::filesystem::path directory = std::filesystem::absolute(outputPath).parent_path();
    std::filesystem::path runtimeLibrary;
    if (!LinuxRuntimeLibrary::publish(directory, runtimeLibrary, error))
    {
        return false;
    }
    const std::filesystem::path versionScript = temporary->path() / "exports.map";
    if (!writeVersionScript(versionScript, error))
    {
        return false;
    }
    // lib<name>.so -> soname lib<name>.so.M and file lib<name>.so.M.m.p; any other name is its own soname.
    const std::string name = outputPath.filename().string();
    std::string soname = name;
    std::filesystem::path file = directory / name;
    const bool linkName = name.size() > 3 && name.ends_with(".so");
    if (linkName)
    {
        const std::string major = version_.substr(0, version_.find('.'));
        soname = name + "." + major;
        file = directory / (name + "." + version_);
    }
    std::vector<std::filesystem::path> objects(programObjects.begin(), programObjects.end());
    std::vector<std::filesystem::path> libraries = linkLibraries_;
    libraries.push_back(runtimeLibrary);
    const std::vector<std::string> arguments =
        toolchain.sharedLibraryArguments(file, soname, versionScript, objects, libraries);
    ElfExecutableLinker linker;
    if (!linker.link(arguments, error))
    {
        std::error_code removeError;
        std::filesystem::remove(file, removeError);
        return false;
    }
    ElfExecutableVerifier verifier;
    if (!verifier.verify(file, ElfImageKind::SharedLibrary))
    {
        error = "linux-x64 shared library verification failed: " + verifier.error();
        std::error_code removeError;
        std::filesystem::remove(file, removeError);
        return false;
    }
    info_ = verifier.info();
    if (linkName)
    {
        const std::filesystem::path links[] = {directory / soname, directory / name};
        const std::filesystem::path targets[] = {file.filename(), std::filesystem::path(soname)};
        for (std::size_t index = 0; index < 2; ++index)
        {
            std::error_code linkError;
            std::filesystem::remove(links[index], linkError);
            linkError.clear();
            std::filesystem::create_symlink(targets[index], links[index], linkError);
            if (linkError)
            {
                error = "cannot create the link '" + links[index].string() + "': " + linkError.message();
                return false;
            }
        }
    }
    return true;
}
}
