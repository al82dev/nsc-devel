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

#ifndef NSC_TEST_CLANGXX_EXECUTABLE
#error "CMake must provide the configured Clang C++ host compiler"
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
        directory / "Stage48_4HostApi.nsproj",
        "<Project><PropertyGroup><Name>Stage48_4HostApi</Name><OutputType>" +
            std::string(outputType) +
            "</OutputType></PropertyGroup><ItemGroup><Compile Include=\"**/*.ns\" />"
            "</ItemGroup></Project>");
    writeFile(directory / "Library.ns", source);
}

const char* apiSource()
{
    return R"NS(
namespace NativeSharp.Stage48_4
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

        public static export extern C int NS484_Add(int left, int right) { return left + right; }
        public static export extern C int* NS484_EchoIntPointer(int* values) { return values; }
        public static export extern C int NS484_InvokeBuffer(BufferCallback callback, int* values, int count)
        {
            return callback(values, count);
        }
        public static export extern C void* NS484_EchoPointer(void* value) { return value; }
        public static export extern C Pair NS484_EchoPair(Pair value) { return value; }
        public static export extern C HostMode NS484_EchoMode(HostMode value) { return value; }
        public static export extern C LayoutProbe NS484_EchoLayout(LayoutProbe value) { return value; }
        public static export extern C FixedBlock NS484_EchoFixed(FixedBlock value) { return value; }
        public static export extern C void NS484_WriteAnswer(int* output) { output[0] = 42; }
        public static export extern C void NS484_WritePair(Pair* output, int left, int right)
        {
            output[0].Left = left;
            output[0].Right = right;
        }
        public static export extern C int NS484_Utf8Checksum(byte* data, int count)
        {
            if (count != 3) { return 0; }
            return data[0] + data[1] + data[2];
        }
        public static export extern C int NS484_Invoke(IntCallback callback, int value) { return callback(value); }
        public static export extern C void NS484_SetCallback(IntCallback callback) { StoredCallback = callback; }
        public static export extern C int NS484_CallCallback(int value) { return StoredCallback(value); }
        public static export extern C owned Counter NS484_Counter_Create(int value) { return new Counter(value); }
        public static export extern C int NS484_Counter_Get(Counter counter) { return counter.Value; }
        public static export extern C void NS484_Counter_Add(Counter counter, int delta)
        {
            counter.Value = counter.Value + delta;
        }
        public static export extern C void NS484_Counter_Destroy(Counter counter) { delete counter; }
    }
}
)NS";
}

const char* cppHostSource()
{
    return R"CPP(
#include "Stage48_4HostApi.h"

static int32_t Twice(int32_t value)
{
    return value * 2;
}

static int32_t SumBuffer(int32_t* values, int32_t count)
{
    int32_t sum = 0;
    for (int32_t i = 0; i < count; ++i)
    {
        sum += values[i];
    }
    return sum;
}

class CounterHandle final
{
public:
    explicit CounterHandle(int32_t value)
        : handle_(NS484_Counter_Create(value))
    {
    }

    ~CounterHandle()
    {
        if (handle_ != nullptr) NS484_Counter_Destroy(handle_);
    }

    CounterHandle(const CounterHandle&) = delete;
    CounterHandle& operator=(const CounterHandle&) = delete;

    bool valid() const { return handle_ != nullptr; }
    void add(int32_t delta) { NS484_Counter_Add(handle_, delta); }
    int32_t value() const { return NS484_Counter_Get(handle_); }

private:
    NS_Counter* handle_;
};

int main()
{
    int32_t values[4] = {1, 2, 3, 4};
    NS_Pair pair{20, 22};
    NS_LayoutProbe layout{1, 42};
    NS_FixedBlock fixed{{10, 11, 12, 9}};
    uint8_t utf8[3]{78, 83, 67};
    int32_t output = 0;
    int marker = 7;

    if (NS484_Add(20, 22) != 42) return 1;
    if (NS484_EchoIntPointer(values) != values) return 2;
    if (NS484_InvokeBuffer(SumBuffer, values, 4) != 10) return 3;
    if (NS484_EchoPointer(&marker) != &marker) return 4;
    pair = NS484_EchoPair(pair);
    if (pair.Left != 20 || pair.Right != 22) return 5;
    if (NS484_EchoMode(static_cast<NS_HostMode>(2)) != static_cast<NS_HostMode>(2)) return 6;
    layout = NS484_EchoLayout(layout);
    if (layout.Tag != 1 || layout.Value != 42) return 7;
    fixed = NS484_EchoFixed(fixed);
    if (fixed.Values[0] + fixed.Values[1] + fixed.Values[2] + fixed.Values[3] != 42) return 12;
    NS484_WriteAnswer(&output);
    if (output != 42) return 13;
    NS484_WritePair(&pair, 21, 21);
    if (pair.Left + pair.Right != 42) return 14;
    if (NS484_Utf8Checksum(utf8, 3) != 228) return 15;
    if (NS484_Invoke(Twice, 21) != 42) return 8;
    NS484_SetCallback(Twice);
    if (NS484_CallCallback(21) != 42) return 9;

    CounterHandle counter(40);
    if (!counter.valid()) return 10;
    counter.add(2);
    if (counter.value() != 42) return 11;
    return 0;
}
)CPP";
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
    const std::filesystem::path nm = std::filesystem::path(NSC_TEST_CLANGXX_EXECUTABLE).parent_path() / "llvm-nm";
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

// Linux: an Itanium C++ mangled name starts with _Z (MSVC decorated names start with '?').
bool hasDecoratedNativeSharpImport(const std::vector<std::string>& imported)
{
    for (const std::string& name : imported)
    {
        if (!name.starts_with("_Z")) continue;
        if (name.find("NS484") != std::string::npos)
        {
            return true;
        }
    }
    return false;
}

// Linux: the Windows tree created the kernel32/KERNELBASE/SHELL32/ucrtbase import libraries of the runtime here
// (createWindowsImportLibraries) for the static host link. On Linux a host links the runtime shared library
// (libnativesharp.so.1) and the system C library directly, so there are no import libraries to create.

std::string clangCppCommand(
    const std::filesystem::path& includeDirectory,
    const std::filesystem::path& source,
    const std::filesystem::path& object)
{
    // Linux: the host is a hosted x86-64 Linux program linked with the system C library, so the Windows-only
    // -fms-extensions -fdeclspec -ffreestanding -fno-stack-protector flags are gone; the strict warnings stay.
    return quote(NSC_TEST_CLANGXX_EXECUTABLE) +
        " --target=x86_64-linux-gnu -fno-exceptions -fno-rtti "
        "-std=c++20 -Wall -Wextra -Werror -Wpedantic -c -I" +
        quote(includeDirectory) + " " + quote(source) + " -o " + quote(object);
}

// Links a compiled C++ host into a dynamic executable with the configured Clang driver, without the C++ standard
// library (the host needs no C++ runtime, as the Windows tree linked it with /nodefaultlib).
std::string clangCppLinkCommand(
    const std::filesystem::path& object,
    const std::filesystem::path& program,
    const std::string& libraries)
{
    return quote(NSC_TEST_CLANGXX_EXECUTABLE) + " --target=x86_64-linux-gnu -nostdlib++ " + quote(object) + " -o " +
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

void testGeneratedCppContract(TestContext& tests, const std::filesystem::path& root)
{
    const std::filesystem::path directory = root / "Contract";
    writeProject(directory, "SharedLibrary", apiSource());
    std::string output;
    std::string error;
    tests.expect(emitProduct(
            "--emit-project-oop-so",
            directory / "Stage48_4HostApi.nsproj",
            directory / "Stage48_4HostApi.so",
            output,
            error) == ExitCode::Success,
        "Stage 48.4 builds the C++-host shared library product");
    tests.expect(error.empty(), "valid Stage 48.4 C++ host product keeps stderr empty");

    const std::string header = readFile(directory / "Stage48_4HostApi.h");
    tests.expect(header.find("#ifdef __cplusplus") != std::string::npos &&
            header.find("extern \"C\"") != std::string::npos,
        "generated host header automatically switches exported declarations to C linkage under C++");
    tests.expect(header.find("#define NS_STATIC_ASSERT(condition, message) static_assert") != std::string::npos,
        "generated ABI layout guards use native C++ static_assert in C++ mode");
    tests.expect(header.find("typedef struct NS_Counter NS_Counter;") != std::string::npos,
        "NativeSharp classes stay opaque C handles rather than becoming C++ classes");
    tests.expect(header.find("NS_API int32_t NS_CALL NS484_Add") != std::string::npos &&
            header.find("NS_API NS_Counter* NS_CALL NS484_Counter_Create") != std::string::npos,
        "C++ host sees the exact Stage47 C ABI function surface");
    tests.expect(header.find("int32_t Values[4]") != std::string::npos &&
            header.find("NS_API void NS_CALL NS484_WriteAnswer(int32_t* output)") != std::string::npos &&
            header.find("NS_API int32_t NS_CALL NS484_Utf8Checksum(uint8_t* data, int32_t count)") !=
                std::string::npos,
        "C++ consumption preserves fixed arrays, output pointers, and UTF-8 pointer/count buffers");
    tests.expect(header.find("class NS_Counter") == std::string::npos &&
            header.find("virtual ") == std::string::npos,
        "generated C++ consumption contract exposes no NativeSharp or C++ vtable surface");
}

void testSharedLibraryCppHost(TestContext& tests, const std::filesystem::path& root)
{
    const std::filesystem::path directory = root / "SharedHost";
    writeProject(directory, "SharedLibrary", apiSource());
    std::string output;
    std::string error;
    tests.expect(emitProduct(
            "--emit-project-oop-so",
            directory / "Stage48_4HostApi.nsproj",
            directory / "Stage48_4HostApi.so",
            output,
            error) == ExitCode::Success,
        "Stage 48.4 emits the NativeSharp shared library consumed by C++20");

    writeFile(directory / "host.cpp", cppHostSource());
    tests.expect(runCommand(
            clangCppCommand(directory, directory / "host.cpp", directory / "host.o"),
            directory / "clang_cpp_host.log"),
        "Clang C++20 compiles a strict x86-64 Linux host from only the generated header");

    tests.expect(runCommand(
            clangCppLinkCommand(directory / "host.o", directory / "host_cpp_shared",
                " " + quote(directory / "Stage48_4HostApi.so") + " -Wl,-rpath," + quote(directory)),
            directory / "link_cpp_host.log"),
        "C++20 host links against the NativeSharp shared library without a C++ ABI bridge");

    ElfExecutableVerifier verifier;
    const bool hostValid = verifier.verify(directory / "host_cpp_shared", ElfImageKind::DynamicExecutable);
    tests.expect(hostValid,
        "shared C++ host is a structurally valid x86-64 ELF dynamic executable");
    if (!hostValid) return;
    const auto& info = verifier.info();
    tests.expect(info.entryPoint != 0,
        "shared C++ host has a concrete entry point");
    // Linux: the PE subsystem and CLR directory checks were removed; an ELF image has neither.
    tests.expect(contains(info.needed, "Stage48_4HostApi.so.1"),
        "shared C++ host needs the NativeSharp shared library by its soname");

    const std::vector<std::string> imported =
        undefinedDynamicSymbols(directory / "host_cpp_shared", directory / "host_cpp_shared.imports.log");
    const std::array<std::string_view, 18> expectedSymbols = {
        "NS484_Add", "NS484_EchoIntPointer", "NS484_InvokeBuffer", "NS484_EchoPointer",
        "NS484_EchoPair", "NS484_EchoMode", "NS484_EchoLayout", "NS484_Invoke",
        "NS484_SetCallback", "NS484_CallCallback", "NS484_Counter_Create", "NS484_Counter_Get",
        "NS484_Counter_Add", "NS484_Counter_Destroy", "NS484_EchoFixed", "NS484_WriteAnswer",
        "NS484_WritePair", "NS484_Utf8Checksum"};
    for (const std::string_view symbol : expectedSymbols)
    {
        tests.expect(contains(imported, symbol),
            std::string("C++ host imports unmangled C ABI symbol '") + std::string(symbol) + "'");
    }
    tests.expect(!hasDecoratedNativeSharpImport(imported),
        "C++ host dynamic imports contain no Itanium C++-mangled NativeSharp symbol");
    expectHostRuns(tests, directory, directory / "host_cpp_shared", "shared-library C++ host");
}

void testStaticLibraryCppHost(TestContext& tests, const std::filesystem::path& root)
{
    const std::filesystem::path directory = root / "StaticHost";
    writeProject(directory, "StaticLibrary", apiSource());
    std::string output;
    std::string error;
    tests.expect(emitProduct(
            "--emit-project-oop-lib",
            directory / "Stage48_4HostApi.nsproj",
            directory / "Stage48_4HostApi.a",
            output,
            error) == ExitCode::Success,
        "Stage 48.4 emits the NativeSharp static library consumed by C++20");

    const std::string header = readFile(directory / "Stage48_4HostApi.h");
    tests.expect(header.find("#define NS_API\n") != std::string::npos &&
            header.find("visibility(\"default\")") == std::string::npos,
        "static C++ host contract contains no shared-library visibility decoration");

    writeFile(directory / "host.cpp", cppHostSource());
    tests.expect(runCommand(
            clangCppCommand(directory, directory / "host.cpp", directory / "host.o"),
            directory / "clang_cpp_host.log"),
        "Clang C++20 compiles the same host source against the static-library header");

    // The static library does not carry the runtime (L15): the host links the archive and the one runtime library
    // of the process.
    std::filesystem::path runtimeLibrary;
    const bool runtimeValid = LinuxRuntimeLibrary::publish(directory, runtimeLibrary, error);
    tests.expect(runtimeValid,
        "static C++ host consumes the published NativeSharp runtime library (" + error + ")");
    if (!runtimeValid) return;
    const std::string dependencies = " " + quote(directory / "Stage48_4HostApi.a") + " " +
        quote(runtimeLibrary) + " -Wl,-rpath," + quote(directory);
    tests.expect(runCommand(
            clangCppLinkCommand(directory / "host.o", directory / "host_cpp_static", dependencies),
            directory / "link_cpp_host.log"),
        "C++20 host links directly against NativeSharp static library without C++ runtime dependencies");

    ElfExecutableVerifier verifier;
    const bool hostValid = verifier.verify(directory / "host_cpp_static", ElfImageKind::DynamicExecutable);
    tests.expect(hostValid,
        "static C++ host is a structurally valid x86-64 ELF dynamic executable");
    if (!hostValid) return;
    const auto& info = verifier.info();
    tests.expect(info.entryPoint != 0,
        "static C++ host has a concrete entry point");
    // Linux: the PE subsystem, CLR directory and Win64 exception directory checks were removed; an ELF image has
    // no subsystem or CLR header, and the verifier does not expose the unwind tables.
    tests.expect(!contains(info.needed, "Stage48_4HostApi.so.1"),
        "static C++ host has no dependency on a NativeSharp shared library");
    tests.expect(contains(info.needed, LinuxRuntimeLibrary::soname()) && contains(info.needed, "libc.so.6"),
        "static C++ host needs the expected NativeSharp runtime library and system C library only");
    expectHostRuns(tests, directory, directory / "host_cpp_static", "static-library C++ host");
}

void testCppLinkageAndTypeGuards(TestContext& tests, const std::filesystem::path& root)
{
    const std::filesystem::path directory = root / "Guards";
    writeProject(directory, "SharedLibrary", apiSource());
    std::string output;
    std::string error;
    tests.expect(emitProduct(
            "--emit-project-oop-so",
            directory / "Stage48_4HostApi.nsproj",
            directory / "Stage48_4HostApi.so",
            output,
            error) == ExitCode::Success,
        "Stage 48.4 creates the contract used by C++ negative tests");

    writeFile(directory / "bad_opaque.cpp", R"CPP(
#include "Stage48_4HostApi.h"
int bad(NS_Counter* counter) { return counter->Value; }
)CPP");
    tests.expect(!runCommand(
            clangCppCommand(directory, directory / "bad_opaque.cpp", directory / "bad_opaque.o"),
            directory / "bad_opaque.log"),
        "C++ cannot dereference a NativeSharp opaque class handle");
    tests.expect(readFile(directory / "bad_opaque.log").find("incomplete") != std::string::npos,
        "opaque C++ misuse fails because NativeSharp object layout is intentionally hidden");

    writeFile(directory / "bad_callback.cpp", R"CPP(
#include "Stage48_4HostApi.h"
static int32_t Wrong(int32_t* value) { return value == nullptr ? 0 : *value; }
void bad() { NS484_SetCallback(Wrong); }
)CPP");
    tests.expect(!runCommand(
            clangCppCommand(directory, directory / "bad_callback.cpp", directory / "bad_callback.o"),
            directory / "bad_callback.log"),
        "strict C++20 build rejects callback signature mismatch at compile time");
    const std::string callbackLog = readFile(directory / "bad_callback.log");
    tests.expect(callbackLog.find("incompatible") != std::string::npos ||
            callbackLog.find("no viable conversion") != std::string::npos ||
            callbackLog.find("no matching function") != std::string::npos ||
            callbackLog.find("no known conversion") != std::string::npos,
        "callback misuse diagnostic identifies the C function-pointer incompatibility");

    writeFile(directory / "bad_mangled.cpp", R"CPP(
#include <stdint.h>
int32_t NS484_Add(int32_t left, int32_t right);
int main() { return NS484_Add(20, 22) == 42 ? 0 : 1; }
)CPP");
    tests.expect(runCommand(
            clangCppCommand(directory, directory / "bad_mangled.cpp", directory / "bad_mangled.o"),
            directory / "bad_mangled_compile.log"),
        "control C++ source without generated header compiles with ordinary C++ linkage");

    tests.expect(!runCommand(
            clangCppLinkCommand(directory / "bad_mangled.o", directory / "bad_mangled",
                " " + quote(directory / "Stage48_4HostApi.so") + " -Wl,-rpath," + quote(directory)),
            directory / "bad_mangled_link.log"),
        "omitting generated extern-C declarations makes C++-mangled call fail to link against NativeSharp C ABI");
    const std::string mangledLog = readFile(directory / "bad_mangled_link.log");

    // ESTA COMPROBACION EXIGIA EL TEXTO DE lld-link, Y ESO ERA EL DEFECTO.
    //
    // Pedia que el log contuviera la cadena literal "undefined symbol". Eso es COMO LO DICE
    // lld-link, no lo que tiene que pasar. Medido el 2026-09-02: con NSLink el enlace falla igual
    // --la comprobacion de arriba, que exige el fallo, pasa-- y esta caia solo porque el otro
    // enlazador redacta su diagnostico con otras palabras. Una prueba asi da rojo con cualquier
    // enlazador que no sea aquel contra el que se escribio, y llama defecto suyo a una diferencia
    // de vocabulario.
    //
    // LO QUE SE MIDE AHORA es la propiedad de verdad, y son dos hechos independientes:
    //   1. el enlace FALLA sin las declaraciones extern "C"   -- la comprobacion de arriba;
    //   2. el diagnostico NOMBRA el simbolo que no resolvio    -- esta.
    // El nombre del simbolo en el log es la evidencia de que la causa es el decorado de nombres,
    // y cualquier enlazador que se pueda usar en serio lo nombra. La redaccion no es contrato.
    tests.expect(mangledLog.find("NS484_Add") != std::string::npos,
        "negative linkage test exposes C++ name mangling as the reason the C ABI symbol cannot resolve");
}
}

int main()
{
    TestContext tests;
    const std::filesystem::path root =
        nativesharp::tests::evidenceRoot("nativesharp_stage48_4_cpp_host_integration");
    std::error_code cleanupError;
    std::filesystem::remove_all(root, cleanupError);
    std::filesystem::create_directories(root, cleanupError);

    testGeneratedCppContract(tests, root);
    testSharedLibraryCppHost(tests, root);
    testStaticLibraryCppHost(tests, root);
    testCppLinkageAndTypeGuards(tests, root);

    return tests.resultKeeping(root);
}
