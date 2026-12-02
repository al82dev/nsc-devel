#include "nativesharp/Basic/ExitCode.h"
#include "nativesharp/Compilation/Project.h"
#include "nativesharp/Compilation/ProjectLoader.h"
#include "nativesharp/Driver/Driver.h"
#include "nativesharp/Interop/LibraryMetadata.h"
#include "nativesharp/Linker/TargetArchiveVerifier.h"
#include "nativesharp/Platform/Linux/Linker/ElfDynamicSymbols.h"
#include "nativesharp/Platform/Linux/Linker/ElfExecutableVerifier.h"
#include "nativesharp/Platform/Linux/Linker/ElfImageKind.h"
#include "nativesharp/Platform/Linux/Linker/LinuxLibraryBuilder.h"
#include "nativesharp/Platform/Linux/Runtime/LinuxRuntimeBuilder.h"
#include "nativesharp/LLVM/LlvmModule.h"

#include "../support/HistoricalMetadataProjection.h"
#include "../support/LinuxParity.h"
#include "../support/TestContext.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include <sys/wait.h>

// Linux adaptation (docs/PARITY.md): DLLs are shared libraries (-o X.so gives X.so.1.0.0 with soname X.so.1 and the
// links X.so.1, X.so); a shared library is both the link input and the runtime of a LibraryReference, so there is
// no import library; static libraries are GNU archives (X.a); PE checks read the ELF image (exported dynamic
// symbols, DT_NEEDED by soname); the programs run natively (the Windows tree ran them only on Windows).

#ifndef NSC_TEST_NSC_EXECUTABLE
#error "CMake must provide the nsc executable built by this configuration"
#endif

namespace
{
using nativesharp::ExitCode;
using nativesharp::compilation::ProjectLoader;
using nativesharp::compilation::ProjectOutputKind;
using nativesharp::driver::Driver;
using nativesharp::interop::LibraryMetadata;
using nativesharp::interop::LibraryMetadataCodec;
using nativesharp::linker::ElfDynamicSymbols;
using nativesharp::linker::ElfExecutableVerifier;
using nativesharp::linker::ElfImageKind;
using nativesharp::linker::LinuxLibraryBuilder;
using nativesharp::linker::TargetArchiveVerifier;
using nativesharp::runtime::LinuxRuntimeBuilder;
using nativesharp::tests::TestContext;

// What the PE checks of the Windows tree read, taken from the ELF image: the symbols a shared library exports
// (its dynamic symbol table) and the libraries an image needs (DT_NEEDED, by soname).
struct ElfImageFacts final
{
    std::vector<std::string> exportedSymbols;
    std::vector<std::string> importedLibraries;
};

class ElfImageVerifier final
{
public:
    bool verifyDynamicLibrary(const std::filesystem::path& path)
    {
        info_ = {};
        ElfExecutableVerifier verifier;
        if (!verifier.verify(path, ElfImageKind::SharedLibrary))
        {
            error_ = verifier.error();
            return false;
        }
        ElfDynamicSymbols symbols;
        if (!symbols.read(path))
        {
            error_ = symbols.error();
            return false;
        }
        info_.exportedSymbols = symbols.definedSymbols();
        info_.importedLibraries = verifier.info().needed;
        return true;
    }

    bool verify(const std::filesystem::path& path)
    {
        info_ = {};
        ElfExecutableVerifier verifier;
        if (!verifier.verify(path, ElfImageKind::DynamicExecutable))
        {
            error_ = verifier.error();
            return false;
        }
        info_.importedLibraries = verifier.info().needed;
        return true;
    }

    const ElfImageFacts& info() const noexcept { return info_; }
    const std::string& error() const noexcept { return error_; }

private:
    ElfImageFacts info_;
    std::string error_;
};

std::string utf8Path(const std::filesystem::path& path)
{
    const std::u8string value = path.generic_u8string();
    return std::string(reinterpret_cast<const char*>(value.data()), value.size());
}

bool usesNsLinker()
{
    std::string value;
    if (const char* linker = std::getenv("NSC_LLD_LINK"); linker != nullptr) value.assign(linker);
    if (value.empty()) return false;
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char character) {
        return static_cast<char>(std::tolower(character));
    });
    return value.find("nslink") != std::string::npos;
}

// True when the file holds `text` (a section name of an ELF image or archive, for example).
bool fileContains(const std::filesystem::path& path, std::string_view text)
{
    std::ifstream stream(path, std::ios::binary);
    const std::string bytes((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
    return bytes.find(text) != std::string::npos;
}

void writeFile(const std::filesystem::path& path, std::string_view text)
{
    std::filesystem::create_directories(path.parent_path());
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    stream << text;
}

void writeProject(const std::filesystem::path& directory,
                  std::string_view name,
                  std::string_view outputType,
                  std::string_view source)
{
    writeFile(directory / (std::string(name) + ".nsproj"),
              "<Project><PropertyGroup><Name>" + std::string(name) + "</Name><OutputType>" + std::string(outputType) +
                  "</OutputType></PropertyGroup><ItemGroup><Compile "
                  "Include=\"**/*.ns\" />"
                  "</ItemGroup></Project>");
    writeFile(directory / "Library.ns", source);
}

ExitCode emitLibrary(std::string_view action,
                     const std::filesystem::path& project,
                     const std::filesystem::path& outputPath,
                     std::string& output,
                     std::string& error,
                     bool optimize)
{
    Driver driver;
    std::ostringstream out;
    std::ostringstream err;
    const std::string projectText = utf8Path(project);
    const std::string outputText = utf8Path(outputPath);
    ExitCode result = ExitCode::CommandLineError;
    if (optimize)
    {
        const std::array<std::string_view, 5> args = { "-O2", action, projectText, "-o", outputText };
        result = driver.run(args, out, err);
    } else
    {
        const std::array<std::string_view, 4> args = { action, projectText, "-o", outputText };
        result = driver.run(args, out, err);
    }
    output = out.str();
    error = err.str();
    return result;
}

// Stage 46 exercises dozens of complete compilations in one test process. The final transitive
// DLL closure is deliberately run through the built compiler executable: that is the production
// process boundary and prevents LLVM/driver state accumulated by earlier embedded compilations
// from turning this packaging check into a test-harness fast-fail.
ExitCode emitLibraryFreshProcess(std::string_view action,
                                 const std::filesystem::path& project,
                                 const std::filesystem::path& outputPath,
                                 std::string& output,
                                 std::string& error,
                                 bool optimize)
{
    // Linux: the fresh compiler process is the built nsc started through the shell (the Windows tree used
    // _wspawnv).
    const std::string optimization = optimize ? "-O2" : "-O0";
    const std::string command = "'" + std::string(NSC_TEST_NSC_EXECUTABLE) + "' " + optimization + " " +
        std::string(action) + " '" + utf8Path(project) + "' -o '" + utf8Path(outputPath) + "' >'" +
        utf8Path(outputPath) + ".nsc.log' 2>&1";
    const int raw = std::system(command.c_str());
    int code = -1;
    if (raw != -1)
    {
        if (WIFEXITED(raw))
        {
            code = WEXITSTATUS(raw);
        }
    }
    if (code == 0)
    {
        output = "fresh compiler process: ok";
        error.clear();
        return ExitCode::Success;
    }
    output.clear();
    std::ifstream log(utf8Path(outputPath) + ".nsc.log", std::ios::binary);
    std::ostringstream logText;
    logText << log.rdbuf();
    error = "fresh compiler process exited with code " + std::to_string(code) + ": " + logText.str();
    return ExitCode::CompilationError;
}

ExitCode emitDebugLibrary(std::string_view action,
                          const std::filesystem::path& project,
                          const std::filesystem::path& outputPath,
                          std::string& output,
                          std::string& error)
{
    Driver driver;
    std::ostringstream out;
    std::ostringstream err;
    const std::string projectText = utf8Path(project);
    const std::string outputText = utf8Path(outputPath);
    const std::array<std::string_view, 5> args = { "-g", action, projectText, "-o", outputText };
    const ExitCode result = driver.run(args, out, err);
    output = out.str();
    error = err.str();
    return result;
}

ExitCode
runProjectAction(std::string_view action, const std::filesystem::path& project, std::string& output, std::string& error)
{
    Driver driver;
    std::ostringstream out;
    std::ostringstream err;
    const std::string projectText = project.string();
    const std::array<std::string_view, 2> args = { action, projectText };
    const ExitCode result = driver.run(args, out, err);
    output = out.str();
    error = err.str();
    return result;
}

ExitCode verifyLibraryArtifacts(const std::filesystem::path& metadata,
                                const std::filesystem::path& library,
                                std::string& output,
                                std::string& error);

// Linux: a shared library is its own link input and runtime (no import library), so the artifact set of a shared
// library is its metadata and the .so; a static library has no runtime and is checked with its archive.
ExitCode verifyLibraryArtifacts(const std::filesystem::path& metadata,
                                const std::filesystem::path& library,
                                const std::filesystem::path& runtime,
                                std::string& output,
                                std::string& error)
{
    if (runtime.empty())
    {
        return verifyLibraryArtifacts(metadata, library, output, error);
    }
    return verifyLibraryArtifacts(metadata, runtime, output, error);
}

ExitCode verifyLibraryArtifacts(const std::filesystem::path& metadata,
                                const std::filesystem::path& library,
                                std::string& output,
                                std::string& error)
{
    Driver driver;
    std::ostringstream out;
    std::ostringstream err;
    const std::string metadataText = metadata.string();
    const std::string libraryText = library.string();
    const std::array<std::string_view, 3> args = {
        "--verify-library-artifacts", metadataText, libraryText
    };
    const ExitCode result = driver.run(args, out, err);
    output = out.str();
    error = err.str();
    return result;
}

bool contains(const std::span<const std::string> values, std::string_view expected)
{
    for (const std::string& value : values)
    {
        if (value == expected)
        {
            return true;
        }
    }
    return false;
}

// Runs a built program natively in its folder and returns its exit code (-1 when it cannot be started). A dynamic
// program finds the runtime library and the shared libraries published next to it through its run path ($ORIGIN);
// `libraryDirectories` name the folders of shared libraries published elsewhere (LD_LIBRARY_PATH), where the
// Windows tree copied the DLL closure next to the program.
int runExecutable(const std::filesystem::path& path, const std::vector<std::filesystem::path>& libraryDirectories = {})
{
    std::optional<std::string> previous;
    if (const char* value = std::getenv("LD_LIBRARY_PATH"); value != nullptr) previous = std::string(value);
    if (!libraryDirectories.empty())
    {
        std::string searchPath;
        for (const std::filesystem::path& directory : libraryDirectories)
        {
            if (!searchPath.empty())
            {
                searchPath += ":";
            }
            searchPath += utf8Path(directory);
        }
        setenv("LD_LIBRARY_PATH", searchPath.c_str(), 1);
    }
    const std::filesystem::path log = std::filesystem::path(utf8Path(path) + ".run.log");
    const nativesharp::tests::linux_parity::NativeRun run =
        nativesharp::tests::linux_parity::runNative(path.parent_path(), path, log);
    if (!libraryDirectories.empty())
    {
        if (previous.has_value())
        {
            setenv("LD_LIBRARY_PATH", previous->c_str(), 1);
        }
        else
        {
            unsetenv("LD_LIBRARY_PATH");
        }
    }
    if (!run.started)
    {
        return -1;
    }
    return run.exitCode;
}

void testProjectKinds(TestContext& tests, const std::filesystem::path& root)
{
    writeProject(root / "StaticKind", "StaticKind", "StaticLibrary", "class A { }");
    writeProject(root / "LegacyKind", "LegacyKind", "Library", "class A { }");
    writeProject(root / "SharedKind", "SharedKind", "SharedLibrary", "class A { }");

    ProjectLoader loader;
    std::string error;
    auto project = loader.load(root / "StaticKind/StaticKind.nsproj", error);
    tests.expect(project.has_value() && project->outputKind() == ProjectOutputKind::Library,
                 "Stage 46 parses StaticLibrary as the static-library project product");
    error.clear();
    project = loader.load(root / "LegacyKind/LegacyKind.nsproj", error);
    tests.expect(project.has_value() && project->outputKind() == ProjectOutputKind::Library,
                 "legacy OutputType Library remains accepted as static-library "
                 "compatible");
    error.clear();
    project = loader.load(root / "SharedKind/SharedKind.nsproj", error);
    tests.expect(project.has_value() && project->outputKind() == ProjectOutputKind::SharedLibrary,
                 "Stage 46 parses SharedLibrary as the DLL project product");
}

void testRuntimeSupportMode(TestContext& tests)
{
    LinuxRuntimeBuilder builder;
    std::string error;
    auto module = builder.buildSupport(error);
    tests.expect(module != nullptr && error.empty(),
                 "DLL/static-library runtime support builds without an "
                 "executable entry contract");
    if (module == nullptr)
    {
        return;
    }
    const std::string text = module->text();
    tests.expect(text.find("@__nativesharp_start") == std::string::npos,
                 "library runtime support deliberately omits __nativesharp_start");
    tests.expect(text.find("@__nativesharp_alloc") != std::string::npos &&
                     text.find("@__nativesharp_free") != std::string::npos,
                 "library runtime support preserves NativeSharp "
                 "allocation/deallocation helpers");
    tests.expect(text.find("@__nativesharp_throw") != std::string::npos,
                 "library runtime support preserves native exception transport");
}

void testStaticLibrary(TestContext& tests, const std::filesystem::path& root)
{
    const std::filesystem::path directory = root / "StaticLibrary";
    writeProject(directory, "StaticLibrary", "StaticLibrary", R"NS(
namespace Stage46.Static
{
    public class Math
    {
        public static int Add(int left, int right) { return left + right; }
    }
}
)NS");

    const std::filesystem::path library = directory / "NativeMath.a";
    std::string output;
    std::string error;
    tests.expect(
        emitLibrary("--emit-project-oop-lib", directory / "StaticLibrary.nsproj", library, output, error, true) ==
            ExitCode::Success,
        "Stage 46 driver emits a native static archive from a "
        "StaticLibrary project");
    tests.expect(error.empty(), "successful static-library generation keeps stderr empty");
    tests.expect(output.find("project OOP static library emission: ok") != std::string::npos &&
                     output.find("format: GNU archive") != std::string::npos,
                 "static-library driver output reports the physical GNU archive product");
    tests.expect(std::filesystem::is_regular_file(library) && std::filesystem::file_size(library) > 512,
                 "static-library generation creates a non-empty archive artifact");

    TargetArchiveVerifier verifier;
    tests.expect(verifier.verify(library), "ELF archive verifier accepts the generated static library");
    if (verifier.verify(library))
    {
        // Linux: the runtime is not an archive member (the executable adds it once, L15); the archive holds the
        // program objects.
        tests.expect(verifier.info().memberCount >= 1,
                     "static library contains the NativeSharp program members");
    }

    // Linux: the archive is written by LinuxLibraryBuilder inside nsc (no lld-link /lib step).
    {
        LinuxLibraryBuilder emptyBuilder;
        const std::array<std::filesystem::path, 0> noObjects{};
        error.clear();
        tests.expect(!emptyBuilder.buildStaticObjects(noObjects, directory / "Empty.a", error) &&
                         error.find("static library has no program objects") != std::string::npos,
                     "static-library builder rejects an empty object set deterministically");
    }

    const std::filesystem::path unoptimizedLibrary = directory / "NativeMathO0.a";
    output.clear();
    error.clear();
    tests.expect(
        emitLibrary(
            "--emit-project-oop-lib", directory / "StaticLibrary.nsproj", unoptimizedLibrary, output, error, false) ==
            ExitCode::Success,
        "Stage 46 static-library pipeline also closes at O0");
    tests.expect(verifier.verify(unoptimizedLibrary),
                 "O0 static-library output remains a structurally valid ELF archive");

    const std::filesystem::path debugLibrary = directory / "NativeMathDebug.a";
    output.clear();
    error.clear();
    tests.expect(emitDebugLibrary("--emit-project-oop-lib", directory / "StaticLibrary.nsproj",
                     debugLibrary, output, error) == ExitCode::Success,
                 "static-library emission accepts -g and retains DWARF in archive members");
    tests.expect(verifier.verify(debugLibrary) &&
                     output.find("debug-information: full") != std::string::npos &&
                     fileContains(debugLibrary, ".debug_info"),
                 "debug static-library output reports and preserves its debug information");
}

void testDynamicLibrary(TestContext& tests, const std::filesystem::path& root)
{
    const std::filesystem::path directory = root / "DynamicLibrary";
    writeProject(directory, "DynamicLibrary", "SharedLibrary", R"NS(
namespace Stage46.Shared
{
    public class Math
    {
        public static export extern C int Add(int left, int right) { return left + right; }
        public static export extern C int Multiply(int left, int right) { return left * right; }
        private static int Hidden(int value) { return value + 1; }
    }

}
)NS");

    const std::filesystem::path dll = directory / "NativeMath.so";
    std::string output;
    std::string error;
    tests.expect(emitLibrary("--emit-project-oop-so", directory / "DynamicLibrary.nsproj", dll, output, error, true) ==
                     ExitCode::Success,
                 "Stage 46 driver emits a native ELF shared library from a SharedLibrary project");
    tests.expect(error.empty(), "successful shared-library generation keeps stderr empty");
    tests.expect(std::filesystem::is_regular_file(dll) && std::filesystem::file_size(dll) > 1024,
                 "shared-library generation creates a non-trivial ELF image");
    // Linux: no import library; a consumer links the shared library itself.

    ElfImageVerifier verifier;
    tests.expect(verifier.verifyDynamicLibrary(dll),
                 "ELF verifier accepts the generated NativeSharp shared library (" + verifier.error() + ")");
    if (!verifier.verifyDynamicLibrary(dll))
    {
        return;
    }
    const auto& info = verifier.info();
    const std::string add = "Add";
    const std::string multiply = "Multiply";
    const std::string hidden = "Hidden";
    // Linux: ElfImageKind::SharedLibrary checks an x86-64 ELF ET_DYN image with a dynamic section and a soname,
    // the counterpart of AMD64 PE32+ with IMAGE_FILE_DLL; there is no CLR header to check on Linux.
    tests.expect(contains(info.exportedSymbols, add) && contains(info.exportedSymbols, multiply),
                 "Stage 46 library product remains valid under the Stage 47 "
                 "stable C ABI export policy");
    tests.expect(!contains(info.exportedSymbols, hidden) &&
                     std::none_of(info.exportedSymbols.begin(),
                                  info.exportedSymbols.end(),
                                  [](const std::string& symbol) { return symbol.find("Hidden") != std::string::npos; }),
                 "Stage 46 does not export private static methods under plain or mangled "
                 "names");
    tests.expect(info.exportedSymbols.size() == 6 &&
                     std::ranges::any_of(info.exportedSymbols, [](const std::string& symbol)
                                         { return symbol.starts_with("__nsc_get_classdesc_"); }) &&
                     std::ranges::any_of(info.exportedSymbols, [](const std::string& symbol)
                                         { return symbol.starts_with("__nsc_ctor_"); }),
                 "shared library exports each public method plus the public class "
                 "descriptor and implicit constructor required "
                 "by precompiled object construction");
    tests.expect(fileContains(dll, ".eh_frame"),
                 "NativeSharp shared library retains unwind tables (.eh_frame) from its native "
                 "runtime support");

    tests.expect(output.find("linux-x64 shared library: ok") != std::string::npos &&
                     output.find("exports: ") != std::string::npos,
                 "shared-library driver output reports the product and its export count");

    const std::filesystem::path unoptimizedDll = directory / "NativeMathO0.so";
    output.clear();
    error.clear();
    tests.expect(
        emitLibrary(
            "--emit-project-oop-so", directory / "DynamicLibrary.nsproj", unoptimizedDll, output, error, false) ==
            ExitCode::Success,
        "Stage 46 shared-library pipeline also closes at O0");
    tests.expect(verifier.verifyDynamicLibrary(unoptimizedDll),
                 "O0 shared library remains a verified x86-64 ELF shared library");
    if (verifier.verifyDynamicLibrary(unoptimizedDll))
    {
        tests.expect(contains(verifier.info().exportedSymbols, add) &&
                         contains(verifier.info().exportedSymbols, multiply),
                     "O0 shared library preserves the same explicit C ABI export set");
    }

    // Linux: debug information stays in the shared library as DWARF; there is no separate PDB, so the PDB
    // identity, module and checksum checks and the DLL/PDB artifact pair have no Linux counterpart.
    const std::filesystem::path debugDll = directory / "NativeMathDebug.so";
    output.clear();
    error.clear();
    tests.expect(emitDebugLibrary("--emit-project-oop-so", directory / "DynamicLibrary.nsproj",
                     debugDll, output, error) == ExitCode::Success,
                 "shared-library emission accepts -g (" + error + ")");
    tests.expect(std::filesystem::is_regular_file(debugDll) && fileContains(debugDll, ".debug_info"),
                 "debug shared library carries its DWARF debug information");
    output.clear();
    error.clear();
    tests.expect(verifyLibraryArtifacts(directory / "NativeMathDebug.nsmeta", debugDll, output, error) ==
                     ExitCode::Success,
                 "library artifact verification accepts the debug shared library (" + error + ")");
}

void testPrecompiledDllRegressionCorpus(TestContext& tests, const std::filesystem::path& root)
{
    const auto corpusRoot = root / "PrecompiledDllRegressionCorpus";
    const auto genericProducer = corpusRoot / "GenericProducer";
    const auto typeProducer = corpusRoot / "TypeProducer";
    const auto products = corpusRoot / "Products";
    const auto consumer = corpusRoot / "Consumer";
    std::filesystem::create_directories(products);

    // DLL-P0 keeps the four external failures independent of any binding repository. The
    // producer combines an interface-only closed-generic implementation, a concrete generic
    // struct constructor, and a private native dependency that must not enter the imported API.
    writeProject(genericProducer, "DllP0Generics", "SharedLibrary", R"NS(
namespace DllP0
{
    public interface IValue
    {
        public int Get();
    }

    public class Box<T> : IValue
    {
        private T Stored;
        public Box(T value) { Stored = value; }
        public int Get() { return 42; }
    }

    public struct ValueBox<T>
    {
        private T Stored;
        public ValueBox(T value) { Stored = value; }
        public T Read() { return Stored; }
    }

    public struct Catalog<T>
    {
        public T Value;
    }

    public class NativeSupport
    {
        extern C
        {
            public void Copy(void* destination, void* source, long count);
        }
    }

    public class Api
    {
        private static int Read(IValue value) { return value.Get(); }

        public static int Run()
        {
            raii Box<int> box = new Box<int>(42);
            ValueBox<int> answer = new ValueBox<int>(Read(box));
            return answer.Read();
        }
    }
}
)NS");

    // These supported metadata declaration shapes complement the source-project reduction: the
    // consumer is the first project to specialize Catalog<T>, while T is declared by a different
    // producer. The Stage 52 regression retains the nested and transitive source cases.
    writeProject(typeProducer, "DllP0Types", "SharedLibrary", R"NS(
namespace DllP0.Types
{
    public interface IAsset { public int Kind(); }

    public class Texture
    {
        public Texture() { }
    }

    public struct Song
    {
        public int Id;
    }

    public class Shader : IAsset
    {
        public Shader() { }
        public int Kind() { return 2; }
    }

    public class Api
    {
        public static int Zero() { return 0; }
    }
}
)NS");

    std::string output;
    std::string error;
    const auto genericDll = products / "DllP0Generics.so";
    const auto genericLibrary = products / "DllP0Generics.so";
    const auto genericMetadata = products / "DllP0Generics.nsmeta";
    const ExitCode genericResult = emitLibrary(
        "--emit-project-oop-so",
        genericProducer / "DllP0Generics.nsproj",
        genericDll,
        output,
        error,
        true);
    tests.expect(genericResult == ExitCode::Success,
                 "DLL-P0 generic producer emits the shared library and NSMETA (" + error + ")");
    output.clear();
    error.clear();
    tests.expect(genericResult == ExitCode::Success &&
                     verifyLibraryArtifacts(genericMetadata, genericLibrary, genericDll, output, error) ==
                         ExitCode::Success,
                 "DLL-P0 generic producer passes joint DLL/import-library/NSMETA verification (" +
                     error + ")");

    const auto typeDll = products / "DllP0Types.so";
    const auto typeLibrary = products / "DllP0Types.so";
    const auto typeMetadata = products / "DllP0Types.nsmeta";
    output.clear();
    error.clear();
    const ExitCode typeResult = emitLibrary(
        "--emit-project-oop-so",
        typeProducer / "DllP0Types.nsproj",
        typeDll,
        output,
        error,
        true);
    tests.expect(typeResult == ExitCode::Success,
                 "DLL-P0 external-type producer emits the shared library and NSMETA (" + error + ")");
    output.clear();
    error.clear();
    tests.expect(typeResult == ExitCode::Success &&
                     verifyLibraryArtifacts(typeMetadata, typeLibrary, typeDll, output, error) == ExitCode::Success,
                 "DLL-P0 external-type producer passes joint artifact verification (" + error + ")");

    writeFile(consumer / "Main.ns", R"NS(
public class Program
{
    public static int Main()
    {
        DllP0.Catalog<DllP0.Types.Texture> textures;
        DllP0.Catalog<DllP0.Types.Song> songs;
        DllP0.Catalog<DllP0.Types.IAsset> assets;
        DllP0.Catalog<DllP0.Types.Shader> shaders;
        return DllP0.Api.Run() + DllP0.Types.Api.Zero();
    }
}
)NS");
    writeFile(consumer / "DllP0Consumer.nsproj",
              "<Project><PropertyGroup><Name>DllP0Consumer</Name><OutputType>Exe</OutputType>"
              "</PropertyGroup><ItemGroup><Compile Include=\"**/*.ns\"/>"
              "<LibraryReference Include=\"../Products/DllP0Generics.so\" "
              "Runtime=\"../Products/DllP0Generics.so\"/>"
              "<LibraryReference Include=\"../Products/DllP0Types.so\" "
              "Runtime=\"../Products/DllP0Types.so\"/>"
              "</ItemGroup></Project>");
    output.clear();
    error.clear();
    const auto executable = products / "DllP0Consumer.exe";
    const ExitCode consumerResult = emitLibrary(
        "--emit-project-oop-exe", consumer / "DllP0Consumer.nsproj", executable, output, error, true);
    tests.expect(consumerResult == ExitCode::Success,
                 "DLL-P0 source-free consumer compiles against both verified metadata products (" + error + ")");
    if (consumerResult == ExitCode::Success)
    {
        tests.expect(runExecutable(executable) == 42,
                     "DLL-P0 source-free consumer executes the interface-only generic body to 42");
    }
}

void testDllP4ImportedSignaturesAndEvents(TestContext& tests, const std::filesystem::path& root)
{
    const auto corpusRoot = root / "DllP4ImportedSignaturesAndEvents";
    const auto products = corpusRoot / "Products";
    const auto importedTypes = corpusRoot / "ImportedTypes";
    const auto importedApi = corpusRoot / "ImportedApi";
    const auto importedConsumer = corpusRoot / "ImportedConsumer";
    const auto eventProducer = corpusRoot / "EventProducer";
    const auto eventConsumer = corpusRoot / "EventConsumer";
    std::filesystem::create_directories(products);

    writeProject(importedTypes, "ImportedTypes", "SharedLibrary", R"NS(
namespace ImportedTypes
{
    public struct Vector
    {
        public float X;
        public float Y;
        public float Z;
    }

    public class TypesMarker
    {
        public static int Ready() { return 42; }
    }
}
)NS");
    writeProject(importedApi, "ImportedTypeApi", "SharedLibrary", R"NS(
namespace ImportedTypeApi
{
    using ImportedTypes;

    public class Vectors
    {
        public Vectors() { }
        public Vector EchoInstance(Vector value) { return value; }
        public static Vector EchoValue(Vector value) { return value; }
        public static Vector* Echo(Vector* value)
        {
            if (TypesMarker.Ready() != 42) { return null; }
            return value;
        }
    }
}
)NS");
    writeFile(importedApi / "ImportedTypeApi.nsproj",
              "<Project><PropertyGroup><Name>ImportedTypeApi</Name><OutputType>SharedLibrary</OutputType>"
              "</PropertyGroup><ItemGroup><Compile Include=\"**/*.ns\"/>"
              "<LibraryReference Include=\"../Products/ImportedTypes.so\" "
              "Metadata=\"../Products/ImportedTypes.nsmeta\" "
              "Runtime=\"../Products/ImportedTypes.so\"/>"
              "</ItemGroup></Project>");
    writeFile(importedConsumer / "Main.ns", R"NS(
namespace ImportedTypeConsumer
{
    using ImportedTypeApi;
    using ImportedTypes;

    public class Program
    {
        public static int Main()
        {
            Vector value;
            value.X = 42.0f;
            value.Y = 0.0f;
            value.Z = 0.0f;
            raii Vectors vectors = new Vectors();
            Vector instance = vectors.EchoInstance(value);
            Vector direct = Vectors.EchoValue(instance);
            return (int)direct.X;
        }
    }
}
)NS");
    writeFile(importedConsumer / "ImportedTypeConsumer.nsproj",
              "<Project><PropertyGroup><Name>ImportedTypeConsumer</Name><OutputType>Exe</OutputType>"
              "</PropertyGroup><ItemGroup><Compile Include=\"**/*.ns\"/>"
              "<LibraryReference Include=\"../Products/ImportedTypes.so\" "
              "Metadata=\"../Products/ImportedTypes.nsmeta\" "
              "Runtime=\"../Products/ImportedTypes.so\"/>"
              "<LibraryReference Include=\"../Products/ImportedTypeApi.so\" "
              "Metadata=\"../Products/ImportedTypeApi.nsmeta\" "
              "Runtime=\"../Products/ImportedTypeApi.so\"/>"
              "</ItemGroup></Project>");

    std::string output;
    std::string error;
    const auto typesDll = products / "ImportedTypes.so";
    const auto apiDll = products / "ImportedTypeApi.so";
    const ExitCode typesResult = emitLibrary(
        "--emit-project-oop-so", importedTypes / "ImportedTypes.nsproj", typesDll, output, error, true);
    tests.expect(typesResult == ExitCode::Success,
                 "DLL-P4 imported-type producer emits its DLL triplet (" + error + ")");
    output.clear();
    error.clear();
    tests.expect(typesResult == ExitCode::Success &&
                     verifyLibraryArtifacts(products / "ImportedTypes.nsmeta",
                                            products / "ImportedTypes.so",
                                            typesDll,
                                            output,
                                            error) == ExitCode::Success,
                 "DLL-P4 imported-type producer passes physical and public-source verification (" + error + ")");

    output.clear();
    error.clear();
    const ExitCode apiResult = emitLibrary(
        "--emit-project-oop-so", importedApi / "ImportedTypeApi.nsproj", apiDll, output, error, true);
    tests.expect(apiResult == ExitCode::Success,
                 "DLL-P4 API producer accepts public static and instance signatures from another NSMETA (" +
                     error + ")");
    output.clear();
    error.clear();
    tests.expect(apiResult == ExitCode::Success &&
                     verifyLibraryArtifacts(products / "ImportedTypeApi.nsmeta",
                                            products / "ImportedTypeApi.so",
                                            apiDll,
                                            output,
                                            error) == ExitCode::Success,
                 "DLL-P4 verifier expects the imported-type instance export and materializes its API (" + error +
                     ")");

    for (const bool optimize : {false, true})
    {
        output.clear();
        error.clear();
        const std::string level = optimize ? "O2" : "O0";
        const auto executable = products / ("ImportedTypeConsumer-" + level + ".exe");
        const ExitCode result = emitLibrary("--emit-project-oop-exe",
                                            importedConsumer / "ImportedTypeConsumer.nsproj",
                                            executable,
                                            output,
                                            error,
                                            optimize);
        tests.expect(result == ExitCode::Success,
                     "DLL-P4 source-free imported-type consumer compiles at " + level + " (" + error + ")");
        if (result == ExitCode::Success)
            tests.expect(runExecutable(executable) == 42,
                         "DLL-P4 imported-type instance consumer executes to 42 at " + level);
    }

    writeProject(eventProducer, "PrecompiledEvents", "SharedLibrary", R"NS(
namespace PrecompiledEvents
{
    public delegate void ChangedHandler(int value);

    public class Source
    {
        public event ChangedHandler Changed;

        public Source() { Changed += Ignore; }
        private static void Ignore(int value) { }
        public void Raise(int value) { Changed(value); }
    }
}
)NS");
    writeFile(eventConsumer / "Main.ns", R"NS(
using PrecompiledEvents;

namespace PrecompiledEventConsumer
{
    public class Program
    {
        private static int observed;
        private static void OnChanged(int value) { observed = value; }

        public static int Main()
        {
            raii Source source = new Source();
            source.Changed += OnChanged;
            source.Raise(42);
            return observed;
        }
    }
}
)NS");
    writeFile(eventConsumer / "PrecompiledEventConsumer.nsproj",
              "<Project><PropertyGroup><Name>PrecompiledEventConsumer</Name><OutputType>Exe</OutputType>"
              "</PropertyGroup><ItemGroup><Compile Include=\"**/*.ns\"/>"
              "<LibraryReference Include=\"../Products/PrecompiledEvents.so\" "
              "Metadata=\"../Products/PrecompiledEvents.nsmeta\" "
              "Runtime=\"../Products/PrecompiledEvents.so\"/>"
              "</ItemGroup></Project>");

    output.clear();
    error.clear();
    const auto eventDll = products / "PrecompiledEvents.so";
    const ExitCode eventResult = emitLibrary(
        "--emit-project-oop-so", eventProducer / "PrecompiledEvents.nsproj", eventDll, output, error, true);
    tests.expect(eventResult == ExitCode::Success,
                 "DLL-P4 public-event producer emits its DLL triplet (" + error + ")");
    output.clear();
    error.clear();
    tests.expect(eventResult == ExitCode::Success &&
                     verifyLibraryArtifacts(products / "PrecompiledEvents.nsmeta",
                                            products / "PrecompiledEvents.so",
                                            eventDll,
                                            output,
                                            error) == ExitCode::Success,
                 "DLL-P4 verifier parses the exact public API synthesized from event NSMETA (" + error + ")");

    for (const bool optimize : {false, true})
    {
        output.clear();
        error.clear();
        const std::string level = optimize ? "O2" : "O0";
        const auto executable = products / ("PrecompiledEventConsumer-" + level + ".exe");
        const ExitCode result = emitLibrary("--emit-project-oop-exe",
                                            eventConsumer / "PrecompiledEventConsumer.nsproj",
                                            executable,
                                            output,
                                            error,
                                            optimize);
        tests.expect(result == ExitCode::Success,
                     "DLL-P4 source-free event consumer compiles at " + level + " (" + error + ")");
        if (result == ExitCode::Success)
            tests.expect(runExecutable(executable) == 42,
                         "DLL-P4 precompiled event consumer executes to 42 at " + level);
    }
}

void testDllP4ImportedBaseContract(TestContext& tests, const std::filesystem::path& root)
{
    const auto corpusRoot = root / "DllP4ImportedBaseContract";
    const auto products = corpusRoot / "Products";
    const auto baseProducer = corpusRoot / "Base";
    const auto derivedProducer = corpusRoot / "Derived";
    const auto consumer = corpusRoot / "Consumer";
    std::filesystem::create_directories(products);

    writeProject(baseProducer, "ImportedBase", "SharedLibrary", R"NS(
namespace ImportedBase
{
    public interface IScore
    {
        public int Score();
    }

    public struct Payload
    {
        public int Number;
    }

    public enum Mode : byte
    {
        Answer = 42
    }

    public delegate void ChangedHandler(int value);
    public delegate void BaseChangedHandler(int value);

    public class Base
    {
        public event BaseChangedHandler BaseChanged;
        public Base() { BaseChanged += Ignore; }
        ~Base() { }
        private static void Ignore(int value) { }
        public void RaiseBaseChanged(int value) { BaseChanged(value); }
        public virtual int Value() { return 40; }
    }
}
)NS");
    writeProject(derivedProducer, "ImportedDerived", "SharedLibrary", R"NS(
using ImportedBase;

namespace ImportedDerived
{
    public interface IExtended : IScore
    {
        public int Extra();
    }

    public class Derived : Base, IExtended
    {
        ~Derived() { }
        public override int Value() { return 42; }
        public int Score() { return 42; }
        public int Extra() { return 42; }
    }

    public class ContractSurface
    {
        public Payload Stored;
        public event ChangedHandler Changed;

        public ContractSurface(Payload value)
        {
            Stored = value;
            Changed += Ignore;
        }

        private static void Ignore(int value) { }
        public Payload Echo(Payload value) { return value; }
        public Mode CurrentMode() { return Mode.Answer; }
        public void Raise(int value) { Changed(value); }
    }
}
)NS");
    writeFile(derivedProducer / "ImportedDerived.nsproj",
              "<Project><PropertyGroup><Name>ImportedDerived</Name><OutputType>SharedLibrary</OutputType>"
              "</PropertyGroup><ItemGroup><Compile Include=\"**/*.ns\"/>"
              "<LibraryReference Include=\"../Products/ImportedBase.so\" "
              "Metadata=\"../Products/ImportedBase.nsmeta\" "
              "Runtime=\"../Products/ImportedBase.so\"/>"
              "</ItemGroup></Project>");
    writeFile(consumer / "Main.ns", R"NS(
using ImportedBase;
using ImportedDerived;

namespace ImportedBaseConsumer
{
    public class Program
    {
        private static int observed;
        private static void OnChanged(int value) { observed = value; }

        public static int Main()
        {
            raii Derived value = new Derived();
            borrowed Base asBase = value;
            borrowed IScore asScore = value;
            borrowed IExtended extended = value;
            if (asBase.Value() != 42 || asScore.Score() != 42 || extended.Extra() != 42) { return 1; }
            value.BaseChanged += OnChanged;
            value.RaiseBaseChanged(42);
            if (observed != 42) { return 3; }

            Payload payload;
            payload.Number = 42;
            raii ContractSurface surface = new ContractSurface(payload);
            Payload echoed = surface.Echo(surface.Stored);
            if (echoed.Number != 42 || surface.CurrentMode() != Mode.Answer) { return 2; }
            surface.Changed += OnChanged;
            surface.Raise(42);
            return observed;
        }
    }
}
)NS");
    writeFile(consumer / "ImportedBaseConsumer.nsproj",
              "<Project><PropertyGroup><Name>ImportedBaseConsumer</Name><OutputType>Exe</OutputType>"
              "</PropertyGroup><ItemGroup><Compile Include=\"**/*.ns\"/>"
              "<LibraryReference Include=\"../Products/ImportedBase.so\" "
              "Metadata=\"../Products/ImportedBase.nsmeta\" "
              "Runtime=\"../Products/ImportedBase.so\"/>"
              "<LibraryReference Include=\"../Products/ImportedDerived.so\" "
              "Metadata=\"../Products/ImportedDerived.nsmeta\" "
              "Runtime=\"../Products/ImportedDerived.so\"/>"
              "</ItemGroup></Project>");

    std::string output;
    std::string error;
    const auto baseDll = products / "ImportedBase.so";
    const ExitCode baseResult = emitLibrary(
        "--emit-project-oop-so", baseProducer / "ImportedBase.nsproj", baseDll, output, error, true);
    tests.expect(baseResult == ExitCode::Success,
                 "DLL-P4 imported-base producer emits its DLL triplet (" + error + ")");
    output.clear();
    error.clear();
    const ExitCode baseVerifyResult = baseResult == ExitCode::Success
        ? verifyLibraryArtifacts(products / "ImportedBase.nsmeta",
                                 products / "ImportedBase.so",
                                 baseDll,
                                 output,
                                 error)
        : ExitCode::CompilationError;
    tests.expect(baseVerifyResult == ExitCode::Success,
                 "DLL-P4 imported-base producer passes artifact and public-source verification (" + error + ")");

    output.clear();
    error.clear();
    const auto derivedDll = products / "ImportedDerived.so";
    const ExitCode derivedResult = emitLibrary(
        "--emit-project-oop-so", derivedProducer / "ImportedDerived.nsproj", derivedDll, output, error, true);
    tests.expect(derivedResult == ExitCode::Success,
                 "DLL-P4 derived producer accepts a base class owned by peer NSMETA (" + error + ")");
    output.clear();
    error.clear();
    const ExitCode derivedVerifyResult = derivedResult == ExitCode::Success
        ? verifyLibraryArtifacts(products / "ImportedDerived.nsmeta",
                                 products / "ImportedDerived.so",
                                 derivedDll,
                                 output,
                                 error)
        : ExitCode::CompilationError;
    tests.expect(derivedVerifyResult == ExitCode::Success,
                 "DLL-P4 verifier parses a derived public API with an external base (" + error + ")");

    for (const bool optimize : {false, true})
    {
        output.clear();
        error.clear();
        const std::string level = optimize ? "O2" : "O0";
        const auto executable = products / ("ImportedBaseConsumer-" + level + ".exe");
        const ExitCode result = emitLibrary("--emit-project-oop-exe",
                                            consumer / "ImportedBaseConsumer.nsproj",
                                            executable,
                                            output,
                                            error,
                                            optimize);
        tests.expect(result == ExitCode::Success,
                     "DLL-P4 source-free imported-base consumer compiles at " + level + " (" + error + ")");
        if (result == ExitCode::Success)
            tests.expect(runExecutable(executable) == 42,
                         "DLL-P4 imported-base dispatch executes to 42 at " + level);
    }
}

void testCompileOnlyMetadataReferenceDoesNotPromiseRuntime(TestContext& tests, const std::filesystem::path& root)
{
    const auto corpusRoot = root / "CompileOnlyMetadataReference";
    const auto products = corpusRoot / "Products";
    const auto typesProducer = corpusRoot / "TypesProducer";
    const auto apiProducer = corpusRoot / "ApiProducer";
    const auto consumer = corpusRoot / "Consumer";
    const auto falseRuntimeConsumer = corpusRoot / "FalseRuntimeConsumer";
    std::filesystem::create_directories(products);

    writeProject(typesProducer, "MetadataTypes", "SharedLibrary", R"NS(
namespace MetadataTypes
{
    public struct Token
    {
        public int Value;
    }

    public class PhysicalApi
    {
        public static int Answer() { return 42; }
    }
}
)NS");
    writeFile(apiProducer / "Library.ns", R"NS(
using MetadataTypes;

namespace MetadataOnlyApi
{
    public class Api
    {
        public static Token Echo(Token value) { return value; }
    }
}
)NS");
    writeFile(apiProducer / "MetadataOnlyApi.nsproj",
              "<Project><PropertyGroup><Name>MetadataOnlyApi</Name><OutputType>SharedLibrary</OutputType>"
              "</PropertyGroup><ItemGroup><Compile Include=\"**/*.ns\"/>"
              "<LibraryReference Include=\"../Products/MetadataTypes.so\" "
              "Metadata=\"../Products/MetadataTypes.nsmeta\"/>"
              "</ItemGroup></Project>");
    const std::string consumerSource = R"NS(
using MetadataTypes;
using MetadataOnlyApi;

public class Program
{
    public static int Main()
    {
        Token value;
        value.Value = 42;
        Token echoed = Api.Echo(value);
        return echoed.Value;
    }
}
)NS";
    writeFile(consumer / "Main.ns", consumerSource);
    writeFile(consumer / "Consumer.nsproj",
              "<Project><PropertyGroup><Name>MetadataOnlyConsumer</Name><OutputType>Exe</OutputType>"
              "</PropertyGroup><ItemGroup><Compile Include=\"**/*.ns\"/>"
              "<LibraryReference Include=\"../Products/MetadataTypes.so\" "
              "Metadata=\"../Products/MetadataTypes.nsmeta\"/>"
              "<LibraryReference Include=\"../Products/MetadataOnlyApi.so\" "
              "Metadata=\"../Products/MetadataOnlyApi.nsmeta\" "
              "Runtime=\"../Products/MetadataOnlyApi.so\"/>"
              "</ItemGroup></Project>");
    writeFile(falseRuntimeConsumer / "Main.ns", consumerSource);
    writeFile(falseRuntimeConsumer / "FalseRuntimeConsumer.nsproj",
              "<Project><PropertyGroup><Name>FalseRuntimeConsumer</Name><OutputType>Exe</OutputType>"
              "</PropertyGroup><ItemGroup><Compile Include=\"**/*.ns\"/>"
              "<LibraryReference Include=\"../Products/MetadataTypes.so\" "
              "Metadata=\"../Products/MetadataTypes.nsmeta\" "
              "Runtime=\"../Products/MetadataTypes.so\"/>"
              "<LibraryReference Include=\"../Products/MetadataOnlyApi.so\" "
              "Metadata=\"../Products/MetadataOnlyApi.nsmeta\" "
              "Runtime=\"../Products/MetadataOnlyApi.so\"/>"
              "</ItemGroup></Project>");

    std::string output;
    std::string error;
    const auto typesDll = products / "MetadataTypes.so";
    const ExitCode typesResult = emitLibrary(
        "--emit-project-oop-so", typesProducer / "MetadataTypes.nsproj", typesDll, output, error, true);
    tests.expect(typesResult == ExitCode::Success,
                 "compile-only metadata fixture emits its independent DLL contract (" + error + ")");

    output.clear();
    error.clear();
    const auto apiDll = products / "MetadataOnlyApi.so";
    const ExitCode apiResult = emitLibrary(
        "--emit-project-oop-so", apiProducer / "MetadataOnlyApi.nsproj", apiDll, output, error, true);
    tests.expect(apiResult == ExitCode::Success,
                 "DLL producer may use a peer contract's types without promising its runtime (" + error + ")");
    ElfImageVerifier apiVerifier;
    tests.expect(apiResult == ExitCode::Success && apiVerifier.verifyDynamicLibrary(apiDll) &&
                     !contains(apiVerifier.info().importedLibraries, "MetadataTypes.so.1"),
                 "metadata-only type use does not invent a physical DLL import");
    output.clear();
    error.clear();
    tests.expect(apiResult == ExitCode::Success &&
                     verifyLibraryArtifacts(products / "MetadataOnlyApi.nsmeta",
                                            products / "MetadataOnlyApi.so",
                                            apiDll,
                                            output,
                                            error) == ExitCode::Success,
                 "metadata-only producer triplet verifies without a false runtime edge (" + error + ")");

    for (const bool optimize : {false, true})
    {
        output.clear();
        error.clear();
        const std::string level = optimize ? "O2" : "O0";
        const auto executable = products / ("MetadataOnlyConsumer-" + level + ".exe");
        const ExitCode result = emitLibrary("--emit-project-oop-exe",
                                            consumer / "Consumer.nsproj",
                                            executable,
                                            output,
                                            error,
                                            optimize);
        tests.expect(result == ExitCode::Success,
                     "consumer resolves the compile-only type contract at " + level + " (" + error + ")");
        ElfImageVerifier consumerVerifier;
        tests.expect(result == ExitCode::Success && consumerVerifier.verify(executable) &&
                         contains(consumerVerifier.info().importedLibraries, "MetadataOnlyApi.so.1") &&
                         !contains(consumerVerifier.info().importedLibraries, "MetadataTypes.so.1"),
                     "consumer imports only the runtime that contributes a physical symbol at " + level);
        if (result == ExitCode::Success)
            tests.expect(runExecutable(executable) == 42,
                         "compile-only metadata consumer executes to 42 at " + level);
    }

    output.clear();
    error.clear();
    const auto falseRuntimeExecutable = products / "FalseRuntimeConsumer.exe";
    const ExitCode falseRuntimeResult = emitLibrary("--emit-project-oop-exe",
                                                     falseRuntimeConsumer / "FalseRuntimeConsumer.nsproj",
                                                     falseRuntimeExecutable,
                                                     output,
                                                     error,
                                                     true);
    tests.expect(falseRuntimeResult == ExitCode::Success,
                 "an unused Runtime declaration does not invent a physical dependency (" + error + ")");
    ElfImageVerifier falseRuntimeVerifier;
    tests.expect(falseRuntimeResult == ExitCode::Success &&
                     falseRuntimeVerifier.verify(falseRuntimeExecutable) &&
                     contains(falseRuntimeVerifier.info().importedLibraries, "MetadataOnlyApi.so.1") &&
                     !contains(falseRuntimeVerifier.info().importedLibraries, "MetadataTypes.so.1"),
                 "the linked executable needs only runtimes that contribute physical symbols");
    if (falseRuntimeResult == ExitCode::Success)
        tests.expect(runExecutable(falseRuntimeExecutable) == 42,
                     "consumer with an unused Runtime declaration executes to 42");
}

void testDllP4ProtectedConsumerCallableContract(TestContext& tests, const std::filesystem::path& root)
{
    const auto corpusRoot = root / "DllP4ProtectedConsumerCallable";
    const auto products = corpusRoot / "Products";
    const auto producer = corpusRoot / "Producer";
    const auto consumer = corpusRoot / "Consumer";
    std::filesystem::create_directories(products);

    writeProject(producer, "ProtectedVirtuals", "SharedLibrary", R"NS(
namespace ProtectedVirtuals
{
    public class Base
    {
        protected int Seed;
        protected Base(int seed) { Seed = seed; }
        protected virtual int Value() { return Seed; }
        protected int Plain() { return Seed + 1; }
        public int Read() { return Value(); }
    }

    public class Derived : Base
    {
        protected Derived() : base(40) { }
        protected override int Value() { return 42; }
    }
}
)NS");
    writeFile(consumer / "Main.ns", R"NS(
using ProtectedVirtuals;

namespace ProtectedVirtualConsumer
{
    public class Leaf : Derived
    {
        public Leaf() : base() { }
        public int ReadBaseOverride() { return base.Value(); }
        public int ReadProtectedPlain() { return Plain(); }
    }

    public class Program
    {
        public static int Main()
        {
            raii Leaf value = new Leaf();
            if (value.Read() != 42 || value.ReadBaseOverride() != 42 || value.ReadProtectedPlain() != 41)
            {
                return 1;
            }
            return 42;
        }
    }
}
)NS");
    writeFile(consumer / "ProtectedVirtualConsumer.nsproj",
              "<Project><PropertyGroup><Name>ProtectedVirtualConsumer</Name><OutputType>Exe</OutputType>"
              "</PropertyGroup><ItemGroup><Compile Include=\"**/*.ns\"/>"
              "<LibraryReference Include=\"../Products/ProtectedVirtuals.so\" "
              "Metadata=\"../Products/ProtectedVirtuals.nsmeta\" "
              "Runtime=\"../Products/ProtectedVirtuals.so\"/>"
              "</ItemGroup></Project>");

    std::string output;
    std::string error;
    const auto runtime = products / "ProtectedVirtuals.so";
    const ExitCode producerResult = emitLibrary(
        "--emit-project-oop-so", producer / "ProtectedVirtuals.nsproj", runtime, output, error, true);
    tests.expect(producerResult == ExitCode::Success,
                 "DLL-P4 protected-callable producer emits public classes and protected entries (" + error + ")");

    output.clear();
    error.clear();
    const ExitCode verifyResult = producerResult == ExitCode::Success
        ? verifyLibraryArtifacts(products / "ProtectedVirtuals.nsmeta",
                                 products / "ProtectedVirtuals.so",
                                 runtime,
                                 output,
                                 error)
        : ExitCode::CompilationError;
    tests.expect(verifyResult == ExitCode::Success,
                 "DLL-P4 verifier requires each concrete protected callable published by NSMETA (" + error + ")");

    for (const bool optimize : {false, true})
    {
        output.clear();
        error.clear();
        const std::string level = optimize ? "O2" : "O0";
        const auto executable = products / ("ProtectedVirtualConsumer-" + level + ".exe");
        const ExitCode result = emitLibrary("--emit-project-oop-exe",
                                            consumer / "ProtectedVirtualConsumer.nsproj",
                                            executable,
                                            output,
                                            error,
                                            optimize);
        tests.expect(result == ExitCode::Success,
                     "DLL-P4 consumer can derive, chain protected construction, and call base/protected members at " +
                         level + " (" + error + ")");
        if (result == ExitCode::Success)
            tests.expect(runExecutable(executable) == 42,
                         "DLL-P4 protected direct and virtual calls execute to 42 at " + level);
    }
}

void testDllP4ProtectedVirtualAccessors(TestContext& tests, const std::filesystem::path& root)
{
    const auto corpusRoot = root / "DllP4ProtectedVirtualAccessors";
    const auto products = corpusRoot / "Products";
    const auto producer = corpusRoot / "Producer";
    const auto consumer = corpusRoot / "Consumer";
    std::filesystem::create_directories(products);

    writeProject(producer, "ProtectedAccessors", "SharedLibrary", R"NS(
namespace ProtectedAccessors
{
    public abstract class AccessBase
    {
        protected abstract int Value { get; set; }
        protected abstract int this[int index] { get; set; }
        public int ReadProperty() { return Value; }
        public int ReadIndex(int index) { return this[index]; }
    }

    public class AccessDerived : AccessBase
    {
        private static int stored;
        public AccessDerived(int seed) { stored = seed; }
        protected override int Value
        {
            get { return stored; }
            set { stored = value; }
        }
        protected override int this[int index]
        {
            get { return stored + index; }
            set { stored = value - index; }
        }
    }

    public class AutoSurface
    {
        public int Automatic { get; set; }
        public AutoSurface(int value) { Automatic = value; }
    }
}
)NS");
    writeFile(consumer / "Main.ns", R"NS(
using ProtectedAccessors;

namespace ProtectedAccessorConsumer
{
    public class Leaf : AccessDerived
    {
        public Leaf() : base(40) { }
        public int GetProtected() { return Value; }
        public void SetProtected(int next) { Value = next; }
        public int GetProtectedIndex(int index) { return this[index]; }
        public void SetProtectedIndex(int index, int next) { this[index] = next; }
    }

    public class Program
    {
        public static int Main()
        {
            raii Leaf value = new Leaf();
            if (value.ReadProperty() != 40) { return 10; }
            if (value.GetProtected() != 40) { return 11; }
            if (value.ReadIndex(2) != 42) { return 12; }
            if (value.GetProtectedIndex(2) != 42) { return 13; }
            raii AutoSurface automatic = new AutoSurface(42);
            if (automatic.Automatic != 42) { return 14; }
            value.SetProtected(41);
            value.SetProtectedIndex(1, 43);
            return value.ReadProperty();
        }
    }
}
)NS");
    writeFile(consumer / "ProtectedAccessorConsumer.nsproj",
              "<Project><PropertyGroup><Name>ProtectedAccessorConsumer</Name><OutputType>Exe</OutputType>"
              "</PropertyGroup><ItemGroup><Compile Include=\"**/*.ns\"/>"
              "<LibraryReference Include=\"../Products/ProtectedAccessors.so\" "
              "Metadata=\"../Products/ProtectedAccessors.nsmeta\" "
              "Runtime=\"../Products/ProtectedAccessors.so\"/>"
              "</ItemGroup></Project>");

    std::string output;
    std::string error;
    const auto runtime = products / "ProtectedAccessors.so";
    const ExitCode producerResult = emitLibrary(
        "--emit-project-oop-so", producer / "ProtectedAccessors.nsproj", runtime, output, error, true);
    tests.expect(producerResult == ExitCode::Success,
                 "DLL-P4 protected virtual property/indexer producer emits its DLL contract (" + error + ")");
    output.clear();
    error.clear();
    const ExitCode verifyResult = producerResult == ExitCode::Success
        ? verifyLibraryArtifacts(products / "ProtectedAccessors.nsmeta",
                                 products / "ProtectedAccessors.so",
                                 runtime,
                                 output,
                                 error)
        : ExitCode::CompilationError;
    tests.expect(verifyResult == ExitCode::Success,
                 "DLL-P4 verifier reconstructs protected abstract and override accessors (" + error + ")");

    for (const bool optimize : {false, true})
    {
        output.clear();
        error.clear();
        const std::string level = optimize ? "O2" : "O0";
        const auto executable = products / ("ProtectedAccessorConsumer-" + level + ".exe");
        const ExitCode result = emitLibrary("--emit-project-oop-exe",
                                            consumer / "ProtectedAccessorConsumer.nsproj",
                                            executable,
                                            output,
                                            error,
                                            optimize);
        tests.expect(result == ExitCode::Success,
                     "DLL-P4 consumer binds protected property/indexer accessors at " + level + " (" + error + ")");
        if (result == ExitCode::Success)
            tests.expect(runExecutable(executable) == 42,
                         "DLL-P4 protected property/indexer dispatch executes to 42 at " + level);
    }
}

void testDllP4QualifiedBaseIdentity(TestContext& tests, const std::filesystem::path& root)
{
    const auto corpusRoot = root / "DllP4QualifiedBaseIdentity";
    const auto products = corpusRoot / "Products";
    const auto producerA = corpusRoot / "ProducerA";
    const auto producerB = corpusRoot / "ProducerB";
    const auto derived = corpusRoot / "Derived";
    const auto consumer = corpusRoot / "Consumer";
    std::filesystem::create_directories(products);

    writeProject(producerA, "ModuleA", "SharedLibrary", R"NS(
namespace A
{
    public class Base { public virtual int Value() { return 20; } }
}
)NS");
    writeProject(producerB, "ModuleB", "SharedLibrary", R"NS(
namespace B
{
    public class Base { public virtual int Value() { return 22; } }
}
)NS");
    writeFile(derived / "Library.ns", R"NS(
using A;
using B;
using ABase = A.Base;
using BBase = B.Base;

namespace QualifiedDerived
{
    public class FromA : ABase { public override int Value() { return 20; } }
    public class FromB : BBase { public override int Value() { return 22; } }
}
)NS");
    writeFile(derived / "QualifiedDerived.nsproj",
              "<Project><PropertyGroup><Name>QualifiedDerived</Name><OutputType>SharedLibrary</OutputType>"
              "</PropertyGroup><ItemGroup><Compile Include=\"**/*.ns\"/>"
              "<LibraryReference Include=\"../Products/ModuleA.so\" Metadata=\"../Products/ModuleA.nsmeta\" "
              "Runtime=\"../Products/ModuleA.so\"/>"
              "<LibraryReference Include=\"../Products/ModuleB.so\" Metadata=\"../Products/ModuleB.nsmeta\" "
              "Runtime=\"../Products/ModuleB.so\"/>"
              "</ItemGroup></Project>");
    writeFile(consumer / "Main.ns", R"NS(
using QualifiedDerived;

public class Program
{
    public static int Main()
    {
        raii FromA left = new FromA();
        raii FromB right = new FromB();
        return left.Value() + right.Value();
    }
}
)NS");
    writeFile(consumer / "QualifiedConsumer.nsproj",
              "<Project><PropertyGroup><Name>QualifiedConsumer</Name><OutputType>Exe</OutputType>"
              "</PropertyGroup><ItemGroup><Compile Include=\"**/*.ns\"/>"
              "<LibraryReference Include=\"../Products/ModuleA.so\" Metadata=\"../Products/ModuleA.nsmeta\" "
              "Runtime=\"../Products/ModuleA.so\"/>"
              "<LibraryReference Include=\"../Products/ModuleB.so\" Metadata=\"../Products/ModuleB.nsmeta\" "
              "Runtime=\"../Products/ModuleB.so\"/>"
              "<LibraryReference Include=\"../Products/QualifiedDerived.so\" "
              "Metadata=\"../Products/QualifiedDerived.nsmeta\" Runtime=\"../Products/QualifiedDerived.so\"/>"
              "</ItemGroup></Project>");

    std::string output;
    std::string error;
    for (const auto& [name, project] : std::array<std::pair<std::string, std::filesystem::path>, 2>{
             std::pair<std::string, std::filesystem::path>{"ModuleA", producerA / "ModuleA.nsproj"},
             std::pair<std::string, std::filesystem::path>{"ModuleB", producerB / "ModuleB.nsproj"}})
    {
        output.clear();
        error.clear();
        tests.expect(emitLibrary("--emit-project-oop-so", project, products / (name + ".so"), output, error, true) ==
                         ExitCode::Success,
                     "DLL-P4 same-simple-name base producer " + name + " emits (" + error + ")");
    }
    output.clear();
    error.clear();
    const auto derivedRuntime = products / "QualifiedDerived.so";
    const ExitCode derivedResult = emitLibrary(
        "--emit-project-oop-so", derived / "QualifiedDerived.nsproj", derivedRuntime, output, error, true);
    tests.expect(derivedResult == ExitCode::Success,
                 "DLL-P4 producer preserves A.Base and B.Base as distinct qualified bases (" + error + ")");
    output.clear();
    error.clear();
    tests.expect(derivedResult == ExitCode::Success &&
                     verifyLibraryArtifacts(products / "QualifiedDerived.nsmeta",
                                            products / "QualifiedDerived.so",
                                            derivedRuntime,
                                            output,
                                            error) == ExitCode::Success,
                 "DLL-P4 verifier preserves module/namespace identity for duplicate simple base names (" + error + ")");
    for (const bool optimize : {false, true})
    {
        output.clear();
        error.clear();
        const std::string level = optimize ? "O2" : "O0";
        const auto executable = products / ("QualifiedConsumer-" + level + ".exe");
        const ExitCode result = emitLibrary("--emit-project-oop-exe",
                                            consumer / "QualifiedConsumer.nsproj",
                                            executable,
                                            output,
                                            error,
                                            optimize);
        tests.expect(result == ExitCode::Success,
                     "DLL-P4 consumer resolves duplicate simple base names at " + level + " (" + error + ")");
        if (result == ExitCode::Success)
            tests.expect(runExecutable(executable) == 42,
                         "DLL-P4 qualified base identities execute independently at " + level);
    }
}

void testDllP4FoundationAndImportedCleanup(TestContext& tests, const std::filesystem::path& root)
{
    const auto corpusRoot = root / "DllP4FoundationAndImportedCleanup";
    const auto products = corpusRoot / "Products";
    const auto foundation = corpusRoot / "Foundation";
    const auto lifetime = corpusRoot / "Lifetime";
    const auto consumer = corpusRoot / "Consumer";
    std::filesystem::create_directories(products);

    writeProject(foundation, "Foundation", "SharedLibrary", R"NS(
namespace NativeSharp.Core
{
    public class Object { }
    public class Exception : Object { }
}
)NS");
    writeFile(lifetime / "Library.ns", R"NS(
using NativeSharp.Core;

namespace ImportedLifetime
{
    public class Problem : Exception { public Problem() { } }

    public class Lifetime
    {
        private static int destroyed;
        public static void Reset() { destroyed = 0; }
        public static void Record(int value) { destroyed += value; }
        public static int Destroyed() { return destroyed; }
    }

    public class Base
    {
        public Base() { }
        ~Base() { Lifetime.Record(1); }
    }

    public class Derived : Base
    {
        public Derived() : base() { }
        ~Derived() { Lifetime.Record(20); }
    }
}
)NS");
    writeFile(lifetime / "ImportedLifetime.nsproj",
              "<Project><PropertyGroup><Name>ImportedLifetime</Name><OutputType>SharedLibrary</OutputType>"
              "</PropertyGroup><ItemGroup><Compile Include=\"**/*.ns\"/>"
              "<LibraryReference Include=\"../Products/Foundation.so\" "
              "Metadata=\"../Products/Foundation.nsmeta\" Runtime=\"../Products/Foundation.so\"/>"
              "</ItemGroup></Project>");
    writeFile(consumer / "Main.ns", R"NS(
using NativeSharp.Core;
using ImportedLifetime;

public class Program
{
    private static void Normal()
    {
        raii Base value = new Derived();
    }

    // The error contract (C-13) requires the throw to be declared; Main catches it as before.
    private static void Exceptional() throws Problem
    {
        raii Base value = new Derived();
        raii Problem problem = new Problem();
        throw move(problem);
    }

    public static int Main()
    {
        Lifetime.Reset();
        Normal();
        try { Exceptional(); }
        catch (Problem caught) { }
        return Lifetime.Destroyed();
    }
}
)NS");
    writeFile(consumer / "ImportedCleanupConsumer.nsproj",
              "<Project><PropertyGroup><Name>ImportedCleanupConsumer</Name><OutputType>Exe</OutputType>"
              "</PropertyGroup><ItemGroup><Compile Include=\"**/*.ns\"/>"
              "<LibraryReference Include=\"../Products/Foundation.so\" "
              "Metadata=\"../Products/Foundation.nsmeta\" Runtime=\"../Products/Foundation.so\"/>"
              "<LibraryReference Include=\"../Products/ImportedLifetime.so\" "
              "Metadata=\"../Products/ImportedLifetime.nsmeta\" Runtime=\"../Products/ImportedLifetime.so\"/>"
              "</ItemGroup></Project>");

    std::string output;
    std::string error;
    const auto foundationDll = products / "Foundation.so";
    const ExitCode foundationResult = emitLibrary(
        "--emit-project-oop-so", foundation / "Foundation.nsproj", foundationDll, output, error, true);
    tests.expect(foundationResult == ExitCode::Success,
                 "DLL-P4 Foundation emits the imported Object root contract (" + error + ")");
    output.clear();
    error.clear();
    tests.expect(foundationResult == ExitCode::Success &&
                     verifyLibraryArtifacts(products / "Foundation.nsmeta",
                                            products / "Foundation.so",
                                            foundationDll,
                                            output,
                                            error) == ExitCode::Success,
                 "DLL-P4 Foundation Object root passes public-source verification (" + error + ")");

    output.clear();
    error.clear();
    const auto lifetimeDll = products / "ImportedLifetime.so";
    const ExitCode lifetimeResult = emitLibrary(
        "--emit-project-oop-so", lifetime / "ImportedLifetime.nsproj", lifetimeDll, output, error, true);
    tests.expect(lifetimeResult == ExitCode::Success,
                 "DLL-P4 dependent DLL implicitly inherits NativeSharp.Core.Object from Foundation (" + error + ")");
    output.clear();
    error.clear();
    tests.expect(lifetimeResult == ExitCode::Success &&
                     verifyLibraryArtifacts(products / "ImportedLifetime.nsmeta",
                                            products / "ImportedLifetime.so",
                                            lifetimeDll,
                                            output,
                                            error) == ExitCode::Success,
                 "DLL-P4 verifier reconstructs the Foundation-rooted inheritance and destruction entries (" +
                     error + ")");

    for (const bool optimize : {false, true})
    {
        output.clear();
        error.clear();
        const std::string level = optimize ? "O2" : "O0";
        const auto executable = products / ("ImportedCleanupConsumer-" + level + ".exe");
        const ExitCode result = emitLibrary("--emit-project-oop-exe",
                                            consumer / "ImportedCleanupConsumer.nsproj",
                                            executable,
                                            output,
                                            error,
                                            optimize);
        tests.expect(result == ExitCode::Success,
                     "DLL-P4 consumer preserves imported-base cleanup on normal and exceptional exits at " +
                         level + " (" + error + ")");
        if (result == ExitCode::Success)
            tests.expect(runExecutable(executable) == 42,
                         "DLL-P4 imported-base destruction executes twice to 42 at " + level);
    }
}

void testDllP4PrivateStagingSurface(TestContext& tests, const std::filesystem::path& root)
{
    const auto corpusRoot = root / "DllP4PrivateStagingSurface";
    const auto products = corpusRoot / "Products";
    const auto producer = corpusRoot / "Producer";
    const auto validConsumer = corpusRoot / "ValidConsumer";
    const auto stagingConsumer = corpusRoot / "StagingConsumer";
    const auto nativeImportConsumer = corpusRoot / "NativeImportConsumer";
    std::filesystem::create_directories(products);

    writeProject(producer, "CleanSurface", "SharedLibrary", R"NS(
namespace CleanSurface
{
    internal class __NsbNative_Helper
    {
        // Linux: a private import of the C library stands for the kernel32 import of the Windows tree.
        extern C from "libc.so.6"
        {
            public static int getpid();
        }

        public static int Secret() { return 1; }
    }

    public class Api
    {
        public static int Answer() { return 42; }
    }
}
)NS");
    const std::string reference =
        "<LibraryReference Include=\"../Products/CleanSurface.so\" "
        "Metadata=\"../Products/CleanSurface.nsmeta\" Runtime=\"../Products/CleanSurface.so\"/>";
    writeFile(validConsumer / "Main.ns", R"NS(
using CleanSurface;
public class Program { public static int Main() { return Api.Answer(); } }
)NS");
    writeFile(validConsumer / "ValidConsumer.nsproj",
              "<Project><PropertyGroup><Name>ValidConsumer</Name><OutputType>Exe</OutputType>"
              "</PropertyGroup><ItemGroup><Compile Include=\"**/*.ns\"/>" + reference +
                  "</ItemGroup></Project>");
    writeFile(stagingConsumer / "Main.ns", R"NS(
using CleanSurface;
public class Program { public static int Main() { return __NsbNative_Helper.Secret(); } }
)NS");
    writeFile(stagingConsumer / "StagingConsumer.nsproj",
              "<Project><PropertyGroup><Name>StagingConsumer</Name><OutputType>Exe</OutputType>"
              "</PropertyGroup><ItemGroup><Compile Include=\"**/*.ns\"/>" + reference +
                  "</ItemGroup></Project>");
    writeFile(nativeImportConsumer / "Main.ns", R"NS(
using CleanSurface;
public class Program { public static int Main() { return Api.getpid(); } }
)NS");
    writeFile(nativeImportConsumer / "NativeImportConsumer.nsproj",
              "<Project><PropertyGroup><Name>NativeImportConsumer</Name><OutputType>Exe</OutputType>"
              "</PropertyGroup><ItemGroup><Compile Include=\"**/*.ns\"/>" + reference +
                  "</ItemGroup></Project>");

    std::string output;
    std::string error;
    const auto runtime = products / "CleanSurface.so";
    const ExitCode producerResult = emitLibrary(
        "--emit-project-oop-so", producer / "CleanSurface.nsproj", runtime, output, error, true);
    tests.expect(producerResult == ExitCode::Success,
                 "DLL-P4 producer accepts private native imports and internal staging helpers (" + error + ")");
    output.clear();
    error.clear();
    tests.expect(producerResult == ExitCode::Success &&
                     verifyLibraryArtifacts(products / "CleanSurface.nsmeta",
                                            products / "CleanSurface.so",
                                            runtime,
                                            output,
                                            error) == ExitCode::Success,
                 "DLL-P4 materialized API excludes private native imports and staging types (" + error + ")");

    for (const bool optimize : {false, true})
    {
        output.clear();
        error.clear();
        const std::string level = optimize ? "O2" : "O0";
        const auto executable = products / ("CleanSurfaceConsumer-" + level + ".exe");
        const ExitCode result = emitLibrary("--emit-project-oop-exe",
                                            validConsumer / "ValidConsumer.nsproj",
                                            executable,
                                            output,
                                            error,
                                            optimize);
        tests.expect(result == ExitCode::Success,
                     "DLL-P4 clean public surface remains consumable at " + level + " (" + error + ")");
        if (result == ExitCode::Success)
            tests.expect(runExecutable(executable) == 42,
                         "DLL-P4 clean public surface executes to 42 at " + level);
    }

    output.clear();
    error.clear();
    tests.expect(runProjectAction("--check-project-method-bodies",
                                  stagingConsumer / "StagingConsumer.nsproj",
                                  output,
                                  error) == ExitCode::CompilationError,
                 "DLL-P4 consumer cannot name an internal __NsbNative staging type");
    output.clear();
    error.clear();
    tests.expect(runProjectAction("--check-project-method-bodies",
                                  nativeImportConsumer / "NativeImportConsumer.nsproj",
                                  output,
                                  error) == ExitCode::CompilationError,
                 "DLL-P4 consumer cannot call a producer-private extern C import");
}

void testPrecompiledStructConstructorContract(TestContext& tests, const std::filesystem::path& root)
{
    const auto contractRoot = root / "PrecompiledStructConstructor";
    const auto producer = contractRoot / "Producer";
    const auto products = contractRoot / "Products";

    for (const bool dynamic : {false, true})
    {
        writeProject(producer,
                     "StructConstructor",
                     dynamic ? "SharedLibrary" : "StaticLibrary",
                     R"NS(
namespace SurfaceParity
{
    public struct Vector3
    {
        public int X;
        public int Y;
        public int Z;

        public Vector3(int x, int y, int z)
        {
            X = x;
            Y = y;
            Z = z;
        }
    }
}
)NS");
        for (const bool optimize : {false, true})
        {
            const std::string productName = std::string(dynamic ? "Dll" : "Static") +
                (optimize ? "O2" : "O0");
            const auto productDirectory = products / productName;
            std::filesystem::create_directories(productDirectory);
            const auto library = productDirectory / (dynamic ? "StructConstructor.so" : "StructConstructor.a");
            const auto runtime = productDirectory / "StructConstructor.so";
            std::string output;
            std::string error;
            const ExitCode producerResult = emitLibrary(dynamic ? "--emit-project-oop-so" : "--emit-project-oop-lib",
                                                         producer / "StructConstructor.nsproj",
                                                         dynamic ? runtime : library,
                                                         output,
                                                         error,
                                                         optimize);
            tests.expect(producerResult == ExitCode::Success,
                         productName + " producer preserves the public struct constructor (" + error + ")");
            if (producerResult != ExitCode::Success) continue;

            const auto metadata = productDirectory / "StructConstructor.nsmeta";
            output.clear();
            error.clear();
            tests.expect(verifyLibraryArtifacts(metadata,
                                                library,
                                                dynamic ? runtime : std::filesystem::path(),
                                                output,
                                                error) == ExitCode::Success,
                         productName + " struct-constructor artifacts verify as one contract (" + error + ")");

            const auto consumer = contractRoot / ("Consumer" + productName);
            writeFile(consumer / "Main.ns", R"NS(
using SurfaceParity;

public class Program
{
    public static int Main()
    {
        Vector3 value = new Vector3(10, 11, 21);
        return value.X + value.Y + value.Z;
    }
}
)NS");
            const std::string runtimeAttribute = dynamic
                ? " Runtime=\"../Products/" + productName + "/StructConstructor.so\""
                : std::string();
            writeFile(consumer / "Consumer.nsproj",
                      "<Project><PropertyGroup><Name>StructConstructorConsumer</Name>"
                      "<OutputType>Exe</OutputType></PropertyGroup><ItemGroup>"
                      "<Compile Include=\"**/*.ns\"/>"
                      "<LibraryReference Include=\"../Products/" + productName +
                          "/StructConstructor" + std::string(dynamic ? ".so" : ".a") + "\"" + runtimeAttribute + "/>"
                      "</ItemGroup></Project>");
            output.clear();
            error.clear();
            const auto executable = consumer / "Consumer.exe";
            const ExitCode consumerResult = emitLibrary("--emit-project-oop-exe",
                                                         consumer / "Consumer.nsproj",
                                                         executable,
                                                         output,
                                                         error,
                                                         optimize);
            tests.expect(consumerResult == ExitCode::Success,
                         productName + " consumer materializes new Vector3(x, y, z) from NSMETA (" + error + ")");
            if (consumerResult == ExitCode::Success)
                tests.expect(runExecutable(executable, {productDirectory}) == 42,
                             productName + " precompiled struct constructor executes to 42");
        }
    }
}

void testPrecompiledNumericConstantContract(TestContext& tests, const std::filesystem::path& root)
{
    const auto contractRoot = root / "PrecompiledNumericConstants";
    const auto producer = contractRoot / "Producer";
    const auto products = contractRoot / "Products";
    const std::string producerSource = R"NS(
namespace SurfaceParity
{
    public class Constants
    {
        public const int Signed = 44;
        public const int Negative = -4;
        public const uint Unsigned = 2u;
        public const bool Enabled = true;
        public const float Left = 44.0f;
        public const double Right = -2.0;
        public static int Anchor() { return 0; }
    }
}
)NS";

    for (const bool dynamic : {false, true})
    {
        writeProject(producer,
                     "NumericConstants",
                     dynamic ? "SharedLibrary" : "StaticLibrary",
                     producerSource);
        for (const bool optimize : {false, true})
        {
            const std::string productName = std::string(dynamic ? "Dll" : "Static") +
                (optimize ? "O2" : "O0");
            const auto productDirectory = products / productName;
            std::filesystem::create_directories(productDirectory);
            const auto library = productDirectory / (dynamic ? "NumericConstants.so" : "NumericConstants.a");
            const auto runtime = productDirectory / "NumericConstants.so";
            std::string output;
            std::string error;
            const ExitCode producerResult = emitLibrary(dynamic ? "--emit-project-oop-so" : "--emit-project-oop-lib",
                                                         producer / "NumericConstants.nsproj",
                                                         dynamic ? runtime : library,
                                                         output,
                                                         error,
                                                         optimize);
            tests.expect(producerResult == ExitCode::Success,
                         productName + " producer records numeric constants (" + error + ")");
            if (producerResult != ExitCode::Success) continue;

            output.clear();
            error.clear();
            tests.expect(verifyLibraryArtifacts(productDirectory / "NumericConstants.nsmeta",
                                                library,
                                                dynamic ? runtime : std::filesystem::path(),
                                                output,
                                                error) == ExitCode::Success,
                         productName + " numeric-constant artifacts verify as one contract (" + error + ")");

            const auto consumer = contractRoot / ("Consumer" + productName);
            writeFile(consumer / "Main.ns", R"NS(
using SurfaceParity;

public class Program
{
    public static int Main()
    {
        if (!Constants.Enabled) { return 1; }
        int integral = Constants.Signed + Constants.Negative + (int)Constants.Unsigned;
        int floating = (int)Constants.Left + (int)Constants.Right;
        return integral == 42 && floating == 42 ? 42 + Constants.Anchor() : 2;
    }
}
)NS");
            const std::string runtimeAttribute = dynamic
                ? " Runtime=\"../Products/" + productName + "/NumericConstants.so\""
                : std::string();
            writeFile(consumer / "Consumer.nsproj",
                      "<Project><PropertyGroup><Name>NumericConstantConsumer</Name>"
                      "<OutputType>Exe</OutputType></PropertyGroup><ItemGroup>"
                      "<Compile Include=\"**/*.ns\"/>"
                      "<LibraryReference Include=\"../Products/" + productName +
                          "/NumericConstants" + std::string(dynamic ? ".so" : ".a") + "\"" + runtimeAttribute + "/>"
                      "</ItemGroup></Project>");
            output.clear();
            error.clear();
            const auto executable = consumer / "Consumer.exe";
            const ExitCode consumerResult = emitLibrary("--emit-project-oop-exe",
                                                         consumer / "Consumer.nsproj",
                                                         executable,
                                                         output,
                                                         error,
                                                         optimize);
            tests.expect(consumerResult == ExitCode::Success,
                         productName + " consumer materializes numeric constants from NSMETA (" + error + ")");
            if (consumerResult == ExitCode::Success)
                tests.expect(runExecutable(executable, {productDirectory}) == 42,
                             productName + " precompiled numeric constants execute to 42");
        }
    }
}

void testPrecompiledStringConstantContract(TestContext& tests, const std::filesystem::path& root)
{
    const auto contractRoot = root / "PrecompiledStringConstant";
    const auto producer = contractRoot / "Producer";
    const auto products = contractRoot / "Products";
    const std::string producerSource = R"NS(
namespace SurfaceParity
{
    public class TextContract
    {
        public const string Value = "NativeSharp";
        public static int Anchor() { return 0; }
    }
}
)NS";

    for (const bool dynamic : {false, true})
    {
        writeProject(producer,
                     "StringConstant",
                     dynamic ? "SharedLibrary" : "StaticLibrary",
                     producerSource);
        for (const bool optimize : {false, true})
        {
            const std::string productName = std::string(dynamic ? "Dll" : "Static") +
                (optimize ? "O2" : "O0");
            const auto productDirectory = products / productName;
            std::filesystem::create_directories(productDirectory);
            const auto library = productDirectory / (dynamic ? "StringConstant.so" : "StringConstant.a");
            const auto runtime = productDirectory / "StringConstant.so";
            std::string output;
            std::string error;
            const ExitCode producerResult = emitLibrary(dynamic ? "--emit-project-oop-so" : "--emit-project-oop-lib",
                                                         producer / "StringConstant.nsproj",
                                                         dynamic ? runtime : library,
                                                         output,
                                                         error,
                                                         optimize);
            tests.expect(producerResult == ExitCode::Success,
                         productName + " producer records the string constant payload (" + error + ")");
            if (producerResult != ExitCode::Success) continue;

            output.clear();
            error.clear();
            tests.expect(verifyLibraryArtifacts(productDirectory / "StringConstant.nsmeta",
                                                library,
                                                dynamic ? runtime : std::filesystem::path(),
                                                output,
                                                error) == ExitCode::Success,
                         productName + " string-constant artifacts verify as one contract (" + error + ")");

            const auto consumer = contractRoot / ("Consumer" + productName);
            writeFile(consumer / "Main.ns", R"NS(
using SurfaceParity;

public class Program
{
    public static int Main()
    {
        return TextContract.Value == "NativeSharp" ? 42 + TextContract.Anchor() : 1;
    }
}
)NS");
            const std::string runtimeAttribute = dynamic
                ? " Runtime=\"../Products/" + productName + "/StringConstant.so\""
                : std::string();
            writeFile(consumer / "Consumer.nsproj",
                      "<Project><PropertyGroup><Name>StringConstantConsumer</Name>"
                      "<OutputType>Exe</OutputType></PropertyGroup><ItemGroup>"
                      "<Compile Include=\"**/*.ns\"/>"
                      "<LibraryReference Include=\"../Products/" + productName +
                          "/StringConstant" + std::string(dynamic ? ".so" : ".a") + "\"" + runtimeAttribute + "/>"
                      "</ItemGroup></Project>");
            output.clear();
            error.clear();
            const auto executable = consumer / "Consumer.exe";
            const ExitCode consumerResult = emitLibrary("--emit-project-oop-exe",
                                                         consumer / "Consumer.nsproj",
                                                         executable,
                                                         output,
                                                         error,
                                                         optimize);
            tests.expect(consumerResult == ExitCode::Success,
                         productName + " consumer materializes the string constant from NSMETA (" + error + ")");
            if (consumerResult == ExitCode::Success)
                tests.expect(runExecutable(executable, {productDirectory}) == 42,
                             productName + " precompiled string constant executes to 42");
        }
    }
}

void testPrecompiledNewVirtualSlotContract(TestContext& tests, const std::filesystem::path& root)
{
    const auto contractRoot = root / "PrecompiledNewVirtualSlot";
    const auto producer = contractRoot / "Producer";
    const auto products = contractRoot / "Products";
    const std::string producerSource = R"NS(
namespace SurfaceParity
{
    public class Base
    {
        public virtual int Value() { return 20; }
    }

    public class Derived : Base
    {
        public new virtual int Value() { return 42; }
    }
}
)NS";

    for (const bool dynamic : {false, true})
    {
        writeProject(producer,
                     "NewVirtualSlot",
                     dynamic ? "SharedLibrary" : "StaticLibrary",
                     producerSource);
        for (const bool optimize : {false, true})
        {
            const std::string productName = std::string(dynamic ? "Dll" : "Static") +
                (optimize ? "O2" : "O0");
            const auto productDirectory = products / productName;
            std::filesystem::create_directories(productDirectory);
            const auto library = productDirectory / (dynamic ? "NewVirtualSlot.so" : "NewVirtualSlot.a");
            const auto runtime = productDirectory / "NewVirtualSlot.so";
            std::string output;
            std::string error;
            const ExitCode producerResult = emitLibrary(dynamic ? "--emit-project-oop-so" : "--emit-project-oop-lib",
                                                         producer / "NewVirtualSlot.nsproj",
                                                         dynamic ? runtime : library,
                                                         output,
                                                         error,
                                                         optimize);
            tests.expect(producerResult == ExitCode::Success,
                         productName + " producer records the independent virtual slot (" + error + ")");
            if (producerResult != ExitCode::Success) continue;

            output.clear();
            error.clear();
            tests.expect(verifyLibraryArtifacts(productDirectory / "NewVirtualSlot.nsmeta",
                                                library,
                                                dynamic ? runtime : std::filesystem::path(),
                                                output,
                                                error) == ExitCode::Success,
                         productName + " new-virtual artifacts verify as one contract (" + error + ")");

            const auto consumer = contractRoot / ("Consumer" + productName);
            writeFile(consumer / "Main.ns", R"NS(
using SurfaceParity;

public class Program
{
    public static int Main()
    {
        raii Derived derived = new Derived();
        borrowed Base baseValue = derived;
        return derived.Value() + baseValue.Value() - 20;
    }
}
)NS");
            const std::string runtimeAttribute = dynamic
                ? " Runtime=\"../Products/" + productName + "/NewVirtualSlot.so\""
                : std::string();
            writeFile(consumer / "Consumer.nsproj",
                      "<Project><PropertyGroup><Name>NewVirtualSlotConsumer</Name>"
                      "<OutputType>Exe</OutputType></PropertyGroup><ItemGroup>"
                      "<Compile Include=\"**/*.ns\"/>"
                      "<LibraryReference Include=\"../Products/" + productName +
                          "/NewVirtualSlot" + std::string(dynamic ? ".so" : ".a") + "\"" + runtimeAttribute + "/>"
                      "</ItemGroup></Project>");
            output.clear();
            error.clear();
            const auto executable = consumer / "Consumer.exe";
            const ExitCode consumerResult = emitLibrary("--emit-project-oop-exe",
                                                         consumer / "Consumer.nsproj",
                                                         executable,
                                                         output,
                                                         error,
                                                         optimize);
            tests.expect(consumerResult == ExitCode::Success,
                         productName + " consumer preserves new virtual dispatch from NSMETA (" + error + ")");
            if (consumerResult == ExitCode::Success)
                tests.expect(runExecutable(executable, {productDirectory}) == 42,
                             productName + " precompiled new virtual slot executes to 42");
        }
    }
}

void testPrecompiledTypeSemanticFlags(TestContext& tests, const std::filesystem::path& root)
{
    const auto contractRoot = root / "PrecompiledTypeSemanticFlags";
    const auto producer = contractRoot / "Producer";
    const auto products = contractRoot / "Products";
    const std::string producerSource = R"NS(
namespace SurfaceParity
{
    public borrowed struct Slice
    {
        public int* Start;
        public int Count;
    }

    public class Views
    {
        public static Slice FromPointer(int* source, int count)
        {
            Slice result;
            result.Start = source;
            result.Count = count;
            return result;
        }
    }

    public static class Utilities
    {
        public static int Answer() { return 42; }
    }
}
)NS";

    for (const bool dynamic : {false, true})
    {
        writeProject(producer,
                     "TypeSemanticFlags",
                     dynamic ? "SharedLibrary" : "StaticLibrary",
                     producerSource);
        for (const bool optimize : {false, true})
        {
            const std::string productName = std::string(dynamic ? "Dll" : "Static") +
                (optimize ? "O2" : "O0");
            const auto productDirectory = products / productName;
            std::filesystem::create_directories(productDirectory);
            const auto library = productDirectory / (dynamic ? "TypeSemanticFlags.so" : "TypeSemanticFlags.a");
            const auto runtime = productDirectory / "TypeSemanticFlags.so";
            std::string output;
            std::string error;
            const ExitCode producerResult = emitLibrary(dynamic ? "--emit-project-oop-so" : "--emit-project-oop-lib",
                                                         producer / "TypeSemanticFlags.nsproj",
                                                         dynamic ? runtime : library,
                                                         output,
                                                         error,
                                                         optimize);
            tests.expect(producerResult == ExitCode::Success,
                         productName + " producer records borrowed/static type semantics (" + error + ")");
            if (producerResult != ExitCode::Success) continue;

            output.clear();
            error.clear();
            tests.expect(verifyLibraryArtifacts(productDirectory / "TypeSemanticFlags.nsmeta",
                                                library,
                                                dynamic ? runtime : std::filesystem::path(),
                                                output,
                                                error) == ExitCode::Success,
                         productName + " semantic-type artifacts verify as one contract (" + error + ")");

            const std::string runtimeAttribute = dynamic
                ? " Runtime=\"../Products/" + productName + "/TypeSemanticFlags.so\""
                : std::string();
            const auto writeConsumerProject = [&](const std::filesystem::path& directory,
                                                  const std::string& name) {
                writeFile(directory / "Consumer.nsproj",
                          "<Project><PropertyGroup><Name>" + name + "</Name>"
                          "<OutputType>Exe</OutputType></PropertyGroup><ItemGroup>"
                          "<Compile Include=\"**/*.ns\"/>"
                          "<LibraryReference Include=\"../Products/" + productName +
                              "/TypeSemanticFlags" + std::string(dynamic ? ".so" : ".a") + "\"" + runtimeAttribute + "/>"
                          "</ItemGroup></Project>");
            };

            const auto borrowedConsumer = contractRoot / ("BorrowedConsumer" + productName);
            writeFile(borrowedConsumer / "Main.ns", R"NS(
using SurfaceParity;

public class Program
{
    public static Slice Leak()
    {
        int[] values = new int[1];
        return Views.FromPointer(&values[0], 1);
    }
    public static int Main() { return 42; }
}
)NS");
            writeConsumerProject(borrowedConsumer, "BorrowedEscapeConsumer");
            output.clear();
            error.clear();
            tests.expect(emitLibrary("--emit-project-oop-exe",
                                     borrowedConsumer / "Consumer.nsproj",
                                     borrowedConsumer / "Consumer.exe",
                                     output,
                                     error,
                                     optimize) == ExitCode::CompilationError,
                         productName + " consumer rejects escape of an imported borrowed struct");

            const auto staticConsumer = contractRoot / ("StaticConsumer" + productName);
            writeFile(staticConsumer / "Main.ns", R"NS(
using SurfaceParity;

public class Program
{
    public static int Main()
    {
        raii Utilities invalid = new Utilities();
        return Utilities.Answer();
    }
}
)NS");
            writeConsumerProject(staticConsumer, "StaticInstantiationConsumer");
            output.clear();
            error.clear();
            tests.expect(emitLibrary("--emit-project-oop-exe",
                                     staticConsumer / "Consumer.nsproj",
                                     staticConsumer / "Consumer.exe",
                                     output,
                                     error,
                                     optimize) == ExitCode::CompilationError,
                         productName + " consumer rejects construction of an imported static class");
        }
    }
}

void testPrecompiledOperatorsAndConversions(TestContext& tests, const std::filesystem::path& root)
{
    const auto contractRoot = root / "PrecompiledOperatorsAndConversions";
    const auto producer = contractRoot / "Producer";
    const auto products = contractRoot / "Products";
    const std::string producerSource = R"NS(
namespace SurfaceParity
{
    public struct Source
    {
        public int Number;
        public static Source Create(int number)
        {
            Source result;
            result.Number = number;
            return result;
        }
        public static Source operator +(Source left, Source right)
        {
            return Create(left.Number + right.Number);
        }
    }

    public struct Target
    {
        public int Number;
        public static implicit operator Target(Source value)
        {
            Target result;
            result.Number = value.Number;
            return result;
        }
    }
}
)NS";

    for (const bool dynamic : {false, true})
    {
        writeProject(producer,
                     "OperatorsAndConversions",
                     dynamic ? "SharedLibrary" : "StaticLibrary",
                     producerSource);
        for (const bool optimize : {false, true})
        {
            const std::string productName = std::string(dynamic ? "Dll" : "Static") +
                (optimize ? "O2" : "O0");
            const auto productDirectory = products / productName;
            std::filesystem::create_directories(productDirectory);
            const auto library = productDirectory / (dynamic ? "OperatorsAndConversions.so" : "OperatorsAndConversions.a");
            const auto runtime = productDirectory / "OperatorsAndConversions.so";
            std::string output;
            std::string error;
            const ExitCode producerResult = emitLibrary(dynamic ? "--emit-project-oop-so" : "--emit-project-oop-lib",
                                                         producer / "OperatorsAndConversions.nsproj",
                                                         dynamic ? runtime : library,
                                                         output,
                                                         error,
                                                         optimize);
            tests.expect(producerResult == ExitCode::Success,
                         productName + " producer publishes operators and conversions (" + error + ")");
            if (producerResult != ExitCode::Success) continue;

            output.clear();
            error.clear();
            tests.expect(verifyLibraryArtifacts(productDirectory / "OperatorsAndConversions.nsmeta",
                                                library,
                                                dynamic ? runtime : std::filesystem::path(),
                                                output,
                                                error) == ExitCode::Success,
                         productName + " operator artifacts verify as one contract (" + error + ")");

            const auto consumer = contractRoot / ("Consumer" + productName);
            writeFile(consumer / "Main.ns", R"NS(
using SurfaceParity;

public class Program
{
    public static int Main()
    {
        Source left = Source.Create(20);
        Source right = Source.Create(22);
        Source sum = left + right;
        Target converted = sum;
        return converted.Number;
    }
}
)NS");
            const std::string runtimeAttribute = dynamic
                ? " Runtime=\"../Products/" + productName + "/OperatorsAndConversions.so\""
                : std::string();
            writeFile(consumer / "Consumer.nsproj",
                      "<Project><PropertyGroup><Name>OperatorConsumer</Name>"
                      "<OutputType>Exe</OutputType></PropertyGroup><ItemGroup>"
                      "<Compile Include=\"**/*.ns\"/>"
                      "<LibraryReference Include=\"../Products/" + productName +
                          "/OperatorsAndConversions" + std::string(dynamic ? ".so" : ".a") + "\"" + runtimeAttribute + "/>"
                      "</ItemGroup></Project>");
            output.clear();
            error.clear();
            const auto executable = consumer / "Consumer.exe";
            const ExitCode consumerResult = emitLibrary("--emit-project-oop-exe",
                                                         consumer / "Consumer.nsproj",
                                                         executable,
                                                         output,
                                                         error,
                                                         optimize);
            tests.expect(consumerResult == ExitCode::Success,
                         productName + " consumer materializes operator and conversion syntax (" + error + ")");
            if (consumerResult == ExitCode::Success)
                tests.expect(runExecutable(executable, {productDirectory}) == 42,
                             productName + " precompiled operator and conversion execute to 42");
        }
    }
}

void testPrecompiledMutableStaticFieldContract(TestContext& tests, const std::filesystem::path& root)
{
    const auto contractRoot = root / "PrecompiledMutableStaticField";
    const auto producer = contractRoot / "Producer";
    const auto products = contractRoot / "Products";
    const std::string producerSource = R"NS(
namespace SurfaceParity
{
    public class State
    {
        public static int Value = 40;
    }
}
)NS";

    for (const bool dynamic : {false, true})
    {
        writeProject(producer,
                     "MutableStaticField",
                     dynamic ? "SharedLibrary" : "StaticLibrary",
                     producerSource);
        for (const bool optimize : {false, true})
        {
            const std::string productName = std::string(dynamic ? "Dll" : "Static") +
                (optimize ? "O2" : "O0");
            const auto productDirectory = products / productName;
            std::filesystem::create_directories(productDirectory);
            const auto library = productDirectory / (dynamic ? "MutableStaticField.so" : "MutableStaticField.a");
            const auto runtime = productDirectory / "MutableStaticField.so";
            std::string output;
            std::string error;
            const ExitCode producerResult = emitLibrary(dynamic ? "--emit-project-oop-so" : "--emit-project-oop-lib",
                                                         producer / "MutableStaticField.nsproj",
                                                         dynamic ? runtime : library,
                                                         output,
                                                         error,
                                                         optimize);
            tests.expect(producerResult == ExitCode::Success,
                         productName + " producer publishes mutable static storage accessor (" + error + ")");
            if (producerResult != ExitCode::Success) continue;

            output.clear();
            error.clear();
            tests.expect(verifyLibraryArtifacts(productDirectory / "MutableStaticField.nsmeta",
                                                library,
                                                dynamic ? runtime : std::filesystem::path(),
                                                output,
                                                error) == ExitCode::Success,
                         productName + " mutable static field artifacts verify as one contract (" + error + ")");

            const auto consumer = contractRoot / ("Consumer" + productName);
            writeFile(consumer / "Main.ns", R"NS(
using SurfaceParity;

public class Program
{
    public static int Main()
    {
        int initial = State.Value;
        State.Value = initial + 2;
        return State.Value;
    }
}
)NS");
            const std::string runtimeAttribute = dynamic
                ? " Runtime=\"../Products/" + productName + "/MutableStaticField.so\""
                : std::string();
            writeFile(consumer / "Consumer.nsproj",
                      "<Project><PropertyGroup><Name>MutableStaticFieldConsumer</Name>"
                      "<OutputType>Exe</OutputType></PropertyGroup><ItemGroup>"
                      "<Compile Include=\"**/*.ns\"/>"
                      "<LibraryReference Include=\"../Products/" + productName +
                          "/MutableStaticField" + std::string(dynamic ? ".so" : ".a") + "\"" + runtimeAttribute + "/>"
                      "</ItemGroup></Project>");
            output.clear();
            error.clear();
            const auto executable = consumer / "Consumer.exe";
            const ExitCode consumerResult = emitLibrary("--emit-project-oop-exe",
                                                         consumer / "Consumer.nsproj",
                                                         executable,
                                                         output,
                                                         error,
                                                         optimize);
            tests.expect(consumerResult == ExitCode::Success,
                         productName + " consumer reads and writes producer-owned static storage (" + error + ")");
            if (consumerResult == ExitCode::Success)
                tests.expect(runExecutable(executable, {productDirectory}) == 42,
                             productName + " mutable static field preserves one producer-owned value");
        }
    }
}

void testPrecompiledImplicitClassConstructionContract(TestContext& tests, const std::filesystem::path& root)
{
    const auto contractRoot = root / "PrecompiledImplicitClassConstruction";
    const auto producer = contractRoot / "Producer";
    const auto products = contractRoot / "Products";
    const std::string producerSource = R"NS(
namespace SurfaceParity
{
    public class Initialized
    {
        public int Value = 42;
    }

    public class ZeroInitialized
    {
        public int Value;
    }
}
)NS";

    for (const bool dynamic : {false, true})
    {
        writeProject(producer,
                     "ImplicitClassConstruction",
                     dynamic ? "SharedLibrary" : "StaticLibrary",
                     producerSource);
        for (const bool optimize : {false, true})
        {
            const std::string productName = std::string(dynamic ? "Dll" : "Static") +
                (optimize ? "O2" : "O0");
            const auto productDirectory = products / productName;
            std::filesystem::create_directories(productDirectory);
            const auto library = productDirectory / (dynamic ? "ImplicitClassConstruction.so" : "ImplicitClassConstruction.a");
            const auto runtime = productDirectory / "ImplicitClassConstruction.so";
            std::string output;
            std::string error;
            const ExitCode producerResult = emitLibrary(dynamic ? "--emit-project-oop-so" : "--emit-project-oop-lib",
                                                         producer / "ImplicitClassConstruction.nsproj",
                                                         dynamic ? runtime : library,
                                                         output,
                                                         error,
                                                         optimize);
            tests.expect(producerResult == ExitCode::Success,
                         productName + " producer publishes implicit class constructors (" + error + ")");
            if (producerResult != ExitCode::Success) continue;

            output.clear();
            error.clear();
            tests.expect(verifyLibraryArtifacts(productDirectory / "ImplicitClassConstruction.nsmeta",
                                                library,
                                                dynamic ? runtime : std::filesystem::path(),
                                                output,
                                                error) == ExitCode::Success,
                         productName + " implicit class artifacts verify as one contract (" + error + ")");

            const auto consumer = contractRoot / ("Consumer" + productName);
            writeFile(consumer / "Main.ns", R"NS(
using SurfaceParity;

public class Program
{
    public static int Main()
    {
        raii Initialized initialized = new Initialized();
        raii ZeroInitialized zero = new ZeroInitialized();
        int result = initialized.Value + zero.Value;


        return result;
    }
}
)NS");
            const std::string runtimeAttribute = dynamic
                ? " Runtime=\"../Products/" + productName + "/ImplicitClassConstruction.so\""
                : std::string();
            writeFile(consumer / "Consumer.nsproj",
                      "<Project><PropertyGroup><Name>ImplicitClassConstructionConsumer</Name>"
                      "<OutputType>Exe</OutputType></PropertyGroup><ItemGroup>"
                      "<Compile Include=\"**/*.ns\"/>"
                      "<LibraryReference Include=\"../Products/" + productName +
                          "/ImplicitClassConstruction" + std::string(dynamic ? ".so" : ".a") + "\"" + runtimeAttribute + "/>"
                      "</ItemGroup></Project>");
            output.clear();
            error.clear();
            const auto executable = consumer / "Consumer.exe";
            const ExitCode consumerResult = emitLibrary("--emit-project-oop-exe",
                                                         consumer / "Consumer.nsproj",
                                                         executable,
                                                         output,
                                                         error,
                                                         optimize);
            tests.expect(consumerResult == ExitCode::Success,
                         productName + " consumer materializes both implicit construction shapes (" + error + ")");
            if (consumerResult == ExitCode::Success)
                tests.expect(runExecutable(executable, {productDirectory}) == 42,
                             productName + " implicit constructors preserve initialized and zeroed fields");
        }
    }
}

void testPrecompiledNestedTypeContract(TestContext& tests, const std::filesystem::path& root)
{
    const auto contractRoot = root / "PrecompiledNestedType";
    const auto producer = contractRoot / "Producer";
    const auto products = contractRoot / "Products";
    const std::string producerSource = R"NS(
namespace SurfaceParity
{
    public class Outer
    {
        public struct Inner
        {
            public int Number;
        }

        public static Inner Create()
        {
            Inner result;
            result.Number = 42;
            return result;
        }
    }
}
)NS";

    for (const bool dynamic : {false, true})
    {
        writeProject(producer, "NestedType", dynamic ? "SharedLibrary" : "StaticLibrary", producerSource);
        for (const bool optimize : {false, true})
        {
            const std::string productName = std::string(dynamic ? "Dll" : "Static") +
                (optimize ? "O2" : "O0");
            const auto productDirectory = products / productName;
            std::filesystem::create_directories(productDirectory);
            const auto library = productDirectory / (dynamic ? "NestedType.so" : "NestedType.a");
            const auto runtime = productDirectory / "NestedType.so";
            std::string output;
            std::string error;
            const ExitCode producerResult = emitLibrary(dynamic ? "--emit-project-oop-so" : "--emit-project-oop-lib",
                                                         producer / "NestedType.nsproj",
                                                         dynamic ? runtime : library,
                                                         output,
                                                         error,
                                                         optimize);
            tests.expect(producerResult == ExitCode::Success,
                         productName + " producer preserves the nested nominal identity (" + error + ")");
            if (producerResult != ExitCode::Success) continue;

            output.clear();
            error.clear();
            tests.expect(verifyLibraryArtifacts(productDirectory / "NestedType.nsmeta",
                                                library,
                                                dynamic ? runtime : std::filesystem::path(),
                                                output,
                                                error) == ExitCode::Success,
                         productName + " nested-type artifacts verify as one contract (" + error + ")");

            const auto consumer = contractRoot / ("Consumer" + productName);
            writeFile(consumer / "Main.ns", R"NS(
using SurfaceParity;

public class Program
{
    public static int Main()
    {
        Outer.Inner value = Outer.Create();
        return value.Number;
    }
}
)NS");
            const std::string runtimeAttribute = dynamic
                ? " Runtime=\"../Products/" + productName + "/NestedType.so\""
                : std::string();
            writeFile(consumer / "Consumer.nsproj",
                      "<Project><PropertyGroup><Name>NestedTypeConsumer</Name>"
                      "<OutputType>Exe</OutputType></PropertyGroup><ItemGroup>"
                      "<Compile Include=\"**/*.ns\"/>"
                      "<LibraryReference Include=\"../Products/" + productName +
                          "/NestedType" + std::string(dynamic ? ".so" : ".a") + "\"" + runtimeAttribute + "/>"
                      "</ItemGroup></Project>");
            output.clear();
            error.clear();
            const auto executable = consumer / "Consumer.exe";
            const ExitCode consumerResult = emitLibrary("--emit-project-oop-exe",
                                                         consumer / "Consumer.nsproj",
                                                         executable,
                                                         output,
                                                         error,
                                                         optimize);
            tests.expect(consumerResult == ExitCode::Success,
                         productName + " consumer resolves Outer.Inner without flattening it (" + error + ")");
            if (consumerResult == ExitCode::Success)
                tests.expect(runExecutable(executable, {productDirectory}) == 42,
                             productName + " nested type contract executes to 42");
        }
    }
}

void testPrecompiledExternCImportContract(TestContext& tests, const std::filesystem::path& root)
{
    const auto contractRoot = root / "PrecompiledExternCImport";
    const auto producer = contractRoot / "Producer";
    const auto products = contractRoot / "Products";
    const std::string producerSource = R"NS(
namespace SurfaceParity
{
    public class Kernel
    {
        // Linux: an import of the C library stands for the kernel32 import of the Windows tree.
        extern C from "libc.so.6"
        {
            public int getpid();
        }
    }

    public class ProducerAnchor
    {
        public static int Touch() { return 0; }
    }
}
)NS";

    for (const bool dynamic : {false, true})
    {
        writeProject(producer,
                     "ExternCImport",
                     dynamic ? "SharedLibrary" : "StaticLibrary",
                     producerSource);
        for (const bool optimize : {false, true})
        {
            const std::string productName = std::string(dynamic ? "Dll" : "Static") +
                (optimize ? "O2" : "O0");
            const auto productDirectory = products / productName;
            std::filesystem::create_directories(productDirectory);
            const auto library = productDirectory / (dynamic ? "ExternCImport.so" : "ExternCImport.a");
            const auto runtime = productDirectory / "ExternCImport.so";
            std::string output;
            std::string error;
            const ExitCode producerResult = emitLibrary(dynamic ? "--emit-project-oop-so" : "--emit-project-oop-lib",
                                                         producer / "ExternCImport.nsproj",
                                                         dynamic ? runtime : library,
                                                         output,
                                                         error,
                                                         optimize);
            tests.expect(producerResult == ExitCode::Success,
                         productName + " producer records the external DLL import (" + error + ")");
            if (producerResult != ExitCode::Success) continue;

            output.clear();
            error.clear();
            tests.expect(verifyLibraryArtifacts(productDirectory / "ExternCImport.nsmeta",
                                                library,
                                                dynamic ? runtime : std::filesystem::path(),
                                                output,
                                                error) == ExitCode::Success,
                         productName + " extern-C artifacts verify as one contract (" + error + ")");

            const auto consumer = contractRoot / ("Consumer" + productName);
            writeFile(consumer / "Main.ns", R"NS(
using SurfaceParity;

public class Program
{
    public static int Main()
    {
        return Kernel.getpid() == 0 ? 1 : 42 + ProducerAnchor.Touch();
    }
}
)NS");
            const std::string runtimeAttribute = dynamic
                ? " Runtime=\"../Products/" + productName + "/ExternCImport.so\""
                : std::string();
            writeFile(consumer / "Consumer.nsproj",
                      "<Project><PropertyGroup><Name>ExternCImportConsumer</Name>"
                      "<OutputType>Exe</OutputType></PropertyGroup><ItemGroup>"
                      "<Compile Include=\"**/*.ns\"/>"
                      "<LibraryReference Include=\"../Products/" + productName +
                          "/ExternCImport" + std::string(dynamic ? ".so" : ".a") + "\"" + runtimeAttribute + "/>"
                      "</ItemGroup></Project>");
            output.clear();
            error.clear();
            const auto executable = consumer / "Consumer.exe";
            const ExitCode consumerResult = emitLibrary("--emit-project-oop-exe",
                                                         consumer / "Consumer.nsproj",
                                                         executable,
                                                         output,
                                                         error,
                                                         optimize);
            tests.expect(consumerResult == ExitCode::Success,
                         productName + " consumer rebuilds extern C from libc.so.6 (" + error + ")");
            if (consumerResult == ExitCode::Success)
                tests.expect(runExecutable(executable, {productDirectory}) == 42,
                             productName + " precompiled extern C import executes to 42");
        }
    }
}

void testMetadataOnlyDllContract(TestContext& tests, const std::filesystem::path& root)
{
    const auto contractRoot = root / "MetadataOnlyDll";
    const auto producer = contractRoot / "Producer";
    const auto products = contractRoot / "Products";
    writeProject(producer, "MetadataOnly", "SharedLibrary", R"NS(
namespace SurfaceParity
{
    public enum Mode
    {
        Zero = 0
    }

    public struct Box<T>
    {
        public T Value;
    }

    public interface IValue
    {
        int Read();
    }

    public static class Algorithms
    {
        public static int Invoke<T>(T value) where T : class, IValue
        {
            return value.Read();
        }
    }

}

)NS");

    for (const bool optimize : {false, true})
    {
        const std::string level = optimize ? "O2" : "O0";
        const auto productDirectory = products / level;
        std::filesystem::create_directories(productDirectory);
        const auto library = productDirectory / "MetadataOnly.so";
        const auto runtime = productDirectory / "MetadataOnly.so";
        std::string output;
        std::string error;
        const ExitCode producerResult = emitLibrary("--emit-project-oop-so",
                                                     producer / "MetadataOnly.nsproj",
                                                     runtime,
                                                     output,
                                                     error,
                                                     optimize);
        tests.expect(producerResult == ExitCode::Success,
                     "metadata-only DLL emits without inventing a public export at " + level + " (" + error + ")");
        if (producerResult != ExitCode::Success) continue;

        ElfImageVerifier peVerifier;
        tests.expect(peVerifier.verifyDynamicLibrary(runtime) && peVerifier.info().exportedSymbols.empty(),
                     "metadata-only shared library has a valid ELF image and zero fabricated exports at " + level);
        output.clear();
        error.clear();
        tests.expect(verifyLibraryArtifacts(productDirectory / "MetadataOnly.nsmeta",
                                            library,
                                            runtime,
                                            output,
                                            error) == ExitCode::Success,
                     "metadata-only shared library and NSMETA verify together at " + level + " (" + error + ")");

        const auto consumer = contractRoot / ("Consumer" + level);
        writeFile(consumer / "Main.ns", R"NS(
using SurfaceParity;

public class Item : IValue
{
    public int Read() { return 42; }
}

public class Program
{
    public static int Main()
    {
        Box<int> value;
        raii Item item = new Item();
        value.Value = Algorithms.Invoke<Item>(item);
        return value.Value + (int)Mode.Zero;
    }
}
)NS");
        writeFile(consumer / "Consumer.nsproj",
                  "<Project><PropertyGroup><Name>MetadataOnlyConsumer</Name>"
                  "<OutputType>Exe</OutputType></PropertyGroup><ItemGroup>"
                  "<Compile Include=\"**/*.ns\"/>"
                  "<LibraryReference Include=\"../Products/" + level + "/MetadataOnly.so\"/>"
                  "</ItemGroup></Project>");
        output.clear();
        error.clear();
        const auto executable = consumer / "Consumer.exe";
        const ExitCode consumerResult = emitLibrary("--emit-project-oop-exe",
                                                     consumer / "Consumer.nsproj",
                                                     executable,
                                                     output,
                                                     error,
                                                     optimize);
        tests.expect(consumerResult == ExitCode::Success,
                     "metadata-only LibraryReference materializes enum, generic struct, and generic method at " +
                         level + " (" + error + ")");
        if (consumerResult == ExitCode::Success)
            tests.expect(runExecutable(executable, {productDirectory}) == 42,
                         "metadata-only DLL contract executes to 42 at " + level);
    }

    const auto genericOnlyProducer = contractRoot / "GenericOnlyProducer";
    writeProject(genericOnlyProducer, "GenericOnly", "SharedLibrary", R"NS(
namespace SurfaceParity
{
    public struct OnlyBox<T>
    {
        public T Value;
    }
}
)NS");
    for (const bool optimize : {false, true})
    {
        const std::string level = optimize ? "O2" : "O0";
        const auto productDirectory = products / ("GenericOnly" + level);
        std::filesystem::create_directories(productDirectory);
        const auto runtime = productDirectory / "GenericOnly.so";
        const auto library = productDirectory / "GenericOnly.so";
        std::string output;
        std::string error;
        const ExitCode producerResult = emitLibrary("--emit-project-oop-so",
                                                     genericOnlyProducer / "GenericOnly.nsproj",
                                                     runtime,
                                                     output,
                                                     error,
                                                     optimize);
        tests.expect(producerResult == ExitCode::Success,
                     "DLL containing only a public generic struct emits at " + level + " (" + error + ")");
        if (producerResult != ExitCode::Success) continue;

        ElfImageVerifier peVerifier;
        tests.expect(peVerifier.verifyDynamicLibrary(runtime) && peVerifier.info().exportedSymbols.empty(),
                     "generic-struct-only DLL has zero fabricated exports at " + level);
        output.clear();
        error.clear();
        tests.expect(verifyLibraryArtifacts(productDirectory / "GenericOnly.nsmeta",
                                            library,
                                            runtime,
                                            output,
                                            error) == ExitCode::Success,
                     "generic-struct-only DLL contract verifies at " + level + " (" + error + ")");

        const auto consumer = contractRoot / ("GenericOnlyConsumer" + level);
        writeFile(consumer / "Main.ns", R"NS(
using SurfaceParity;

public class Program
{
    public static int Main()
    {
        OnlyBox<int> value;
        value.Value = 42;
        return value.Value;
    }
}
)NS");
        writeFile(consumer / "Consumer.nsproj",
                  "<Project><PropertyGroup><Name>GenericOnlyConsumer</Name>"
                  "<OutputType>Exe</OutputType></PropertyGroup><ItemGroup>"
                  "<Compile Include=\"**/*.ns\"/>"
                  "<LibraryReference Include=\"../Products/GenericOnly" + level + "/GenericOnly.so\"/>"
                  "</ItemGroup></Project>");
        output.clear();
        error.clear();
        const auto executable = consumer / "Consumer.exe";
        const ExitCode consumerResult = emitLibrary("--emit-project-oop-exe",
                                                     consumer / "Consumer.nsproj",
                                                     executable,
                                                     output,
                                                     error,
                                                     optimize);
        tests.expect(consumerResult == ExitCode::Success,
                     "generic-struct-only LibraryReference materializes at " + level + " (" + error + ")");
        if (consumerResult == ExitCode::Success)
            tests.expect(runExecutable(executable, {productDirectory}) == 42,
                         "generic-struct-only DLL contract executes to 42 at " + level);
    }
}

void testSynthesizedSymbolHygiene(TestContext& tests, const std::filesystem::path& root)
{
    const auto hygieneRoot = root / "SynthesizedSymbolHygiene";
    const auto first = hygieneRoot / "First";
    const auto second = hygieneRoot / "Second";
    writeProject(first, "FirstLibrary", "StaticLibrary", R"NS(
namespace FirstContract
{
    public static class State
    {
        public static int Value = 20;
        public static string Label = "First";
        public static int Read() { return Label == "First" ? Value : 1; }
    }
}
)NS");
    writeProject(second, "SecondLibrary", "StaticLibrary", R"NS(
namespace SecondContract
{
    public static class State
    {
        public static int Value = 22;
        public static string Label = "Second";
        public static int Read() { return Label == "Second" ? Value : 1; }
    }
}
)NS");

    for (const bool optimize : {false, true})
    {
        const std::string level = optimize ? "O2" : "O0";
        const auto products = hygieneRoot / ("Products" + level);
        std::filesystem::create_directories(products);
        const auto firstLibrary = products / "FirstLibrary.a";
        const auto secondLibrary = products / "SecondLibrary.a";
        std::string output;
        std::string error;
        const ExitCode firstResult = emitLibrary("--emit-project-oop-lib",
                                                 first / "FirstLibrary.nsproj",
                                                 firstLibrary,
                                                 output,
                                                 error,
                                                 optimize);
        tests.expect(firstResult == ExitCode::Success,
                     "first synthesized-symbol hygiene library emits at " + level + " (" + error + ")");
        output.clear();
        error.clear();
        const ExitCode secondResult = emitLibrary("--emit-project-oop-lib",
                                                  second / "SecondLibrary.nsproj",
                                                  secondLibrary,
                                                  output,
                                                  error,
                                                  optimize);
        tests.expect(secondResult == ExitCode::Success,
                     "second synthesized-symbol hygiene library emits at " + level + " (" + error + ")");
        if (firstResult != ExitCode::Success || secondResult != ExitCode::Success) continue;

        const auto consumer = hygieneRoot / ("Consumer" + level);
        writeFile(consumer / "Main.ns", R"NS(
public class Program
{
    public static int Main()
    {
        return FirstContract.State.Read() + SecondContract.State.Read();
    }
}
)NS");
        writeFile(consumer / "Consumer.nsproj",
                  "<Project><PropertyGroup><Name>HygieneConsumer</Name>"
                  "<OutputType>Exe</OutputType></PropertyGroup><ItemGroup>"
                  "<Compile Include=\"**/*.ns\"/>"
                  "<LibraryReference Include=\"../Products" + level + "/FirstLibrary.a\"/>"
                  "<LibraryReference Include=\"../Products" + level + "/SecondLibrary.a\"/>"
                  "</ItemGroup></Project>");
        output.clear();
        error.clear();
        const auto executable = consumer / "Consumer.exe";
        const ExitCode consumerResult = emitLibrary("--emit-project-oop-exe",
                                                     consumer / "Consumer.nsproj",
                                                     executable,
                                                     output,
                                                     error,
                                                     optimize);
        tests.expect(consumerResult == ExitCode::Success,
                     "independent synthesized symbols link together at " + level + " (" + error + ")");
        if (consumerResult == ExitCode::Success)
            tests.expect(runExecutable(executable) == 42,
                         "two libraries with static initialization and strings execute to 42 at " + level);
    }
}

void testReusableTemplateClosureAcrossLibraries(TestContext& tests,
                                                const std::filesystem::path& root)
{
    const auto closureRoot = root / "ReusableTemplateClosureAcrossLibraries";
    const auto dependency = closureRoot / "Dependency";
    const auto facade = closureRoot / "Facade";
    const auto consumer = closureRoot / "Consumer";
    writeProject(dependency, "ClosureB", "StaticLibrary", R"NS(
namespace Dependency
{
    public class Helpers
    {
        private static T Core<T>(T value) { return value; }
        public static T Echo<T>(T value) { return Core<T>(value); }
    }
}
)NS");
    writeFile(facade / "Api.ns", R"NS(
namespace Facade
{
    public class Api
    {
        public static T Forward<T>(T value)
        {
            return Dependency.Helpers.Echo<T>(value);
        }
    }
}
)NS");
    writeFile(facade / "ClosureA.nsproj",
              "<Project><PropertyGroup><Name>ClosureA</Name>"
              "<OutputType>StaticLibrary</OutputType></PropertyGroup><ItemGroup>"
              "<Compile Include=\"**/*.ns\"/>"
              "<LibraryReference Include=\"../Dependency/ClosureB.a\"/>"
              "</ItemGroup></Project>");
    writeFile(consumer / "Main.ns", R"NS(
public struct ConsumerValue
{
    public int Number;
}

public class Program
{
    public static int Main()
    {
        ConsumerValue value;
        value.Number = 42;
        return Facade.Api.Forward<ConsumerValue>(value).Number;
    }
}
)NS");
    writeFile(consumer / "Consumer.nsproj",
              "<Project><PropertyGroup><Name>ClosureConsumer</Name>"
              "<OutputType>Exe</OutputType></PropertyGroup><ItemGroup>"
              "<Compile Include=\"**/*.ns\"/>"
              "<LibraryReference Include=\"../Dependency/ClosureB.a\"/>"
              "<LibraryReference Include=\"../Facade/ClosureA.a\"/>"
              "</ItemGroup></Project>");

    std::string output;
    std::string error;
    const auto dependencyLibrary = dependency / "ClosureB.a";
    tests.expect(emitLibrary("--emit-project-oop-lib",
                             dependency / "ClosureB.nsproj",
                             dependencyLibrary,
                             output,
                             error,
                             false) == ExitCode::Success,
                 "dependency library publishes a public template and its private closure (" +
                     error + ")");
    output.clear();
    error.clear();
    const auto facadeLibrary = facade / "ClosureA.a";
    tests.expect(emitLibrary("--emit-project-oop-lib",
                             facade / "ClosureA.nsproj",
                             facadeLibrary,
                             output,
                             error,
                             false) == ExitCode::Success,
                 "facade library records a reusable template dependency owned by another "
                 "NSMETA module (" + error + ")");
    output.clear();
    error.clear();
    tests.expect(verifyLibraryArtifacts(dependency / "ClosureB.nsmeta",
                                        dependencyLibrary,
                                        output,
                                        error) == ExitCode::Success,
                 "dependency template closure verifies before publication (" + error + ")");
    output.clear();
    error.clear();
    tests.expect(verifyLibraryArtifacts(facade / "ClosureA.nsmeta",
                                        facadeLibrary,
                                        output,
                                        error) == ExitCode::Success,
                 "external template edge does not become a false same-module closure failure (" +
                     error + ")");

    for (const bool optimize : {false, true})
    {
        output.clear();
        error.clear();
        const auto executable = consumer / (optimize ? "ConsumerO2.exe" : "ConsumerO0.exe");
        const ExitCode result = emitLibrary("--emit-project-oop-exe",
                                            consumer / "Consumer.nsproj",
                                            executable,
                                            output,
                                            error,
                                            optimize);
        tests.expect(result == ExitCode::Success,
                     std::string("consumer materializes A -> B -> private helper with a type "
                                 "declared only by the consumer at ") +
                         (optimize ? "O2 (" : "O0 (") + error + ")");
        if (result == ExitCode::Success)
            tests.expect(runExecutable(executable) == 42,
                         std::string("cross-library reusable template closure executes to 42 at ") +
                             (optimize ? "O2" : "O0"));
    }
}

void testPrecompiledLibraryReferences(TestContext& tests, const std::filesystem::path& root)
{
    // C8's optional Object root must remain usable when it arrives through NSMETA. The consumer's
    // Program has no explicit base, so the inheritance model attaches the imported Object and the
    // LLVM descriptor must resolve it through the producer's PE-safe descriptor accessor.
    const auto objectRoot = root / "PrecompiledObjectRoot";
    const auto objectProducer = objectRoot / "Producer";
    const auto objectConsumer = objectRoot / "Consumer";
    writeProject(objectProducer, "ObjectProducer", "StaticLibrary", R"NS(
namespace NativeSharp.Core
{
    public class Object { }
    public class MathUtil
    {
        public static int Max(int left, int right) { return left > right ? left : right; }
    }
}
)NS");
    std::string output;
    std::string error;
    const auto objectLibrary = objectProducer / "ObjectProducer.a";
    const ExitCode objectProducerResult = emitLibrary(
        "--emit-project-oop-lib",
        objectProducer / "ObjectProducer.nsproj",
        objectLibrary,
        output,
        error,
        false);
    tests.expect(objectProducerResult == ExitCode::Success,
                 "precompiled Object-root producer emits its static archive and NSMETA (" + error + ")");
    writeFile(objectConsumer / "Main.ns", R"NS(
namespace Consumer
{
    using NativeSharp.Core;
    public class Program
    {
        public static int Main() { return MathUtil.Max(4, 42); }
    }
}
)NS");
    writeFile(objectConsumer / "ObjectConsumer.nsproj",
              "<Project><PropertyGroup><Name>ObjectConsumer</Name><OutputType>Exe</OutputType>"
              "</PropertyGroup><ItemGroup><Compile Include=\"**/*.ns\"/>"
              "<LibraryReference Include=\"../Producer/ObjectProducer.a\"/>"
              "</ItemGroup></Project>");
    output.clear();
    error.clear();
    const auto objectExecutable = objectConsumer / "ObjectConsumer.exe";
    const ExitCode objectConsumerResult = emitLibrary(
        "--emit-project-oop-exe",
        objectConsumer / "ObjectConsumer.nsproj",
        objectExecutable,
        output,
        error,
        false);
    tests.expect(objectConsumerResult == ExitCode::Success,
                 "consumer resolves its implicit precompiled Object base through the published "
                 "descriptor accessor (" + error + ")");
    if (objectConsumerResult == ExitCode::Success)
        tests.expect(runExecutable(objectExecutable) == 42,
                     "consumer with an implicit precompiled Object base executes to 42");

    const std::string producerSource = R"NS(
namespace NativeSharp.Core
{
    public class Exception { }
}
using NativeSharp.Core;

namespace Precompiled
{
    public class NativeSupport
    {
        extern C
        {
            public void Copy(void* destination, void* source, long count);
        }
    }

    public struct Pair
    {
        public int X;
        public int Y;

        public int Sum() { return X + Y; }
        public void Offset(int delta) { X += delta; }
    }

    public union Overlay
    {
        public int Number;
        public float Floating;
    }

    public pack(1) size(5) struct Packed
    {
        public byte Tag;
        public int Value;
    }

    public pack(1) size(13) struct Packet
    {
        public Packed Header;
        public long Tail;
    }

    public enum Mode : byte
    {
        Zero = 0,
        Active = 1
    }

    public extern C delegate int Transform(int value);
    public delegate int ManagedTransform(int value);

    public class ManagedCallbacks
    {
        private int Bias;

        public ManagedCallbacks(int bias) { Bias = bias; }
        public int Add(int value) { return value + Bias; }
        private static int PlusTwo(int value) { return value + 2; }

        public static owned ManagedTransform MakeStatic() { return ManagedCallbacks.PlusTwo; }
        public static owned ManagedTransform MakeClosure(int bias) { return value => value + bias; }
        public static owned ManagedTransform MakeInstance(owned ManagedCallbacks target)
        {
            return move(target.Add);
        }
        public static int Invoke(borrowed ManagedTransform callback, int value)
        {
            return callback(value);
        }
    }

    public class Problem : Exception
    {
        public int Code;
        public Problem(int code) { Code = code; }
    }

    public class CrossModuleExceptions
    {
        public static void Raise(owned Problem problem) throws Precompiled.Problem { throw move(problem); }
    }

    public class Counter
    {
        private int Value;

        public Counter(int value) { Value = value; }
        public int Add(int delta) { Value += delta; return Value; }
        public int Read() { return Value; }
    }

    public interface IScore
    {
        public int Score();
    }

    public abstract class CounterBase
    {
        protected int Value;

        public CounterBase(int value) { Value = value; }
        public virtual int Score() { return Value; }
    }

    public sealed class BonusCounter : CounterBase, IScore
    {
        public BonusCounter(int value) : base(value) { }
        public override int Score() { return Value + 2; }
    }

    public class Objects
    {
        public static owned Counter Create(int value) { return new Counter(value); }
        public static int Read(borrowed Counter value) { return value.Read(); }
        public static void Destroy(owned Counter value) { }
    }

    public class Lifetime
    {
        private static int DestroyedCount;
        public static void Reset() { DestroyedCount = 0; }
        public static void Record() { DestroyedCount += 1; }
        public static int Destroyed() { return DestroyedCount; }
    }

    public class Tracked
    {
        public Tracked() { }
        ~Tracked() { Lifetime.Record(); }
    }

    public class Callbacks
    {
        public static int Invoke(Transform callback, int value) { return callback(value); }
    }

    public class Math
    {
        public static export extern C int Add(int left, int right = 22) { return left + right; }
        public static int Blend(int left, int right = 22) { return left + right; }
        public static long Blend(long left, long right) { return left + right; }
        public static Pair Echo(Pair value) { return value; }
        public static int ReadOverlay(Overlay value) { return value.Number; }
        public static Packet EchoPacket(Packet value) { return value; }
        public static Mode EchoMode(Mode value) { return value; }
        public static void Bump(ref int value) { value += 1; }
        public static void Assign(out int value) { value = 0; }
        public static int Read(in int value) { return value; }
        private static int Hidden(int value) { return value + 1; }
    }

    public static class Utility
    {
        public static int Answer() { return 42; }
    }

    public struct Box<T>
    {
        public T Value;
        public T Read() { return Value; }
    }

    public class GenericAlgorithms
    {
        private static T ClosureLeaf<T>(T value) { return value; }
        private static T ClosureMiddle<T>(T value) { return ClosureLeaf<T>(value); }
        public static T ClosureRoot<T>(T value) { return ClosureMiddle<T>(value); }
        public static T Identity<T>(T value) { return value; }
        public static int Pick<T>(T value) { return 1; }
        public static int Pick<T>(T[] values) { return 2; }
        public static int AddDefault<T>(T value, int extra = 2) { return extra; }
        public static owned T Transfer<T>(owned T value) where T : class
        {
            return move(value);
        }
        private static T Secret<T>(T value) { return value; }
        public static int ScoreOf<T>(borrowed T value) where T : IScore
        {
            return value.Score();
        }
        public static int Warm()
        {
            Box<int> box;
            box.Value = Identity<int>(1);
            return box.Read();
        }
    }

    public class ClosureOuter
    {
        public static class NestedAlgorithms
        {
            private static T NestedLeaf<T>(T value) { return value; }
            public static T NestedRoot<T>(T value) { return NestedLeaf<T>(value); }
        }
    }
}
)NS";
    const std::string consumerSource = R"NS(
namespace Consumer
{
    public class NativeMath
    {
        extern C { public int Add(int left, int right); }
    }

    public class Program
    {
        public static int Main() { return NativeMath.Add(20, 22); }
    }
}
)NS";

    const auto staticRoot = root / "PrecompiledStatic";
    const auto staticProducer = staticRoot / "Producer";
    const auto staticConsumer = staticRoot / "Consumer";
    writeProject(staticProducer, "StaticProducer", "StaticLibrary", producerSource);
    const auto staticLibrary = staticProducer / "NativeMath.a";
    tests.expect(
        emitLibrary(
            "--emit-project-oop-lib", staticProducer / "StaticProducer.nsproj", staticLibrary, output, error, true) ==
            ExitCode::Success,
        "1.0.1 precompiled static-library producer emits the archive and metadata (" + error + output + ")");
    TargetArchiveVerifier precompiledArchiveVerifier;
    tests.expect(precompiledArchiveVerifier.verify(staticLibrary) &&
                     contains(precompiledArchiveVerifier.info().symbolNames, "Add"),
                 "ELF archive index exposes the C ABI symbol published by metadata");
    writeFile(staticConsumer / "Main.ns", consumerSource);
    writeFile(staticConsumer / "StaticConsumer.nsproj",
              "<Project><PropertyGroup><Name>StaticConsumer</"
              "Name><OutputType>Exe</OutputType>"
              "</PropertyGroup><ItemGroup><Compile Include=\"**/*.ns\"/>"
              "<LibraryReference Include=\"../Producer/NativeMath.a\"/>"
              "</ItemGroup></Project>");
    output.clear();
    error.clear();
    const auto staticExecutable = staticConsumer / "StaticConsumer.exe";
    const ExitCode staticResult = emitLibrary(
        "--emit-project-oop-exe", staticConsumer / "StaticConsumer.nsproj", staticExecutable, output, error, true);
    tests.expect(staticResult == ExitCode::Success,
                 "consumer links a NativeSharp static library from "
                 "LibraryReference without --link-lib (" +
                     error + ")");
    // Linux: the executable report names its link inputs "link-libraries".
    tests.expect(output.find("link-libraries: 1") != std::string::npos,
                 "static consumer reports one validated project library reference");
    if (staticResult == ExitCode::Success)
    {
        tests.expect(runExecutable(staticExecutable) == 42,
                     "separate static-library producer/consumer executes through "
                     "the published C ABI");
    }

    const auto duplicateModuleProducer = staticRoot / "DuplicateModuleProducer";
    writeProject(duplicateModuleProducer, "StaticProducer", "StaticLibrary", R"NS(
namespace DuplicateContract
{
    public class Service { public static int Answer() { return 42; } }
}
)NS");
    output.clear();
    error.clear();
    tests.expect(emitLibrary("--emit-project-oop-lib",
                             duplicateModuleProducer / "StaticProducer.nsproj",
                             duplicateModuleProducer / "DuplicateModule.a",
                             output,
                             error,
                             true) == ExitCode::Success,
                 "P6 duplicate-module fixture emits a valid archive with an independently signed contract");
    const auto duplicateModuleConsumer = staticRoot / "DuplicateModuleConsumer";
    writeFile(duplicateModuleConsumer / "Main.ns", consumerSource);
    writeFile(duplicateModuleConsumer / "DuplicateModuleConsumer.nsproj",
              "<Project><PropertyGroup><Name>DuplicateModuleConsumer</Name>"
              "<OutputType>Exe</OutputType></PropertyGroup><ItemGroup>"
              "<Compile Include=\"**/*.ns\"/>"
              "<LibraryReference Include=\"../Producer/NativeMath.a\"/>"
              "<LibraryReference Include=\"../DuplicateModuleProducer/DuplicateModule.a\"/>"
              "</ItemGroup></Project>");
    output.clear();
    error.clear();
    const auto duplicateModuleExecutable = duplicateModuleConsumer / "DuplicateModuleConsumer.exe";
    tests.expect(emitLibrary("--emit-project-oop-exe",
                             duplicateModuleConsumer / "DuplicateModuleConsumer.nsproj",
                             duplicateModuleExecutable,
                             output,
                             error,
                             true) == ExitCode::CompilationError,
                 "P6 rejects two precompiled products with the same canonical module identity");
    tests.expect(error.find("precompiled module 'StaticProducer' was explicitly referenced with incompatible artifacts") !=
                     std::string::npos,
                  "P6 duplicate-module diagnostic names the conflicting canonical identity and artifacts");
    tests.expect(!std::filesystem::exists(duplicateModuleExecutable),
                 "P6 duplicate-module rejection leaves no partial executable");

    const auto automaticStaticConsumer = staticRoot / "AutomaticConsumer";
    writeFile(automaticStaticConsumer / "Main.ns", R"NS(
namespace Consumer
{
    public class Program
    {
        public static int Main()
        {
            int probe = -1;
            Precompiled.Math.Bump(ref probe);
            int assigned;
            Precompiled.Math.Assign(out assigned);
            return Precompiled.Math.Blend(left: 20) +
                (int)Precompiled.Math.Blend((long)0, (long)0) +
                probe + Precompiled.Math.Read(in assigned);
        }
    }
}
)NS");
    writeFile(automaticStaticConsumer / "AutomaticConsumer.nsproj",
              "<Project><PropertyGroup><Name>AutomaticConsumer</"
              "Name><OutputType>Exe</OutputType>"
              "</PropertyGroup><ItemGroup><Compile Include=\"**/*.ns\"/>"
              "<LibraryReference Include=\"../Producer/NativeMath.a\"/>"
              "</ItemGroup></Project>");
    output.clear();
    error.clear();
    const auto automaticStaticExecutable = automaticStaticConsumer / "AutomaticConsumer.exe";
    const ExitCode automaticStaticResult = emitLibrary("--emit-project-oop-exe",
                                                       automaticStaticConsumer / "AutomaticConsumer.nsproj",
                                                       automaticStaticExecutable,
                                                       output,
                                                       error,
                                                       true);
    tests.expect(automaticStaticResult == ExitCode::Success,
                 "metadata-backed static consumer resolves overloads, defaults, "
                 "and ref/out/in without an "
                 "extern C redeclaration (" +
                     error + ")");
    if (automaticStaticResult == ExitCode::Success)
    {
        tests.expect(runExecutable(automaticStaticExecutable) == 42,
                     "metadata-backed static overload calls use imported defaults "
                     "and execute to 42");
    }

    const auto nominalStaticConsumer = staticRoot / "NominalConsumer";
    writeFile(nominalStaticConsumer / "Main.ns", R"NS(
namespace Consumer
{
    public class Program
    {
        public static int Main()
        {
            Precompiled.Pair value;
            value.X = 10;
            value.Y = 9;
            Precompiled.Pair copy = Precompiled.Math.Echo(value);
            copy.Offset(1);
            Precompiled.Overlay overlay;
            overlay.Number = 1;
            Precompiled.Packet packet;
            packet.Header.Tag = 1;
            packet.Header.Value = 10;
            packet.Tail = 10;
            Precompiled.Packet packetCopy = Precompiled.Math.EchoPacket(packet);
            Precompiled.Mode mode = Precompiled.Math.EchoMode(Precompiled.Mode.Zero);
            return copy.Sum() + Precompiled.Math.ReadOverlay(overlay) +
                packetCopy.Header.Tag + packetCopy.Header.Value +
                (int)packetCopy.Tail + (int)mode;
        }
    }
}
)NS");
    writeFile(nominalStaticConsumer / "NominalConsumer.nsproj",
              "<Project><PropertyGroup><Name>NominalStaticConsumer</"
              "Name><OutputType>Exe</OutputType>"
              "</PropertyGroup><ItemGroup><Compile Include=\"**/*.ns\"/>"
              "<LibraryReference Include=\"../Producer/NativeMath.a\"/>"
              "</ItemGroup></Project>");
    for (const bool optimize : { false, true })
    {
        output.clear();
        error.clear();
        const auto executable = nominalStaticConsumer / (optimize ? "NominalStaticO2.exe" : "NominalStaticO0.exe");
        const ExitCode result = emitLibrary("--emit-project-oop-exe",
                                            nominalStaticConsumer / "NominalConsumer.nsproj",
                                            executable,
                                            output,
                                            error,
                                            optimize);
        tests.expect(result == ExitCode::Success,
                     std::string("metadata-backed static consumer imports struct "
                                 "layout and enum identity at ") +
                         (optimize ? "O2 (" : "O0 (") + error + ")");
        if (result == ExitCode::Success)
        {
            tests.expect(runExecutable(executable) == 42,
                         std::string("static nominal ABI executes to 42 at ") + (optimize ? "O2" : "O0"));
        }
    }

    const auto invalidGenericConsumer = staticRoot / "InvalidGenericConsumer";
    writeFile(invalidGenericConsumer / "Main.ns", R"NS(
public class Program
{
    public static int Main()
    {
        raii Precompiled.Counter value = new Precompiled.Counter(42);
        return Precompiled.GenericAlgorithms.ScoreOf<Precompiled.Counter>(value);
    }
}
)NS");
    writeFile(invalidGenericConsumer / "InvalidGenericConsumer.nsproj",
              "<Project><PropertyGroup><Name>InvalidGenericConsumer</Name>"
              "<OutputType>Exe</OutputType></PropertyGroup><ItemGroup>"
              "<Compile Include=\"**/*.ns\"/>"
              "<LibraryReference Include=\"../Producer/NativeMath.a\"/>"
              "</ItemGroup></Project>");
    output.clear();
    error.clear();
    tests.expect(runProjectAction("--check-project-generic-constraints",
                                  invalidGenericConsumer / "InvalidGenericConsumer.nsproj", output,
                                  error) == ExitCode::CompilationError,
                 "consumer rejects an imported generic specialization whose interface "
                 "constraint is false");
    tests.expect(error.find("requires an implementation of 'IScore'") != std::string::npos,
                 "cross-library constraint diagnostic names the producer's "
                 "canonical interface contract");

    const auto privateGenericConsumer = staticRoot / "PrivateGenericConsumer";
    writeFile(privateGenericConsumer / "Main.ns", R"NS(
public class Program
{
    public static int Main()
    {
        return Precompiled.GenericAlgorithms.ClosureLeaf<int>(42);
    }
}
)NS");
    writeFile(privateGenericConsumer / "PrivateGenericConsumer.nsproj",
              "<Project><PropertyGroup><Name>PrivateGenericConsumer</Name>"
              "<OutputType>Exe</OutputType></PropertyGroup><ItemGroup>"
              "<Compile Include=\"**/*.ns\"/>"
              "<LibraryReference Include=\"../Producer/NativeMath.a\"/>"
              "</ItemGroup></Project>");
    output.clear();
    error.clear();
    tests.expect(runProjectAction("--check-project-generics", privateGenericConsumer / "PrivateGenericConsumer.nsproj",
                                  output, error) == ExitCode::CompilationError,
                 "consumer cannot instantiate a private materialization-only generic method");
    tests.expect(error.find("has no visible Stage 44 generic method template") != std::string::npos,
                  "private generic method fails during generic selection, "
                  "before name lookup or link");

    const auto genericStaticConsumer = staticRoot / "GenericConsumer";
    writeFile(genericStaticConsumer / "Main.ns", R"NS(
namespace Consumer
{
    public class Program
    {
        public static int Main()
        {
            Precompiled.Box<int> box;
            box.Value = Precompiled.GenericAlgorithms.Identity<int>(42);
            Precompiled.Box<long> fresh;
            fresh.Value = Precompiled.GenericAlgorithms.Identity<long>((long)0);
            int[] probes = new int[1];
            raii Precompiled.Counter original = new Precompiled.Counter(37);
            raii Precompiled.Counter transferred =
                Precompiled.GenericAlgorithms.Transfer<Precompiled.Counter>(move(original));
            if (Precompiled.GenericAlgorithms.Pick<int>(0) != 1) { return 1; }
            if (Precompiled.GenericAlgorithms.Pick<int>(probes) != 2) { return 2; }
            if (Precompiled.GenericAlgorithms.AddDefault<int>(0) != 2) { return 3; }
            if (transferred.Read() != 37) { return 4; }
            if (Precompiled.GenericAlgorithms.ClosureRoot<int>(42) != 42) { return 5; }
            if (Precompiled.ClosureOuter.NestedAlgorithms.NestedRoot<int>(42) != 42) { return 6; }
            return box.Read() + (int)fresh.Read() + Precompiled.Math.Add(0, 0);
        }
    }
}
)NS");
    writeFile(genericStaticConsumer / "GenericConsumer.nsproj",
              "<Project><PropertyGroup><Name>GenericStaticConsumer</Name>"
              "<OutputType>Exe</OutputType></PropertyGroup><ItemGroup>"
              "<Compile Include=\"**/*.ns\"/>"
              "<LibraryReference Include=\"../Producer/NativeMath.a\"/>"
              "</ItemGroup></Project>");
    for (const bool optimize : {false, true})
    {
        output.clear();
        error.clear();
        const auto executable = genericStaticConsumer / (optimize ? "GenericStaticO2.exe" : "GenericStaticO0.exe");
        const ExitCode result = emitLibrary("--emit-project-oop-exe", genericStaticConsumer / "GenericConsumer.nsproj",
                                            executable, output, error, optimize);
        tests.expect(result == ExitCode::Success, std::string("static LibraryReference materializes a new "
                                                              "generic type and method at ") +
                                                      (optimize ? "O2 (" : "O0 (") + error + ")");
        if (result == ExitCode::Success)
            tests.expect(runExecutable(executable) == 42, std::string("cross-library static generic specializations "
                                                                      "execute to 42 at ") +
                                                              (optimize ? "O2" : "O0"));
    }

    const auto callbackStaticConsumer = staticRoot / "CallbackConsumer";
    writeFile(callbackStaticConsumer / "Main.ns", R"NS(
namespace Consumer
{
    public class Program
    {
        private static int PlusTwo(int value) { return value + 2; }

        public static int Main()
        {
            Precompiled.Transform callback = Program.PlusTwo;
            return Precompiled.Callbacks.Invoke(callback, 40);
        }
    }
}
)NS");

    // E3: el delegate ordinario ya no se degrada a extern C al reconstruirse. Los tres casos
    // ejercitan codigo estático, entorno de closure y receptor de instancia creados en el
    // productor; el owner y su cleanup viven en el consumidor.
    const auto managedStaticConsumer = staticRoot / "ManagedDelegateConsumer";
    writeFile(managedStaticConsumer / "Main.ns", R"NS(
public class Program
{
    public static int Main()
    {
        raii Precompiled.ManagedTransform direct = Precompiled.ManagedCallbacks.MakeStatic();
        raii Precompiled.ManagedTransform closure = Precompiled.ManagedCallbacks.MakeClosure(2);
        raii Precompiled.ManagedCallbacks target = new Precompiled.ManagedCallbacks(2);
        raii Precompiled.ManagedTransform instance =
            Precompiled.ManagedCallbacks.MakeInstance(move(target));
        return Precompiled.ManagedCallbacks.Invoke(direct, 10) +
            Precompiled.ManagedCallbacks.Invoke(closure, 10) +
            Precompiled.ManagedCallbacks.Invoke(instance, 8) + 8;
    }
}
)NS");
    writeFile(managedStaticConsumer / "ManagedDelegateConsumer.nsproj",
              "<Project><PropertyGroup><Name>ManagedDelegateStaticConsumer</Name>"
              "<OutputType>Exe</OutputType></PropertyGroup><ItemGroup>"
              "<Compile Include=\"**/*.ns\"/>"
              "<LibraryReference Include=\"../Producer/NativeMath.a\"/>"
              "</ItemGroup></Project>");
    for (const bool optimize : {false, true})
    {
        output.clear();
        error.clear();
        const auto executable = managedStaticConsumer /
            (optimize ? "ManagedDelegateStaticO2.exe" : "ManagedDelegateStaticO0.exe");
        const ExitCode result = emitLibrary("--emit-project-oop-exe",
                                            managedStaticConsumer / "ManagedDelegateConsumer.nsproj",
                                            executable, output, error, optimize);
        tests.expect(result == ExitCode::Success,
                     std::string("ordinary delegates and closures cross a static-library boundary at ") +
                         (optimize ? "O2 (" : "O0 (") + error + ")");
        if (result == ExitCode::Success)
            tests.expect(runExecutable(executable) == 42,
                         std::string("static-library delegate code/context ABI executes to 42 at ") +
                             (optimize ? "O2" : "O0"));
    }

    const auto exceptionStaticConsumer = staticRoot / "ExceptionConsumer";
    writeFile(exceptionStaticConsumer / "Main.ns", R"NS(
using Precompiled;

public class Program
{
    public static int Main()
    {
        int finallyCount = 0;
        raii Precompiled.Problem problem = new Precompiled.Problem(40);
        try
        {
            Precompiled.CrossModuleExceptions.Raise(move(problem));
        }
        catch (Problem caught)
        {
            return caught.Code + finallyCount + 2;
        }
        finally
        {
            finallyCount += 1;
        }
        return 1;
    }
}
)NS");
    writeFile(exceptionStaticConsumer / "ExceptionConsumer.nsproj",
              "<Project><PropertyGroup><Name>ExceptionStaticConsumer</Name>"
              "<OutputType>Exe</OutputType></PropertyGroup><ItemGroup>"
              "<Compile Include=\"**/*.ns\"/>"
              "<LibraryReference Include=\"../Producer/NativeMath.a\"/>"
              "</ItemGroup></Project>");
    for (const bool optimize : {false, true})
    {
        output.clear();
        error.clear();
        const auto executable = exceptionStaticConsumer /
            (optimize ? "ExceptionStaticO2.exe" : "ExceptionStaticO0.exe");
        const ExitCode result = emitLibrary("--emit-project-oop-exe",
                                            exceptionStaticConsumer / "ExceptionConsumer.nsproj",
                                            executable, output, error, optimize);
        tests.expect(result == ExitCode::Success,
                     std::string("typed exceptions and finally cross a static-library boundary at ") +
                         (optimize ? "O2 (" : "O0 (") + error + ")");
        if (result == ExitCode::Success)
            tests.expect(runExecutable(executable) == 42,
                         std::string("static-library exception RTTI/finally executes to 42 at ") +
                             (optimize ? "O2" : "O0"));
    }
    writeFile(callbackStaticConsumer / "CallbackConsumer.nsproj",
              "<Project><PropertyGroup><Name>CallbackStaticConsumer</Name>"
              "<OutputType>Exe</OutputType></PropertyGroup><ItemGroup>"
              "<Compile Include=\"**/*.ns\"/>"
              "<LibraryReference Include=\"../Producer/NativeMath.a\"/>"
              "</ItemGroup></Project>");
    for (const bool optimize : { false, true })
    {
        output.clear();
        error.clear();
        const auto executable =
            callbackStaticConsumer / (optimize ? "CallbackStaticO2.exe" : "CallbackStaticO0.exe");
        const ExitCode result = emitLibrary("--emit-project-oop-exe",
                                            callbackStaticConsumer / "CallbackConsumer.nsproj",
                                            executable,
                                            output,
                                            error,
                                            optimize);
        tests.expect(result == ExitCode::Success,
                     std::string("metadata-backed static consumer reconstructs an "
                                                              "extern C delegate callback at ") +
                         (optimize ? "O2 (" : "O0 (") + error + ")");
        if (result == ExitCode::Success)
            tests.expect(runExecutable(executable) == 42,
                         std::string("static precompiled callback executes to 42 at ") +
                             (optimize ? "O2" : "O0"));
    }

    const auto opaqueStaticConsumer = staticRoot / "OpaqueClassConsumer";
    writeFile(opaqueStaticConsumer / "Main.ns", R"NS(
namespace Consumer
{
    public class Program
    {
        public static int Main()
        {
            raii Precompiled.Counter value = new Precompiled.Counter(40);
            int answer = value.Add(2);
            if (Precompiled.Objects.Read(value) != 42) { return 1; }
            raii Precompiled.BonusCounter polymorphic = new Precompiled.BonusCounter(40);
            borrowed Precompiled.CounterBase baseView = polymorphic;
            borrowed Precompiled.IScore interfaceView = polymorphic;
            if (baseView.Score() != 42) { return 2; }
            if (interfaceView.Score() != 42) { return 3; }
            if (Precompiled.GenericAlgorithms.ScoreOf<Precompiled.BonusCounter>(polymorphic) != 42)
            {
                return 4;
            }
            Precompiled.Lifetime.Reset();
            {
                raii Precompiled.Tracked tracked = new Precompiled.Tracked();
            }
            if (Precompiled.Lifetime.Destroyed() != 1) { return 5; }
            return answer;
        }
    }
}
)NS");
    writeFile(opaqueStaticConsumer / "OpaqueClassConsumer.nsproj",
              "<Project><PropertyGroup><Name>OpaqueClassStaticConsumer</"
              "Name><OutputType>Exe</OutputType>"
              "</PropertyGroup><ItemGroup><Compile Include=\"**/*.ns\"/>"
              "<LibraryReference Include=\"../Producer/NativeMath.a\"/>"
              "</ItemGroup></Project>");
    for (const bool optimize : { false, true })
    {
        output.clear();
        error.clear();
        const auto executable =
            opaqueStaticConsumer / (optimize ? "OpaqueClassStaticO2.exe" : "OpaqueClassStaticO0.exe");
        const ExitCode result = emitLibrary("--emit-project-oop-exe",
                                            opaqueStaticConsumer / "OpaqueClassConsumer.nsproj",
                                            executable,
                                            output,
                                            error,
                                            optimize);
        tests.expect(result == ExitCode::Success,
                     std::string("metadata-backed static consumer constructs a "
                                                              "precompiled class and calls a "
                                                              "concrete instance receiver at ") +
                         (optimize ? "O2 (" : "O0 (") + error + ")");
        if (result == ExitCode::Success)
        {
            tests.expect(runExecutable(executable) == 42,
                         std::string("static precompiled construction and ownership "
                                                                      "execute to 42 at ") +
                             (optimize ? "O2" : "O0"));
        }
    }

    const auto badLayoutRoot = staticRoot / "BadNominalLayout";
    LibraryMetadata nominalMetadata;
    LibraryMetadataCodec metadataCodec;
    error.clear();
    tests.expect(metadataCodec.read(staticProducer / "NativeMath.nsmeta", nominalMetadata, error),
                 "nominal ABI negative fixture reads the producer metadata");

    const auto utilityType = std::ranges::find_if(nominalMetadata.types, [](const auto& type) {
        return type.fullyQualifiedName == "Precompiled.Utility";
    });
    tests.expect(utilityType != nominalMetadata.types.end() &&
                     (utilityType->flags & (1U << 3U)) != 0U &&
                     utilityType->baseTypeKey.empty() && utilityType->interfaceTypeKeys.empty(),
                 "a new producer serializes a static class without an instance hierarchy");
    output.clear();
    error.clear();
    tests.expect(verifyLibraryArtifacts(staticProducer / "NativeMath.nsmeta",
                                        staticLibrary,
                                        output,
                                        error) == ExitCode::Success,
                 "a static class in current NSMETA materializes during artifact verification (" +
                     error + ")");

    const auto legacyStaticProducer = staticRoot / "LegacyStaticProducer";
    writeProject(legacyStaticProducer, "LegacyStaticProducer", "StaticLibrary", R"NS(
namespace Precompiled
{
    public class Counter { }
    public interface IScore { public int Score(); }
    public static class Utility
    {
        public static int Answer() { return 42; }
    }
}
)NS");
    const auto legacyStaticLibrary = legacyStaticProducer / "NativeMath.a";
    output.clear();
    error.clear();
    const bool emittedLegacyStaticProducer =
        emitLibrary("--emit-project-oop-lib",
                    legacyStaticProducer / "LegacyStaticProducer.nsproj",
                    legacyStaticLibrary,
                    output,
                    error,
                    false) == ExitCode::Success;
    tests.expect(emittedLegacyStaticProducer,
                 "dedicated static-hierarchy fixture emits a current library (" + error + ")");

    const auto legacyStaticRoot = staticRoot / "LegacyStaticHierarchy";
    LibraryMetadata legacyStaticMetadata;
    error.clear();
    const bool readLegacyStaticMetadata = emittedLegacyStaticProducer &&
        metadataCodec.read(
            legacyStaticProducer / "NativeMath.nsmeta", legacyStaticMetadata, error);
    tests.expect(readLegacyStaticMetadata,
                 "dedicated static-hierarchy fixture reads current metadata (" + error + ")");
    nativesharp::tests::projectFixtureMetadata(legacyStaticMetadata, 0U);
    const auto legacyUtilityType = std::ranges::find_if(
        legacyStaticMetadata.types,
        [](const auto& type) { return type.fullyQualifiedName == "Precompiled.Utility"; });
    const auto legacyBaseType = std::ranges::find_if(
        legacyStaticMetadata.types,
        [](const auto& type) { return type.fullyQualifiedName == "Precompiled.Counter"; });
    const auto legacyInterfaceType = std::ranges::find_if(
        legacyStaticMetadata.types,
        [](const auto& type) { return type.fullyQualifiedName == "Precompiled.IScore"; });
    if (legacyUtilityType != legacyStaticMetadata.types.end() &&
        legacyBaseType != legacyStaticMetadata.types.end() &&
        legacyInterfaceType != legacyStaticMetadata.types.end())
    {
        legacyUtilityType->baseTypeKey = legacyBaseType->identityKey;
        legacyUtilityType->interfaceTypeKeys = {legacyInterfaceType->identityKey};
    }
    error.clear();
    const auto legacyStaticMetadataPath = legacyStaticRoot / "NativeMath.nsmeta";
    const bool wroteLegacyStaticMetadata =
        legacyUtilityType != legacyStaticMetadata.types.end() &&
        legacyBaseType != legacyStaticMetadata.types.end() &&
        legacyInterfaceType != legacyStaticMetadata.types.end() &&
        metadataCodec.writeModel(legacyStaticMetadata, legacyStaticMetadataPath, error);
    tests.expect(wroteLegacyStaticMetadata,
                 "legacy NSMETA fixture records the historical bogus static hierarchy (" +
                     error + ")");
    output.clear();
    error.clear();
    tests.expect(verifyLibraryArtifacts(legacyStaticMetadataPath,
                                        legacyStaticLibrary,
                                        output,
                                        error) == ExitCode::Success,
                 "artifact verification ignores base classes and interfaces attached to a static "
                 "class by a legacy NSMETA producer (" + error + ")");
    writeFile(legacyStaticRoot / "Main.ns", R"NS(
public class Program
{
    public static int Main() { return Precompiled.Utility.Answer(); }
}
)NS");
    writeFile(legacyStaticRoot / "LegacyStaticHierarchy.nsproj",
              "<Project><PropertyGroup><Name>LegacyStaticHierarchy</Name>"
              "<OutputType>Exe</OutputType></PropertyGroup><ItemGroup>"
              "<Compile Include=\"**/*.ns\"/>"
              "<LibraryReference Include=\"../LegacyStaticProducer/NativeMath.a\" "
              "Metadata=\"NativeMath.nsmeta\"/>"
              "</ItemGroup></Project>");
    output.clear();
    error.clear();
    const auto legacyStaticExecutable = legacyStaticRoot / "LegacyStaticHierarchy.exe";
    const ExitCode legacyStaticResult = emitLibrary("--emit-project-oop-exe",
                                                    legacyStaticRoot / "LegacyStaticHierarchy.nsproj",
                                                    legacyStaticExecutable,
                                                    output,
                                                    error,
                                                    false);
    tests.expect(legacyStaticResult == ExitCode::Success,
                 "a consumer materializes and calls a static class from polluted NSMETA (" +
                     error + ")");
    if (legacyStaticResult == ExitCode::Success)
        tests.expect(runExecutable(legacyStaticExecutable) == 42,
                     "the legacy static-class consumer executes to 42");

    const auto packetType = std::ranges::find_if(
        nominalMetadata.types, [](const auto& type) { return type.fullyQualifiedName == "Precompiled.Packet"; });
    if (packetType != nominalMetadata.types.end()) packetType->size = 12;
    const auto badMetadata = badLayoutRoot / "NativeMath.nsmeta";
    tests.expect(packetType != nominalMetadata.types.end() &&
                     metadataCodec.writeModel(nominalMetadata, badMetadata, error),
                 "negative fixture recomputes a self-consistent fingerprint for a false "
                 "struct size");
    writeFile(badLayoutRoot / "Main.ns", R"NS(
public class Program
{
    public static int Main()
    {
        Precompiled.Packet value;
        value.Header.Tag = 1;
        value.Header.Value = 20;
        value.Tail = 21;
        return (int)Precompiled.Math.EchoPacket(value).Tail;
    }
}
)NS");
    writeFile(badLayoutRoot / "BadNominalLayout.nsproj",
              "<Project><PropertyGroup><Name>BadNominalLayout</"
              "Name><OutputType>Exe</OutputType>"
              "</PropertyGroup><ItemGroup><Compile Include=\"**/*.ns\"/>"
              "<LibraryReference Include=\"../Producer/NativeMath.a\" "
              "Metadata=\"NativeMath.nsmeta\"/>"
              "</ItemGroup></Project>");
    output.clear();
    error.clear();
    const auto badLayoutExecutable = badLayoutRoot / "BadNominalLayout.exe";
    tests.expect(emitLibrary("--emit-project-oop-exe",
                             badLayoutRoot / "BadNominalLayout.nsproj",
                             badLayoutExecutable,
                             output,
                             error,
                             true) == ExitCode::CompilationError,
                 "consumer rejects self-consistent metadata whose nominal size "
                 "cannot be materialized");
    tests.expect(error.find("declares size(12)") != std::string::npos && error.find("13 bytes") != std::string::npos &&
                     !std::filesystem::exists(badLayoutExecutable),
                 "nominal ABI mismatch reports recorded and reconstructed sizes "
                 "before link");

    const auto badReferenceRoot = staticRoot / "BadReferenceAbi";
    LibraryMetadata badReferenceMetadata = nominalMetadata;
    const auto counterType = std::ranges::find_if(badReferenceMetadata.types, [](const auto& type) {
        return type.fullyQualifiedName == "Precompiled.Counter";
    });
    if (counterType != badReferenceMetadata.types.end()) counterType->referenceSize = 4;
    error.clear();
    tests.expect(counterType != badReferenceMetadata.types.end() &&
                     metadataCodec.writeModel(badReferenceMetadata,
                                              badReferenceRoot / "NativeMath.nsmeta",
                                              error),
                 "negative fixture recomputes a valid fingerprint for a false "
                 "class reference carrier");
    writeFile(badReferenceRoot / "Main.ns", R"NS(
public class Program
{
    public static int Main()
    {
        raii Precompiled.Counter value = Precompiled.Objects.Create(42);
        Precompiled.Objects.Destroy(move(value));
        return 42;
    }
}
)NS");
    writeFile(badReferenceRoot / "BadReferenceAbi.nsproj", "<Project><PropertyGroup><Name>BadReferenceAbi</"
                                                           "Name><OutputType>Exe</OutputType>"
              "</PropertyGroup><ItemGroup><Compile Include=\"**/*.ns\"/>"
                                                           "<LibraryReference Include=\"../Producer/NativeMath.a\" "
                                                           "Metadata=\"NativeMath.nsmeta\"/>"
              "</ItemGroup></Project>");
    output.clear();
    error.clear();
    tests.expect(emitLibrary("--emit-project-oop-exe",
                             badReferenceRoot / "BadReferenceAbi.nsproj",
                             badReferenceRoot / "BadReferenceAbi.exe",
                             output,
                             error,
                             true) == ExitCode::CompilationError &&
                     error.find("reference ABI") != std::string::npos &&
                     error.find("4/8") != std::string::npos && error.find("8/8") != std::string::npos,
                 "consumer rejects a self-consistent class reference ABI "
                 "mismatch before link");

    output.clear();
    error.clear();
    tests.expect(
        runProjectAction("--dump-project-names", automaticStaticConsumer / "AutomaticConsumer.nsproj", output, error) ==
                ExitCode::Success &&
            output.find("StaticProducer::Precompiled.Math") != std::string::npos,
        "metadata type enters name lookup with the producer's canonical module "
        "identity");

    const auto hiddenConsumer = staticRoot / "HiddenConsumer";
    writeFile(hiddenConsumer / "Main.ns", R"NS(
namespace Consumer
{
    public class Program
    {
        public static int Main() { return Precompiled.Math.Hidden(20); }
    }
}
)NS");
    writeFile(hiddenConsumer / "HiddenConsumer.nsproj",
              "<Project><PropertyGroup><Name>HiddenConsumer</"
              "Name><OutputType>Exe</OutputType>"
              "</PropertyGroup><ItemGroup><Compile Include=\"**/*.ns\"/>"
              "<LibraryReference Include=\"../Producer/NativeMath.a\"/>"
              "</ItemGroup></Project>");
    output.clear();
    error.clear();
    tests.expect(emitLibrary("--emit-project-oop-exe",
                             hiddenConsumer / "HiddenConsumer.nsproj",
                             hiddenConsumer / "HiddenConsumer.exe",
                             output,
                             error,
                             true) == ExitCode::CompilationError,
                 "metadata-backed consumer cannot call a method that was not published");
    tests.expect(error.find("Hidden") != std::string::npos,
                 "unpublished-member diagnostic names the inaccessible API "
                 "requested by the consumer");

    const auto ambiguousProducer = staticRoot / "AmbiguousProducer";
    writeProject(ambiguousProducer, "OtherMath", "StaticLibrary", R"NS(
namespace Precompiled
{
    public class Math
    {
        public static export extern C int Other(int value) { return value; }
    }
}
)NS");
    output.clear();
    error.clear();
    const auto ambiguousLibrary = ambiguousProducer / "OtherMath.a";
    tests.expect(
        emitLibrary(
            "--emit-project-oop-lib", ambiguousProducer / "OtherMath.nsproj", ambiguousLibrary, output, error, true) ==
            ExitCode::Success,
        "ambiguity fixture emits a second module with the same public "
        "type spelling");

    const auto ambiguousConsumer = staticRoot / "AmbiguousConsumer";
    writeFile(ambiguousConsumer / "Main.ns", R"NS(
namespace Consumer
{
    public class Program
    {
        public static int Main()
        {
            int probe = -1;
            Precompiled.Math.Bump(ref probe);
            int assigned;
            Precompiled.Math.Assign(out assigned);
            return Precompiled.Math.Blend(20) +
                (int)Precompiled.Math.Blend((long)0, (long)0) +
                probe + Precompiled.Math.Read(in assigned);
        }
    }
}
)NS");
    writeFile(ambiguousConsumer / "AmbiguousConsumer.nsproj",
              "<Project><PropertyGroup><Name>AmbiguousConsumer</"
              "Name><OutputType>Exe</OutputType>"
              "</PropertyGroup><ItemGroup><Compile Include=\"**/*.ns\"/>"
              "<LibraryReference Include=\"../Producer/NativeMath.a\"/>"
              "<LibraryReference Include=\"../AmbiguousProducer/OtherMath.a\"/>"
              "</ItemGroup></Project>");
    output.clear();
    error.clear();
    tests.expect(emitLibrary("--emit-project-oop-exe",
                             ambiguousConsumer / "AmbiguousConsumer.nsproj",
                             ambiguousConsumer / "AmbiguousConsumer.exe",
                             output,
                             error,
                             true) == ExitCode::CompilationError,
                 "two referenced modules with the same public type spelling are "
                 "rejected as ambiguous");
    tests.expect(error.find("ambiguous") != std::string::npos,
                 "cross-library type ambiguity is diagnosed before lowering and link");

    const auto ambiguousGenericProducer = staticRoot / "AmbiguousGenericProducer";
    writeProject(ambiguousGenericProducer, "OtherGeneric", "StaticLibrary", R"NS(
namespace Precompiled
{
    public struct Box<T> { public T Value; }
}
)NS");
    output.clear();
    error.clear();
    const auto ambiguousGenericLibrary = ambiguousGenericProducer / "OtherGeneric.a";
    tests.expect(emitLibrary("--emit-project-oop-lib", ambiguousGenericProducer / "OtherGeneric.nsproj",
                             ambiguousGenericLibrary, output, error, true) == ExitCode::Success,
                 "generic ambiguity fixture emits a second public Box<T> contract");

    const auto ambiguousGenericConsumer = staticRoot / "AmbiguousGenericConsumer";
    writeFile(ambiguousGenericConsumer / "Main.ns", R"NS(
public class Program
{
    public static int Main()
    {
        Precompiled.Box<int> value;
        value.Value = 42;
        return value.Value;
    }
}
)NS");
    writeFile(ambiguousGenericConsumer / "AmbiguousGenericConsumer.nsproj",
              "<Project><PropertyGroup><Name>AmbiguousGenericConsumer</Name>"
              "<OutputType>Exe</OutputType></PropertyGroup><ItemGroup>"
              "<Compile Include=\"**/*.ns\"/>"
              "<LibraryReference Include=\"../Producer/NativeMath.a\"/>"
              "<LibraryReference "
              "Include=\"../AmbiguousGenericProducer/OtherGeneric.a\"/>"
              "</ItemGroup></Project>");
    output.clear();
    error.clear();
    tests.expect(runProjectAction("--check-project-generics",
                                  ambiguousGenericConsumer / "AmbiguousGenericConsumer.nsproj", output,
                                  error) == ExitCode::CompilationError,
                 "two visible library templates with the same qualified spelling "
                 "are rejected");
    tests.expect(error.find("does not name a unique visible generic class/struct template") != std::string::npos,
                 "generic ambiguity is diagnosed during template selection before "
                 "materialization");

    const auto compositeProducer = staticRoot / "CompositeProducer";
    writeFile(compositeProducer / "Main.ns", R"NS(
namespace Precompiled
{
    public class Composite
    {
        public static export extern C int Answer()
        {
            Box<long> value;
            value.Value = GenericAlgorithms.Identity<long>((long)41);
            return (int)value.Read() + Math.Add(0, 1);
        }
    }
}
)NS");
    writeFile(compositeProducer / "CompositeProducer.nsproj",
              "<Project><PropertyGroup><Name>CompositeProducer</"
              "Name><OutputType>StaticLibrary</OutputType>"
              "</PropertyGroup><ItemGroup><Compile Include=\"**/*.ns\"/>"
              "<LibraryReference Include=\"../Producer/NativeMath.a\"/>"
              "</ItemGroup></Project>");
    output.clear();
    error.clear();
    const auto compositeLibrary = compositeProducer / "Composite.a";
    const ExitCode compositeResult = emitLibrary("--emit-project-oop-lib",
                                                 compositeProducer / "CompositeProducer.nsproj",
                                                 compositeLibrary,
                                                 output,
                                                 error,
                                                 true);
    tests.expect(compositeResult == ExitCode::Success,
                 "static producer records its validated external LibraryReference (" + error + ")");
    TargetArchiveVerifier compositeVerifier;
    tests.expect(compositeResult == ExitCode::Success && compositeVerifier.verify(compositeLibrary) &&
                     contains(compositeVerifier.info().symbolNames, "Answer") &&
                     !contains(compositeVerifier.info().symbolNames, "Add"),
                 "static archive indexes its own API without vending dependency symbols");

    const auto compositeConsumer = staticRoot / "CompositeConsumer";
    writeFile(compositeConsumer / "Main.ns", R"NS(
namespace Consumer
{
    public class Program
    {
        public static int Main() { return Precompiled.Composite.Answer(); }
    }
}
)NS");
    writeFile(compositeConsumer / "CompositeConsumer.nsproj",
              "<Project><PropertyGroup><Name>CompositeConsumer</"
              "Name><OutputType>Exe</OutputType>"
              "</PropertyGroup><ItemGroup><Compile Include=\"**/*.ns\"/>"
              "<LibraryReference Include=\"../CompositeProducer/Composite.a\"/>"
              "<LibraryReference Include=\"../Producer/NativeMath.a\"/>"
              "</ItemGroup></Project>");
    output.clear();
    error.clear();
    const auto compositeExecutable = compositeConsumer / "CompositeConsumer.exe";
    const ExitCode compositeConsumerResult = emitLibrary("--emit-project-oop-exe",
                                                         compositeConsumer / "CompositeConsumer.nsproj",
                                                         compositeExecutable,
                                                         output,
                                                         error,
                                                         true);
    tests.expect(compositeConsumerResult == ExitCode::Success,
                 "metadata consumer links the static product with its explicit dependency (" +
                     error + ")");
    if (compositeConsumerResult == ExitCode::Success)
    {
        tests.expect(runExecutable(compositeExecutable) == 42,
                     "explicit A-to-B static dependency closure executes to 42");
    }

    const auto badSignatureConsumer = staticRoot / "BadSignatureConsumer";
    writeFile(badSignatureConsumer / "Main.ns", R"NS(
namespace Consumer
{
    public class NativeMath
    {
        extern C { public long Add(int left, int right); }
    }

    public class Program
    {
        public static int Main() { return (int)NativeMath.Add(20, 22); }
    }
}
)NS");
    writeFile(badSignatureConsumer / "BadSignatureConsumer.nsproj",
              "<Project><PropertyGroup><Name>BadSignatureConsumer</"
              "Name><OutputType>Exe</OutputType>"
              "</PropertyGroup><ItemGroup><Compile Include=\"**/*.ns\"/>"
              "<LibraryReference Include=\"../Producer/NativeMath.a\"/>"
              "</ItemGroup></Project>");
    output.clear();
    error.clear();
    const auto badSignatureExecutable = badSignatureConsumer / "BadSignatureConsumer.exe";
    tests.expect(emitLibrary("--emit-project-oop-exe",
                             badSignatureConsumer / "BadSignatureConsumer.nsproj",
                             badSignatureExecutable,
                             output,
                             error,
                             true) == ExitCode::CompilationError,
                 "LibraryReference rejects an extern C declaration with an "
                 "ABI-incompatible signature");
    tests.expect(error.find("does not match the metadata signature published by module "
                            "'StaticProducer'") != std::string::npos ||
                     error.find("conflicting declarations of imported C symbol 'Add'") != std::string::npos,
                 "signature mismatch is rejected before link by the imported metadata "
                 "contract");
    tests.expect(!std::filesystem::exists(badSignatureExecutable),
                 "signature mismatch stops before producing an executable");

    const auto wrongArchiveConsumer = staticRoot / "WrongArchiveConsumer";
    writeFile(wrongArchiveConsumer / "Main.ns", consumerSource);
    writeFile(wrongArchiveConsumer / "WrongArchiveConsumer.nsproj",
              "<Project><PropertyGroup><Name>WrongArchiveConsumer</"
              "Name><OutputType>Exe</OutputType>"
              "</PropertyGroup><ItemGroup><Compile Include=\"**/*.ns\"/>"
              "<LibraryReference Include=\"../../StaticLibrary/NativeMath.a\" "
              "Metadata=\"../Producer/NativeMath.nsmeta\"/>"
              "</ItemGroup></Project>");
    output.clear();
    error.clear();
    tests.expect(emitLibrary("--emit-project-oop-exe",
                             wrongArchiveConsumer / "WrongArchiveConsumer.nsproj",
                             wrongArchiveConsumer / "WrongArchiveConsumer.exe",
                             output,
                             error,
                             true) == ExitCode::CompilationError,
                 "LibraryReference rejects metadata paired with a different "
                 "static archive");
    tests.expect(error.find("does not contain C ABI symbol 'Add' published by metadata module "
                            "'StaticProducer'") != std::string::npos,
                 "static archive/metadata mismatch reports the first missing published "
                 "symbol");

    const auto dllRoot = root / "PrecompiledDll";
    const auto dllProducer = dllRoot / "Producer";
    const auto dllConsumer = dllRoot / "Consumer";
    writeProject(dllProducer, "DllProducer", "SharedLibrary", producerSource);
    output.clear();
    error.clear();
    const auto dll = dllProducer / "NativeMath.so";
    tests.expect(emitLibrary("--emit-project-oop-so", dllProducer / "DllProducer.nsproj", dll, output, error, true) ==
                     ExitCode::Success,
                 "1.0.1 precompiled shared-library producer emits the .so and metadata");
    writeFile(dllConsumer / "Main.ns", consumerSource);
    writeFile(dllConsumer / "DllConsumer.nsproj",
              "<Project><PropertyGroup><Name>DllConsumer</Name><OutputType>Exe</"
              "OutputType>"
              "</PropertyGroup><ItemGroup><Compile Include=\"**/*.ns\"/>"
              "<LibraryReference Include=\"../Producer/NativeMath.so\" "
              "Runtime=\"../Producer/NativeMath.so\"/>"
              "</ItemGroup></Project>");
    output.clear();
    error.clear();
    // Put the consumer beside the shared library so the loader resolves (through $ORIGIN) the
    // exact product that LibraryReference validated.
    const auto dllExecutable = dllProducer / "DllConsumer.exe";
    const ExitCode dllResult =
        emitLibrary("--emit-project-oop-exe", dllConsumer / "DllConsumer.nsproj", dllExecutable, output, error, true);
    tests.expect(dllResult == ExitCode::Success,
                 "consumer links a shared library from LibraryReference "
                 "without --link-lib (" +
                     error + ")");
    // Linux: the executable report names its link inputs "link-libraries".
    tests.expect(output.find("link-libraries: 1") != std::string::npos,
                 "DLL consumer reports one validated project library reference");
    ElfImageVerifier consumerVerifier;
    tests.expect(dllResult == ExitCode::Success && consumerVerifier.verify(dllExecutable) &&
                     contains(consumerVerifier.info().importedLibraries, "NativeMath.so.1"),
                 "consumer needs (DT_NEEDED) the declared NativeSharp shared library by soname");
    if (dllResult == ExitCode::Success)
    {
        tests.expect(runExecutable(dllExecutable) == 42,
                     "separate DLL producer/consumer executes through its import library");
    }

    const auto genericDllConsumer = dllRoot / "GenericConsumer";
    writeFile(genericDllConsumer / "Main.ns", R"NS(
namespace Consumer
{
    public class Program
    {
        public static int Main()
        {
            Precompiled.Box<int> box;
            box.Value = Precompiled.GenericAlgorithms.Identity<int>(42);
            Precompiled.Box<long> fresh;
            fresh.Value = Precompiled.GenericAlgorithms.Identity<long>((long)0);
            int[] probes = new int[1];
            raii Precompiled.Counter original = new Precompiled.Counter(37);
            raii Precompiled.Counter transferred =
                Precompiled.GenericAlgorithms.Transfer<Precompiled.Counter>(move(original));
            if (Precompiled.GenericAlgorithms.Pick<int>(0) != 1) { return 1; }
            if (Precompiled.GenericAlgorithms.Pick<int>(probes) != 2) { return 2; }
            if (Precompiled.GenericAlgorithms.AddDefault<int>(0) != 2) { return 3; }
            if (transferred.Read() != 37) { return 4; }
            if (Precompiled.GenericAlgorithms.ClosureRoot<int>(42) != 42) { return 5; }
            if (Precompiled.ClosureOuter.NestedAlgorithms.NestedRoot<int>(42) != 42) { return 6; }
            return box.Read() + (int)fresh.Read() + Precompiled.Math.Add(0, 0);
        }
    }
}
)NS");
    writeFile(genericDllConsumer / "GenericConsumer.nsproj", "<Project><PropertyGroup><Name>GenericDllConsumer</Name>"
                                                             "<OutputType>Exe</OutputType></PropertyGroup><ItemGroup>"
                                                             "<Compile Include=\"**/*.ns\"/>"
                                                             "<LibraryReference Include=\"../Producer/NativeMath.so\" "
                                                             "Runtime=\"../Producer/NativeMath.so\"/>"
                                                             "</ItemGroup></Project>");
    for (const bool optimize : {false, true})
    {
        output.clear();
        error.clear();
        const auto executable = dllProducer / (optimize ? "GenericDllO2.exe" : "GenericDllO0.exe");
        const ExitCode result = emitLibrary("--emit-project-oop-exe", genericDllConsumer / "GenericConsumer.nsproj",
                                            executable, output, error, optimize);
        tests.expect(result == ExitCode::Success, std::string("DLL LibraryReference materializes a new generic "
                                                              "type and method at ") +
                                                      (optimize ? "O2 (" : "O0 (") + error + ")");
        if (result == ExitCode::Success)
            tests.expect(runExecutable(executable) == 42,
                         std::string("cross-library DLL generic specializations execute to 42 at ") +
                             (optimize ? "O2" : "O0"));
    }

    const auto nominalDllConsumer = dllRoot / "NominalConsumer";
    writeFile(nominalDllConsumer / "Main.ns", R"NS(
namespace Consumer
{
    public class Program
    {
        public static int Main()
        {
            Precompiled.Pair value;
            value.X = 9;
            value.Y = 10;
            Precompiled.Pair copy = Precompiled.Math.Echo(value);
            copy.Offset(1);
            Precompiled.Overlay overlay;
            overlay.Number = 1;
            Precompiled.Packet packet;
            packet.Header.Tag = 1;
            packet.Header.Value = 10;
            packet.Tail = 10;
            Precompiled.Packet packetCopy = Precompiled.Math.EchoPacket(packet);
            Precompiled.Mode mode = Precompiled.Math.EchoMode(Precompiled.Mode.Zero);
            return copy.Sum() + Precompiled.Math.ReadOverlay(overlay) +
                packetCopy.Header.Tag + packetCopy.Header.Value +
                (int)packetCopy.Tail + (int)mode;
        }
    }
}
)NS");
    writeFile(nominalDllConsumer / "NominalConsumer.nsproj",
              "<Project><PropertyGroup><Name>NominalDllConsumer</"
              "Name><OutputType>Exe</OutputType>"
              "</PropertyGroup><ItemGroup><Compile Include=\"**/*.ns\"/>"
              "<LibraryReference Include=\"../Producer/NativeMath.so\" "
              "Runtime=\"../Producer/NativeMath.so\"/>"
              "</ItemGroup></Project>");
    for (const bool optimize : { false, true })
    {
        output.clear();
        error.clear();
        const auto executable = dllProducer / (optimize ? "NominalDllO2.exe" : "NominalDllO0.exe");
        const ExitCode result = emitLibrary("--emit-project-oop-exe",
                                            nominalDllConsumer / "NominalConsumer.nsproj",
                                            executable,
                                            output,
                                            error,
                                            optimize);
        tests.expect(result == ExitCode::Success,
                     std::string("metadata-backed DLL consumer imports struct "
                                 "layout and enum identity at ") +
                         (optimize ? "O2 (" : "O0 (") + error + ")");
        if (result == ExitCode::Success)
        {
            tests.expect(runExecutable(executable) == 42,
                         std::string("DLL nominal ABI executes to 42 at ") + (optimize ? "O2" : "O0"));
        }
    }

    const auto callbackDllConsumer = dllRoot / "CallbackConsumer";
    writeFile(callbackDllConsumer / "Main.ns", R"NS(
namespace Consumer
{
    public class Program
    {
        private static int PlusTwo(int value) { return value + 2; }

        public static int Main()
        {
            Precompiled.Transform callback = Program.PlusTwo;
            return Precompiled.Callbacks.Invoke(callback, 40);
        }
    }
}
)NS");
    writeFile(callbackDllConsumer / "CallbackConsumer.nsproj",
              "<Project><PropertyGroup><Name>CallbackDllConsumer</Name>"
              "<OutputType>Exe</OutputType></PropertyGroup><ItemGroup>"
              "<Compile Include=\"**/*.ns\"/>"
              "<LibraryReference Include=\"../Producer/NativeMath.so\" "
              "Runtime=\"../Producer/NativeMath.so\"/>"
              "</ItemGroup></Project>");
    for (const bool optimize : { false, true })
    {
        output.clear();
        error.clear();
        const auto executable = dllProducer / (optimize ? "CallbackDllO2.exe" : "CallbackDllO0.exe");
        const ExitCode result = emitLibrary("--emit-project-oop-exe",
                                            callbackDllConsumer / "CallbackConsumer.nsproj",
                                            executable,
                                            output,
                                            error,
                                            optimize);
        tests.expect(result == ExitCode::Success,
                     std::string("metadata-backed DLL consumer reconstructs an "
                                                              "extern C delegate callback at ") +
                         (optimize ? "O2 (" : "O0 (") + error + ")");
        if (result == ExitCode::Success)
            tests.expect(runExecutable(executable) == 42,
                         std::string("DLL precompiled callback executes to 42 at ") +
                             (optimize ? "O2" : "O0"));
    }

    const auto managedDllConsumer = dllRoot / "ManagedDelegateConsumer";
    writeFile(managedDllConsumer / "Main.ns", R"NS(
public class Program
{
    public static int Main()
    {
        raii Precompiled.ManagedTransform direct = Precompiled.ManagedCallbacks.MakeStatic();
        raii Precompiled.ManagedTransform closure = Precompiled.ManagedCallbacks.MakeClosure(2);
        raii Precompiled.ManagedCallbacks target = new Precompiled.ManagedCallbacks(2);
        raii Precompiled.ManagedTransform instance =
            Precompiled.ManagedCallbacks.MakeInstance(move(target));
        return Precompiled.ManagedCallbacks.Invoke(direct, 10) +
            Precompiled.ManagedCallbacks.Invoke(closure, 10) +
            Precompiled.ManagedCallbacks.Invoke(instance, 8) + 8;
    }
}
)NS");
    writeFile(managedDllConsumer / "ManagedDelegateConsumer.nsproj",
              "<Project><PropertyGroup><Name>ManagedDelegateDllConsumer</Name>"
              "<OutputType>Exe</OutputType></PropertyGroup><ItemGroup>"
              "<Compile Include=\"**/*.ns\"/>"
              "<LibraryReference Include=\"../Producer/NativeMath.so\" "
              "Runtime=\"../Producer/NativeMath.so\"/>"
              "</ItemGroup></Project>");
    for (const bool optimize : {false, true})
    {
        output.clear();
        error.clear();
        const auto executable = dllProducer /
            (optimize ? "ManagedDelegateDllO2.exe" : "ManagedDelegateDllO0.exe");
        const ExitCode result = emitLibrary("--emit-project-oop-exe",
                                            managedDllConsumer / "ManagedDelegateConsumer.nsproj",
                                            executable, output, error, optimize);
        tests.expect(result == ExitCode::Success,
                     std::string("ordinary delegates and closures cross a DLL boundary at ") +
                         (optimize ? "O2 (" : "O0 (") + error + ")");
        if (result == ExitCode::Success)
            tests.expect(runExecutable(executable) == 42,
                         std::string("DLL delegate code/context/destructor ABI executes to 42 at ") +
                             (optimize ? "O2" : "O0"));
    }

    const auto exceptionDllConsumer = dllRoot / "ExceptionConsumer";
    writeFile(exceptionDllConsumer / "Main.ns", R"NS(
using Precompiled;

public class Program
{
    public static int Main()
    {
        int finallyCount = 0;
        raii Problem problem = new Problem(40);
        try
        {
            CrossModuleExceptions.Raise(move(problem));
        }
        catch (Problem caught)
        {
            return caught.Code + finallyCount + 2;
        }
        finally
        {
            finallyCount += 1;
        }
        return 1;
    }
}
)NS");
    writeFile(exceptionDllConsumer / "ExceptionConsumer.nsproj",
              "<Project><PropertyGroup><Name>ExceptionDllConsumer</Name>"
              "<OutputType>Exe</OutputType></PropertyGroup><ItemGroup>"
              "<Compile Include=\"**/*.ns\"/>"
              "<LibraryReference Include=\"../Producer/NativeMath.so\" "
              "Runtime=\"../Producer/NativeMath.so\"/>"
              "</ItemGroup></Project>");
    for (const bool optimize : {false, true})
    {
        output.clear();
        error.clear();
        const auto executable = dllProducer /
            (optimize ? "ExceptionDllO2.exe" : "ExceptionDllO0.exe");
        const ExitCode result = emitLibrary("--emit-project-oop-exe",
                                            exceptionDllConsumer / "ExceptionConsumer.nsproj",
                                            executable, output, error, optimize);
        tests.expect(result == ExitCode::Success,
                     std::string("typed exceptions, RTTI and finally cross a DLL boundary at ") +
                         (optimize ? "O2 (" : "O0 (") + error + ")");
        if (result == ExitCode::Success)
            tests.expect(runExecutable(executable) == 42,
                         std::string("DLL exception identity and cleanup execute to 42 at ") +
                             (optimize ? "O2" : "O0"));
    }

    const auto opaqueDllConsumer = dllRoot / "OpaqueClassConsumer";
    writeFile(opaqueDllConsumer / "Main.ns", R"NS(
namespace Consumer
{
    using Precompiled;

    public sealed class LocalCounter : CounterBase, IScore
    {
        public LocalCounter(int value) : base(value) { }
        public override int Score() { return Value + 2; }
    }

    public class Program
    {
        public static int Main()
        {
            raii Precompiled.Counter value = new Precompiled.Counter(40);
            int answer = value.Add(2);
            if (Precompiled.Objects.Read(value) != 42) { return 1; }
            raii Precompiled.BonusCounter polymorphic = new Precompiled.BonusCounter(40);
            borrowed Precompiled.CounterBase baseView = polymorphic;
            borrowed Precompiled.IScore interfaceView = polymorphic;
            if (baseView.Score() != 42) { return 2; }
            if (interfaceView.Score() != 42) { return 3; }
            if (Precompiled.GenericAlgorithms.ScoreOf<Precompiled.BonusCounter>(polymorphic) != 42)
            {
                return 4;
            }
            raii LocalCounter local = new LocalCounter(40);
            borrowed Precompiled.CounterBase localBase = local;
            borrowed Precompiled.IScore localInterface = local;
            if (local.Score() != 42) { return 6; }
            if (localBase.Score() != 42) { return 7; }
            if (localInterface.Score() != 42) { return 8; }
            Precompiled.Lifetime.Reset();
            {
                raii Precompiled.Tracked tracked = new Precompiled.Tracked();
            }
            if (Precompiled.Lifetime.Destroyed() != 1) { return 5; }
            return answer;
        }
    }
}
)NS");
    writeFile(opaqueDllConsumer / "OpaqueClassConsumer.nsproj",
              "<Project><PropertyGroup><Name>OpaqueClassDllConsumer</Name>"
              "<OutputType>Exe</OutputType></PropertyGroup><ItemGroup>"
              "<Compile Include=\"**/*.ns\"/>"
              "<LibraryReference Include=\"../Producer/NativeMath.so\" "
              "Runtime=\"../Producer/NativeMath.so\"/>"
              "</ItemGroup></Project>");
    for (const bool optimize : { false, true })
    {
        output.clear();
        error.clear();
        const auto executable = dllProducer / (optimize ? "OpaqueClassDllO2.exe" : "OpaqueClassDllO0.exe");
        const ExitCode result = emitLibrary("--emit-project-oop-exe",
                                            opaqueDllConsumer / "OpaqueClassConsumer.nsproj",
                                            executable,
                                            output,
                                            error,
                                            optimize);
        tests.expect(result == ExitCode::Success,
                     std::string("metadata-backed DLL consumer constructs a "
                                                              "precompiled class and calls a "
                                 "concrete instance receiver at ") +
                         (optimize ? "O2 (" : "O0 (") + error + ")");
        if (result == ExitCode::Success)
        {
            tests.expect(runExecutable(executable) == 42,
                         std::string("DLL precompiled construction and ownership execute to 42 at ") +
                             (optimize ? "O2" : "O0"));
        }
    }

    const auto automaticDllConsumer = dllRoot / "AutomaticConsumer";
    writeFile(automaticDllConsumer / "Main.ns", R"NS(
namespace Consumer
{
    public class Program
    {
        public static int Main() { return Precompiled.Math.Add(20); }
    }
}
)NS");
    writeFile(automaticDllConsumer / "AutomaticConsumer.nsproj",
              "<Project><PropertyGroup><Name>AutomaticDllConsumer</"
              "Name><OutputType>Exe</OutputType>"
              "</PropertyGroup><ItemGroup><Compile Include=\"**/*.ns\"/>"
              "<LibraryReference Include=\"../Producer/NativeMath.so\" "
              "Runtime=\"../Producer/NativeMath.so\"/>"
              "</ItemGroup></Project>");
    output.clear();
    error.clear();
    const auto automaticDllExecutable = dllProducer / "AutomaticConsumer.exe";
    const ExitCode automaticDllResult = emitLibrary("--emit-project-oop-exe",
                                                    automaticDllConsumer / "AutomaticConsumer.nsproj",
                                                    automaticDllExecutable,
                                                    output,
                                                    error,
                                                    true);
    tests.expect(automaticDllResult == ExitCode::Success,
                 "metadata-backed DLL consumer resolves NativeSharp overloads "
                 "without an extern C redeclaration (" +
                     error + ")");
    if (automaticDllResult == ExitCode::Success)
    {
        tests.expect(runExecutable(automaticDllExecutable) == 42,
                     "metadata-backed DLL overload calls use the import library "
                     "and execute to 42");
    }

    const auto compositeDllProducer = dllRoot / "CompositeProducer";
    writeFile(compositeDllProducer / "Main.ns", R"NS(
namespace Precompiled
{
    public class CompositeDll
    {
        public static int Answer()
        {
            Box<long> value;
            value.Value = GenericAlgorithms.Identity<long>((long)41);
            return (int)value.Read() + Math.Add(0, 1);
        }
    }
}
)NS");
    writeFile(compositeDllProducer / "CompositeDllProducer.nsproj",
              "<Project><PropertyGroup><Name>CompositeDllProducer</Name>"
              "<OutputType>SharedLibrary</OutputType></PropertyGroup><ItemGroup>"
              "<Compile Include=\"**/*.ns\"/>"
              "<LibraryReference Include=\"../Producer/NativeMath.so\" "
              "Runtime=\"../Producer/NativeMath.so\"/>"
              "</ItemGroup></Project>");
    output.clear();
    error.clear();
    const auto compositeDll = compositeDllProducer / "CompositeNative.so";
    const ExitCode compositeDllResult = emitLibrary("--emit-project-oop-so",
                                                    compositeDllProducer / "CompositeDllProducer.nsproj",
                                                    compositeDll,
                                                    output,
                                                    error,
                                                    true);
    tests.expect(compositeDllResult == ExitCode::Success,
                 "DLL producer consumes a dynamic nominal dependency without "
                 "source sharing (" +
                     error + ")");
    // Linux: no runtime closure is copied beside a shared library (Windows DLL search); the loader finds
    // NativeMath.so through the run path or LD_LIBRARY_PATH.
    LibraryMetadata compositeDllMetadata;
    std::string compositeMetadataError;
    tests.expect(compositeDllResult == ExitCode::Success &&
                     LibraryMetadataCodec{}.read(
                         compositeDllProducer / "CompositeNative.nsmeta",
                         compositeDllMetadata,
                         compositeMetadataError) &&
                     compositeDllMetadata.binaryDependencies.empty(),
                 "a linked DLL does not republish private inputs as static binary-closure edges");

    const auto compositeSiblingProducer = dllRoot / "CompositeSiblingProducer";
    writeFile(compositeSiblingProducer / "Main.ns", R"NS(
namespace Precompiled
{
    public class CompositeSibling
    {
        public static int Zero()
        {
            Box<long> value;
            value.Value = GenericAlgorithms.Identity<long>((long)0);
            return (int)value.Read() + Math.Add(0, 0);
        }
    }
}
)NS");
    writeFile(compositeSiblingProducer / "CompositeSiblingProducer.nsproj",
              "<Project><PropertyGroup><Name>CompositeSiblingProducer</Name>"
              "<OutputType>SharedLibrary</OutputType></PropertyGroup><ItemGroup>"
              "<Compile Include=\"**/*.ns\"/>"
              "<LibraryReference Include=\"../Producer/NativeMath.so\" "
              "Runtime=\"../Producer/NativeMath.so\"/>"
              "</ItemGroup></Project>");
    output.clear();
    error.clear();
    const auto compositeSiblingDll = compositeSiblingProducer / "CompositeSibling.so";
    const ExitCode compositeSiblingResult = emitLibrary("--emit-project-oop-so",
                                                         compositeSiblingProducer / "CompositeSiblingProducer.nsproj",
                                                         compositeSiblingDll,
                                                         output,
                                                         error,
                                                         true);
    tests.expect(compositeSiblingResult == ExitCode::Success,
                 "a second DLL composes the same dynamic generic dependency without auxiliary symbol collisions (" +
                     error + ")");
    // Linux: no copy of the transitive runtime is packaged beside the sibling shared library (Windows DLL search).

    const auto compositeDllConsumer = dllRoot / "CompositeConsumer";
    writeFile(compositeDllConsumer / "Main.ns", R"NS(
public class Program
{
    public static int Main() { return Precompiled.CompositeDll.Answer(); }
}
)NS");
    writeFile(compositeDllConsumer / "CompositeDllConsumer.nsproj",
              "<Project><PropertyGroup><Name>CompositeDllConsumer</"
              "Name><OutputType>Exe</OutputType>"
              "</PropertyGroup><ItemGroup><Compile Include=\"**/*.ns\"/>"
              "<LibraryReference Include=\"../CompositeProducer/CompositeNative.so\" "
              "Runtime=\"../CompositeProducer/CompositeNative.so\"/>"
              "</ItemGroup></Project>");
    for (const bool optimize : { false, true })
    {
        output.clear();
        error.clear();
        const auto packageRoot = usesNsLinker()
                                     ? root / "package_outside_checkout"
                                     : root / std::filesystem::path(u8"paquete_áé_运行");
        const auto packageDirectory = packageRoot / (optimize ? "O2" : "O0");
        std::filesystem::create_directories(packageDirectory);
        const auto executable = packageDirectory / "CompositeConsumer.exe";
        const ExitCode result = emitLibraryFreshProcess(
            "--emit-project-oop-exe",
            compositeDllConsumer / "CompositeDllConsumer.nsproj",
            executable,
            output,
            error,
            optimize);
        tests.expect(result == ExitCode::Success,
                     std::string("consumer links only the top-level DLL of a "
                                 "nominal dependency chain at ") +
                         (optimize ? "O2 (" : "O0 (") + error + ")");
        ElfImageVerifier compositeConsumerVerifier;
        tests.expect(result == ExitCode::Success && compositeConsumerVerifier.verify(executable) &&
                         contains(compositeConsumerVerifier.info().importedLibraries, "CompositeNative.so.1") &&
                         !contains(compositeConsumerVerifier.info().importedLibraries, "NativeMath.so.1"),
                     "the final executable needs only the top-level shared library while its private NativeMath "
                     "dependency stays transitive");
        // Linux: no runtime closure is copied into the package folder (Windows DLL search); the program runs from
        // the out-of-checkout folder with the producer folders on LD_LIBRARY_PATH.
        if (result == ExitCode::Success)
        {
            tests.expect(runExecutable(executable, {compositeDllProducer, dllProducer}) == 42,
                         std::string("transitive nominal DLL composition executes to 42 at ") +
                             (optimize ? "O2" : "O0"));
        }
    }

    const auto diamondConsumer = dllRoot / "DiamondConsumer";
    writeFile(diamondConsumer / "Main.ns", R"NS(
public class Program
{
    public static int Main()
    {
        return Precompiled.CompositeDll.Answer() + Precompiled.CompositeSibling.Zero();
    }
}
)NS");
    writeFile(diamondConsumer / "DiamondConsumer.nsproj",
              "<Project><PropertyGroup><Name>DiamondConsumer</Name><OutputType>Exe</OutputType>"
              "</PropertyGroup><ItemGroup><Compile Include=\"**/*.ns\"/>"
              "<LibraryReference Include=\"../CompositeProducer/CompositeNative.so\" "
              "Runtime=\"../CompositeProducer/CompositeNative.so\"/>"
              "<LibraryReference Include=\"../CompositeSiblingProducer/CompositeSibling.so\" "
              "Runtime=\"../CompositeSiblingProducer/CompositeSibling.so\"/>"
              "</ItemGroup></Project>");
    const auto diamondPackage = root / "diamond_package_o0";
    std::filesystem::create_directories(diamondPackage);
    const auto diamondExecutable = diamondPackage / "DiamondConsumer.exe";
    output.clear();
    error.clear();
    const ExitCode diamondResult = emitLibraryFreshProcess(
        "--emit-project-oop-exe",
        diamondConsumer / "DiamondConsumer.nsproj",
        diamondExecutable,
        output,
        error,
        false);
    ElfImageVerifier diamondVerifier;
    tests.expect(diamondResult == ExitCode::Success && diamondVerifier.verify(diamondExecutable) &&
                     contains(diamondVerifier.info().importedLibraries, "CompositeNative.so.1") &&
                     contains(diamondVerifier.info().importedLibraries, "CompositeSibling.so.1") &&
                     !contains(diamondVerifier.info().importedLibraries, "NativeMath.so.1"),
                 "O0 diamond consumer imports both top-level DLLs while the shared dependency remains transitive (" +
                     error + ")");
    // Linux: no runtime closure is packaged beside the program (Windows DLL search), so there are no copies to
    // deduplicate; the loader maps the one NativeMath.so that both shared libraries need.
    if (diamondResult == ExitCode::Success)
        tests.expect(runExecutable(diamondExecutable, {compositeDllProducer, compositeSiblingProducer, dllProducer}) == 42,
                     "O0 diamond DLL composition with shared generics, RTTI and runtime executes to 42");

    const auto wrongProducer = dllRoot / "WrongProducer";
    writeProject(wrongProducer, "WrongProducer", "SharedLibrary", R"NS(
public class Other
{
    public static export extern C int Add(int left, int right) { return left - right; }
}
)NS");
    output.clear();
    error.clear();
    const auto wrongDll = wrongProducer / "Wrong.so";
    tests.expect(
        emitLibrary("--emit-project-oop-so", wrongProducer / "WrongProducer.nsproj", wrongDll, output, error, true) ==
            ExitCode::Success,
        "mismatched-runtime negative fixture builds its own valid DLL");

    const auto basenameProducer = dllRoot / "BasenameCollisionProducer";
    writeProject(basenameProducer, "BasenameCollisionProducer", "SharedLibrary", R"NS(
namespace Collision
{
    public class Service
    {
        public static export extern C int OtherAnswer() { return 42; }
    }
}
)NS");
    output.clear();
    error.clear();
    const auto collidingDll = basenameProducer / "NativeMath.so";
    tests.expect(emitLibrary("--emit-project-oop-so",
                             basenameProducer / "BasenameCollisionProducer.nsproj",
                             collidingDll,
                             output,
                             error,
                             true) == ExitCode::Success,
                 "basename-collision fixture emits a second valid NativeMath.so with a distinct module contract");

    const auto basenameConsumer = dllRoot / "BasenameCollisionConsumer";
    writeFile(basenameConsumer / "Main.ns", R"NS(
public class Program
{
    public static int Main() { return Precompiled.Math.Add(20, 22); }
}
)NS");
    writeFile(basenameConsumer / "BasenameCollisionConsumer.nsproj",
              "<Project><PropertyGroup><Name>BasenameCollisionConsumer</Name>"
              "<OutputType>Exe</OutputType></PropertyGroup><ItemGroup>"
              "<Compile Include=\"**/*.ns\"/>"
              "<LibraryReference Include=\"../Producer/NativeMath.so\" "
              "Runtime=\"../Producer/NativeMath.so\"/>"
              "<LibraryReference Include=\"../BasenameCollisionProducer/NativeMath.so\" "
              "Runtime=\"../BasenameCollisionProducer/NativeMath.so\"/>"
              "</ItemGroup></Project>");
    output.clear();
    error.clear();
    tests.expect(emitLibrary("--emit-project-oop-exe",
                             basenameConsumer / "BasenameCollisionConsumer.nsproj",
                             basenameConsumer / "BasenameCollisionConsumer.exe",
                             output,
                             error,
                             true) == ExitCode::CompilationError,
                 "two module contracts cannot claim distinct runtime files with the same DLL basename");
    // Linux: the diagnostic names runtime libraries (shared libraries, by their resolved file NativeMath.so.1.0.0)
    // instead of DLLs.
    tests.expect(error.find("require different runtime libraries named 'NativeMath.so") != std::string::npos,
                 "DLL basename collision is diagnosed before link and packaging");

    const auto wrongNativeArchiveConsumer = dllRoot / "WrongNativeArchiveConsumer";
    writeFile(wrongNativeArchiveConsumer / "Main.ns", R"NS(
public class Program
{
    public static int Main() { return Precompiled.Math.Blend(20); }
}
)NS");
    writeFile(wrongNativeArchiveConsumer / "WrongNativeArchiveConsumer.nsproj",
              "<Project><PropertyGroup><Name>WrongNativeArchiveConsumer</"
              "Name><OutputType>Exe</OutputType>"
              "</PropertyGroup><ItemGroup><Compile Include=\"**/*.ns\"/>"
              "<LibraryReference Include=\"../WrongProducer/Wrong.so\" "
              "Metadata=\"../Producer/NativeMath.nsmeta\" "
              "Runtime=\"../WrongProducer/Wrong.so\"/>"
              "</ItemGroup></Project>");
    output.clear();
    error.clear();
    tests.expect(emitLibrary("--emit-project-oop-exe",
                             wrongNativeArchiveConsumer / "WrongNativeArchiveConsumer.nsproj",
                             wrongNativeArchiveConsumer / "WrongNativeArchiveConsumer.exe",
                             output,
                             error,
                             true) == ExitCode::CompilationError,
                 "a same-shaped C import library cannot impersonate a NativeSharp module");
    tests.expect(error.find("does not contain NativeSharp symbol") != std::string::npos,
                 "native archive/metadata mismatch reports the missing mangled "
                 "symbol before link");

    const auto mismatchConsumer = dllRoot / "MismatchConsumer";
    writeFile(mismatchConsumer / "Main.ns", consumerSource);
    writeFile(mismatchConsumer / "MismatchConsumer.nsproj",
              "<Project><PropertyGroup><Name>MismatchConsumer</"
              "Name><OutputType>Exe</OutputType>"
              "</PropertyGroup><ItemGroup><Compile Include=\"**/*.ns\"/>"
              "<LibraryReference Include=\"../Producer/NativeMath.so\" "
              "Metadata=\"../Producer/NativeMath.nsmeta\" "
              "Runtime=\"../WrongProducer/Wrong.so\"/>"
              "</ItemGroup></Project>");
    output.clear();
    error.clear();
    tests.expect(emitLibrary("--emit-project-oop-exe",
                             mismatchConsumer / "MismatchConsumer.nsproj",
                             mismatchConsumer / "MismatchConsumer.exe",
                             output,
                             error,
                             true) == ExitCode::CompilationError,
                 "LibraryReference rejects a runtime DLL that does not match its "
                 "metadata");
    // Linux: the runtime of the reference is checked against the dynamic symbols of the shared library.
    tests.expect(error.find("does not export the metadata contract of module") != std::string::npos,
                 "same-shaped wrong shared library is rejected by its NativeSharp export set");
}

void testOutputKindGuards(TestContext& tests, const std::filesystem::path& root)
{
    const std::filesystem::path directory = root / "WrongKind";
    writeProject(directory, "WrongKind", "Exe", R"NS(
class Program
{
    public static int Main() { return 0; }
    public static int Add(int a, int b) { return a + b; }
}
)NS");

    std::string output;
    std::string error;
    tests.expect(emitLibrary("--emit-project-oop-lib",
                             directory / "WrongKind.nsproj",
                             directory / "WrongKind.a",
                             output,
                             error,
                             false) == ExitCode::CompilationError,
                 "static-library emission rejects an Exe root project");
    tests.expect(error.find("requires root OutputType Library or StaticLibrary") != std::string::npos,
                 "wrong static-library project kind reports a precise Stage 46 "
                 "diagnostic");

    output.clear();
    error.clear();
    tests.expect(emitLibrary("--emit-project-oop-so",
                             directory / "WrongKind.nsproj",
                             directory / "WrongKind.so",
                             output,
                             error,
                             false) == ExitCode::CompilationError,
                 "DLL emission rejects an Exe root project");
    tests.expect(error.find("requires root OutputType SharedLibrary") != std::string::npos,
                 "wrong DLL project kind reports a precise Stage 46 diagnostic");
}

void testStaticLibraryKeepsReferencesExternal(TestContext& tests, const std::filesystem::path& root)
{
    const auto contractRoot = root / "StaticLibraryExternalReferences";
    const auto dependency = contractRoot / "Dependency";
    const auto producer = contractRoot / "Producer";
    writeProject(dependency, "ExternalDependency", "StaticLibrary", R"NS(
namespace External
{
    public class ValueSource
    {
        public static int Value() { return 42; }
    }
}
)NS");

    std::string output;
    std::string error;
    const auto dependencyLibrary = dependency / "ExternalDependency.a";
    tests.expect(emitLibrary("--emit-project-oop-lib",
                             dependency / "ExternalDependency.nsproj",
                             dependencyLibrary,
                             output,
                             error,
                             false) == ExitCode::Success,
                 "dependency archive for external-reference ownership is emitted (" + error + ")");

    writeFile(producer / "Producer.ns", R"NS(
using External;

namespace Surface
{
    public class Api
    {
        public static int Read() { return ValueSource.Value(); }
    }
}
)NS");
    writeFile(producer / "Producer.nsproj",
              "<Project><PropertyGroup><Name>ExternalReferenceProducer</Name>"
              "<OutputType>StaticLibrary</OutputType></PropertyGroup><ItemGroup>"
              "<Compile Include=\"**/*.ns\"/>"
              "<LibraryReference Include=\"../Dependency/ExternalDependency.a\"/>"
              "</ItemGroup></Project>");
    output.clear();
    error.clear();
    const auto producerLibrary = producer / "ExternalReferenceProducer.a";
    tests.expect(emitLibrary("--emit-project-oop-lib",
                             producer / "Producer.nsproj",
                             producerLibrary,
                             output,
                             error,
                             false) == ExitCode::Success,
                 "producer archive keeps its LibraryReference as an external dependency (" + error + ")");

    TargetArchiveVerifier verifier;
    const bool archiveValid = verifier.verify(producerLibrary);
    tests.expect(archiveValid,
                 "producer archive without vendored references remains a valid ELF archive");
    if (!archiveValid) return;
    const auto& symbols = verifier.info().symbolNames;
    const bool ownsProducerMethod = std::ranges::any_of(symbols, [](const std::string& symbol) {
        return symbol.find("ExternalReferenceProducer$3A$3ASurface$2EApi__Read") != std::string::npos;
    });
    const bool vendorsDependencyMethod = std::ranges::any_of(symbols, [](const std::string& symbol) {
        return symbol.find("ExternalDependency$3A$3AExternal$2EValueSource__Value") != std::string::npos;
    });
    tests.expect(ownsProducerMethod,
                 "producer archive retains the root project's own public implementation");
    tests.expect(!vendorsDependencyMethod,
                 "producer archive does not flatten a LibraryReference implementation into itself");
}

void testPrecompiledGenericInterfaceHierarchy(TestContext& tests, const std::filesystem::path& root)
{
    const auto contractRoot = root / "PrecompiledGenericInterfaceHierarchy";
    const auto producer = contractRoot / "Producer";
    const auto consumer = contractRoot / "Consumer";
    writeProject(producer, "GenericInterfaceProducer", "StaticLibrary", R"NS(
namespace GenericContracts
{
    public interface IValue<T>
    {
        public T Get();
    }

    public interface ITaggedValue<T> : IValue<T>
    {
        public int Tag();
    }

    public class Box<T> : ITaggedValue<T>
    {
        private T stored;
        public Box(T value) { stored = value; }
        public T Get() { return stored; }
        public int Tag() { return 2; }
        public static owned Box<T> Create(T value) { return new Box<T>(value); }
    }

    public class Reader<T> where T : IValue<int>
    {
        public static int Read(T value) { return value.Get(); }
    }
}
)NS");

    std::string output;
    std::string error;
    const auto library = producer / "GenericInterfaceProducer.a";
    const ExitCode producerResult = emitLibrary(
        "--emit-project-oop-lib", producer / "GenericInterfaceProducer.nsproj",
        library, output, error, false);
    tests.expect(producerResult == ExitCode::Success,
        "O0 producer emits a generic interface hierarchy and constrained generic class (" + error + ")");
    output.clear();
    error.clear();
    tests.expect(producerResult == ExitCode::Success &&
                     verifyLibraryArtifacts(producer / "GenericInterfaceProducer.nsmeta",
                         library, output, error) == ExitCode::Success,
        "generic interface templates, inheritance, constraints, and physical identities verify in NSMETA (" +
            error + ")");

    writeFile(consumer / "Main.ns", R"NS(
using GenericContracts;

public class Program
{
    public static int Main()
    {
        raii Box<int> box = Box<int>.Create(40);
        borrowed ITaggedValue<int> tagged = box;
        return Reader<Box<int>>.Read(box) + tagged.Tag();
    }
}
)NS");
    writeFile(consumer / "GenericInterfaceConsumer.nsproj",
        "<Project><PropertyGroup><Name>GenericInterfaceConsumer</Name><OutputType>Exe</OutputType>"
        "</PropertyGroup><ItemGroup><Compile Include=\"**/*.ns\"/>"
        "<LibraryReference Include=\"../Producer/GenericInterfaceProducer.a\"/>"
        "</ItemGroup></Project>");
    output.clear();
    error.clear();
    const auto executable = consumer / "GenericInterfaceConsumer.exe";
    const ExitCode consumerResult = emitLibrary(
        "--emit-project-oop-exe", consumer / "GenericInterfaceConsumer.nsproj",
        executable, output, error, false);
    tests.expect(consumerResult == ExitCode::Success,
        "O0 source-free consumer closes public generic interfaces and their constraints from NSMETA (" +
            error + ")");
    if (consumerResult == ExitCode::Success)
        tests.expect(runExecutable(executable) == 42,
            "precompiled generic interface inheritance and dispatch execute to 42");
}
} // namespace

int main(int argc, char** argv)
{
    // Directed O0 entry point used to validate the fresh-process boundary without running the
    // complete Stage 46 O0/O2 corpus. It is intentionally not registered as a separate CTest.
    if (argc == 4 && std::string_view(argv[1]) == "--fresh-process-o0")
    {
        std::string output;
        std::string error;
        const std::filesystem::path executable = argv[3];
        const ExitCode result = emitLibraryFreshProcess(
            "--emit-project-oop-exe", argv[2], executable, output, error, false);
        if (result != ExitCode::Success) return 1;
        return runExecutable(executable) == 42 ? 0 : 2;
    }

    TestContext tests;
    const std::filesystem::path root = nativesharp::tests::evidenceRoot("nativesharp_stage46_native_libraries");
    std::error_code cleanupError;
    std::filesystem::remove_all(root, cleanupError);
    std::filesystem::create_directories(root, cleanupError);

    testProjectKinds(tests, root);
    testRuntimeSupportMode(tests);
    testStaticLibrary(tests, root);
    testDynamicLibrary(tests, root);
    testPrecompiledDllRegressionCorpus(tests, root);
    testDllP4ImportedSignaturesAndEvents(tests, root);
    testDllP4ImportedBaseContract(tests, root);
    testCompileOnlyMetadataReferenceDoesNotPromiseRuntime(tests, root);
    testDllP4ProtectedConsumerCallableContract(tests, root);
    testDllP4ProtectedVirtualAccessors(tests, root);
    testDllP4QualifiedBaseIdentity(tests, root);
    testDllP4FoundationAndImportedCleanup(tests, root);
    testDllP4PrivateStagingSurface(tests, root);
    testPrecompiledStructConstructorContract(tests, root);
    testPrecompiledNumericConstantContract(tests, root);
    testPrecompiledStringConstantContract(tests, root);
    testPrecompiledNewVirtualSlotContract(tests, root);
    testPrecompiledTypeSemanticFlags(tests, root);
    testPrecompiledOperatorsAndConversions(tests, root);
    testPrecompiledMutableStaticFieldContract(tests, root);
    testPrecompiledImplicitClassConstructionContract(tests, root);
    testPrecompiledNestedTypeContract(tests, root);
    testPrecompiledExternCImportContract(tests, root);
    testMetadataOnlyDllContract(tests, root);
    testSynthesizedSymbolHygiene(tests, root);
    testReusableTemplateClosureAcrossLibraries(tests, root);
    testPrecompiledLibraryReferences(tests, root);
    testOutputKindGuards(tests, root);
    testStaticLibraryKeepsReferencesExternal(tests, root);
    testPrecompiledGenericInterfaceHierarchy(tests, root);

    return tests.resultKeeping(root);
}
