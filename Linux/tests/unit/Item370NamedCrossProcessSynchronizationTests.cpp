#include "nativesharp/Basic/ExitCode.h"
#include "nativesharp/Driver/Driver.h"
#include "nativesharp/LLVM/LlvmModule.h"
#include "nativesharp/Platform/Linux/Runtime/LinuxRuntimeBuilder.h"

#include "../support/LinuxParity.h"
#include "../support/TestContext.h"

#include <array>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <future>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>

// Linux: the named kernel objects of Win32 (OpenEventA) become POSIX shared memory objects of the runtime under
// /dev/shm, named "/nativesharp-sync.<name>" (LinuxRuntimeSynchronization.c).

namespace
{
using nativesharp::ExitCode;
using nativesharp::driver::Driver;
using nativesharp::tests::TestContext;

void writeFile(const std::filesystem::path& path, std::string_view contents)
{
    std::filesystem::create_directories(path.parent_path());
    std::ofstream stream(path, std::ios::binary);
    stream << contents;
}

ExitCode runDriver(std::span<const std::string_view> arguments, std::string& output, std::string& error)
{
    std::ostringstream outputStream;
    std::ostringstream errorStream;
    const ExitCode result = Driver{}.run(arguments, outputStream, errorStream);
    output = outputStream.str();
    error = errorStream.str();
    return result;
}

bool buildExecutable(
    const std::filesystem::path& project,
    const std::filesystem::path& executable,
    std::string_view level,
    std::string& diagnostic)
{
    const std::string projectText = project.string();
    const std::string executableText = executable.string();
    const std::array<std::string_view, 5> arguments = {
        "--emit-project-oop-exe", projectText, level, "-o", executableText};
    std::string output;
    std::string error;
    const bool ok = runDriver(arguments, output, error) == ExitCode::Success;
    diagnostic = error + output;
    return ok;
}
}

int main()
{
    TestContext tests;
    const auto sourceRoot = std::filesystem::path(NSC_LIBRARIES_SOURCE_ROOT);
    const auto root = std::filesystem::path(NSC_BINARY_DIR) / "item370_named_sync";
    std::error_code filesystemError;
    std::filesystem::remove_all(root, filesystemError);
    std::filesystem::create_directories(root, filesystemError);

    const std::string threadingProject =
        (sourceRoot / "stdlib/NativeSharp.Core.Threading/NativeSharp.Core.Threading.nsproj").generic_string();
    const std::array<std::string_view, 2> dumpArguments = {
        "--dump-project-oop-llvm", threadingProject};
    std::string libraryIr;
    std::string libraryError;
    const bool libraryCompiled =
        runDriver(dumpArguments, libraryIr, libraryError) == ExitCode::Success;
    tests.expect(libraryCompiled,
        "the threading library compiles with named synchronization overloads (" + libraryError + ")");
    tests.expect(
        libraryIr.find("call i64 @__nativesharp_mutex_create_named(") != std::string::npos &&
            libraryIr.find("call i64 @__nativesharp_semaphore_create_named(") != std::string::npos &&
            libraryIr.find("call i64 @__nativesharp_event_create_named(") != std::string::npos,
        "all three named constructors lower to their dedicated runtime hooks");

    nativesharp::runtime::LinuxRuntimeBuilder runtimeBuilder;
    std::string runtimeError;
    auto runtimeModule = runtimeBuilder.buildSupport(runtimeError);
    tests.expect(runtimeModule != nullptr && runtimeError.empty(),
        "the runtime module builds with named kernel-object support (" + runtimeError + ")");
    if (runtimeModule != nullptr)
    {
        std::string verifyError;
        tests.expect(runtimeModule->verify(verifyError),
            "the runtime module with named synchronization verifies (" + verifyError + ")");
        const std::string runtimeIr = runtimeModule->text();
        using nativesharp::tests::linux_parity::irCalls;
        using nativesharp::tests::linux_parity::irDefines;
        tests.expect(
            irDefines(runtimeIr, "__nativesharp_mutex_create_named") &&
                irDefines(runtimeIr, "__nativesharp_semaphore_create_named") &&
                irDefines(runtimeIr, "__nativesharp_event_create_named"),
            "the runtime exports named mutex, semaphore, and event creation");
        // Linux: the ANSI name buffer of the Win32 A functions becomes the null-terminated name of a POSIX shared
        // memory object, opened with shm_open.
        tests.expect(runtimeIr.find("c\"/nativesharp-sync.\\00\"") != std::string::npos &&
                irCalls(runtimeIr, "shm_open"),
            "NativeSharp object names are copied to null-terminated shared memory object names");
    }

    const std::string uniqueName = "NativeSharp_Item370_" +
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
    const auto waiterDirectory = root / "waiter";
    const auto signalerDirectory = root / "signaler";
    const std::string projectPrefix =
        "<Project><PropertyGroup><Name>Item370</Name></PropertyGroup><ItemGroup>"
        "<Compile Include=\"Main.ns\"/><ProjectReference Include=\"" + threadingProject +
        "\"/></ItemGroup></Project>";
    writeFile(waiterDirectory / "Waiter.nsproj", projectPrefix);
    writeFile(signalerDirectory / "Signaler.nsproj", projectPrefix);
    writeFile(waiterDirectory / "Main.ns",
        "using NativeSharp.Core.Threading; public class Program { public static int Main() { "
        "raii Event ready = new Event(false, false, \"" + uniqueName +
        "\"); return ready.Wait(15000) ? 42 : 1; } }");
    writeFile(signalerDirectory / "Main.ns",
        "using NativeSharp.Core.Threading; public class Program { public static int Main() { "
        "raii Event ready = new Event(false, false, \"" + uniqueName +
        "\"); ready.Set(); return 42; } }");

    for (const std::string_view level : {"-O0", "-O1", "-O2", "-O3"})
    {
        const auto waiterExecutable = waiterDirectory / ("Waiter" + std::string(level) + ".exe");
        const auto signalerExecutable = signalerDirectory / ("Signaler" + std::string(level) + ".exe");
        std::string waiterDiagnostic;
        std::string signalerDiagnostic;
        const bool waiterBuilt = buildExecutable(
            waiterDirectory / "Waiter.nsproj", waiterExecutable, level, waiterDiagnostic);
        const bool signalerBuilt = buildExecutable(
            signalerDirectory / "Signaler.nsproj", signalerExecutable, level, signalerDiagnostic);
        tests.expect(waiterBuilt, std::string(level) + ": the cross-process waiter builds (" + waiterDiagnostic + ")");
        tests.expect(signalerBuilt, std::string(level) + ": the cross-process signaler builds (" + signalerDiagnostic + ")");

        if (waiterBuilt && signalerBuilt)
        {
            auto waiter = std::async(std::launch::async, [&waiterExecutable]() {
                return nsc_linux::system(("\"" + waiterExecutable.string() + "\"").c_str());
            });
            // Linux: the named event exists once its shared memory object exists; the wait is bounded so a waiter
            // that never creates it fails the expectation below instead of hanging the test.
            const std::filesystem::path sharedObject = "/dev/shm/nativesharp-sync." + uniqueName;
            bool waiterReady = false;
            for (int attempt = 0; attempt < 1500; ++attempt)
            {
                if (std::filesystem::exists(sharedObject))
                {
                    waiterReady = true;
                    break;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
            }
            tests.expect(waiterReady,
                "the waiter creates the named event before the signaler starts");
            const int signalerExit = waiterReady
                ? nsc_linux::system(("\"" + signalerExecutable.string() + "\"").c_str())
                : 1;
            const int waiterExit = waiter.get();
            tests.expect(signalerExit == 42,
                "the second process opens and signals the named event");
            tests.expect(waiterExit == 42,
                "the first process observes the signal through the shared named event");
        }
    }

    const int result = tests.result();
    if (result == 0) std::filesystem::remove_all(root, filesystemError);
    return result;
}
