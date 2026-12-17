#include "nativesharp/Basic/ExitCode.h"
#include "nativesharp/Driver/Driver.h"
#include "../support/TestContext.h"

#include <array>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>

namespace
{
using nativesharp::ExitCode;
using nativesharp::driver::Driver;
using nativesharp::tests::TestContext;

void writeFile(const std::filesystem::path& path, std::string_view text)
{
    std::filesystem::create_directories(path.parent_path());
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    stream << text;
}

ExitCode run(std::span<const std::string_view> args, std::string& output, std::string& error)
{
    std::ostringstream out;
    std::ostringstream err;
    const ExitCode code = Driver{}.run(args, out, err);
    output = out.str();
    error = err.str();
    return code;
}

bool execute(const std::filesystem::path& project, const std::filesystem::path& executable,
             std::string_view optimization, std::string& diagnostic)
{
    const std::string projectText = project.string();
    const std::string executableText = executable.string();
    const std::array<std::string_view, 5> args = {"--emit-project-oop-exe", projectText, optimization, "-o",
                                                  executableText};
    std::string out;
    std::string err;
    if (run(args, out, err) != ExitCode::Success)
    {
        diagnostic = err + out;
        return false;
    }
    const int result = std::system(("\"" + executableText + "\"").c_str());
    diagnostic = result == 42 ? std::string{} : "process result " + std::to_string(result);
    return result == 42;
}
} // namespace

int main()
{
    TestContext tests;
    const std::filesystem::path root = std::filesystem::path(NSC_BINARY_DIR) / "item350_aligned_simd_memory";
    std::error_code filesystemError;
    std::filesystem::remove_all(root, filesystemError);
    std::filesystem::create_directories(root, filesystemError);
    const std::string coreProject =
        (std::filesystem::path(NSC_LIBRARIES_SOURCE_ROOT) / "stdlib/NativeSharp.Core/NativeSharp.Core.nsproj")
            .generic_string();
    writeFile(root / "AlignedSimd.nsproj", "<Project><PropertyGroup><Name>AlignedSimd</Name></PropertyGroup>"
                                           "<ItemGroup><Compile Include=\"**/*.ns\"/>"
                                           "<ProjectReference Include=\"" +
                                               coreProject +
                                               "\"/>"
                                               "</ItemGroup></Project>");
    writeFile(root / "Main.ns", R"NS(
using NativeSharp.Core.Numerics;

public class Program
{
    public static int Main()
    {
        Int32x4 source;
        source.X = 42; source.Y = 2; source.Z = 3; source.W = 4;
        Int32x4 destination;
        destination.X = 0; destination.Y = 0; destination.Z = 0; destination.W = 0;
        Int32x4 value = Int32x4.LoadAligned(&source);
        Int32x4.StoreAligned(&destination, value);
        return destination.X;
    }
}
)NS");

    std::string diagnostic;
    const bool o0 = execute(root / "AlignedSimd.nsproj", root / "AlignedSimdO0.exe", "-O0", diagnostic);
    tests.expect(o0, "aligned SIMD load/store execute at O0 (" + diagnostic + ")");
    diagnostic.clear();
    const bool o2 = execute(root / "AlignedSimd.nsproj", root / "AlignedSimdO2.exe", "-O2", diagnostic);
    tests.expect(o2, "aligned SIMD load/store execute at O2 (" + diagnostic + ")");

    const std::string projectText = (root / "AlignedSimd.nsproj").string();
    const std::array<std::string_view, 2> irArgs = {"--dump-project-oop-llvm", projectText};
    std::string out;
    std::string err;
    const bool dumped = run(irArgs, out, err) == ExitCode::Success;
    tests.expect(dumped && out.find("simd.load.aligned = load <4 x i32>") != std::string::npos &&
                     out.find("align 16") != std::string::npos,
                 "aligned load publishes a 16-byte LLVM alignment contract (" + err + ")");
    tests.expect(dumped && out.find("store <4 x i32>") != std::string::npos,
                 "aligned store writes the full vector in one LLVM operation");

    const int result = tests.result();
    if (result == 0)
    {
        std::filesystem::remove_all(root, filesystemError);
    }
    return result;
}
