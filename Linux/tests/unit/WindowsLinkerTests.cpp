#include "nativesharp/Frontend/FrontendCompilation.h"
#include "nativesharp/LLVM/LlvmLowerer.h"
#include "nativesharp/LLVM/LlvmModule.h"
#include "nativesharp/LLVM/LlvmTargetMachine.h"
#include "nativesharp/Linker/LldLinker.h"
#include "nativesharp/Passes/OptimizationModule.h"
#include "nativesharp/Platform/Linux/Linker/ElfExecutableVerifier.h"
#include "nativesharp/Platform/Linux/Linker/ElfImageKind.h"
#include "nativesharp/Platform/Linux/Linker/LinuxExecutableBuilder.h"
#include "nativesharp/Platform/Linux/Linker/LinuxLinkMode.h"
#include "nativesharp/Sema/SemanticAnalyzer.h"

#include "../support/LinuxParity.h"
#include "../support/TestContext.h"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// Linux: the Windows tree's Stage 19 linker test (WindowsExecutableBuilder, PE32+ verification, KERNEL32/UCRT
// imports, NSLink import libraries) checks the same capability here through the Linux mechanism: the program is
// emitted as an x86-64 ELF object, linked by the ELF linker inside nsc (LinuxExecutableBuilder) into a dynamic
// executable (L13), verified by ElfExecutableVerifier and run natively.

namespace
{
using nativesharp::frontend::FrontendCompilation;
using nativesharp::linker::ElfExecutableVerifier;
using nativesharp::linker::ElfImageKind;
using nativesharp::linker::LinuxExecutableBuilder;
using nativesharp::linker::LinuxLinkMode;
using nativesharp::llvm_backend::LlvmCodeGenFileType;
using nativesharp::llvm_backend::LlvmLowerer;
using nativesharp::llvm_backend::LlvmModule;
using nativesharp::llvm_backend::LlvmOptimizationLevel;
using nativesharp::llvm_backend::LlvmTargetMachine;

std::unique_ptr<LlvmModule> compileProgram(
    std::string_view source,
    FrontendCompilation& compilation,
    std::unique_ptr<LlvmLowerer>& lowerer)
{
    if (!compilation.compileBuffer(
            std::filesystem::path("windows_linker_test.ns"),
            std::string(source),
            true))
    {
        return nullptr;
    }
    if (compilation.semanticAnalyzer() == nullptr || compilation.optimizationModule() == nullptr)
    {
        return nullptr;
    }

    lowerer = std::make_unique<LlvmLowerer>(compilation.semanticAnalyzer()->globalSymbols());
    return lowerer->lower(compilation.optimizationModule());
}

// Emits `module` as an x86-64 ELF object beside `executablePath` and links it with LinuxExecutableBuilder, as the
// Windows tree's WindowsExecutableBuilder::build did in one step.
bool buildExecutable(
    LlvmModule& module,
    const std::filesystem::path& executablePath,
    LinuxLinkMode linkMode,
    std::string& error)
{
    std::unique_ptr<LlvmTargetMachine> target = LlvmTargetMachine::createDefaultX64(error);
    if (target == nullptr)
    {
        return false;
    }
    if (!target->configureModuleForTarget(module, error))
    {
        return false;
    }
    const std::filesystem::path objectPath =
        std::filesystem::temp_directory_path() / (executablePath.filename().string() + ".o");
    if (!target->emit(module, objectPath, LlvmCodeGenFileType::Object, error))
    {
        return false;
    }
    LinuxExecutableBuilder builder;
    builder.setLinkMode(linkMode);
    const std::vector<std::filesystem::path> objects = {objectPath};
    const bool built = builder.buildObjects(
        std::span<const std::filesystem::path>(objects), executablePath, LlvmOptimizationLevel::O0, "Main", error);
    std::error_code cleanupError;
    std::filesystem::remove(objectPath, cleanupError);
    return built;
}

std::vector<unsigned char> readBytes(const std::filesystem::path& path)
{
    std::ifstream stream(path, std::ios::binary);
    std::vector<unsigned char> bytes;
    char character = 0;
    while (stream.get(character))
    {
        bytes.push_back(static_cast<unsigned char>(character));
    }
    return bytes;
}

void writeBytes(const std::filesystem::path& path, const std::vector<unsigned char>& bytes)
{
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    stream.write(
        reinterpret_cast<const char*>(bytes.data()),
        static_cast<std::streamsize>(bytes.size()));
}

void setU16(std::vector<unsigned char>& bytes, std::size_t offset, std::uint16_t value)
{
    bytes[offset] = static_cast<unsigned char>(value & 0xffU);
    bytes[offset + 1] = static_cast<unsigned char>((value >> 8U) & 0xffU);
}

void setU32(std::vector<unsigned char>& bytes, std::size_t offset, std::uint32_t value)
{
    bytes[offset] = static_cast<unsigned char>(value & 0xffU);
    bytes[offset + 1] = static_cast<unsigned char>((value >> 8U) & 0xffU);
    bytes[offset + 2] = static_cast<unsigned char>((value >> 16U) & 0xffU);
    bytes[offset + 3] = static_cast<unsigned char>((value >> 24U) & 0xffU);
}

bool containsLibrary(const std::vector<std::string>& libraries, std::string_view expected)
{
    return std::find(libraries.begin(), libraries.end(), expected) != libraries.end();
}

class ScopedEnvironmentVariable final
{
public:
    ScopedEnvironmentVariable(std::string name, std::string value)
        : name_(std::move(name))
    {
        const char* previous = std::getenv(name_.c_str());
        if (previous != nullptr)
        {
            hadPrevious_ = true;
            previous_ = previous;
        }
        setenv(name_.c_str(), value.c_str(), 1);
    }

    ScopedEnvironmentVariable(const ScopedEnvironmentVariable&) = delete;
    ScopedEnvironmentVariable& operator=(const ScopedEnvironmentVariable&) = delete;

    ~ScopedEnvironmentVariable()
    {
        if (hadPrevious_)
        {
            setenv(name_.c_str(), previous_.c_str(), 1);
        }
        else
        {
            unsetenv(name_.c_str());
        }
    }

private:
    std::string name_;
    std::string previous_;
    bool hadPrevious_ = false;
};

// Linux: the Windows tree runs this fixture only on Windows, from an A: folder; here it uses a temporary folder and
// the Linux NSLink name (nslink) looked up in PATH.
void testConfiguredLinkerDiscoveryByName(
    nativesharp::tests::TestContext& tests,
    const std::filesystem::path& root)
{
    using nativesharp::linker::LldLinker;

    std::error_code filesystemError;
    std::filesystem::remove_all(root, filesystemError);
    std::filesystem::create_directories(root, filesystemError);
    const std::filesystem::path executable = root / "nslink";
    writeBytes(executable, std::vector<unsigned char>{0x7f, 'E', 'L', 'F'});

    {
        ScopedEnvironmentVariable path("PATH", root.string());
        ScopedEnvironmentVariable configured("NSC_LINKER", "nslink");
        std::string error;
        std::unique_ptr<LldLinker> linker = LldLinker::discover(error);
        tests.expect(linker != nullptr && linker->executablePath() == executable,
            "NSC_LINKER resolves nslink by name from PATH");
        tests.expect(error.empty(), "named NSC_LINKER discovery keeps its diagnostic empty");
    }

    {
        ScopedEnvironmentVariable path("PATH", (root / "missing").string());
        ScopedEnvironmentVariable configured("NSC_LINKER", executable.string());
        std::string error;
        std::unique_ptr<LldLinker> linker = LldLinker::discover(error);
        tests.expect(linker != nullptr && linker->executablePath() == executable,
            "NSC_LINKER preserves an explicit executable path without consulting PATH");
    }

    {
        ScopedEnvironmentVariable path("PATH", (root / "missing").string());
        ScopedEnvironmentVariable configured("NSC_LINKER", "nslink");
        std::string error;
        std::unique_ptr<LldLinker> linker = LldLinker::discover(error);
        tests.expect(linker == nullptr &&
                error == "NSC_LINKER executable 'nslink' was not found in PATH",
            "a missing named NSC_LINKER reports the exact PATH lookup failure");
    }

    std::filesystem::remove_all(root, filesystemError);
}
}

int main()
{
    using nativesharp::linker::LldLinker;
    using nativesharp::tests::TestContext;
    using nativesharp::tests::linux_parity::NativeRun;
    using nativesharp::tests::linux_parity::runNative;

    TestContext tests;
    std::error_code cleanupError;

    testConfiguredLinkerDiscoveryByName(
        tests,
        std::filesystem::temp_directory_path() / "nativesharp_nsc_linker_path_discovery");

    // Linux: NSLink is optional (docs/PARITY.md A2): products are linked by the LLD inside nsc, so the ambient
    // discovery either finds NSLink or reports the exact diagnostic. The librarian and the NSLink import-library
    // checks are removed: Linux links shared objects directly and nsc writes GNU archives itself.
    std::string discoveryError;
    std::unique_ptr<LldLinker> linker = LldLinker::discover(discoveryError);
    if (linker != nullptr)
    {
        tests.expect(discoveryError.empty(), "successful NSLink discovery keeps its diagnostic empty");
        tests.expect(std::filesystem::is_regular_file(linker->executablePath()),
            "discovered NSLink path names a real executable file");
    }
    else
    {
        tests.expect(!discoveryError.empty(),
            "NSLink discovery without NSLink reports why it found none");
    }

    FrontendCompilation compilation;
    std::unique_ptr<LlvmLowerer> lowerer;
    std::unique_ptr<LlvmModule> module = compileProgram(
        "extern C int puts(char* text);"
        "int DynamicStack(int n) {"
        "    int* values = stackalloc int[n];"
        "    values[0] = n;"
        "    return values[0];"
        "}"
        "int Main() { puts(\"NativeSharp stage 19\"); return DynamicStack(12000); }",
        compilation,
        lowerer);
    tests.expect(module != nullptr, "linker fixture reaches optimized and lowered LLVM IR");

    const std::filesystem::path workDirectory =
        std::filesystem::temp_directory_path() / "nativesharp_stage19_linker";
    std::filesystem::remove_all(workDirectory, cleanupError);
    std::filesystem::create_directories(workDirectory, cleanupError);
    const std::filesystem::path executablePath = workDirectory / "nativesharp_stage19_linker_test";

    std::string buildError;
    if (module != nullptr)
    {
        tests.expect(buildExecutable(*module, executablePath, LinuxLinkMode::Dynamic, buildError),
            "LinuxExecutableBuilder emits and links an ELF executable (" + buildError + ")");
        tests.expect(buildError.empty(), "successful ELF construction keeps its diagnostic empty");
        tests.expect(std::filesystem::is_regular_file(executablePath) &&
                std::filesystem::file_size(executablePath) > 512,
            "linked Linux executable exists and is non-trivial");

        ElfExecutableVerifier verifier;
        tests.expect(verifier.verify(executablePath, ElfImageKind::DynamicExecutable),
            "NativeSharp ELF verifier accepts the linked executable (" + verifier.error() + ")");
        tests.expect(verifier.info().sectionCount > 0,
            "linked executable contains one or more ELF sections");
        tests.expect(verifier.info().programHeaderCount > 0,
            "linked executable contains program headers");
        tests.expect(verifier.info().entryPoint != 0,
            "linked executable has a non-zero native entry point");
        tests.expect(!verifier.info().interpreter.empty(),
            "linked dynamic executable names the program interpreter of the system");
        tests.expect(containsLibrary(verifier.info().needed, "libc.so.6"),
            "linked executable needs the C library of the system for puts and its runtime services");
        tests.expect(containsLibrary(verifier.info().needed, "libnativesharp.so.1"),
            "linked dynamic executable needs the NativeSharp runtime library");
        // Linux: no PE32+ magic, console subsystem, CLR header, __chkstk (KERNELBASE) or UCRT personality exist in
        // ELF; dynamic stack allocation is probed inline by LLVM on Linux.

        // The program runs natively: puts writes its line, and DynamicStack(12000) is the exit status modulo 256.
        const NativeRun run = runNative(workDirectory, executablePath, workDirectory / "stage19.log");
        // The status 224 is above 128, so NativeRun::crashed cannot tell it from a signal; the exact status can.
        tests.expect(run.started && run.exitCode == (12000 & 0xff),
            "Stage 19 executable runs natively and exits with DynamicStack(12000) (got " +
                std::to_string(run.exitCode) + ")");
        tests.expect(run.output.find("NativeSharp stage 19") != std::string::npos,
            "Stage 19 executable writes its line through the C library puts");

        const std::vector<unsigned char> original = readBytes(executablePath);
        tests.expect(original.size() > 512, "ELF corruption tests start from a complete executable image");
        if (original.size() > 512)
        {
            const std::filesystem::path corruptedPath = workDirectory / "nativesharp_stage19_corrupt";

            std::vector<unsigned char> corrupted = original;
            corrupted[1] = 'N';
            writeBytes(corruptedPath, corrupted);
            tests.expect(!verifier.verify(corruptedPath, ElfImageKind::DynamicExecutable),
                "ELF verifier rejects a broken ELF signature");

            corrupted = original;
            setU16(corrupted, 18, 3);
            writeBytes(corruptedPath, corrupted);
            tests.expect(!verifier.verify(corruptedPath, ElfImageKind::DynamicExecutable),
                "ELF verifier rejects a non-x86-64 image");

            corrupted = original;
            corrupted[4] = 1;
            writeBytes(corruptedPath, corrupted);
            tests.expect(!verifier.verify(corruptedPath, ElfImageKind::DynamicExecutable),
                "ELF verifier rejects a 32-bit image");

            corrupted = original;
            setU16(corrupted, 16, 2);
            writeBytes(corruptedPath, corrupted);
            tests.expect(!verifier.verify(corruptedPath, ElfImageKind::DynamicExecutable),
                "ELF verifier rejects a position-dependent image as a dynamic executable");

            tests.expect(!verifier.verify(executablePath, ElfImageKind::StaticExecutable),
                "ELF verifier rejects a dynamic executable where a static one is expected");
            // Linux: the zero-entry-point, subsystem and CLR-header corruptions are PE fields with no ELF counterpart.

            std::filesystem::remove(corruptedPath, cleanupError);
        }
    }

    // Linux: the Windows GUI subsystem has no Linux counterpart; the builder's other product kind, a static
    // executable (L13), is linked and verified instead.
    {
        FrontendCompilation staticCompilation;
        std::unique_ptr<LlvmLowerer> staticLowerer;
        std::unique_ptr<LlvmModule> staticModule =
            compileProgram("int Main() { return 0; }", staticCompilation, staticLowerer);
        tests.expect(staticModule != nullptr, "static executable fixture reaches LLVM lowering");
        if (staticModule != nullptr)
        {
            const std::filesystem::path staticPath = workDirectory / "nativesharp_stage19_static_test";
            std::string staticError;
            tests.expect(buildExecutable(*staticModule, staticPath, LinuxLinkMode::Static, staticError),
                "LinuxExecutableBuilder links a static executable (" + staticError + ")");
            ElfExecutableVerifier staticVerifier;
            tests.expect(staticVerifier.verify(staticPath, ElfImageKind::StaticExecutable),
                "ELF verifier accepts the static executable (" + staticVerifier.error() + ")");
            tests.expect(staticVerifier.info().interpreter.empty() && staticVerifier.info().needed.empty(),
                "static executable has no program interpreter and needs no shared library");
            const NativeRun run = runNative(workDirectory, staticPath, workDirectory / "static.log");
            tests.expect(run.started && !run.crashed && run.exitCode == 0,
                "static executable runs natively and exits with 0");
            std::filesystem::remove(staticPath, cleanupError);
        }
    }

    {
        const std::filesystem::path tinyPath = workDirectory / "nativesharp_stage19_tiny";
        writeBytes(tinyPath, std::vector<unsigned char>{0x7f, 'E'});
        ElfExecutableVerifier verifier;
        tests.expect(!verifier.verify(tinyPath, ElfImageKind::DynamicExecutable),
            "ELF verifier rejects a truncated executable");
        tests.expect(verifier.error().find("smaller than its header") != std::string::npos,
            "truncated ELF diagnostic identifies the incomplete ELF header");
        std::filesystem::remove(tinyPath, cleanupError);
    }

    if (module != nullptr)
    {
        const std::filesystem::path missingDirectory =
            std::filesystem::temp_directory_path() / "nativesharp_stage19_missing_dir" / "bad";
        std::filesystem::remove_all(missingDirectory.parent_path(), cleanupError);
        std::string invalidError;
        tests.expect(!buildExecutable(*module, missingDirectory, LinuxLinkMode::Dynamic, invalidError),
            "LinuxExecutableBuilder rejects an output path in a missing directory");
        tests.expect(invalidError.find("nativesharp_stage19_missing_dir") != std::string::npos,
            "missing output directory reports a diagnostic naming the missing folder (" + invalidError + ")");
        tests.expect(!std::filesystem::exists(missingDirectory),
            "missing output directory leaves no executable");
    }

    {
        FrontendCompilation unresolvedCompilation;
        std::unique_ptr<LlvmLowerer> unresolvedLowerer;
        std::unique_ptr<LlvmModule> unresolvedModule = compileProgram(
            "extern C int MissingNativeSymbol();"
            "int Main() { return MissingNativeSymbol(); }",
            unresolvedCompilation,
            unresolvedLowerer);
        tests.expect(unresolvedModule != nullptr,
            "unresolved extern C fixture remains valid through LLVM lowering");
        if (unresolvedModule != nullptr)
        {
            const std::filesystem::path unresolvedPath = workDirectory / "nativesharp_stage19_unresolved_test";
            std::string unresolvedError;
            tests.expect(!buildExecutable(*unresolvedModule, unresolvedPath, LinuxLinkMode::Dynamic, unresolvedError),
                "the ELF link rejects an unresolved external NativeSharp program symbol");
            tests.expect(unresolvedError.find("MissingNativeSymbol") != std::string::npos,
                "unresolved-link diagnostic preserves the missing symbol name");
            tests.expect(!std::filesystem::exists(unresolvedPath),
                "failed linking does not leave a stale executable artifact");
        }
    }

    if (module != nullptr)
    {
        const std::filesystem::path spacedDirectory =
            std::filesystem::temp_directory_path() / "nativesharp stage19 paths";
        std::filesystem::remove_all(spacedDirectory, cleanupError);
        std::filesystem::create_directory(spacedDirectory, cleanupError);
        const std::filesystem::path spacedPath = spacedDirectory / "native sharp program";
        std::string spacedError;
        tests.expect(buildExecutable(*module, spacedPath, LinuxLinkMode::Dynamic, spacedError),
            "linking supports output paths containing spaces (" + spacedError + ")");
        tests.expect(std::filesystem::is_regular_file(spacedPath),
            "space-containing output path receives the linked executable");
        ElfExecutableVerifier spacedVerifier;
        tests.expect(spacedVerifier.verify(spacedPath, ElfImageKind::DynamicExecutable),
            "ELF verifier accepts the executable produced in a path containing spaces");
        const NativeRun run = runNative(spacedDirectory, spacedPath, spacedDirectory / "run.log");
        tests.expect(run.started && run.exitCode == (12000 & 0xff),
            "the executable in a path containing spaces runs natively");
        std::filesystem::remove_all(spacedDirectory, cleanupError);
    }

    std::filesystem::remove_all(workDirectory, cleanupError);
    return tests.result();
}
