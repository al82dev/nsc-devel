#include "nativesharp/Basic/ExitCode.h"
#include "nativesharp/Driver/Driver.h"
#include "nativesharp/Frontend/ProjectCompilation.h"
#include "nativesharp/LLVM/GeneiSectionFormat.h"

#include "../../src/Driver/CompilerInvocation.h"
#include "../support/TestContext.h"

#include <array>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace
{
void writeFile(const std::filesystem::path& path, std::string_view text)
{
    std::filesystem::create_directories(path.parent_path());
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    stream << text;
}

std::filesystem::path writeProject(const std::filesystem::path& root, std::string_view name, std::string_view source)
{
    const std::filesystem::path directory = root / name;
    writeFile(directory / (std::string(name) + ".nsproj"),
              "<Project><PropertyGroup><Name>" + std::string(name) +
                  "</Name><OutputType>Exe</OutputType></PropertyGroup>"
                  "<ItemGroup><Compile Include=\"**/*.ns\" /></ItemGroup></Project>");
    writeFile(directory / "Main.ns", source);
    return directory / (std::string(name) + ".nsproj");
}

nativesharp::ExitCode runDriver(std::span<const std::string_view> arguments, std::string& output, std::string& error)
{
    nativesharp::driver::Driver driver;
    std::ostringstream out;
    std::ostringstream err;
    const nativesharp::ExitCode result = driver.run(arguments, out, err);
    output = out.str();
    error = err.str();
    return result;
}

std::vector<std::uint8_t> readBinaryFile(const std::filesystem::path& path)
{
    std::ifstream stream(path, std::ios::binary);
    if (!stream)
    {
        return {};
    }
    return std::vector<std::uint8_t>(std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>());
}

std::uint16_t readLe16(std::span<const std::uint8_t> data, std::size_t offset)
{
    return static_cast<std::uint16_t>(data[offset]) |
           static_cast<std::uint16_t>(static_cast<std::uint16_t>(data[offset + 1]) << 8U);
}

std::uint32_t readLe32(std::span<const std::uint8_t> data, std::size_t offset)
{
    return static_cast<std::uint32_t>(data[offset]) | (static_cast<std::uint32_t>(data[offset + 1]) << 8U) |
           (static_cast<std::uint32_t>(data[offset + 2]) << 16U) |
           (static_cast<std::uint32_t>(data[offset + 3]) << 24U);
}

std::uint64_t readLe64(std::span<const std::uint8_t> data, std::size_t offset)
{
    std::uint64_t value = 0;
    for (std::size_t i = 0; i < 8U; ++i)
    {
        value |= static_cast<std::uint64_t>(data[offset + i]) << (i * 8U);
    }
    return value;
}

// Extracts the raw bytes of a named section from either a COFF .obj or a PE .exe/.dll image.
bool extractSectionBytes(const std::vector<std::uint8_t>& image, std::string_view sectionName,
                         std::vector<std::uint8_t>& out)
{
    out.clear();
    if (image.size() < 20U)
    {
        return false;
    }
    std::size_t coffHeaderOffset = 0;
    if (image.size() >= 64U && image[0] == 'M' && image[1] == 'Z')
    {
        const std::uint32_t peOffset = readLe32(image, 0x3C);
        if (peOffset + 24U > image.size() || image[peOffset] != 'P' || image[peOffset + 1] != 'E' ||
            image[peOffset + 2] != 0 || image[peOffset + 3] != 0)
        {
            return false;
        }
        coffHeaderOffset = peOffset + 4U;
    }
    if (coffHeaderOffset + 20U > image.size())
    {
        return false;
    }
    const std::uint16_t numberOfSections = readLe16(image, coffHeaderOffset + 2U);
    const std::uint16_t sizeOfOptionalHeader = readLe16(image, coffHeaderOffset + 16U);
    const std::size_t sectionTableOffset = coffHeaderOffset + 20U + sizeOfOptionalHeader;
    for (std::uint16_t index = 0; index < numberOfSections; ++index)
    {
        const std::size_t entry = sectionTableOffset + static_cast<std::size_t>(index) * 40U;
        if (entry + 40U > image.size())
        {
            return false;
        }
        std::size_t nameLen = 0;
        while (nameLen < 8U && image[entry + nameLen] != 0U)
        {
            ++nameLen;
        }
        const std::string_view name(reinterpret_cast<const char*>(image.data() + entry), nameLen);
        if (name != sectionName)
        {
            continue;
        }
        const std::uint32_t virtualSize = readLe32(image, entry + 8U);
        const std::uint32_t rawSize = readLe32(image, entry + 16U);
        const std::uint32_t rawPointer = readLe32(image, entry + 20U);
        const std::uint32_t effectiveSize =
            (coffHeaderOffset > 0U && virtualSize > 0U && virtualSize < rawSize) ? virtualSize : rawSize;
        if (rawPointer + effectiveSize > image.size())
        {
            return false;
        }
        out.assign(image.begin() + rawPointer, image.begin() + rawPointer + effectiveSize);
        return true;
    }
    return false;
}

struct ParsedGeneiSummary final
{
    bool allHeadersValid = true;
    std::size_t totalChunks = 0;
    bool foundModuleInfo = false;
    std::string moduleName;
    std::string appId;
    std::uint64_t moduleBuildId = 0;
    bool foundNodeClassLayout = false;
    std::uint16_t nodePointerFieldCount = 0;
    bool foundPointStructLayout = false;
    std::uint16_t pointPointerFieldCount = 0;
    std::size_t allocProbeCount = 0;
    std::size_t freeProbeCount = 0;
    bool foundNoAllocContract = false;
    bool foundZeroLeakContract = false;
    bool foundBudgetContract = false;
    std::uint32_t budgetMaxAllocs = 0;
    std::uint64_t budgetMaxBytes = 0;
};

ParsedGeneiSummary parseGeneiSection(std::span<const std::uint8_t> bytes)
{
    namespace genei = nativesharp::llvm_backend::genei;
    ParsedGeneiSummary summary;
    std::size_t offset = 0;
    while (offset < bytes.size())
    {
        // Stop at trailing zero-padding at the end of a PE section if remaining bytes are all zero.
        bool remainingZero = true;
        for (std::size_t i = offset; i < bytes.size(); ++i)
        {
            if (bytes[i] != 0U)
            {
                remainingZero = false;
                break;
            }
        }
        if (remainingZero)
        {
            break;
        }
        if (offset + genei::kChunkHeaderSize > bytes.size())
        {
            summary.allHeadersValid = false;
            break;
        }
        if (std::memcmp(bytes.data() + offset, genei::kChunkMagic.data(), genei::kChunkMagic.size()) != 0)
        {
            summary.allHeadersValid = false;
            break;
        }
        const std::uint16_t version = readLe16(bytes, offset + 8U);
        const std::uint16_t kind = readLe16(bytes, offset + 10U);
        const std::uint32_t payloadSize = readLe32(bytes, offset + 16U);
        const std::uint32_t reserved = readLe32(bytes, offset + 20U);
        const std::uint64_t buildId = readLe64(bytes, offset + 24U);
        if (version != genei::kFormatVersion || reserved != 0U ||
            offset + genei::kChunkHeaderSize + payloadSize > bytes.size())
        {
            summary.allHeadersValid = false;
            break;
        }
        const std::span<const std::uint8_t> payload = bytes.subspan(offset + genei::kChunkHeaderSize, payloadSize);
        ++summary.totalChunks;

        if (kind == static_cast<std::uint16_t>(genei::ChunkKind::ModuleInfo) && payload.size() >= 8U)
        {
            const std::uint32_t nameLen = readLe32(payload, 0U);
            const std::uint32_t appIdLen = readLe32(payload, 4U);
            if (8U + nameLen + appIdLen == payload.size())
            {
                summary.foundModuleInfo = true;
                summary.moduleBuildId = buildId;
                summary.moduleName.assign(reinterpret_cast<const char*>(payload.data() + 8U), nameLen);
                summary.appId.assign(reinterpret_cast<const char*>(payload.data() + 8U + nameLen), appIdLen);
            }
        }
        else if (kind == static_cast<std::uint16_t>(genei::ChunkKind::TypeLayout) && payload.size() >= 24U)
        {
            const std::uint16_t isValueType = readLe16(payload, 16U);
            const std::uint16_t pointerFieldCount = readLe16(payload, 18U);
            const std::uint32_t nameLen = readLe32(payload, 20U);
            const std::size_t nameOffset = 24U + static_cast<std::size_t>(pointerFieldCount) * 4U;
            if (nameOffset + nameLen == payload.size())
            {
                const std::string_view typeName(reinterpret_cast<const char*>(payload.data() + nameOffset), nameLen);
                if (typeName == "Node" && isValueType == 0U)
                {
                    summary.foundNodeClassLayout = true;
                    summary.nodePointerFieldCount = pointerFieldCount;
                }
                else if (typeName == "Point" && isValueType == 1U)
                {
                    summary.foundPointStructLayout = true;
                    summary.pointPointerFieldCount = pointerFieldCount;
                }
            }
        }
        else if (kind == static_cast<std::uint16_t>(genei::ChunkKind::MemoryProbe) && payload.size() >= 28U)
        {
            const std::uint16_t probeKind = readLe16(payload, 16U);
            if (probeKind == static_cast<std::uint16_t>(genei::ProbeKind::Alloc))
            {
                ++summary.allocProbeCount;
            }
            else if (probeKind == static_cast<std::uint16_t>(genei::ProbeKind::Free))
            {
                ++summary.freeProbeCount;
            }
        }
        else if (kind == static_cast<std::uint16_t>(genei::ChunkKind::MemoryContract) && payload.size() >= 28U)
        {
            const std::uint16_t contractKind = readLe16(payload, 8U);
            const std::uint32_t maxAllocs = readLe32(payload, 12U);
            const std::uint64_t maxBytes = readLe64(payload, 16U);
            if (contractKind == static_cast<std::uint16_t>(genei::ContractKind::NoAlloc))
            {
                summary.foundNoAllocContract = true;
            }
            else if (contractKind == static_cast<std::uint16_t>(genei::ContractKind::ZeroLeak))
            {
                summary.foundZeroLeakContract = true;
            }
            else if (contractKind == static_cast<std::uint16_t>(genei::ContractKind::Budget))
            {
                summary.foundBudgetContract = true;
                summary.budgetMaxAllocs = maxAllocs;
                summary.budgetMaxBytes = maxBytes;
            }
        }

        const std::size_t chunkTotal = genei::kChunkHeaderSize + payloadSize;
        const std::size_t padded = (chunkTotal + (genei::kChunkAlignment - 1U)) & ~(genei::kChunkAlignment - 1U);
        offset += padded;
    }
    return summary;
}
} // namespace

int main()
{
    using nativesharp::ExitCode;
    using nativesharp::driver::CompilerInvocation;
    using nativesharp::driver::parseCompilerOptions;
    nativesharp::tests::TestContext tests;

    // 1. CLI flag parsing tests (default off, --genei, --genei-app-id=<string>, duplicate/empty errors).
    {
        CompilerInvocation defaultInv;
        std::ostringstream err;
        const std::array<std::string_view, 1> args = {"Main.ns"};
        tests.expect(parseCompilerOptions(args, defaultInv, err) == ExitCode::Success, "default options parse cleanly");
        tests.expect(!defaultInv.genei && defaultInv.geneiAppId.empty(),
                     "--genei defaults to false and --genei-app-id defaults to empty");
    }
    {
        CompilerInvocation inv;
        std::ostringstream err;
        const std::array<std::string_view, 3> args = {"--genei", "--genei-app-id=my-service-v1", "Main.ns"};
        tests.expect(parseCompilerOptions(args, inv, err) == ExitCode::Success,
                     "--genei and --genei-app-id parse cleanly");
        tests.expect(inv.genei && inv.geneiAppId == "my-service-v1",
                     "--genei sets bool and --genei-app-id captures string value");
        tests.expect(inv.arguments.size() == 1U && inv.arguments[0] == "Main.ns",
                     "genei flags are consumed and positional arguments remain intact");
    }
    {
        CompilerInvocation dupInv;
        std::ostringstream err;
        const std::array<std::string_view, 2> args = {"--genei", "--genei"};
        tests.expect(parseCompilerOptions(args, dupInv, err) == ExitCode::CommandLineError,
                     "duplicate --genei is rejected");
    }
    {
        CompilerInvocation emptyInv;
        std::ostringstream err;
        const std::array<std::string_view, 1> args = {"--genei-app-id="};
        tests.expect(parseCompilerOptions(args, emptyInv, err) == ExitCode::CommandLineError,
                     "empty --genei-app-id= is rejected");
    }

    // 2. Attribute parsing/binding and end-to-end .genei emission tests.
    const std::filesystem::path root = std::filesystem::path(NSC_BINARY_DIR) / "genei_foundation_tests";
    std::error_code ignored;
    std::filesystem::remove_all(root, ignored);
    const std::string runtime =
        (std::filesystem::path(NSC_BINARY_DIR) / "generated/NativeSharp.Runtime.Win32.lib").string();
    _putenv_s("NSC_WINDOWS_RUNTIME_LIBRARY", runtime.c_str());

    const std::filesystem::path project = writeProject(root, "GeneiDemo", R"NS(
public struct Point
{
    public int X;
    public int Y;
}

public class Node
{
    public Node Next;
    public int Value;

    public Node(int value)
    {
        this.Next = null;
        this.Value = value;
    }
}

public class Program
{
    [no_alloc]
    public static int Compute(Point p)
    {
        return p.X + p.Y;
    }

    [zero_leak]
    public static int RunOwned()
    {
        Node n = new Node(30);
        return n.Value;
    }

    [budget(4, 1024)]
    public static int RunBudgeted()
    {
        Point p;
        p.X = 5;
        p.Y = 7;
        return Compute(p) + RunOwned();
    }

    public static int Main()
    {
        return RunBudgeted();
    }
}
)NS");

    // 2a. Verify invalid attribute arguments are rejected cleanly.
    const std::filesystem::path invalidProject = writeProject(root, "GeneiInvalid", R"NS(
public class Bad
{
    [budget("not-a-number")]
    public static int Main() { return 0; }
}
)NS");
    {
        std::string out;
        std::string err;
        const std::string badPath = invalidProject.string();
        const std::array<std::string_view, 3> checkBad = {"--check-project-oop-hir", badPath, "-O0"};
        tests.expect(runDriver(checkBad, out, err) != ExitCode::Success,
                     "invalid [budget(...)] argument is rejected by frontend");
    }

    const std::string projectPath = project.string();

    // 2b. Without --genei: emit .obj and .exe and verify NO .genei section exists.
    const std::filesystem::path objNoGenei = project.parent_path() / "GeneiDemo.nogenei.obj";
    {
        std::string out;
        std::string err;
        const std::string objPath = objNoGenei.string();
        const std::array<std::string_view, 5> args = {"--emit-project-oop-obj", projectPath, "-O0", "-o", objPath};
        tests.expect(runDriver(args, out, err) == ExitCode::Success,
                     "program compiles to .obj without --genei (" + err + out + ")");
        const std::vector<std::uint8_t> bytes = readBinaryFile(objNoGenei);
        tests.expect(!bytes.empty(), "non-genei .obj file was produced");
        std::vector<std::uint8_t> geneiBytes;
        tests.expect(!extractSectionBytes(bytes, ".genei", geneiBytes),
                     "without --genei, no .genei section is emitted in .obj");
    }

    // 2c. With --genei --genei-app-id=genei-test-app: emit .obj and verify all 4 chunk kinds.
    const std::filesystem::path objWithGenei = project.parent_path() / "GeneiDemo.genei.obj";
    {
        std::string out;
        std::string err;
        const std::string objPath = objWithGenei.string();
        const std::array<std::string_view, 7> args = {
            "--genei", "--genei-app-id=genei-test-app", "--emit-project-oop-obj", projectPath, "-O0", "-o", objPath};
        tests.expect(runDriver(args, out, err) == ExitCode::Success,
                     "program compiles to .obj with --genei (" + err + out + ")");
        const std::vector<std::uint8_t> bytes = readBinaryFile(objWithGenei);
        std::vector<std::uint8_t> geneiBytes;
        tests.expect(extractSectionBytes(bytes, ".genei", geneiBytes) && !geneiBytes.empty(),
                     "with --genei, .genei section is present in .obj");
        const ParsedGeneiSummary summary = parseGeneiSection(geneiBytes);
        tests.expect(summary.allHeadersValid && summary.totalChunks >= 6U,
                     "all .genei chunks in .obj have valid GENEI01 headers and alignment");
        tests.expect(summary.foundModuleInfo && summary.appId == "genei-test-app" && summary.moduleBuildId != 0U,
                     "ModuleInfo chunk carries appId and deterministic non-zero buildId");
        tests.expect(summary.foundNodeClassLayout && summary.nodePointerFieldCount >= 1U,
                     "TypeLayout chunk for class Node records pointer fields");
        tests.expect(summary.foundPointStructLayout && summary.pointPointerFieldCount == 0U,
                     "TypeLayout chunk for struct Point records value type with 0 pointer fields");
        tests.expect(summary.allocProbeCount >= 1U && summary.freeProbeCount >= 1U,
                     "MemoryProbe chunks record lowered Alloc and Free sites");
        tests.expect(summary.foundNoAllocContract && summary.foundZeroLeakContract && summary.foundBudgetContract &&
                         summary.budgetMaxAllocs == 4U && summary.budgetMaxBytes == 1024U,
                     "MemoryContract chunks record [no_alloc], [zero_leak], and [budget(4, 1024)]");
    }

    // 2d. Link an executable with --genei and verify .genei survives linking and exe runs cleanly.
    const std::filesystem::path exeWithGenei = project.parent_path() / "GeneiDemo.genei.exe";
    {
        std::string out;
        std::string err;
        const std::string exePath = exeWithGenei.string();
        const std::array<std::string_view, 7> args = {
            "--genei", "--genei-app-id=genei-test-app", "--emit-project-oop-exe", projectPath, "-O0", "-o", exePath};
        const bool linked = runDriver(args, out, err) == ExitCode::Success;
        tests.expect(linked, "program links to .exe with --genei (" + err + out + ")");
        if (linked)
        {
            const std::vector<std::uint8_t> exeBytes = readBinaryFile(exeWithGenei);
            std::vector<std::uint8_t> geneiBytes;
            tests.expect(extractSectionBytes(exeBytes, ".genei", geneiBytes) && !geneiBytes.empty(),
                         ".genei section is preserved in linked .exe");
            const ParsedGeneiSummary summary = parseGeneiSection(geneiBytes);
            tests.expect(summary.allHeadersValid && summary.foundModuleInfo && summary.foundNodeClassLayout &&
                             summary.foundNoAllocContract && summary.foundZeroLeakContract &&
                             summary.foundBudgetContract,
                         "linked .exe .genei section preserves ModuleInfo, TypeLayout, and MemoryContract chunks");
            tests.expect(std::system(("\"" + exePath + "\"").c_str()) == 42,
                         "linked --genei executable executes cleanly and returns 42");
        }
    }

    return tests.resultKeeping(root);
}
