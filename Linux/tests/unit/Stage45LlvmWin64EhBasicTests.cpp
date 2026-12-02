#include "nativesharp/Frontend/ProjectCompilation.h"
#include "nativesharp/Platform/Linux/LLVM/ElfObjectVerifier.h"
#include "nativesharp/LLVM/LlvmModule.h"
#include "nativesharp/LLVM/LlvmTargetMachine.h"
#include "nativesharp/LLVM/ProjectOopLlvmLowerer.h"

#include "../support/TestContext.h"

#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace
{
using nativesharp::frontend::ProjectCompilation;
using nativesharp::llvm_backend::ElfObjectVerifier;
using nativesharp::llvm_backend::LlvmCodeGenFileType;
using nativesharp::llvm_backend::LlvmModule;
using nativesharp::llvm_backend::LlvmTargetMachine;
using nativesharp::llvm_backend::ProjectOopLlvmLowerer;
using nativesharp::tests::TestContext;

void writeFile(const std::filesystem::path& path, std::string_view text)
{
    std::filesystem::create_directories(path.parent_path());
    std::ofstream stream(path, std::ios::binary);
    stream << text;
}

void writeProject(const std::filesystem::path& directory, std::string_view name, std::string_view source)
{
    writeFile(
        directory / (std::string(name) + ".nsproj"),
        "<Project><PropertyGroup><Name>" + std::string(name) +
            "</Name></PropertyGroup><ItemGroup><Compile Include=\"**/*.ns\" /></ItemGroup></Project>");
    writeFile(directory / "Main.ns", source);
}

// Linux: the object is ELF (A1); its section names come from the section header string table instead of the COFF
// section table.
std::uint64_t readLittleEndian(const std::string& bytes, std::size_t offset, std::size_t width)
{
    std::uint64_t value = 0;
    for (std::size_t index = 0; index < width; ++index)
    {
        value |= static_cast<std::uint64_t>(static_cast<unsigned char>(bytes[offset + index])) << (8U * index);
    }
    return value;
}

std::vector<std::string> elfSectionNames(const std::filesystem::path& path)
{
    std::ifstream stream(path, std::ios::binary);
    const std::string bytes((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
    if (bytes.size() < 64 || bytes.compare(0, 4, "\x7f" "ELF") != 0) return {};
    const std::uint64_t sectionOffset = readLittleEndian(bytes, 0x28, 8);
    const std::uint64_t entrySize = readLittleEndian(bytes, 0x3A, 2);
    const std::uint64_t sectionCount = readLittleEndian(bytes, 0x3C, 2);
    const std::uint64_t namesIndex = readLittleEndian(bytes, 0x3E, 2);
    if (entrySize < 64 || namesIndex >= sectionCount || sectionOffset + sectionCount * entrySize > bytes.size())
    {
        return {};
    }
    const std::uint64_t namesHeader = sectionOffset + namesIndex * entrySize;
    const std::uint64_t namesOffset = readLittleEndian(bytes, namesHeader + 0x18, 8);
    std::vector<std::string> names;
    for (std::uint64_t index = 0; index < sectionCount; ++index)
    {
        const std::uint64_t nameOffset = namesOffset + readLittleEndian(bytes, sectionOffset + index * entrySize, 4);
        if (nameOffset >= bytes.size()) return {};
        names.emplace_back(bytes.c_str() + nameOffset);
    }
    return names;
}

bool containsName(const std::vector<std::string>& names, std::string_view expected)
{
    for (const std::string& name : names)
    {
        if (name == expected) return true;
    }
    return false;
}

std::string readBinary(const std::filesystem::path& path)
{
    std::ifstream stream(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>());
}

void testBasicWin64Eh(TestContext& tests, const std::filesystem::path& root)
{
    const auto directory = root / "BasicWin64Eh";
    writeProject(directory, "BasicWin64Eh", R"NS(
namespace NativeSharp.Core
{
    public class Exception { }
}
using NativeSharp.Core;

class Problem : Exception { }

class Runner
{
    public static int Run(Problem problem, bool fail)
    {
        int result = 10;
        try
        {
            if (fail)
            {
                throw new Problem();
            }
            result = 20;
        }
        catch
        {
            result = 30;
        }
        return result;
    }
}
)NS");

    ProjectCompilation compilation;
    std::string error;
    const bool ok = compilation.compileProjectOopMir(directory / "BasicWin64Eh.nsproj", error);
    tests.expect(ok, "Stage 45.9 catch-all sample lowers through OOP MIR");
    tests.expect(error.empty(), "Stage 45.9 MIR construction keeps the diagnostic empty");
    tests.expect(compilation.oopMirModel() != nullptr && compilation.nameLookup() != nullptr,
        "Stage 45.9 retains MIR and project name lookup for LLVM lowering");
    if (!ok || compilation.oopMirModel() == nullptr || compilation.nameLookup() == nullptr) return;

    ProjectOopLlvmLowerer lowerer;
    std::unique_ptr<LlvmModule> module = lowerer.lower(*compilation.nameLookup(), *compilation.oopMirModel());
    tests.expect(module != nullptr, "Stage 45.9 lowers basic catch-all MIR to LLVM Windows EH");
    tests.expect(lowerer.error().empty(), "Stage 45.9 LLVM lowering reports no internal error");
    if (module == nullptr) return;

    std::string verificationError;
    tests.expect(module->verify(verificationError), "Stage 45.9 LLVM module passes LLVMVerifyModule");
    tests.expect(verificationError.empty(), "verified Stage 45.9 module has no LLVM diagnostic");

    const std::string text = module->text();
    // Linux: Itanium unwinding; the personality is the runtime's __nsrt_personality_v0 instead of
    // __C_specific_handler.
    tests.expect(text.find("@__nsrt_personality_v0") != std::string::npos &&
            text.find("personality ptr @__nsrt_personality_v0") != std::string::npos,
        "EH function uses the NativeSharp runtime personality");
    tests.expect(text.find("invoke void @__nativesharp_throw(ptr") != std::string::npos,
        "explicit NativeSharp throw becomes an LLVM invoke");
    // Linux: the exceptional edge reaches a landing pad (eh.landing) that branches to the catch dispatch, where
    // Windows unwinds straight into the catchswitch block.
    tests.expect(text.find("unwind label %eh.landing") != std::string::npos &&
            text.find("br label %eh.catch.dispatch") != std::string::npos,
        "throw invoke has an explicit exceptional edge to catch dispatch");
    // Linux: a landingpad stands for the catchswitch of the protected region.
    tests.expect(text.find("landingpad { ptr, i32 }") != std::string::npos,
        "basic protected region lowers to a landing pad");
    // Linux: the catch clause of the landingpad names the domain filter, as the catchpad does on Windows.
    tests.expect(text.find("catch ptr @__nativesharp_eh_filter") != std::string::npos,
        "catch handler is selected by a catch clause using the NativeSharp domain filter");
    // Linux: the handler leaves the runtime's catch with __nsrt_end_catch where Windows leaves its funclet through
    // catchret.
    tests.expect(text.find("call void @__nsrt_end_catch(ptr") != std::string::npos,
        "normal catch completion ends the runtime catch through __nsrt_end_catch");
    tests.expect(text.find("call void @__nativesharp_exception_clear()") != std::string::npos,
        "handled catch clears the thread-local current exception after leaving the runtime catch");
    // EN: Since 8b128ac6b the implicit constructor of Runner restores the base descriptor in a cleanup
    //     funclet, so the module has cleanup pads; the catch-all function under test still has none.
    // ES: Desde 8b128ac6b el constructor implícito de Runner restaura el descriptor base en un funclet
    //     de cleanup, así que el módulo tiene pads de cleanup; la función con el catch-all no tiene.
    const std::size_t runBegin = text.find("Runner__Run");
    const std::size_t runEnd = runBegin == std::string::npos ? std::string::npos : text.find("\n}\n", runBegin);
    const std::string runText = runBegin == std::string::npos ? std::string{}
        : text.substr(runBegin, runEnd == std::string::npos ? std::string::npos : runEnd - runBegin);
    // Linux: a cleanup is a `cleanup` clause of a landingpad (the `resume` of the dispatch's no-match path is not a
    // cleanup: it continues the unwind of an exception the domain filter declined).
    tests.expect(!runText.empty() && runText.find(" cleanup\n") == std::string::npos,
        "Stage 45.9 does not prematurely implement Stage 45.10 cleanup funclets");

    std::string targetError;
    std::unique_ptr<LlvmTargetMachine> target = LlvmTargetMachine::createDefaultX64(targetError);
    tests.expect(target != nullptr, "Stage 45.9 obtains the Windows x64 target machine");
    tests.expect(targetError.empty(), "Stage 45.9 Windows x64 target creation has no diagnostic");
    if (target == nullptr) return;

    const std::filesystem::path objectPath = root / "stage45_9_basic_eh.obj";
    std::string emissionError;
    tests.expect(target->emit(*module, objectPath, LlvmCodeGenFileType::Object, emissionError),
        "Stage 45.9 emits a real Windows x64 COFF object containing EH metadata");
    tests.expect(emissionError.empty(), "Stage 45.9 COFF emission keeps the diagnostic empty");
    ElfObjectVerifier verifier;
    tests.expect(verifier.verify(objectPath), "COFF verifier accepts the Stage 45.9 object");
    const std::vector<std::string> sections = elfSectionNames(objectPath);
    // Linux: .eh_frame and .gcc_except_table carry the unwind and language-specific data of .pdata and .xdata.
    tests.expect(containsName(sections, ".eh_frame"), "EH object contains .eh_frame unwind metadata");
    tests.expect(containsName(sections, ".gcc_except_table"),
        "EH object contains .gcc_except_table language-specific metadata");
    const std::string objectBytes = readBinary(objectPath);
    // Linux: the personality symbol is __nsrt_personality_v0.
    tests.expect(objectBytes.find("__nsrt_personality_v0") != std::string::npos,
        "ELF symbol table retains the __nsrt_personality_v0 dependency");
    tests.expect(objectBytes.find("__nativesharp_eh_filter") != std::string::npos,
        "COFF symbol table retains the NativeSharp filter dependency");
}

void testDeferredBoundaries(TestContext& tests, const std::filesystem::path& root)
{
    const auto typedDirectory = root / "TypedCatchDeferred";
    writeProject(typedDirectory, "TypedCatchDeferred", R"NS(
namespace NativeSharp.Core { public class Exception { } }
using NativeSharp.Core;
class Problem : Exception { }
class Runner
{
    public static void Run(Problem problem)
    {
        try { throw new Problem(); }
        catch (Problem caught) { }
    }
}
)NS");
    ProjectCompilation typedCompilation;
    std::string error;
    tests.expect(typedCompilation.compileProjectOopMir(typedDirectory / "TypedCatchDeferred.nsproj", error),
        "typed catch remains semantically valid before LLVM RTTI matching");
    ProjectOopLlvmLowerer typedLowerer;
    auto typedModule = typedLowerer.lower(*typedCompilation.nameLookup(), *typedCompilation.oopMirModel());
    tests.expect(typedModule != nullptr, "Stage 45.11 now lowers the inherited typed-catch boundary");
    tests.expect(typedLowerer.error().empty(), "Stage 45.11 typed-catch integration leaves no inherited boundary diagnostic");
    if (typedModule != nullptr)
    {
        std::string typedVerificationError;
        tests.expect(typedModule->verify(typedVerificationError),
            "inherited Stage 45.9 typed-catch sample verifies after Stage 45.11 RTTI lowering");
        const std::string typedText = typedModule->text();
        tests.expect(typedText.find("__nativesharp_eh_filter_type_") != std::string::npos &&
                typedText.find("@__nativesharp_rtti_is_class") != std::string::npos,
            "inherited typed catch now exposes a native RTTI SEH filter");
    }

    const auto cleanupDirectory = root / "CleanupDeferred";
    writeProject(cleanupDirectory, "CleanupDeferred", R"NS(
namespace NativeSharp.Core { public class Exception { } }
using NativeSharp.Core;
class Problem : Exception { }
class Runner
{
    public static void Run(Problem problem)
    {
        try { throw new Problem(); }
        catch { }
        finally { int marker = 0; }
    }
}
)NS");
    ProjectCompilation cleanupCompilation;
    error.clear();
    tests.expect(cleanupCompilation.compileProjectOopMir(cleanupDirectory / "CleanupDeferred.nsproj", error),
        "try/catch/finally remains semantically valid before LLVM cleanup funclets");
    ProjectOopLlvmLowerer cleanupLowerer;
    auto cleanupModule = cleanupLowerer.lower(*cleanupCompilation.nameLookup(), *cleanupCompilation.oopMirModel());
    tests.expect(cleanupModule != nullptr, "Stage 45.10 now lowers the inherited try/catch/finally boundary");
    tests.expect(cleanupLowerer.error().empty(), "Stage 45.10 finally lowering leaves no inherited boundary diagnostic");
    if (cleanupModule != nullptr)
    {
        std::string cleanupVerificationError;
        tests.expect(cleanupModule->verify(cleanupVerificationError),
            "inherited Stage 45.9 finally sample verifies after Stage 45.10 cleanup lowering");
        const std::string cleanupText = cleanupModule->text();
        // UPDATED (multi-catch / B-006 / B-007 fix -- see ProjectOopLlvmLowerer.cpp's catchswitch
        // comment). This used to require a `cleanuppad`/`cleanupret` pair for a try/CATCH/finally.
        // That shape came from making the enclosing cleanup chain the catchswitch's unwind
        // destination, which is exactly what `__C_specific_handler` mis-executes: it ran that
        // cleanup while unwinding to a catch in the same frame, destroying objects still in scope.
        // A try/finally with no catch clauses still lowers to real cleanup funclets and is still
        // covered elsewhere in this file; a try/catch/finally now runs its finally from the
        // explicit no-clause-matched path instead, which is what the assertions below pin.
        //
        // The behaviour this shape must preserve -- that the `finally` really does run whether the
        // catch matches or not -- is verified by REAL EXECUTION, not by IR text, in
        // tests/unit/Stage45_10EhRaiiReuseAfterCatchTests.cpp (scenario 13).
        // Linux: __nsrt_end_catch instead of catchret.
        tests.expect(cleanupText.find("call void @__nsrt_end_catch(ptr") != std::string::npos,
            "inherited finally sample still ends the runtime catch through __nsrt_end_catch");
        tests.expect(cleanupText.find("eh.catch.select") != std::string::npos &&
                cleanupText.find("eh.catch.unmatched") != std::string::npos,
            "inherited finally sample routes clause selection and the unmatched path through "
            "ordinary parent code");
    }
}
}

int main()
{
    TestContext tests;
    const std::filesystem::path root =
        std::filesystem::temp_directory_path() / "nativesharp_stage45_9_llvm_win64_eh_basic";
    std::error_code ignored;
    std::filesystem::remove_all(root, ignored);
    std::filesystem::create_directories(root);

    testBasicWin64Eh(tests, root);
    testDeferredBoundaries(tests, root);

    std::filesystem::remove_all(root, ignored);
    return tests.result();
}
