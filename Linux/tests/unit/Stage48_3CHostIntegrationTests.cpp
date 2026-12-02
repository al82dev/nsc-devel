#include "nativesharp/Basic/ExitCode.h"
#include "nativesharp/Driver/Driver.h"
#include "nativesharp/Platform/Linux/Linker/ElfExecutableVerifier.h"
#include "nativesharp/Platform/Linux/Linker/ElfImageKind.h"
#include "nativesharp/Platform/Linux/Linker/LinuxRuntimeLibrary.h"

#include "../support/LinuxParity.h"
#include "../support/TestContext.h"

#include <array>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#ifndef NSC_TEST_CLANG_EXECUTABLE
#error "CMake must provide the configured Clang C host compiler"
#endif

namespace
{
using nativesharp::ExitCode;
using nativesharp::driver::Driver;
using nativesharp::linker::ElfExecutableVerifier;
using nativesharp::linker::ElfImageKind;
using nativesharp::linker::LinuxRuntimeLibrary;
using nativesharp::tests::TestContext;

void writeFile(const std::filesystem::path& path, std::string_view text)
{
    std::filesystem::create_directories(path.parent_path());
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    stream << text;
}

std::string readFile(const std::filesystem::path& path)
{
    std::ifstream stream(path, std::ios::binary);
    std::ostringstream text;
    text << stream.rdbuf();
    return text.str();
}

std::string quote(const std::filesystem::path& path)
{
    return "\"" + path.string() + "\"";
}

bool runCommand(std::string command, const std::filesystem::path& logPath)
{
    command += " >" + quote(logPath) + " 2>&1";
#ifdef _WIN32
    // See the matching comment in Stage47HostCAbiTests.cpp -- cmd.exe /c misparses a
    // command line with more than two quote characters, wrapping the whole thing in one
    // more outer pair of quotes is the documented workaround.
    command = "\"" + command + "\"";
#endif
    return nsc_linux::system(command.c_str()) == 0;
}

ExitCode runDriver(
    std::span<const std::string_view> args,
    std::string& output,
    std::string& error)
{
    Driver driver;
    std::ostringstream out;
    std::ostringstream err;
    const ExitCode result = driver.run(args, out, err);
    output = out.str();
    error = err.str();
    return result;
}

ExitCode emitProduct(
    std::string_view action,
    const std::filesystem::path& project,
    const std::filesystem::path& outputPath,
    std::string& output,
    std::string& error)
{
    const std::string projectText = project.string();
    const std::string outputText = outputPath.string();
    const std::array<std::string_view, 5> args = {
        "-O2", action, projectText, "-o", outputText};
    return runDriver(args, output, error);
}

void writeProject(
    const std::filesystem::path& directory,
    std::string_view outputType,
    std::string_view source)
{
    writeFile(
        directory / "Stage48_3HostApi.nsproj",
        "<Project><PropertyGroup><Name>Stage48_3HostApi</Name><OutputType>" +
            std::string(outputType) +
            "</OutputType></PropertyGroup><ItemGroup><Compile Include=\"**/*.ns\" />"
            "</ItemGroup></Project>");
    writeFile(directory / "Library.ns", source);
}

const char* apiSource()
{
    return R"NS(
namespace NativeSharp.Stage48_3
{
    extern C delegate int IntCallback(int value);
    extern C delegate int BufferCallback(int* values, int count);

    public enum HostMode
    {
        First = 1,
        Second = 2
    }

    public struct Pair
    {
        public int Left;
        public int Right;
    }

    public struct LayoutProbe
    {
        public byte Tag;
        public int Value;
    }

    public struct FixedBlock
    {
        public int[4] Values;
    }

    public class Counter
    {
        public int Value;
        public Counter(int value) { Value = value; }
    }

    public class HostApi
    {
        private static IntCallback StoredCallback;

        public static export extern C int NS48_Add(int left, int right) { return left + right; }
        public static export extern C int* NS48_EchoIntPointer(int* values) { return values; }
        public static export extern C int NS48_InvokeBuffer(BufferCallback callback, int* values, int count)
        {
            return callback(values, count);
        }
        public static export extern C void* NS48_EchoPointer(void* value) { return value; }
        public static export extern C Pair NS48_EchoPair(Pair value) { return value; }
        public static export extern C HostMode NS48_EchoMode(HostMode value) { return value; }
        public static export extern C LayoutProbe NS48_EchoLayout(LayoutProbe value) { return value; }
        public static export extern C FixedBlock NS48_EchoFixed(FixedBlock value) { return value; }
        public static export extern C void NS48_WriteAnswer(int* output) { output[0] = 42; }
        public static export extern C void NS48_WritePair(Pair* output, int left, int right)
        {
            output[0].Left = left;
            output[0].Right = right;
        }
        public static export extern C int NS48_Utf8Checksum(byte* data, int count)
        {
            if (count != 3) { return 0; }
            return data[0] + data[1] + data[2];
        }
        public static export extern C int NS48_Invoke(IntCallback callback, int value) { return callback(value); }
        public static export extern C void NS48_SetCallback(IntCallback callback) { StoredCallback = callback; }
        public static export extern C int NS48_CallCallback(int value) { return StoredCallback(value); }
        public static export extern C owned Counter NS48_Counter_Create(int value) { return new Counter(value); }
        public static export extern C int NS48_Counter_Get(Counter counter) { return counter.Value; }
        public static export extern C void NS48_Counter_Add(Counter counter, int delta)
        {
            counter.Value = counter.Value + delta;
        }
        public static export extern C void NS48_Counter_Destroy(Counter counter) { delete counter; }
    }
}
)NS";
}

const char* cHostSource()
{
    return R"C(
#include "Stage48_3HostApi.h"

static int32_t Twice(int32_t value)
{
    return value * 2;
}

static int32_t SumBuffer(int32_t* values, int32_t count)
{
    int32_t sum = 0;
    int32_t i;
    for (i = 0; i < count; ++i)
    {
        sum += values[i];
    }
    return sum;
}

int main(void)
{
    int32_t values[4] = {1, 2, 3, 4};
    NS_Pair pair = {20, 22};
    NS_LayoutProbe layout = {1, 42};
    NS_FixedBlock fixed = {{10, 11, 12, 9}};
    uint8_t utf8[3] = {78, 83, 67};
    int32_t output = 0;
    NS_Counter* counter;
    int marker = 7;

    if (NS48_Add(20, 22) != 42) return 1;
    if (NS48_EchoIntPointer(values) != values) return 2;
    if (NS48_InvokeBuffer(SumBuffer, values, 4) != 10) return 3;
    if (NS48_EchoPointer(&marker) != &marker) return 4;
    pair = NS48_EchoPair(pair);
    if (pair.Left != 20 || pair.Right != 22) return 5;
    if (NS48_EchoMode((NS_HostMode)2) != (NS_HostMode)2) return 6;
    layout = NS48_EchoLayout(layout);
    if (layout.Tag != 1 || layout.Value != 42) return 7;
    fixed = NS48_EchoFixed(fixed);
    if (fixed.Values[0] + fixed.Values[1] + fixed.Values[2] + fixed.Values[3] != 42) return 12;
    NS48_WriteAnswer(&output);
    if (output != 42) return 13;
    NS48_WritePair(&pair, 21, 21);
    if (pair.Left + pair.Right != 42) return 14;
    if (NS48_Utf8Checksum(utf8, 3) != 228) return 15;
    if (NS48_Invoke(Twice, 21) != 42) return 8;
    NS48_SetCallback(Twice);
    if (NS48_CallCallback(21) != 42) return 9;

    counter = NS48_Counter_Create(40);
    if (counter == NULL) return 10;
    NS48_Counter_Add(counter, 2);
    if (NS48_Counter_Get(counter) != 42)
    {
        NS48_Counter_Destroy(counter);
        return 11;
    }
    NS48_Counter_Destroy(counter);
    return 0;
}
)C";
}

bool contains(const std::vector<std::string>& values, std::string_view expected)
{
    for (const std::string& value : values)
    {
        if (value == expected) return true;
    }
    return false;
}

// Linux: an ELF executable binds its imports by name, not per library as a PE import table does; the names a host
// imports are the undefined symbols of its dynamic symbol table, listed by llvm-nm of the configured Clang tree.
std::vector<std::string> undefinedDynamicSymbols(const std::filesystem::path& image, const std::filesystem::path& log)
{
    std::vector<std::string> names;
    const std::filesystem::path nm = std::filesystem::path(NSC_TEST_CLANG_EXECUTABLE).parent_path() / "llvm-nm";
    if (!runCommand(quote(nm) + " -D --undefined-only --format=just-symbols " + quote(image), log))
    {
        return names;
    }
    std::istringstream lines(readFile(log));
    std::string line;
    while (std::getline(lines, line))
    {
        // Versioned C library symbols are printed as name@VERSION.
        const std::size_t version = line.find('@');
        if (version != std::string::npos)
        {
            line.resize(version);
        }
        if (!line.empty())
        {
            names.push_back(line);
        }
    }
    return names;
}

// Linux: the Windows tree created the kernel32/KERNELBASE/SHELL32/ucrtbase import libraries of the runtime here
// (createWindowsImportLibraries) for the static host link. On Linux a host links the runtime shared library
// (libnativesharp.so.1) and the system C library directly, so there are no import libraries to create.

std::string clangCCommand(
    const std::filesystem::path& includeDirectory,
    const std::filesystem::path& source,
    const std::filesystem::path& object)
{
    // Linux: the host is a hosted x86-64 Linux program linked with the system C library, so the Windows-only
    // -fms-extensions -fdeclspec -ffreestanding -fno-stack-protector flags are gone; the strict warnings stay.
    return quote(NSC_TEST_CLANG_EXECUTABLE) +
        " --target=x86_64-linux-gnu "
        "-std=c11 -Wall -Wextra -Werror -Wpedantic -c -I" +
        quote(includeDirectory) + " " + quote(source) + " -o " + quote(object);
}

// Links a compiled C host into a dynamic executable with the configured Clang driver.
std::string clangLinkCommand(
    const std::filesystem::path& object,
    const std::filesystem::path& program,
    const std::string& libraries)
{
    return quote(NSC_TEST_CLANG_EXECUTABLE) + " --target=x86_64-linux-gnu " + quote(object) + " -o " +
        quote(program) + libraries;
}

// Runs the host natively; it returns 0 only when every C ABI crossing gave the expected value (each failing
// check returns its own number).
void expectHostRuns(
    TestContext& tests,
    const std::filesystem::path& directory,
    const std::filesystem::path& program,
    std::string_view label)
{
    const nativesharp::tests::linux_parity::NativeRun run = nativesharp::tests::linux_parity::runNative(
        directory, program, directory / (program.filename().string() + ".run.log"));
    tests.expect(run.started && run.exitCode == 0 && !run.crashed,
        std::string(label) + " runs natively and every C ABI crossing returns the expected value (exit " +
            std::to_string(run.exitCode) + ", output: " + run.output + ")");
}

void testGeneratedContract(TestContext& tests, const std::filesystem::path& root)
{
    const std::filesystem::path shared = root / "Contract" / "Shared";
    writeProject(shared, "SharedLibrary", apiSource());

    std::string output;
    std::string error;
    tests.expect(emitProduct(
            "--emit-project-oop-so",
            shared / "Stage48_3HostApi.nsproj",
            shared / "Stage48_3HostApi.so",
            output,
            error) == ExitCode::Success,
        "Stage 48.3 builds the C-host shared library product");
    tests.expect(error.empty(), "valid Stage 48.3 C-host product keeps stderr empty");
    // Linux: there is no import library; the product carries the generated header and the metadata.
    tests.expect(std::filesystem::is_regular_file(shared / "Stage48_3HostApi.h") &&
            std::filesystem::is_regular_file(shared / "Stage48_3HostApi.nsmeta"),
        "C host product carries generated header and NativeSharp metadata sidecars");

    const std::string header = readFile(shared / "Stage48_3HostApi.h");
    tests.expect(header.find("typedef int32_t (NS_CALL *NS_BufferCallback)(int32_t* values, int32_t count);") !=
            std::string::npos,
        "generated C contract expresses pointer+count buffer callbacks without marshaling");
    tests.expect(header.find("NS_API int32_t* NS_CALL NS48_EchoIntPointer(int32_t* values);") !=
            std::string::npos,
        "generated C contract exposes typed raw pointers directly");
    tests.expect(header.find("typedef struct NS_Counter NS_Counter;") != std::string::npos &&
            header.find("NS_API NS_Counter* NS_CALL NS48_Counter_Create") != std::string::npos &&
            header.find("NS_API void NS_CALL NS48_Counter_Destroy(NS_Counter* counter)") != std::string::npos,
        "C ownership pattern uses an opaque handle plus explicit create/destroy API");
    tests.expect(header.find("NS_STATIC_ASSERT(sizeof(NS_LayoutProbe) == 8") != std::string::npos &&
            header.find("offsetof(NS_LayoutProbe, Value) == 4") != std::string::npos,
        "C host header carries executable layout guards for ABI-visible POD structs");
    tests.expect(header.find("int32_t Values[4]") != std::string::npos &&
            header.find("NS_API void NS_CALL NS48_WriteAnswer(int32_t* output)") != std::string::npos &&
            header.find("NS_API int32_t NS_CALL NS48_Utf8Checksum(uint8_t* data, int32_t count)") !=
                std::string::npos,
        "generated C contract expresses fixed arrays, output pointers, and UTF-8 pointer/count buffers");
    tests.expect(header.find("No hidden marshaling, retention or GC occurs at this boundary") != std::string::npos,
        "generated C contract states the zero-hidden-marshaling boundary rule");
}

void testSharedLibraryCHost(TestContext& tests, const std::filesystem::path& root)
{
    const std::filesystem::path directory = root / "SharedHost";
    writeProject(directory, "SharedLibrary", apiSource());
    std::string output;
    std::string error;
    tests.expect(emitProduct(
            "--emit-project-oop-so",
            directory / "Stage48_3HostApi.nsproj",
            directory / "Stage48_3HostApi.so",
            output,
            error) == ExitCode::Success,
        "Stage 48.3 emits the NativeSharp shared library used by the C host");

    writeFile(directory / "host.c", cHostSource());
    tests.expect(runCommand(
            clangCCommand(directory, directory / "host.c", directory / "host.o"),
            directory / "clang_host.log"),
        "Clang C11 compiles a strict x86-64 Linux host using only the generated header");

    tests.expect(runCommand(
            clangLinkCommand(directory / "host.o", directory / "host_shared",
                " " + quote(directory / "Stage48_3HostApi.so") + " -Wl,-rpath," + quote(directory)),
            directory / "link_host.log"),
        "C11 host links into a native executable against the NativeSharp shared library");

    ElfExecutableVerifier verifier;
    const bool hostValid = verifier.verify(directory / "host_shared", ElfImageKind::DynamicExecutable);
    tests.expect(hostValid,
        "shared-library C host is a structurally valid x86-64 ELF dynamic executable");
    if (!hostValid) return;
    const auto& info = verifier.info();
    tests.expect(info.entryPoint != 0,
        "shared C host has a concrete entry point");
    // Linux: the PE subsystem and CLR directory checks were removed; an ELF image has neither.
    tests.expect(contains(info.needed, "Stage48_3HostApi.so.1"),
        "shared C host needs the NativeSharp shared library by its soname");

    const std::vector<std::string> imported =
        undefinedDynamicSymbols(directory / "host_shared", directory / "host_shared.imports.log");
    const std::array<std::string_view, 18> expectedSymbols = {
        "NS48_Add", "NS48_EchoIntPointer", "NS48_InvokeBuffer", "NS48_EchoPointer",
        "NS48_EchoPair", "NS48_EchoMode", "NS48_EchoLayout", "NS48_Invoke",
        "NS48_SetCallback", "NS48_CallCallback", "NS48_Counter_Create", "NS48_Counter_Get",
        "NS48_Counter_Add", "NS48_Counter_Destroy", "NS48_EchoFixed", "NS48_WriteAnswer",
        "NS48_WritePair", "NS48_Utf8Checksum"};
    for (const std::string_view symbol : expectedSymbols)
    {
        tests.expect(contains(imported, symbol),
            std::string("shared C host imports exact C ABI symbol '") + std::string(symbol) + "'");
    }
    expectHostRuns(tests, directory, directory / "host_shared", "shared-library C host");
}

void testStaticLibraryCHost(TestContext& tests, const std::filesystem::path& root)
{
    const std::filesystem::path directory = root / "StaticHost";
    writeProject(directory, "StaticLibrary", apiSource());
    std::string output;
    std::string error;
    tests.expect(emitProduct(
            "--emit-project-oop-lib",
            directory / "Stage48_3HostApi.nsproj",
            directory / "Stage48_3HostApi.a",
            output,
            error) == ExitCode::Success,
        "Stage 48.3 emits the NativeSharp static library used by the C host");

    const std::string header = readFile(directory / "Stage48_3HostApi.h");
    tests.expect(header.find("#define NS_API\n") != std::string::npos &&
            header.find("visibility(\"default\")") == std::string::npos,
        "static C host contract has no shared-library visibility decoration");

    writeFile(directory / "host.c", cHostSource());
    tests.expect(runCommand(
            clangCCommand(directory, directory / "host.c", directory / "host.o"),
            directory / "clang_host.log"),
        "Clang C11 compiles the same host source against the generated static-library header");

    // The static library does not carry the runtime (L15): the host links the archive and the one runtime library
    // of the process.
    std::filesystem::path runtimeLibrary;
    const bool runtimeValid = LinuxRuntimeLibrary::publish(directory, runtimeLibrary, error);
    tests.expect(runtimeValid,
        "static C host consumes the published NativeSharp runtime library (" + error + ")");
    if (!runtimeValid) return;
    const std::string dependencies = " " + quote(directory / "Stage48_3HostApi.a") + " " +
        quote(runtimeLibrary) + " -Wl,-rpath," + quote(directory);
    tests.expect(runCommand(
            clangLinkCommand(directory / "host.o", directory / "host_static", dependencies),
            directory / "link_host.log"),
        "C11 host links directly against the NativeSharp static library and the runtime library");

    ElfExecutableVerifier verifier;
    const bool hostValid = verifier.verify(directory / "host_static", ElfImageKind::DynamicExecutable);
    tests.expect(hostValid,
        "static-library C host is a structurally valid x86-64 ELF dynamic executable");
    if (!hostValid) return;
    const auto& info = verifier.info();
    tests.expect(info.entryPoint != 0,
        "static C host has a concrete entry point");
    // Linux: the PE subsystem, CLR directory and Win64 exception directory checks were removed; an ELF image has
    // no subsystem or CLR header, and the verifier does not expose the unwind tables.
    tests.expect(!contains(info.needed, "Stage48_3HostApi.so.1"),
        "static C host has no dependency on the NativeSharp shared library product");
    tests.expect(contains(info.needed, LinuxRuntimeLibrary::soname()) && contains(info.needed, "libc.so.6"),
        "static C host needs only the NativeSharp runtime library and the system C library");
    expectHostRuns(tests, directory, directory / "host_static", "static-library C host");
}

void testCAbiMisuseGuards(TestContext& tests, const std::filesystem::path& root)
{
    const std::filesystem::path directory = root / "Misuse";
    writeProject(directory, "SharedLibrary", apiSource());
    std::string output;
    std::string error;
    tests.expect(emitProduct(
            "--emit-project-oop-so",
            directory / "Stage48_3HostApi.nsproj",
            directory / "Stage48_3HostApi.so",
            output,
            error) == ExitCode::Success,
        "Stage 48.3 creates the generated contract used by negative C ABI tests");

    writeFile(directory / "bad_pack.c", R"C(
#pragma pack(push, 1)
#include "Stage48_3HostApi.h"
#pragma pack(pop)
int main(void) { return 0; }
)C");
    tests.expect(!runCommand(
            clangCCommand(directory, directory / "bad_pack.c", directory / "bad_pack.o"),
            directory / "bad_pack.log"),
        "generated POD assertions reject a C host that changes ABI packing");
    const std::string packLog = readFile(directory / "bad_pack.log");
    tests.expect(packLog.find("static assertion failed") != std::string::npos ||
            packLog.find("Static_assert") != std::string::npos,
        "packing misuse fails specifically through the generated compile-time layout contract");

    writeFile(directory / "bad_opaque.c", R"C(
#include "Stage48_3HostApi.h"
int bad(NS_Counter* counter) { return counter->Value; }
)C");
    tests.expect(!runCommand(
            clangCCommand(directory, directory / "bad_opaque.c", directory / "bad_opaque.o"),
            directory / "bad_opaque.log"),
        "C host cannot dereference a NativeSharp opaque class handle");
    const std::string opaqueLog = readFile(directory / "bad_opaque.log");
    tests.expect(opaqueLog.find("incomplete") != std::string::npos,
        "opaque-handle misuse is rejected because the generated C type is intentionally incomplete");

    writeFile(directory / "bad_callback.c", R"C(
#include "Stage48_3HostApi.h"
static int32_t Wrong(int32_t* value) { return value == 0 ? 0 : *value; }
void bad(void) { NS48_SetCallback(Wrong); }
)C");
    tests.expect(!runCommand(
            clangCCommand(directory, directory / "bad_callback.c", directory / "bad_callback.o"),
            directory / "bad_callback.log"),
        "strict C11 host build rejects a callback whose function-pointer signature differs from the generated typedef");
    const std::string callbackLog = readFile(directory / "bad_callback.log");
    tests.expect(callbackLog.find("incompatible function pointer") != std::string::npos ||
            callbackLog.find("incompatible-pointer-types") != std::string::npos,
        "callback misuse diagnostic exposes the exact C function-pointer mismatch");
}
}

int main()
{
    TestContext tests;
    const std::filesystem::path root =
        nativesharp::tests::evidenceRoot("nativesharp_stage48_3_c_host_integration");
    std::error_code cleanupError;
    std::filesystem::remove_all(root, cleanupError);
    std::filesystem::create_directories(root, cleanupError);

    testGeneratedContract(tests, root);
    testSharedLibraryCHost(tests, root);
    testStaticLibraryCHost(tests, root);
    testCAbiMisuseGuards(tests, root);

    return tests.resultKeeping(root);
}
