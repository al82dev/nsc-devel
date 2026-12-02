#include "nativesharp/Basic/ArtifactTransaction.h"
#include "nativesharp/Basic/ExitCode.h"
#include "nativesharp/Driver/DiagnosticBundle.h"
#include "nativesharp/Driver/Driver.h"
#include "nativesharp/Platform/Linux/Linker/ElfExecutableVerifier.h"
#include "nativesharp/Platform/Linux/Linker/ElfImageKind.h"
#include "nativesharp/Platform/Linux/Linker/LinuxRuntimeLibrary.h"

#include "../support/TestContext.h"

#include <array>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace
{
namespace fs = std::filesystem;
using nativesharp::ExitCode;

// Linux: the Win32 extended-length prefix and wide-path file APIs have no Linux counterpart; Linux paths have no
// 260-character limit, so the standard library reads the long paths directly.
bool regular(const fs::path& path)
{
    std::error_code error;
    return fs::is_regular_file(path, error);
}

std::string readFile(const fs::path& path)
{
    std::ifstream stream(path, std::ios::binary);
    std::ostringstream text;
    text << stream.rdbuf();
    return text.str();
}

void writeFile(const fs::path& path, std::string_view text)
{
    fs::create_directories(path.parent_path());
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    stream << text;
}

ExitCode run(const std::vector<std::string>& owned, std::string& output, std::string& error)
{
    std::vector<std::string_view> arguments;
    for (const std::string& value : owned) arguments.push_back(value);
    std::ostringstream out;
    std::ostringstream err;
    const ExitCode code = nativesharp::driver::Driver{}.run(arguments, out, err);
    output = out.str();
    error = err.str();
    return code;
}

fs::path longDirectory(const fs::path& root)
{
    fs::path result = root;
    for (unsigned index = 0; index != 8; ++index)
        result /= "native-sharp-long-output-component-0123456789";
    return result;
}
}

int main()
{
    using nativesharp::basic::ArtifactTransaction;
    using nativesharp::basic::OutputFailureKind;
    using nativesharp::tests::TestContext;
    TestContext tests;

    const fs::path root = fs::path(NSC_BINARY_DIR) / "ns3_t34_long_path_publication";
    std::error_code ignored;
    fs::remove_all(root, ignored);
    fs::create_directories(root, ignored);
    const fs::path outputs = longDirectory(root / "outputs");
    tests.expect(outputs.native().size() > 260U,
        "fixture final output directory is longer than 260 characters");
    // Linux: no NSC_WINDOWS_RUNTIME_LIBRARY; the Linux runtime is built into nsc.

    const fs::path executableProjectRoot = root / "exe";
    writeFile(executableProjectRoot / "LongExe.nsproj",
        "<Project><PropertyGroup><Name>LongExe</Name><OutputType>Exe</OutputType></PropertyGroup>"
        "<ItemGroup><Compile Include=\"**/*.ns\"/></ItemGroup></Project>");
    writeFile(executableProjectRoot / "Main.ns",
        "public class Program { public static int Main() { return 0; } }");

    const fs::path libraryProjectRoot = root / "lib";
    writeFile(libraryProjectRoot / "LongLibrary.nsproj",
        "<Project><PropertyGroup><Name>LongLibrary</Name><OutputType>StaticLibrary</OutputType></PropertyGroup>"
        "<ItemGroup><Compile Include=\"**/*.ns\"/></ItemGroup></Project>");
    writeFile(libraryProjectRoot / "Api.ns",
        "public class Api { public static int Answer() { return 42; } }");

    std::string output;
    std::string error;
    const fs::path object = outputs / "LongExe.o";
    const ExitCode objectCode = run({"--emit-project-oop-obj",
        (executableProjectRoot / "LongExe.nsproj").string(), "-O0", "-o", object.string()}, output, error);
    tests.expect(objectCode == ExitCode::Success && regular(object),
        "object publishes through a long-path transaction (" + error + output + ")");

    output.clear();
    error.clear();
    // Linux: no PDB (the DWARF debug information is inside the ELF executable); the set of a dynamic executable is
    // the executable and the runtime library published next to it (L15).
    const fs::path executable = outputs / "LongExe";
    const ExitCode executableCode = run({"--emit-project-oop-exe",
        (executableProjectRoot / "LongExe.nsproj").string(), "-O0", "-g", "-o", executable.string()},
        output, error);
    tests.expect(executableCode == ExitCode::Success && regular(executable) &&
            regular(outputs / nativesharp::linker::LinuxRuntimeLibrary::soname()),
        "executable and runtime library publish as one long-path artifact set (" + error + output + ")");
    nativesharp::linker::ElfExecutableVerifier executableVerifier;
    tests.expect(executableVerifier.verify(executable, nativesharp::linker::ElfImageKind::DynamicExecutable),
        "the long-path executable is a dynamic x86-64 ELF executable (" + executableVerifier.error() + ")");

    output.clear();
    error.clear();
    const fs::path library = outputs / "libLongLibrary.a";
    const ExitCode libraryCode = run({"--emit-project-oop-lib",
        (libraryProjectRoot / "LongLibrary.nsproj").string(), "-O0", "-o", library.string()}, output, error);
    tests.expect(libraryCode == ExitCode::Success && regular(library) &&
            regular(outputs / "libLongLibrary.h") && regular(outputs / "libLongLibrary.nsmeta"),
        "library, host header, and NSMETA publish as one long-path artifact set (" + error + output + ")");

    const fs::path diagnostic = outputs / "failure.nsdiag";
    const std::string projectArgument = (executableProjectRoot / "LongExe.nsproj").string();
    const std::array<std::string_view, 2> diagnosticArguments = {
        "--check-project-oop-mir", projectArgument};
    std::string diagnosticError;
    const bool diagnosticWritten = nativesharp::driver::writeDiagnosticBundle(
        executableProjectRoot / "LongExe.nsproj", diagnostic, ExitCode::CompilationError,
        "stdout", "stderr", {}, diagnosticArguments, diagnosticError);
    tests.expect(diagnosticWritten && regular(diagnostic) &&
            readFile(diagnostic).starts_with("NSDIAG 1\n"),
        "diagnostic log uses the same long-path-safe transactional publisher (" + diagnosticError + ")");

    // Linux: classifyWindowsOutputError maps Win32 error codes (ERROR_FILENAME_EXCED_RANGE...); it has no Linux
    // counterpart and the Linux transaction reports the system error message.

    const fs::path rollbackRoot = root / "rollback";
    fs::create_directories(rollbackRoot, ignored);
    const fs::path first = rollbackRoot / "first.txt";
    const fs::path second = rollbackRoot / "second.txt";
    writeFile(first, "old-first");
    writeFile(second, "old-second");
    ArtifactTransaction transaction;
    fs::path firstStage;
    fs::path secondStage;
    std::string transactionError;
    const bool staged = transaction.add(first, firstStage, transactionError) &&
        transaction.add(second, secondStage, transactionError);
    tests.expect(staged && firstStage.filename() == first.filename() &&
            secondStage.filename() == second.filename() &&
            firstStage.parent_path() != secondStage.parent_path(),
        "transaction stages preserve artifact basenames in isolated directories");
    if (staged)
    {
        writeFile(firstStage, "new-first");
        writeFile(secondStage, "new-second");
    }
    // Linux: there is no mandatory file locking (the Windows test held the second member open without sharing).
    // A third member that must not replace an existing file fails to install after the first two were installed,
    // which exercises the same rollback of the whole set.
    const fs::path third = rollbackRoot / "third.txt";
    writeFile(third, "old-third");
    const fs::path thirdStage = rollbackRoot / "third-stage" / "third.txt";
    writeFile(thirdStage, "new-third");
    const bool thirdStaged = staged && transaction.addStagedNoReplace(third, thirdStage, transactionError);
    const bool committed = thirdStaged && transaction.commit(transactionError);
    tests.expect(thirdStaged && !committed &&
            transactionError.find("rollback-complete") != std::string::npos &&
            readFile(first) == "old-first" && readFile(second) == "old-second" &&
            readFile(third) == "old-third",
        "a member that cannot be installed aborts the set and restores every previous artifact (" +
            transactionError + ")");

    const fs::path occupiedDestination = root / "occupied.o";
    fs::create_directory(occupiedDestination, ignored);
    ArtifactTransaction occupiedTransaction;
    fs::path occupiedStage;
    std::string occupiedError;
    const bool occupiedStaged =
        occupiedTransaction.add(occupiedDestination, occupiedStage, occupiedError);
    if (occupiedStaged) writeFile(occupiedStage, "must-not-replace-directory");
    const bool occupiedCommitted =
        occupiedStaged && occupiedTransaction.commit(occupiedError);
    tests.expect(!occupiedCommitted && fs::is_directory(occupiedDestination) &&
            fs::is_empty(occupiedDestination) &&
            occupiedError.find("destination-not-regular") != std::string::npos,
        "transaction refuses to replace an occupied directory with a file");

    const fs::path unicodeDestination =
        root / L"paquete_\u00e1\u00e9_\u8fd0\u884c" / L"resultado.txt";
    ArtifactTransaction unicodeTransaction;
    fs::path unicodeStage;
    std::string unicodeError;
    const bool unicodeStaged =
        unicodeTransaction.add(unicodeDestination, unicodeStage, unicodeError);
    if (unicodeStaged) writeFile(unicodeStage, "unicode-ok");
    const bool unicodeCommitted = unicodeStaged && unicodeTransaction.commit(unicodeError);
    tests.expect(unicodeCommitted && readFile(unicodeDestination) == "unicode-ok",
        "transaction creates and publishes into a non-ASCII (UTF-8) output directory (" + unicodeError + ")");

    fs::remove_all(root, ignored);
    return tests.result();
}
