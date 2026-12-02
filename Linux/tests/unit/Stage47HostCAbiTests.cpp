#include "nativesharp/Basic/ExitCode.h"
#include "nativesharp/Driver/Driver.h"
#include "nativesharp/Platform/Linux/Linker/ElfArchiveVerifier.h"
#include "nativesharp/Platform/Linux/Linker/ElfDynamicSymbols.h"
#include "nativesharp/Platform/Linux/Linker/ElfExecutableVerifier.h"
#include "nativesharp/Platform/Linux/Linker/ElfImageKind.h"
#include "nativesharp/Platform/Linux/Linker/LinuxRuntimeLibrary.h"

#include "../support/LinuxParity.h"
#include "../support/TestContext.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#if !defined(NSC_TEST_CLANG_EXECUTABLE) || !defined(NSC_TEST_CLANGXX_EXECUTABLE)
#error "CMake must provide the configured Clang host compilers"
#endif

namespace
{
using nativesharp::ExitCode;
using nativesharp::driver::Driver;
using nativesharp::linker::ElfArchiveVerifier;
using nativesharp::linker::ElfDynamicSymbols;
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

void writeProject(
    const std::filesystem::path& directory,
    std::string_view name,
    std::string_view outputType,
    std::string_view source)
{
    writeFile(
        directory / (std::string(name) + ".nsproj"),
        "<Project><PropertyGroup><Name>" + std::string(name) +
            "</Name><OutputType>" + std::string(outputType) +
            "</OutputType></PropertyGroup><ItemGroup><Compile Include=\"**/*.ns\" />"
            "</ItemGroup></Project>");
    writeFile(directory / "Api.ns", source);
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
    bool optimize,
    std::string& output,
    std::string& error)
{
    const std::string projectText = project.string();
    const std::string outputText = outputPath.string();
    if (optimize)
    {
        const std::array<std::string_view, 5> args = {
            "-O2", action, projectText, "-o", outputText};
        return runDriver(args, output, error);
    }
    const std::array<std::string_view, 4> args = {
        action, projectText, "-o", outputText};
    return runDriver(args, output, error);
}

ExitCode dumpLlvm(
    const std::filesystem::path& project,
    std::string& output,
    std::string& error)
{
    const std::string projectText = project.string();
    const std::array<std::string_view, 2> args = {
        "--dump-project-oop-llvm", projectText};
    return runDriver(args, output, error);
}

// Linux: a shared library is checked as an ELF shared object and its exports are the symbols its dynamic symbol
// table defines (the Windows tree read the PE export table).
bool verifySharedLibrary(const std::filesystem::path& path, std::vector<std::string>& exportedSymbols)
{
    exportedSymbols.clear();
    ElfExecutableVerifier verifier;
    if (!verifier.verify(path, ElfImageKind::SharedLibrary))
    {
        return false;
    }
    ElfDynamicSymbols symbols;
    if (!symbols.read(path))
    {
        return false;
    }
    exportedSymbols = symbols.definedSymbols();
    return true;
}

bool contains(const std::span<const std::string> values, std::string_view expected)
{
    for (const std::string& value : values)
    {
        if (value == expected) return true;
    }
    return false;
}

std::string quote(const std::filesystem::path& path)
{
    return "\"" + path.string() + "\"";
}

bool runCommand(std::string command, const std::filesystem::path& logPath)
{
    command += " >" + quote(logPath) + " 2>&1";
#ifdef _WIN32
    // Windows-only cmd.exe quirk (std::system runs "cmd.exe /c <command>"): when the
    // command line starts with a quoted executable path AND contains more than two
    // quote characters in total (true here -- the executable plus every quoted path
    // argument), cmd.exe abandons its simple "strip the two outer quotes" fast path and
    // falls back to a much cruder legacy parse that can misinterpret the remaining
    // quoted arguments entirely, surfacing as a bogus "The filename, directory name, or
    // volume label syntax is incorrect." error -- never seen on Linux/macOS, where
    // std::system runs "/bin/sh -c <command>" and this quoting rule does not exist. The
    // documented workaround is to wrap the WHOLE command in one more outer pair of
    // quotes: cmd.exe /c then strips exactly that outer pair before parsing the
    // (now-correctly-quoted) command underneath.
    command = "\"" + command + "\"";
#endif
    return nsc_linux::system(command.c_str()) == 0;
}

const char* hostApiSource()
{
    return R"NS(
namespace Stage47.Host
{
    extern C delegate int IntCallback(int value);

    public enum Mode
    {
        First = 1,
        Second = 2
    }

    public struct Pair
    {
        public int X;
        public int Y;
    }

    public class Counter
    {
        public int Value;
        public Counter(int value) { Value = value; }
    }

    public class Api
    {
        private static IntCallback StoredCallback;

        public static export extern C int Add(int left, int right) { return left + right; }
        public static export extern C int Invoke(IntCallback callback, int value) { return callback(value); }
        public static export extern C void SetCallback(IntCallback callback) { StoredCallback = callback; }
        public static export extern C int CallCallback(int value) { return StoredCallback(value); }
        public static export extern C void* EchoPointer(void* value) { return value; }
        public static export extern C Pair EchoPair(Pair value) { return value; }
        public static export extern C Mode EchoMode(Mode value) { return value; }
        public static export extern C owned Counter CounterCreate(int value) { return new Counter(value); }
        public static export extern C int CounterGet(Counter counter) { return counter.Value; }
        public static export extern C void CounterDestroy(Counter counter) { delete counter; }

        public static int InternalOnly(int value) { return value + 1; }
        private static int Hidden(int value) { return value + 2; }
    }
}
)NS";
}

void testStableExports(TestContext& tests, const std::filesystem::path& root)
{
    const std::filesystem::path directory = root / "StableExports";
    writeProject(directory, "StableExports", "SharedLibrary", hostApiSource());

    std::string output;
    std::string error;
    const std::filesystem::path dll = directory / "libHostApi.so";
    tests.expect(emitProduct(
            "--emit-project-oop-so",
            directory / "StableExports.nsproj",
            dll,
            true,
            output,
            error) == ExitCode::Success,
        "Stage 47 emits a SharedLibrary containing explicitly selected C ABI exports");
    tests.expect(error.empty(), "valid Stage 47 host ABI generation keeps stderr empty");

    std::vector<std::string> exportedSymbols;
    const bool sharedLibraryValid = verifySharedLibrary(dll, exportedSymbols);
    tests.expect(sharedLibraryValid,
        "Stage 47 C ABI shared library is a structurally valid x86-64 ELF shared object");
    if (!sharedLibraryValid) return;

    const std::array<std::string_view, 10> expected = {
        "Add", "Invoke", "SetCallback", "CallCallback", "EchoPointer", "EchoPair", "EchoMode",
        "CounterCreate", "CounterGet", "CounterDestroy"};
    for (const std::string_view symbol : expected)
    {
        tests.expect(contains(exportedSymbols, symbol),
            std::string("stable C ABI export table contains exact symbol '") + std::string(symbol) + "'");
    }
    tests.expect(exportedSymbols.size() == 25,
        "shared library contains ten stable C wrappers plus methods, explicit and implicit constructors, and public "
        "type descriptors (" + std::to_string(exportedSymbols.size()) + " exports)");
    tests.expect(std::any_of(exportedSymbols.begin(), exportedSymbols.end(),
            [](const std::string& symbol) { return symbol.find("InternalOnly") != std::string::npos; }) &&
            std::none_of(exportedSymbols.begin(), exportedSymbols.end(),
                [](const std::string& symbol) { return symbol.find("Hidden") != std::string::npos; }),
        "public NativeSharp methods are exported by mangled identity while private methods remain private");
    // Linux: the PE32+ machine/magic, CLR directory and PE exception directory checks were removed; the ELF
    // verifier above already requires a 64-bit x86-64 shared object, and ELF has no CLR header.

    // Linux: no import library is produced or needed; a C host links the shared object directly.

    const std::filesystem::path dllO0 = directory / "libHostApiO0.so";
    output.clear();
    error.clear();
    tests.expect(emitProduct(
            "--emit-project-oop-so",
            directory / "StableExports.nsproj",
            dllO0,
            false,
            output,
            error) == ExitCode::Success,
        "Stage 47 stable C ABI shared library also closes at O0");
    tests.expect(verifySharedLibrary(dllO0, exportedSymbols) &&
            contains(exportedSymbols, "Invoke") &&
            exportedSymbols.size() == 25,
        "O0 and O2 preserve the combined C and NativeSharp export surface");
}

void testLlvmThunks(TestContext& tests, const std::filesystem::path& root)
{
    const std::filesystem::path directory = root / "LlvmThunks";
    writeProject(directory, "LlvmThunks", "SharedLibrary", hostApiSource());

    std::string llvm;
    std::string error;
    tests.expect(dumpLlvm(directory / "LlvmThunks.nsproj", llvm, error) == ExitCode::Success,
        "Stage 47 LLVM lowering accepts a complete host ABI surface");
    tests.expect(error.empty(), "Stage 47 LLVM ABI dump keeps stderr empty");
    tests.expect(llvm.find("define i32 @Add(i32") != std::string::npos,
        "LLVM contains an unmangled C ABI thunk named Add");
    tests.expect(llvm.find("define i32 @Invoke(ptr") != std::string::npos,
        "LLVM C ABI callback thunk exposes a raw function pointer carrier");
    tests.expect(llvm.find("cabi.callback.0.cell") == std::string::npos &&
            llvm.find("cabi.callback.result") != std::string::npos,
        "extern C callback remains a raw native function pointer and is invoked directly");
    tests.expect(llvm.find("__nsc_static_") != std::string::npos &&
            llvm.find("StoredCallback") != std::string::npos &&
            llvm.find("define void @SetCallback(ptr") != std::string::npos &&
            llvm.find("define i32 @CallCallback(i32") != std::string::npos,
        "extern C callbacks can persist in NativeSharp storage without a temporary delegate-cell lifetime");
    // NSC-LIMIT-009. LA BUSQUEDA LLEVA `@\"` Y NO `@`, y no es un adorno: todo simbolo que sale
    // de una identidad lleva el `$3A$3A` del `::` del modulo, y LLVM entrecomilla cualquier
    // nombre con un byte que no sea alfanumerico, `-`, `.` o `_`. Lo impreso es
    // `@\"__nsc_...\"`. Escrito a mano sin la comilla encuentra CERO, y en una asercion de
    // ausencia eso seria un verde falso. Ver TypeIdentity.h e `irTextSymbolReference`.
    tests.expect(llvm.find("@\"__nsc_method_") != std::string::npos,
        "internal NativeSharp methods remain mangled behind the stable C ABI thunks");
    tests.expect(llvm.find("define ptr @CounterCreate(i32") != std::string::npos,
        "class references cross the host boundary as opaque pointer-sized handles");
    tests.expect(llvm.find("define i64 @EchoPair(i64") != std::string::npos,
        "8-byte plain struct uses the System V x86-64 integer carrier (one INTEGER eightbyte) at the C ABI boundary");
}

void testStaticLibraryStableSymbols(TestContext& tests, const std::filesystem::path& root)
{
    const std::filesystem::path directory = root / "StaticLibrary";
    writeProject(directory, "StaticLibrary", "StaticLibrary", hostApiSource());

    std::string output;
    std::string error;
    const std::filesystem::path library = directory / "libHostApi.a";
    tests.expect(emitProduct(
            "--emit-project-oop-lib",
            directory / "StaticLibrary.nsproj",
            library,
            true,
            output,
            error) == ExitCode::Success,
        "Stage 47 emits stable C ABI wrappers into a NativeSharp static library");
    ElfArchiveVerifier verifier;
    tests.expect(verifier.verify(library),
        "Stage 47 static host library remains a valid ELF archive");
    tests.expect(contains(verifier.info().symbolNames, "Add") && contains(verifier.info().symbolNames, "Invoke"),
        "Stage 47 static host library indexes the stable C ABI wrappers by their C names");
}

void testSemanticGuards(TestContext& tests, const std::filesystem::path& root)
{
    struct InvalidCase
    {
        const char* name;
        const char* source;
        const char* expected;
    };

    const std::array<InvalidCase, 10> cases = {{
        {"OnlyExport", R"NS(class Api { public static export int Bad(int x) { return x; } })NS",
            "paired modifier sequence 'export extern C'"},
        {"NotPublic", R"NS(class Api { private static export extern C int Bad(int x) { return x; } })NS",
            "ordinary public static concrete method"},
        {"NotStatic", R"NS(class Api { public export extern C int Bad(int x) { return x; } })NS",
            "ordinary public static concrete method"},
        {"Generic", R"NS(class Api { public static export extern C T Bad<T>(T x) { return x; } })NS",
            "does not expose generic methods"},
        {"String", R"NS(class Api { public static export extern C string Bad(string x) { return x; } })NS",
            "cannot export return type"},
        {"DynamicArray", R"NS(class Api { public static export extern C int[] Bad(int[] x) { return x; } })NS",
            "cannot export return type"},
        {"ManagedDelegate", R"NS(delegate int Callback(int x); class Api { public static export extern C int Bad(Callback cb, int x) { return cb(x); } })NS",
            "cannot export parameter type"},
        // C1.1 "function-pointer round trip" flipped this case: an EXTERN C delegate return is a
        // raw C function pointer and is now legal (it is what makes a `wglGetProcAddress`-shaped
        // declaration expressible with its real signature -- see Stage56C1InteropCompletionTests).
        // What stays rejected is the ORDINARY delegate, whose managed cell includes code,
        // context and lifetime callbacks and therefore has no C function-pointer shape.
        {"ManagedDelegateReturn", R"NS(delegate int Callback(int x); class Api { public static export extern C Callback Bad() { return null; } })NS",
            "does not return delegate values"},
        {"Duplicate", R"NS(class A { public static export extern C int Ping(int x) { return x; } } class B { public static export extern C int Ping(int x) { return x + 1; } })NS",
            "duplicate Stage 47 C ABI export name 'Ping'"},
        // Linux: the reserved runtime/toolchain name is the C library start routine instead of ExitProcess.
        {"RuntimeCollision", R"NS(class Api { public static export extern C int __libc_start_main(int x) { return x; } })NS",
            "collides with a reserved NativeSharp/runtime/toolchain symbol"}
    }};

    for (const InvalidCase& invalid : cases)
    {
        const std::filesystem::path directory = root / "Invalid" / invalid.name;
        writeProject(directory, invalid.name, "SharedLibrary", invalid.source);
        std::string output;
        std::string error;
        const ExitCode result = emitProduct(
            "--emit-project-oop-so",
            directory / (std::string(invalid.name) + ".nsproj"),
            directory / ("lib" + std::string(invalid.name) + ".so"),
            false,
            output,
            error);
        tests.expect(result == ExitCode::CompilationError,
            std::string("Stage 47 rejects invalid host ABI case ") + invalid.name);
        tests.expect(error.find(invalid.expected) != std::string::npos,
            std::string("Stage 47 reports precise diagnostic for ") + invalid.name);
    }

    const std::filesystem::path noExports = root / "Invalid" / "NoExports";
    writeProject(noExports, "NoExports", "SharedLibrary", R"NS(
class Api { public static int Internal(int x) { return x; } }
)NS");
    std::string output;
    std::string error;
    tests.expect(emitProduct(
            "--emit-project-oop-so",
            noExports / "NoExports.nsproj",
            noExports / "libNoExports.so",
            false,
            output,
            error) == ExitCode::CompilationError,
        "Stage 47 SharedLibrary rejects a project with no public metadata or binary surface");
    tests.expect(error.find("requires at least one publishable public type or method") != std::string::npos,
        "shared-library-without-public-surface diagnostic names the NativeSharp library contract");

    const std::filesystem::path nativeOnly = root / "NativeOnly";
    writeProject(nativeOnly, "NativeOnly", "SharedLibrary", R"NS(
public class Api
{
    public static int Double(int value) { return value * 2; }
}
)NS");
    output.clear();
    error.clear();
    const std::filesystem::path nativeOnlyDll = nativeOnly / "libNativeOnly.so";
    tests.expect(emitProduct(
            "--emit-project-oop-so",
            nativeOnly / "NativeOnly.nsproj",
            nativeOnlyDll,
            false,
            output,
            error) == ExitCode::Success,
        "a NativeSharp shared library can publish a native API without inventing a C export");
    std::vector<std::string> nativeOnlyExports;
    tests.expect(verifySharedLibrary(nativeOnlyDll, nativeOnlyExports) &&
            nativeOnlyExports.size() == 3 &&
            std::any_of(nativeOnlyExports.begin(),
                nativeOnlyExports.end(),
                [](const std::string& symbol) { return symbol.find("Double") != std::string::npos; }) &&
            std::any_of(nativeOnlyExports.begin(),
                nativeOnlyExports.end(),
                [](const std::string& symbol) { return symbol.find("__nsc_get_classdesc_") != std::string::npos; }),
        "native-only shared library exports its public method and the type descriptor needed by cross-module RTTI");
}

void testParserMemberRestrictions(TestContext& tests, const std::filesystem::path& root)
{
    const std::array<std::string_view, 4> invalidMembers = {
        "class Api { public static export extern C int operator +(Api a, Api b) { return 0; } }",
        "class Api { public static export extern C implicit operator int(Api a) { return 0; } }",
        "delegate void D(); class Api { public static export extern C event D Changed; }",
        "class Api { public export extern C int this[int i] { get { return i; } } }"};

    for (std::size_t index = 0; index < invalidMembers.size(); ++index)
    {
        const std::filesystem::path directory = root / "InvalidMember" / std::to_string(index);
        writeProject(directory, "InvalidMember", "SharedLibrary", invalidMembers[index]);
        std::string output;
        std::string error;
        const ExitCode result = emitProduct(
            "--emit-project-oop-so",
            directory / "InvalidMember.nsproj",
            directory / "libInvalidMember.so",
            false,
            output,
            error);
        tests.expect(result == ExitCode::CompilationError,
            "export extern C is rejected on a non-ordinary class member");
        tests.expect(error.find("valid only on ordinary static methods in Stage 47") != std::string::npos,
            "parser explains that C ABI exports are restricted to ordinary static methods");
    }
}

// Linux: the Windows tree created the kernel32/KERNELBASE/SHELL32/ucrtbase import libraries of the runtime here
// (createWindowsImportLibraries) for the static host link. On Linux a host links the runtime shared library
// (libnativesharp.so.1) and the system C library directly, so there are no import libraries to create.

// Compiles and links one host program with the configured Clang driver for x86-64 Linux.
bool buildHost(
    std::string_view compiler,
    std::string_view flags,
    const std::filesystem::path& source,
    const std::filesystem::path& program,
    const std::string& linkArguments,
    const std::filesystem::path& logPath)
{
    return runCommand(
        quote(compiler) + " " + std::string(flags) + " -O2 " + quote(source) + " -o " + quote(program) +
            linkArguments,
        logPath);
}

// Runs a host program natively; the probe returns 0 when every crossing of the C ABI boundary gave the expected
// value.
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

void testNativeHosts(TestContext& tests, const std::filesystem::path& root)
{
    const std::filesystem::path directory = root / "NativeHosts";
    const std::filesystem::path dynamicDirectory = directory / "Dynamic";
    const std::filesystem::path staticDirectory = directory / "Static";
    writeProject(dynamicDirectory, "DynamicApi", "SharedLibrary", hostApiSource());
    writeProject(staticDirectory, "StaticApi", "StaticLibrary", hostApiSource());

    std::string output;
    std::string error;
    const std::filesystem::path dynamicDll = dynamicDirectory / "libDynamicApi.so";
    tests.expect(emitProduct(
            "--emit-project-oop-so",
            dynamicDirectory / "DynamicApi.nsproj",
            dynamicDll,
            true,
            output,
            error) == ExitCode::Success,
        "native-host certification builds the NativeSharp shared library under test");

    const std::filesystem::path staticLib = staticDirectory / "libStaticApi.a";
    output.clear();
    error.clear();
    tests.expect(emitProduct(
            "--emit-project-oop-lib",
            staticDirectory / "StaticApi.nsproj",
            staticLib,
            true,
            output,
            error) == ExitCode::Success,
        "native-host certification builds the NativeSharp static library under test");

    // Linux: the hosts are programs (a `main` calling the probe) that are run natively, where the Windows tree
    // linked them as DLLs with no entry point and only verified the images.
    writeFile(directory / "host.c", R"C(
int Add(int, int);
int Invoke(int (*)(int), int);
void SetCallback(int (*)(int));
int CallCallback(int);
void* EchoPointer(void*);
typedef struct Pair { int X; int Y; } Pair;
Pair EchoPair(Pair);
int EchoMode(int);
void* CounterCreate(int);
int CounterGet(void*);
void CounterDestroy(void*);
static int Twice(int value) { return value * 2; }
int HostProbe(void)
{
    int marker = 7;
    Pair pair = { 20, 22 };
    Pair echoed = EchoPair(pair);
    SetCallback(Twice);
    void* counter = CounterCreate(42);
    int result = Add(20, 22) == 42 && Invoke(Twice, 21) == 42 && CallCallback(21) == 42 &&
        EchoPointer(&marker) == &marker && EchoMode(2) == 2 &&
        echoed.X == 20 && echoed.Y == 22 && CounterGet(counter) == 42;
    CounterDestroy(counter);
    return result ? 0 : 1;
}
int main(void) { return HostProbe(); }
)C");
    writeFile(directory / "host.cpp", R"CPP(
extern "C" int Add(int, int);
extern "C" int Invoke(int (*)(int), int);
extern "C" void SetCallback(int (*)(int));
extern "C" int CallCallback(int);
struct Pair { int X; int Y; };
extern "C" Pair EchoPair(Pair);
extern "C" int EchoMode(int);
extern "C" void* EchoPointer(void*);
static int Triple(int value) { return value * 3; }
extern "C" int CppHostProbe(void)
{
    int marker = 9;
    Pair pair{ 30, 12 };
    Pair echoed = EchoPair(pair);
    SetCallback(Triple);
    return Add(30, 12) == 42 && Invoke(Triple, 14) == 42 && CallCallback(14) == 42 && EchoPointer(&marker) == &marker &&
        EchoMode(1) == 1 && echoed.X == 30 && echoed.Y == 12 ? 0 : 1;
}
int main() { return CppHostProbe(); }
)CPP");

    // The shared library is found through its link name at link time and through the run path at run time; the
    // runtime library it needs (libnativesharp.so.1) was published next to it by nsc.
    const std::string dynamicLink = " -L" + quote(dynamicDirectory) + " -lDynamicApi -Wl,-rpath," +
        quote(dynamicDirectory);
    tests.expect(buildHost(NSC_TEST_CLANG_EXECUTABLE, "--target=x86_64-linux-gnu",
            directory / "host.c", directory / "CHost", dynamicLink, directory / "clang_c.log"),
        "C host compiles and links against the NativeSharp shared library");
    tests.expect(buildHost(NSC_TEST_CLANGXX_EXECUTABLE, "--target=x86_64-linux-gnu -fno-exceptions -fno-rtti",
            directory / "host.cpp", directory / "CppHost", dynamicLink, directory / "clang_cpp.log"),
        "C++ host compiles and links against the NativeSharp shared library using extern C declarations");

    ElfExecutableVerifier elfVerifier;
    tests.expect(elfVerifier.verify(directory / "CHost", ElfImageKind::DynamicExecutable) &&
            contains(elfVerifier.info().needed, "libDynamicApi.so.1"),
        "linked C host is a valid x86-64 ELF dynamic executable that needs the NativeSharp shared library");
    tests.expect(elfVerifier.verify(directory / "CppHost", ElfImageKind::DynamicExecutable) &&
            contains(elfVerifier.info().needed, "libDynamicApi.so.1"),
        "linked C++ host is a valid x86-64 ELF dynamic executable that needs the NativeSharp shared library");
    expectHostRuns(tests, directory, directory / "CHost", "C host of the NativeSharp shared library");
    expectHostRuns(tests, directory, directory / "CppHost", "C++ host of the NativeSharp shared library");

    std::string cStatic = std::string(
        "int Add(int,int); int Invoke(int (*)(int),int); void* EchoPointer(void*); ") +
        "static int Twice(int x){return x*2;} "
        "int HostProbe(void){int m=1; return Add(20,22)==42 && Invoke(Twice,21)==42 && EchoPointer(&m)==&m ? 0 : 1;} "
        "int main(void){return HostProbe();}";
    writeFile(directory / "host_static.c", cStatic);
    std::string cppStatic = std::string(
        "extern \"C\" int Add(int,int); extern \"C\" int Invoke(int (*)(int),int); extern \"C\" void* EchoPointer(void*); ") +
        "static int Triple(int x){return x*3;} "
        "extern \"C\" int CppHostProbe(void){int m=1; return Add(30,12)==42 && Invoke(Triple,14)==42 && EchoPointer(&m)==&m ? 0 : 1;} "
        "int main(){return CppHostProbe();}";
    writeFile(directory / "host_static.cpp", cppStatic);

    // The static library does not carry the runtime (L15): the host links the archive and the one runtime library
    // of the process, as a NativeSharp executable does.
    std::filesystem::path runtimeLibrary;
    const bool runtimeValid = LinuxRuntimeLibrary::publish(staticDirectory, runtimeLibrary, error);
    tests.expect(runtimeValid,
        "native static hosts consume the published NativeSharp runtime library (" + error + ")");
    if (!runtimeValid) return;
    const std::string staticDependencies = " " + quote(staticLib) + " " + quote(runtimeLibrary) +
        " -Wl,-rpath," + quote(staticDirectory);
    tests.expect(buildHost(NSC_TEST_CLANG_EXECUTABLE, "--target=x86_64-linux-gnu",
            directory / "host_static.c", directory / "CStaticHost", staticDependencies,
            directory / "link_c_static.log"),
        "C host links directly against a NativeSharp static library");
    tests.expect(buildHost(NSC_TEST_CLANGXX_EXECUTABLE, "--target=x86_64-linux-gnu -fno-exceptions -fno-rtti",
            directory / "host_static.cpp", directory / "CppStaticHost", staticDependencies,
            directory / "link_cpp_static.log"),
        "C++ host links directly against a NativeSharp static library");
    tests.expect(elfVerifier.verify(directory / "CStaticHost", ElfImageKind::DynamicExecutable),
        "C + NativeSharp static-library link produces a valid ELF host image");
    tests.expect(elfVerifier.verify(directory / "CppStaticHost", ElfImageKind::DynamicExecutable),
        "C++ + NativeSharp static-library link produces a valid ELF host image");
    expectHostRuns(tests, directory, directory / "CStaticHost", "C host of the NativeSharp static library");
    expectHostRuns(tests, directory, directory / "CppStaticHost", "C++ host of the NativeSharp static library");
}
}

int main()
{
    TestContext tests;
    const std::filesystem::path root =
        nativesharp::tests::evidenceRoot("nativesharp_stage47_host_c_abi");
    std::error_code cleanupError;
    std::filesystem::remove_all(root, cleanupError);
    std::filesystem::create_directories(root, cleanupError);

    testStableExports(tests, root);
    testLlvmThunks(tests, root);
    testStaticLibraryStableSymbols(tests, root);
    testSemanticGuards(tests, root);
    testParserMemberRestrictions(tests, root);
    testNativeHosts(tests, root);

    return tests.resultKeeping(root);
}
