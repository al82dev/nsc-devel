#include "nativesharp/Platform/Linux/Linker/LinuxExecutableBuilder.h"

#include "nativesharp/LLVM/LlvmCodeGenFileType.h"
#include "nativesharp/LLVM/LlvmModule.h"
#include "nativesharp/LLVM/LlvmTargetMachine.h"
#include "nativesharp/Platform/Linux/Linker/ElfExecutableLinker.h"
#include "nativesharp/Platform/Linux/Linker/ElfExecutableVerifier.h"
#include "nativesharp/Platform/Linux/Linker/LinuxRuntimeLibrary.h"
#include "nativesharp/Platform/Linux/Linker/LinuxToolchain.h"
#include "nativesharp/Platform/Linux/Runtime/LinuxRuntimeBuilder.h"

#include "../../../Linker/Internal/ScopedTemporaryDirectory.h"

#include <cstdlib>
#include <memory>
#include <system_error>
#include <utility>

namespace nativesharp::linker
{
namespace
{
// NSC_KEEP_LINK_TEMPS keeps the intermediate files of a link in that directory.
std::string keepLinkTemporariesRoot()
{
    const char* value = std::getenv("NSC_KEEP_LINK_TEMPS");
    if (value == nullptr)
    {
        return {};
    }
    return value;
}

// EN: A static executable links the static archive (lib<name>.a) next to each shared library it references, as the
//     system C compiler does with -static.
// ES: Un ejecutable estatico enlaza el archivo estatico (lib<nombre>.a) junto a cada biblioteca compartida que
//     referencia, como hace el compilador C del sistema con -static.
bool useStaticArchives(std::vector<std::filesystem::path>& libraries, std::string& error)
{
    for (std::filesystem::path& library : libraries)
    {
        const std::string name = library.filename().string();
        const std::size_t shared = name.find(".so");
        if (shared == std::string::npos)
        {
            continue;
        }
        const std::string rest = name.substr(shared + 3);
        if (!rest.empty())
        {
            if (rest.front() != '.')
            {
                continue;
            }
        }
        const std::filesystem::path archive = library.parent_path() / (name.substr(0, shared) + ".a");
        std::error_code archiveError;
        if (!std::filesystem::is_regular_file(archive, archiveError))
        {
            error = "a static executable needs the static archive '" + archive.string() + "' of the shared library '" +
                library.string() + "'";
            return false;
        }
        library = archive;
    }
    return true;
}
}

void LinuxExecutableBuilder::setMainArguments(bool enabled) noexcept
{
    mainArguments_ = enabled;
}

void LinuxExecutableBuilder::setLinkLibraries(std::vector<std::filesystem::path> libraries)
{
    linkLibraries_ = std::move(libraries);
}

void LinuxExecutableBuilder::setLinkMode(LinuxLinkMode mode) noexcept
{
    linkMode_ = mode;
}

void LinuxExecutableBuilder::setRuntimeLibraryDirectory(std::filesystem::path directory)
{
    runtimeLibraryDirectory_ = std::move(directory);
}

const ElfExecutableInfo& LinuxExecutableBuilder::info() const noexcept
{
    return info_;
}

const std::string& LinuxExecutableBuilder::linkerMessages() const noexcept
{
    return linkerMessages_;
}

bool LinuxExecutableBuilder::emitRuntimeObject(
    const std::filesystem::path& objectPath,
    llvm_backend::LlvmOptimizationLevel optimizationLevel,
    std::string_view mainSymbol,
    std::string& error) const
{
    runtime::LinuxRuntimeBuilder runtimeBuilder;
    runtimeBuilder.setMainArguments(mainArguments_);
    std::string runtimeError;
    // A static executable holds the whole runtime; a dynamic one holds only its entry and uses the runtime library.
    std::unique_ptr<llvm_backend::LlvmModule> runtimeModule;
    if (linkMode_ == LinuxLinkMode::Static)
    {
        runtimeModule = runtimeBuilder.build(mainSymbol, runtimeError);
    }
    else
    {
        runtimeModule = runtimeBuilder.buildEntry(mainSymbol, runtimeError);
    }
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

bool LinuxExecutableBuilder::buildObjects(
    std::span<const std::filesystem::path> programObjects,
    const std::filesystem::path& outputPath,
    llvm_backend::LlvmOptimizationLevel optimizationLevel,
    std::string_view mainSymbol,
    std::string& error)
{
    error.clear();
    info_ = {};
    linkerMessages_.clear();
    if (outputPath.empty())
    {
        error = "linux-x64 executable output path is empty";
        return false;
    }
    // The folder of the executable is the caller's: it is not created here (the Windows builder refuses it too).
    std::error_code folderError;
    const std::filesystem::path outputFolder = std::filesystem::absolute(outputPath).parent_path();
    if (!std::filesystem::is_directory(outputFolder, folderError))
    {
        error = "linux-x64 executable output folder does not exist: '" + outputFolder.string() + "'";
        return false;
    }
    LinuxToolchain toolchain;
    if (!toolchain.locate(linkMode_, error))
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
    if (!emitRuntimeObject(runtimeObject, optimizationLevel, mainSymbol, error))
    {
        return false;
    }
    std::vector<std::filesystem::path> objects(programObjects.begin(), programObjects.end());
    objects.push_back(runtimeObject);
    std::vector<std::filesystem::path> libraries = linkLibraries_;
    if (linkMode_ == LinuxLinkMode::Static)
    {
        if (!useStaticArchives(libraries, error))
        {
            return false;
        }
    }
    if (linkMode_ == LinuxLinkMode::Dynamic)
    {
        std::filesystem::path directory = runtimeLibraryDirectory_;
        if (directory.empty())
        {
            directory = outputPath.parent_path();
        }
        std::filesystem::path runtimeLibrary;
        if (!LinuxRuntimeLibrary::publish(directory, runtimeLibrary, error))
        {
            return false;
        }
        libraries.push_back(runtimeLibrary);
    }
    const std::vector<std::string> arguments = toolchain.linkArguments(linkMode_, outputPath, objects, libraries);
    ElfExecutableLinker linker;
    if (!linker.link(arguments, error))
    {
        std::error_code removeError;
        std::filesystem::remove(outputPath, removeError);
        return false;
    }
    ElfExecutableVerifier verifier;
    ElfImageKind kind = ElfImageKind::DynamicExecutable;
    if (linkMode_ == LinuxLinkMode::Static)
    {
        kind = ElfImageKind::StaticExecutable;
    }
    if (!verifier.verify(outputPath, kind))
    {
        error = "linux-x64 executable verification failed: " + verifier.error();
        std::error_code removeError;
        std::filesystem::remove(outputPath, removeError);
        return false;
    }
    info_ = verifier.info();
    linkerMessages_ = linker.messages();
    return true;
}
}
