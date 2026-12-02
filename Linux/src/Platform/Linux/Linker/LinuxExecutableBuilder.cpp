#include "nativesharp/Platform/Linux/Linker/LinuxExecutableBuilder.h"

#include "nativesharp/Basic/Sha256.h"
#include "nativesharp/Basic/Version.h"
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
#include <fstream>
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

// EN: Appends the size and SHA-256 of a link input to the incremental link key, under `label`.
// ES: Agrega a la llave de enlace incremental el tamano y el SHA-256 de una entrada del enlace, con `label`.
bool appendFileIdentity(std::string_view label, const std::filesystem::path& path, std::string& material,
                        std::string& error)
{
    basic::Sha256Digest digest{};
    std::uintmax_t size = 0;
    if (!basic::sha256File(path, digest, size, error))
    {
        return false;
    }
    material += std::string(label) + ":" + std::to_string(size) + ":" + basic::sha256Hex(digest) + "\n";
    return true;
}

// EN: The files of the system toolchain (start files, C library, compiler runtime) are part of the key: the
//     arguments of a link without inputs name them, and each existing file adds its identity.
// ES: Los archivos de la cadena del sistema (archivos de inicio, biblioteca C, runtime del compilador) forman parte
//     de la llave: los argumentos de un enlace sin entradas los nombran y cada archivo existente agrega su identidad.
bool appendToolchainIdentity(const LinuxToolchain& toolchain, LinuxLinkMode mode, std::string& material,
                             std::string& error)
{
    const std::vector<std::string> arguments =
        toolchain.linkArguments(mode, std::filesystem::path("output"), {}, {});
    for (const std::string& argument : arguments)
    {
        material += "argument " + argument + "\n";
        std::string candidate = argument;
        const std::size_t equals = argument.find('=');
        if (equals != std::string::npos)
        {
            candidate = argument.substr(equals + 1);
        }
        std::error_code fileError;
        if (candidate.empty())
        {
            continue;
        }
        if (!std::filesystem::is_regular_file(candidate, fileError))
        {
            continue;
        }
        if (!appendFileIdentity("toolchain-file", candidate, material, error))
        {
            return false;
        }
    }
    return true;
}

// EN: The key of an incremental link: the compiler build (whose LLD links in process), the link options, the
//     toolchain files and the contents of every object and library. Paths of temporary files are left out.
// ES: La llave de un enlace incremental: la compilacion del compilador (cuyo LLD enlaza en el proceso), las opciones
//     del enlace, los archivos de la cadena y el contenido de cada objeto y biblioteca. Las rutas temporales no
//     entran.
std::string incrementalLinkKey(const LinuxToolchain& toolchain, LinuxLinkMode mode,
                               llvm_backend::LlvmOptimizationLevel optimizationLevel, std::string_view mainSymbol,
                               bool mainArguments, std::span<const std::filesystem::path> objects,
                               std::span<const std::filesystem::path> libraries, std::string& error)
{
    std::string material = "NativeSharp.LinuxIncrementalLink.v1\n";
    material += "compiler " + std::string(kCompilerBuildId) + "\n";
    material += std::to_string(static_cast<unsigned>(optimizationLevel)) + ":" +
        std::to_string(static_cast<unsigned>(mode)) + ":" + std::string(mainSymbol) + ":" +
        (mainArguments ? "arguments" : "no-arguments") + "\n";
    if (!appendToolchainIdentity(toolchain, mode, material, error))
    {
        return {};
    }
    for (std::size_t index = 0; index < objects.size(); ++index)
    {
        if (!appendFileIdentity("object-" + std::to_string(index), objects[index], material, error))
        {
            return {};
        }
    }
    for (const std::filesystem::path& library : libraries)
    {
        if (!appendFileIdentity("library " + library.filename().string(), library, material, error))
        {
            return {};
        }
    }
    const std::span<const std::uint8_t> bytes(reinterpret_cast<const std::uint8_t*>(material.data()),
                                              material.size());
    return basic::sha256Hex(basic::sha256(bytes));
}

std::filesystem::path incrementalStatePath(const std::filesystem::path& outputPath)
{
    std::filesystem::path state = outputPath;
    state += ".nslinc";
    return state;
}

std::string readIncrementalState(const std::filesystem::path& path)
{
    std::ifstream file(path, std::ios::binary);
    std::string value;
    if (file)
    {
        std::getline(file, value);
    }
    return value;
}

bool writeIncrementalState(const std::filesystem::path& path, std::string_view key, std::string& error)
{
    const std::filesystem::path temporary = path.string() + ".tmp";
    {
        std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
        if (!file)
        {
            error = "could not write incremental link state: " + temporary.string();
            return false;
        }
        file << key << '\n';
        if (!file)
        {
            error = "could not finish incremental link state: " + temporary.string();
            return false;
        }
    }
    std::error_code filesystemError;
    std::filesystem::rename(temporary, path, filesystemError);
    if (filesystemError)
    {
        error = "could not publish incremental link state: " + filesystemError.message();
        return false;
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

void LinuxExecutableBuilder::setIncrementalLink(bool enabled) noexcept
{
    incrementalLink_ = enabled;
}

bool LinuxExecutableBuilder::reusedIncrementalLink() const noexcept
{
    return reusedIncrementalLink_;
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
    reusedIncrementalLink_ = false;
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
    ElfImageKind kind = ElfImageKind::DynamicExecutable;
    if (linkMode_ == LinuxLinkMode::Static)
    {
        kind = ElfImageKind::StaticExecutable;
    }
    std::string incrementalKey;
    if (incrementalLink_)
    {
        incrementalKey = incrementalLinkKey(toolchain, linkMode_, optimizationLevel, mainSymbol, mainArguments_,
                                            objects, libraries, error);
        if (incrementalKey.empty())
        {
            return false;
        }
        // An executable of the same inputs that still verifies is kept; anything else is linked again.
        if (readIncrementalState(incrementalStatePath(outputPath)) == incrementalKey)
        {
            ElfExecutableVerifier previous;
            if (previous.verify(outputPath, kind))
            {
                info_ = previous.info();
                reusedIncrementalLink_ = true;
                return true;
            }
        }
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
    if (!verifier.verify(outputPath, kind))
    {
        error = "linux-x64 executable verification failed: " + verifier.error();
        std::error_code removeError;
        std::filesystem::remove(outputPath, removeError);
        return false;
    }
    info_ = verifier.info();
    linkerMessages_ = linker.messages();
    if (incrementalLink_)
    {
        if (!writeIncrementalState(incrementalStatePath(outputPath), incrementalKey, error))
        {
            return false;
        }
    }
    return true;
}
}
