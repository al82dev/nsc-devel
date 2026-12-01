#include "nativesharp/Platform/Linux/Linker/LinuxRuntimeLibrary.h"

#include "nativesharp/LLVM/LlvmCodeGenFileType.h"
#include "nativesharp/LLVM/LlvmModule.h"
#include "nativesharp/LLVM/LlvmOptimizationLevel.h"
#include "nativesharp/LLVM/LlvmTargetMachine.h"
#include "nativesharp/Platform/Linux/Linker/ElfExecutableLinker.h"
#include "nativesharp/Platform/Linux/Linker/ElfExecutableVerifier.h"
#include "nativesharp/Platform/Linux/Linker/LinuxToolchain.h"
#include "nativesharp/Platform/Linux/Runtime/LinuxRuntimeBuilder.h"

#include "../../../Linker/Internal/ScopedTemporaryDirectory.h"

#include <fstream>
#include <iterator>
#include <memory>
#include <system_error>
#include <vector>

namespace nativesharp::linker
{
namespace
{
constexpr const char* kRuntimeSoname = "libnativesharp.so.1";

bool readBytes(const std::filesystem::path& path, std::vector<char>& bytes)
{
    std::ifstream stream(path, std::ios::binary);
    if (!stream)
    {
        return false;
    }
    bytes.assign(std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>());
    return true;
}

bool sameContents(const std::filesystem::path& left, const std::filesystem::path& right)
{
    std::vector<char> leftBytes;
    std::vector<char> rightBytes;
    if (!readBytes(left, leftBytes))
    {
        return false;
    }
    if (!readBytes(right, rightBytes))
    {
        return false;
    }
    return leftBytes == rightBytes;
}

bool emitRuntimeObject(const std::filesystem::path& objectPath, std::string& error)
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
        llvm_backend::LlvmTargetMachine::createDefaultX64(llvm_backend::LlvmOptimizationLevel::O2, targetError);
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
}

const char* LinuxRuntimeLibrary::soname() noexcept
{
    return kRuntimeSoname;
}

bool LinuxRuntimeLibrary::publish(
    const std::filesystem::path& directory,
    std::filesystem::path& library,
    std::string& error)
{
    error.clear();
    library = directory / kRuntimeSoname;
    LinuxToolchain toolchain;
    if (!toolchain.locate(LinuxLinkMode::Dynamic, error))
    {
        return false;
    }
    std::unique_ptr<ScopedTemporaryDirectory> temporary =
        ScopedTemporaryDirectory::create("nativesharp-runtime-", "linux-x64 runtime library", {}, error);
    if (temporary == nullptr)
    {
        return false;
    }
    const std::filesystem::path object = temporary->path() / "nativesharp-runtime.o";
    if (!emitRuntimeObject(object, error))
    {
        return false;
    }
    const std::filesystem::path built = temporary->path() / kRuntimeSoname;
    const std::vector<std::filesystem::path> objects = {object};
    const std::vector<std::filesystem::path> libraries;
    const std::vector<std::string> arguments =
        toolchain.sharedLibraryArguments(built, kRuntimeSoname, std::filesystem::path(), objects, libraries);
    ElfExecutableLinker linker;
    if (!linker.link(arguments, error))
    {
        return false;
    }
    ElfExecutableVerifier verifier;
    if (!verifier.verify(built, ElfImageKind::SharedLibrary))
    {
        error = "linux-x64 runtime library verification failed: " + verifier.error();
        return false;
    }
    std::error_code filesystemError;
    if (std::filesystem::exists(library, filesystemError))
    {
        if (sameContents(built, library))
        {
            return true;
        }
    }
    std::filesystem::create_directories(directory, filesystemError);
    const std::filesystem::path staged = directory / (std::string(kRuntimeSoname) + ".tmp");
    std::filesystem::copy_file(built, staged, std::filesystem::copy_options::overwrite_existing, filesystemError);
    if (filesystemError)
    {
        error = "cannot write the runtime library '" + staged.string() + "': " + filesystemError.message();
        return false;
    }
    std::filesystem::rename(staged, library, filesystemError);
    if (filesystemError)
    {
        error = "cannot publish the runtime library '" + library.string() + "': " + filesystemError.message();
        return false;
    }
    return true;
}
}
