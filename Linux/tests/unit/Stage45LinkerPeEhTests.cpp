#include "nativesharp/Basic/ExitCode.h"
#include "nativesharp/Driver/Driver.h"
#include "nativesharp/Platform/Linux/Linker/ElfExecutableVerifier.h"
#include "nativesharp/Platform/Linux/Linker/ElfImageKind.h"

#include "../support/LinuxParity.h"
#include "../support/TestContext.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace
{
using nativesharp::ExitCode;
using nativesharp::driver::Driver;
using nativesharp::linker::ElfExecutableInfo;
using nativesharp::linker::ElfExecutableVerifier;
using nativesharp::linker::ElfImageKind;
using nativesharp::tests::linux_parity::NativeRun;
using nativesharp::tests::linux_parity::runNative;
using nativesharp::tests::TestContext;

void writeFile(const std::filesystem::path& path, std::string_view text)
{
    std::filesystem::create_directories(path.parent_path());
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    stream << text;
}

void writeProject(
    const std::filesystem::path& directory,
    std::string_view name,
    std::string_view source)
{
    writeFile(
        directory / (std::string(name) + ".nsproj"),
        "<Project><PropertyGroup><Name>" + std::string(name) +
            "</Name></PropertyGroup><ItemGroup><Compile Include=\"**/*.ns\" /></ItemGroup></Project>");
    writeFile(directory / "Main.ns", source);
}

// Linux: the PE import table checks (KERNEL32.dll, ucrtbase.dll) become checks of the ELF dynamic section and of the
// sections and undefined dynamic symbols that carry Itanium exception handling (.eh_frame, .gcc_except_table, the
// runtime personality imported from the NativeSharp runtime library).
bool containsLibrary(const ElfExecutableInfo& info, std::string_view expected)
{
    for (const std::string& library : info.needed)
    {
        if (library == expected)
        {
            return true;
        }
    }
    return false;
}

std::uint64_t readLittle(const std::string& bytes, std::size_t offset, std::size_t size)
{
    std::uint64_t value = 0;
    if (offset + size > bytes.size())
    {
        return 0;
    }
    for (std::size_t index = 0; index < size; ++index)
    {
        value |= static_cast<std::uint64_t>(static_cast<unsigned char>(bytes[offset + index])) << (8 * index);
    }
    return value;
}

std::string readCString(const std::string& bytes, std::size_t offset)
{
    if (offset >= bytes.size())
    {
        return {};
    }
    const std::size_t end = bytes.find('\0', offset);
    if (end == std::string::npos)
    {
        return {};
    }
    return bytes.substr(offset, end - offset);
}

// Section names and undefined dynamic symbols of a 64-bit little-endian ELF file.
struct ElfLinkView final
{
    std::vector<std::string> sections;
    std::vector<std::string> undefinedDynamicSymbols;
};

ElfLinkView readElfLinkView(const std::filesystem::path& path)
{
    ElfLinkView view;
    std::ifstream stream(path, std::ios::binary);
    std::ostringstream text;
    text << stream.rdbuf();
    const std::string bytes = text.str();
    if (bytes.size() < 64)
    {
        return view;
    }
    const std::uint64_t sectionOffset = readLittle(bytes, 40, 8);
    const std::uint64_t sectionSize = readLittle(bytes, 58, 2);
    const std::uint64_t sectionCount = readLittle(bytes, 60, 2);
    const std::uint64_t namesIndex = readLittle(bytes, 62, 2);
    if (sectionSize != 64)
    {
        return view;
    }
    const std::size_t namesHeader = static_cast<std::size_t>(sectionOffset + namesIndex * sectionSize);
    const std::uint64_t namesOffset = readLittle(bytes, namesHeader + 24, 8);
    std::uint64_t dynsymOffset = 0;
    std::uint64_t dynsymSize = 0;
    std::uint64_t dynstrOffset = 0;
    for (std::uint64_t index = 0; index < sectionCount; ++index)
    {
        const std::size_t header = static_cast<std::size_t>(sectionOffset + index * sectionSize);
        const std::uint64_t nameOffset = readLittle(bytes, header, 4);
        const std::uint64_t type = readLittle(bytes, header + 4, 4);
        const std::string name = readCString(bytes, static_cast<std::size_t>(namesOffset + nameOffset));
        view.sections.push_back(name);
        // SHT_DYNSYM; its sh_link names the string table.
        if (type == 11)
        {
            dynsymOffset = readLittle(bytes, header + 24, 8);
            dynsymSize = readLittle(bytes, header + 32, 8);
            const std::uint64_t link = readLittle(bytes, header + 40, 4);
            const std::size_t linkHeader = static_cast<std::size_t>(sectionOffset + link * sectionSize);
            dynstrOffset = readLittle(bytes, linkHeader + 24, 8);
        }
    }
    for (std::uint64_t symbol = 0; symbol + 24 <= dynsymSize; symbol += 24)
    {
        const std::size_t entry = static_cast<std::size_t>(dynsymOffset + symbol);
        const std::uint64_t nameOffset = readLittle(bytes, entry, 4);
        const std::uint64_t sectionIndex = readLittle(bytes, entry + 6, 2);
        if (nameOffset == 0)
        {
            continue;
        }
        if (sectionIndex != 0)
        {
            continue;
        }
        view.undefinedDynamicSymbols.push_back(readCString(bytes, static_cast<std::size_t>(dynstrOffset + nameOffset)));
    }
    return view;
}

bool contains(const std::vector<std::string>& names, std::string_view expected)
{
    return std::find(names.begin(), names.end(), expected) != names.end();
}

ExitCode emitProjectExe(
    const std::filesystem::path& project,
    const std::filesystem::path& executable,
    std::string& output,
    std::string& error,
    bool optimize)
{
    Driver driver;
    std::ostringstream out;
    std::ostringstream err;
    const std::string projectText = project.string();
    const std::string executableText = executable.string();
    if (optimize)
    {
        const std::array<std::string_view, 5> args = {
            "-O2", "--emit-project-oop-exe", projectText, "-o", executableText};
        const ExitCode result = driver.run(args, out, err);
        output = out.str();
        error = err.str();
        return result;
    }
    const std::array<std::string_view, 4> args = {
        "--emit-project-oop-exe", projectText, "-o", executableText};
    const ExitCode result = driver.run(args, out, err);
    output = out.str();
    error = err.str();
    return result;
}

void testEndToEndEhPe(TestContext& tests, const std::filesystem::path& root)
{
    const std::filesystem::path directory = root / "EhPeApp";
    writeProject(directory, "EhPeApp", R"NS(
namespace NativeSharp.Core
{
    public class Exception { }
    public interface IDisposable { void Dispose(); }
}
using NativeSharp.Core;

class BaseProblem : Exception { }
class DerivedProblem : BaseProblem { }

class Resource : IDisposable
{
    public void Dispose() { int cleaned = 1; }
}

class Program
{
    public static int Main()
    {
        using (Resource resource = new Resource())
        {
            try
            {
                throw new DerivedProblem();
            }
            catch (DerivedProblem derived)
            {
                return 11;
            }
            catch (BaseProblem baseProblem)
            {
                return 22;
            }
            finally
            {
                int finalized = 33;
            }
        }
        return 44;
    }
}
)NS");

    const std::filesystem::path executable = directory / "EhPeApp.exe";
    std::string output;
    std::string error;
    const ExitCode result = emitProjectExe(
        directory / "EhPeApp.nsproj", executable, output, error, false);
    tests.expect(result == ExitCode::Success,
        "Stage 45.12 driver emits a complete OOP EH executable");
    tests.expect(error.empty(),
        "successful OOP EH executable generation keeps stderr empty");
    tests.expect(output.find("project OOP executable emission: ok") != std::string::npos,
        "driver reports successful project OOP ELF executable emission");
    // Linux: the driver names the entry symbol on its "entry:" line ("entry-symbol:" in the Windows tree).
    tests.expect(output.find("entry: __nsc_method_EhPeApp$3A$3AProgram__Main") != std::string::npos,
        "driver exposes the selected mangled static Main entry symbol");
    tests.expect(std::filesystem::is_regular_file(executable) &&
            std::filesystem::file_size(executable) > 1024,
        "Stage 45.12 produces a non-trivial ELF executable artifact");

    ElfExecutableVerifier verifier;
    const bool verified = verifier.verify(executable, ElfImageKind::DynamicExecutable);
    tests.expect(verified,
        "ELF verifier accepts the linked OOP EH executable as a dynamic executable (" + verifier.error() + ")");
    if (!verified)
    {
        return;
    }
    const ElfExecutableInfo& info = verifier.info();
    tests.expect(info.entryPoint != 0,
        "final OOP EH executable has a native entry point");
    tests.expect(!info.interpreter.empty(),
        "final OOP EH executable names the program interpreter of the system");
    tests.expect(containsLibrary(info, "libnativesharp.so.1"),
        "final executable needs the NativeSharp runtime library for its runtime services");
    tests.expect(containsLibrary(info, "libc.so.6"),
        "final executable needs the C library of the system");
    // Linux: no CLR header, console subsystem or PE32+ magic exist in ELF; the ELF verifier checks the file kind.
    const ElfLinkView view = readElfLinkView(executable);
    tests.expect(contains(view.sections, ".eh_frame"),
        "Itanium EH executable carries unwind tables (.eh_frame)");
    tests.expect(contains(view.sections, ".eh_frame_hdr"),
        "Itanium EH executable carries the unwind table index (.eh_frame_hdr)");
    tests.expect(contains(view.sections, ".gcc_except_table"),
        "Itanium EH executable carries the language-specific data of its landing pads (.gcc_except_table)");
    tests.expect(contains(view.undefinedDynamicSymbols, "__nsrt_personality_v0"),
        "the unwind tables name the NativeSharp personality of the runtime library");
    tests.expect(contains(view.undefinedDynamicSymbols, "__nativesharp_throw"),
        "NativeSharp throw transport resolves to the runtime library");

    const NativeRun run = runNative(directory, executable, directory / "EhPeApp.log");
    tests.expect(run.started && !run.crashed && run.exitCode == 11,
        "the OOP EH executable catches the derived exception natively and exits with 11 (got " +
            std::to_string(run.exitCode) + ": " + run.output + ")");
}

void testEntryPointContract(TestContext& tests, const std::filesystem::path& root)
{
    const std::filesystem::path missing = root / "MissingMain";
    writeProject(missing, "MissingMain", R"NS(
class Program
{
    public static int Run() { return 1; }
}
)NS");
    const std::filesystem::path missingExe = missing / "MissingMain.exe";
    std::string output;
    std::string error;
    tests.expect(emitProjectExe(
            missing / "MissingMain.nsproj", missingExe, output, error, false) ==
            ExitCode::CompilationError,
        "OOP executable generation rejects a project without static int Main()");
    tests.expect(error.find(
            "requires exactly one int Main() or int Main(string[] args) function or static method") !=
            std::string::npos,
        "missing project entry point reports the namespace-or-method contract");
    tests.expect(!std::filesystem::exists(missingExe),
        "missing-entry failure leaves no stale executable");

    const std::filesystem::path ambiguous = root / "AmbiguousMain";
    writeProject(ambiguous, "AmbiguousMain", R"NS(
class First { public static int Main() { return 1; } }
class Second { public static int Main() { return 2; } }
)NS");
    const std::filesystem::path ambiguousExe = ambiguous / "AmbiguousMain.exe";
    output.clear();
    error.clear();
    tests.expect(emitProjectExe(
            ambiguous / "AmbiguousMain.nsproj", ambiguousExe, output, error, false) ==
            ExitCode::CompilationError,
        "OOP executable generation rejects multiple static int Main() methods");
    tests.expect(error.find("multiple int Main() entry points") != std::string::npos,
        "ambiguous project entry point reports a deterministic diagnostic");
    tests.expect(!std::filesystem::exists(ambiguousExe),
        "ambiguous-entry failure leaves no stale executable");
}

void testO2Linkage(TestContext& tests, const std::filesystem::path& root)
{
    const std::filesystem::path directory = root / "OptimizedEh";
    writeProject(directory, "OptimizedEh", R"NS(
namespace NativeSharp.Core { public class Exception { } }
using NativeSharp.Core;
class Problem : Exception { }
class Program
{
    public static int Main()
    {
        try { throw new Problem(); }
        catch (Problem problem) { return 7; }
    }
}
)NS");
    const std::filesystem::path executable = directory / "OptimizedEh.exe";
    std::string output;
    std::string error;
    tests.expect(emitProjectExe(
            directory / "OptimizedEh.nsproj", executable, output, error, true) == ExitCode::Success,
        "O2 project OOP EH executable links through the same Stage 45.12 path");
    tests.expect(error.empty() && output.find("optimization: O2") != std::string::npos,
        "O2 executable generation reports the requested LLVM optimization level");
    ElfExecutableVerifier verifier;
    const bool verified = verifier.verify(executable, ElfImageKind::DynamicExecutable);
    tests.expect(verified,
        "optimized OOP EH executable remains a structurally valid ELF executable (" + verifier.error() + ")");
    if (verified)
    {
        const ElfLinkView view = readElfLinkView(executable);
        tests.expect(contains(view.sections, ".eh_frame") &&
                contains(view.undefinedDynamicSymbols, "__nsrt_personality_v0"),
            "O2 preserves Itanium unwind metadata and the NativeSharp personality import");
        const NativeRun run = runNative(directory, executable, directory / "OptimizedEh.log");
        tests.expect(run.started && !run.crashed && run.exitCode == 7,
            "the O2 OOP EH executable catches its exception natively and exits with 7 (got " +
                std::to_string(run.exitCode) + ": " + run.output + ")");
    }
}
}

int main()
{
    TestContext tests;
    const std::filesystem::path root =
        std::filesystem::temp_directory_path() / "nativesharp_stage45_12_linker_pe_eh";
    std::error_code cleanupError;
    std::filesystem::remove_all(root, cleanupError);
    std::filesystem::create_directories(root, cleanupError);

    testEndToEndEhPe(tests, root);
    testEntryPointContract(tests, root);
    testO2Linkage(tests, root);

    std::filesystem::remove_all(root, cleanupError);
    return tests.result();
}
