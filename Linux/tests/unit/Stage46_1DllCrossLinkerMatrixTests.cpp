#include "nativesharp/Basic/ExitCode.h"
#include "nativesharp/Driver/Driver.h"
#include "nativesharp/Interop/LibraryMetadata.h"
#include "nativesharp/Platform/Linux/Linker/ElfDynamicSymbols.h"
#include "nativesharp/Platform/Linux/Linker/ElfExecutableVerifier.h"
#include "nativesharp/Platform/Linux/Linker/ElfImageKind.h"

#include "../support/LinuxParity.h"
#include "../support/TestContext.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <optional>
#include <sstream>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace
{
using nativesharp::ExitCode;
using nativesharp::driver::Driver;
using nativesharp::interop::LibraryMetadata;
using nativesharp::interop::LibraryMetadataCodec;
using nativesharp::linker::ElfDynamicSymbols;
using nativesharp::linker::ElfExecutableVerifier;
using nativesharp::linker::ElfImageKind;
using nativesharp::tests::TestContext;

void writeFile(const std::filesystem::path& path, std::string_view text)
{
    std::filesystem::create_directories(path.parent_path());
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    stream << text;
}

std::vector<std::uint8_t> readBytes(const std::filesystem::path& path)
{
    std::ifstream stream(path, std::ios::binary);
    return std::vector<std::uint8_t>(
        std::istreambuf_iterator<char>(stream),
        std::istreambuf_iterator<char>());
}

ExitCode runDriver(
    std::span<const std::string_view> arguments,
    std::string& output,
    std::string& error)
{
    Driver driver;
    std::ostringstream out;
    std::ostringstream err;
    const ExitCode result = driver.run(arguments, out, err);
    output = out.str();
    error = err.str();
    return result;
}

ExitCode emitProduct(
    std::string_view action,
    const std::filesystem::path& project,
    const std::filesystem::path& outputPath,
    bool optimize,
    std::string& output,
    std::string& error)
{
    const std::string projectText = project.string();
    const std::string outputText = outputPath.string();
    const std::string_view optimization = optimize ? "-O2" : "-O0";
    const std::array<std::string_view, 5> arguments = {
        optimization, action, projectText, "-o", outputText
    };
    return runDriver(arguments, output, error);
}

// Linux: the artifact set of a shared library is its metadata and the .so (no import library).
ExitCode verifyArtifacts(
    const std::filesystem::path& metadata,
    const std::filesystem::path& library,
    std::string& output,
    std::string& error)
{
    const std::string metadataText = metadata.string();
    const std::string libraryText = library.string();
    const std::array<std::string_view, 3> arguments = {
        "--verify-library-artifacts", metadataText, libraryText
    };
    return runDriver(arguments, output, error);
}

// Runs the consumer natively in its folder, where the producer and the runtime library are published ($ORIGIN).
int runExecutable(const std::filesystem::path& executable)
{
    const nativesharp::tests::linux_parity::NativeRun run = nativesharp::tests::linux_parity::runNative(
        executable.parent_path(), executable, executable.string() + ".run.log");
    if (!run.started)
    {
        return -1;
    }
    return run.exitCode;
}

struct LinkerChoice final
{
    std::string_view name;
    std::filesystem::path executable;
};

// Linux: there is no import library, so the contract of a producer is its exported dynamic symbols and its
// metadata.
struct ProductContract final
{
    std::vector<std::string> exports;
    std::array<std::uint8_t, 32> fingerprint{};
    std::vector<std::uint8_t> metadataBytes;
};

bool readProductContract(
    const std::filesystem::path& products,
    ProductContract& contract,
    std::string& error)
{
    ElfExecutableVerifier image;
    if (!image.verify(products / "MatrixProducer.so", ElfImageKind::SharedLibrary))
    {
        error = image.error();
        return false;
    }
    ElfDynamicSymbols symbols;
    if (!symbols.read(products / "MatrixProducer.so"))
    {
        error = symbols.error();
        return false;
    }
    LibraryMetadata metadata;
    LibraryMetadataCodec codec;
    if (!codec.read(products / "MatrixProducer.nsmeta", metadata, error)) return false;
    contract.exports = symbols.definedSymbols();
    std::sort(contract.exports.begin(), contract.exports.end());
    contract.fingerprint = metadata.abiFingerprint;
    contract.metadataBytes = readBytes(products / "MatrixProducer.nsmeta");
    return true;
}
}

int main()
{
    TestContext tests;
    const std::filesystem::path root =
        nativesharp::tests::evidenceRoot("nativesharp_stage46_1_dll_cross_linker_matrix");
    std::error_code cleanupError;
    std::filesystem::remove_all(root, cleanupError);
    std::filesystem::create_directories(root, cleanupError);

    // Linux: every product is linked by the ELF linker inside nsc (docs/PARITY.md A2); the matrix has that one
    // linker on both sides instead of NSLink selected through NSC_LLD_LINK.
    const std::array<LinkerChoice, 1> linkers = {{{"lld", {}}}};
    const std::array<bool, 2> optimizations = {false, true};

    for (const LinkerChoice& producerLinker : linkers)
    {
        for (const LinkerChoice& consumerLinker : linkers)
        {
            for (const bool producerOptimize : optimizations)
            {
                for (const bool consumerOptimize : optimizations)
                {
                    const std::string label =
                        std::string(producerLinker.name) + "-" +
                        (producerOptimize ? "O2" : "O0") + "__" +
                        std::string(consumerLinker.name) + "-" +
                        (consumerOptimize ? "O2" : "O0");
                    const std::filesystem::path caseRoot = root / label;
                    const std::filesystem::path producer = caseRoot / "Producer";
                    const std::filesystem::path consumer = caseRoot / "Consumer";
                    const std::filesystem::path products = caseRoot / "Products";
                    std::filesystem::create_directories(products);

                    writeFile(producer / "MatrixProducer.nsproj",
                              "<Project><PropertyGroup><Name>MatrixProducer</Name>"
                              "<OutputType>SharedLibrary</OutputType></PropertyGroup>"
                              "<ItemGroup><Compile Include=\"**/*.ns\"/></ItemGroup></Project>");
                    writeFile(producer / "Library.ns", R"NS(
namespace DllMatrix
{
    public class Api
    {
        public static int Answer() { return 42; }
    }
}
)NS");

                    std::string output;
                    std::string error;
                    const std::filesystem::path dll = products / "MatrixProducer.so";
                    tests.expect(
                        emitProduct("--emit-project-oop-so",
                                    producer / "MatrixProducer.nsproj",
                                    dll,
                                    producerOptimize,
                                    output,
                                    error) == ExitCode::Success,
                        label + ": producer emits shared library/NSMETA (" + error + ")");

                    output.clear();
                    error.clear();
                    tests.expect(
                        verifyArtifacts(products / "MatrixProducer.nsmeta",
                                        dll,
                                        output,
                                        error) == ExitCode::Success,
                        label + ": producer artifact pair verifies (" + error + ")");
                    // Linux: no import library to check; the shared library is the link input.

                    writeFile(consumer / "MatrixConsumer.nsproj",
                              "<Project><PropertyGroup><Name>MatrixConsumer</Name>"
                              "<OutputType>Exe</OutputType></PropertyGroup><ItemGroup>"
                              "<Compile Include=\"**/*.ns\"/>"
                              "<LibraryReference Include=\"../Products/MatrixProducer.so\" "
                              "Runtime=\"../Products/MatrixProducer.so\"/>"
                              "</ItemGroup></Project>");
                    writeFile(consumer / "Main.ns", R"NS(
public class Program
{
    public static int Main() { return DllMatrix.Api.Answer(); }
}
)NS");

                    output.clear();
                    error.clear();
                    const std::filesystem::path executable = products / "MatrixConsumer.exe";
                    const ExitCode consumerResult = emitProduct("--emit-project-oop-exe",
                                                                consumer / "MatrixConsumer.nsproj",
                                                                executable,
                                                                consumerOptimize,
                                                                output,
                                                                error);
                    tests.expect(consumerResult == ExitCode::Success,
                                 label + ": consumer links against producer (" + error + ")");
                    ElfExecutableVerifier executableVerifier;
                    tests.expect(consumerResult == ExitCode::Success &&
                                     executableVerifier.verify(executable, ElfImageKind::DynamicExecutable) &&
                                     std::ranges::find(executableVerifier.info().needed,
                                                       "MatrixProducer.so.1") !=
                                         executableVerifier.info().needed.end(),
                                 label + ": consumer needs the declared producer runtime by its soname");
                    if (consumerResult == ExitCode::Success)
                        tests.expect(runExecutable(executable) == 42,
                                     label + ": consumer executes to 42");
                }
            }
        }
    }

    const std::array<std::string_view, 2> deterministicCases = {
        "lld-O0__lld-O0", "lld-O2__lld-O0"
    };
    std::array<ProductContract, 2> contracts;
    bool contractsLoaded = true;
    for (std::size_t index = 0; index < deterministicCases.size(); ++index)
    {
        std::string error;
        const bool loaded = readProductContract(
            root / deterministicCases[index] / "Products", contracts[index], error);
        tests.expect(loaded,
                     std::string(deterministicCases[index]) +
                         ": determinism probe reads the shared library and NSMETA (" + error + ")");
        contractsLoaded = contractsLoaded && loaded;
    }
    if (contractsLoaded)
    {
        tests.expect(std::ranges::all_of(contracts, [&](const ProductContract& contract) {
                         return contract.exports == contracts.front().exports;
                     }),
                     "DLL-P4 export list is identical across producer O0/O2 with the ELF linker of nsc");
        tests.expect(std::ranges::all_of(contracts, [&](const ProductContract& contract) {
                         return contract.fingerprint == contracts.front().fingerprint;
                     }),
                     "DLL-P4 NSMETA ABI fingerprint is identical across producer O0/O2 with the ELF linker of nsc");
        tests.expect(std::ranges::all_of(contracts, [&](const ProductContract& contract) {
                         return contract.metadataBytes == contracts.front().metadataBytes;
                     }),
                     "DLL-P4 NSMETA is byte-identical across producer O0/O2 with the ELF linker of nsc");
        // Linux: no import library, so its entries and bytes have no counterpart.
    }

    return tests.resultKeeping(root);
}
