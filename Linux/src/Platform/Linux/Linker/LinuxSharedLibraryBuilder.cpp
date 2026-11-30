#include "nativesharp/Platform/Linux/Linker/LinuxSharedLibraryBuilder.h"

#include "nativesharp/LLVM/LlvmCodeGenFileType.h"
#include "nativesharp/LLVM/LlvmModule.h"
#include "nativesharp/LLVM/LlvmTargetMachine.h"
#include "nativesharp/Platform/Linux/Linker/ElfExecutableLinker.h"
#include "nativesharp/Platform/Linux/Linker/ElfExecutableVerifier.h"
#include "nativesharp/Platform/Linux/Linker/LinuxToolchain.h"
#include "nativesharp/Platform/Linux/Runtime/LinuxRuntimeBuilder.h"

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

const ElfExecutableInfo& LinuxSharedLibraryBuilder::info() const noexcept
{
    return info_;
}

bool LinuxSharedLibraryBuilder::emitRuntimeObject(
    const std::filesystem::path& objectPath,
    llvm_backend::LlvmOptimizationLevel optimizationLevel,
    std::string& error) const
{
    runtime::LinuxRuntimeBuilder runtimeBuilder;
    std::string runtimeError;
    std::unique_ptr<llvm_backend::LlvmModule> runtimeModule = runtimeBuilder.buildSupport(runtimeError);
    if (runtimeModule == nullptr)
    {
        error = runtimeError;
        return false;
    }
    std::string targetError;
    std::unique_ptr<llvm_backend::LlvmTargetMachine> targetMachine =
        llvm_backend::LlvmTargetMachine::createDefaultX64(optimizationLevel, targetError);
    if (targetMachine == nullptr)
    {
        error = "target machine creation failed for the linux-x64 runtime: " + targetError;
        return false;
    }
    std::string emitError;
    if (!targetMachine->emit(*runtimeModule, objectPath, llvm_backend::LlvmCodeGenFileType::Object, emitError))
    {
        error = "linux-x64 runtime object emission failed: " + emitError;
        return false;
    }
    return true;
}

bool LinuxSharedLibraryBuilder::writeVersionScript(const std::filesystem::path& path, std::string& error) const
{
    std::ofstream script(path, std::ios::binary);
    if (!script)
    {
        error = "cannot write the version script '" + path.string() + "'";
        return false;
    }
    script << "{\n  global:\n";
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
    error.clear();
    info_ = {};
    if (outputPath.empty())
    {
        error = "linux-x64 shared library output path is empty";
        return false;
    }
    if (exports_.empty())
    {
        error = "a shared library needs at least one `export extern C` function in its root project";
        return false;
    }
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
    const std::filesystem::path runtimeObject = temporary->path() / "nativesharp-runtime.o";
    if (!emitRuntimeObject(runtimeObject, optimizationLevel, error))
    {
        return false;
    }
    const std::filesystem::path versionScript = temporary->path() / "exports.map";
    if (!writeVersionScript(versionScript, error))
    {
        return false;
    }
    std::vector<std::filesystem::path> objects(programObjects.begin(), programObjects.end());
    objects.push_back(runtimeObject);
    const std::string soname = outputPath.filename().string();
    const std::vector<std::string> arguments =
        toolchain.sharedLibraryArguments(outputPath, soname, versionScript, objects, linkLibraries_);
    ElfExecutableLinker linker;
    if (!linker.link(arguments, error))
    {
        std::error_code removeError;
        std::filesystem::remove(outputPath, removeError);
        return false;
    }
    ElfExecutableVerifier verifier;
    if (!verifier.verify(outputPath, ElfImageKind::SharedLibrary))
    {
        error = "linux-x64 shared library verification failed: " + verifier.error();
        std::error_code removeError;
        std::filesystem::remove(outputPath, removeError);
        return false;
    }
    info_ = verifier.info();
    return true;
}
}
