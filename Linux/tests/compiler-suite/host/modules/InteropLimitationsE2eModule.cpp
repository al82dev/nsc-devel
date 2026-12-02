// EN: Interop limitations found while porting the tutorials (A:\mejoras-y-limitaciones, L-xxx). Each case copies
//     one fixture of tests/compiler-suite/fixtures/interop-limitations into an isolated directory, instantiates its
//     Project.nsproj.in (@FIXTURE@ is the copy's directory), builds it with the suite's nsc and checks the
//     executable's exit code, or the exact diagnostic for the negative case.
// ES: Limitaciones de interop encontradas al portar los tutoriales (L-xxx). Cada caso copia un fixture de
//     tests/compiler-suite/fixtures/interop-limitations a un directorio aislado, instancia su Project.nsproj.in
//     (@FIXTURE@ es el directorio de la copia), lo compila con el nsc de la suite y comprueba el codigo de salida
//     del ejecutable, o el diagnostico exacto del caso negativo.
#include "ExternalProgramTestSupport.h"
#include "LinuxHostPortability.h"
#include "nsc_suite/LinuxNotApplicable.h"
#include "nsc_suite/TestRegistry.h"

#include <cstdlib>
#include <filesystem>
#include <functional>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#ifndef NSC_SUITE_REPOSITORY_ROOT
#error "NSC_SUITE_REPOSITORY_ROOT is required for interop limitation cases"
#endif
#ifndef NSC_SUITE_NSC_EXECUTABLE
#error "NSC_SUITE_NSC_EXECUTABLE is required for interop limitation cases"
#endif
#ifndef NSC_SUITE_WINDOWS_RUNTIME_LIBRARY
#error "NSC_SUITE_WINDOWS_RUNTIME_LIBRARY is required for interop limitation cases"
#endif
#ifndef NSC_SUITE_CLANG_ROOT
#error "NSC_SUITE_CLANG_ROOT is required for interop limitation cases"
#endif

namespace nsc::suite
{
namespace
{
namespace fs = std::filesystem;
using external_program_support::Result;

// Isolated directory removed with the case. / Directorio aislado que se elimina con el caso.
class IsolatedFixture final
{
public:
    explicit IsolatedFixture(std::string_view caseId)
    {
        path_ = fs::temp_directory_path() / "nsc-component-interop-limitations" /
            (std::string(caseId) + "-" + std::to_string(GetCurrentProcessId()) + "-" +
                std::to_string(GetTickCount64()));
    }

    IsolatedFixture(const IsolatedFixture&) = delete;
    IsolatedFixture& operator=(const IsolatedFixture&) = delete;

    ~IsolatedFixture()
    {
        std::error_code ignored;
        fs::remove_all(path_, ignored);
    }

    [[nodiscard]] const fs::path& path() const noexcept { return path_; }

private:
    fs::path path_;
};

std::string readFile(const fs::path& path)
{
    std::ifstream stream(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
}

std::string describe(std::string_view phase, const Result& result)
{
    return std::string(phase) + " started=" + (result.started ? "true" : "false") +
        " exit=" + std::to_string(result.exitCode) + " error=" + result.error + " output=" + result.output;
}

struct Built
{
    std::string failure;
    Result compilation;
    fs::path executable;
};

// Copies the fixture, writes Project.nsproj and runs `nsc build`. / Copia el fixture, escribe Project.nsproj y
// ejecuta `nsc build`.
Built build(const IsolatedFixture& isolated, std::string_view fixtureName, bool debugInformation = false)
{
    Built built;
    const fs::path fixture = fs::path(NSC_SUITE_REPOSITORY_ROOT) /
        "tests/compiler-suite/fixtures/interop-limitations" / fixtureName;
    std::error_code error;
    fs::create_directories(isolated.path().parent_path(), error);
    fs::copy(fixture, isolated.path(), fs::copy_options::recursive | fs::copy_options::overwrite_existing, error);
    if (error) { built.failure = "fixture copy failed: " + error.message(); return built; }
    std::string project = readFile(isolated.path() / "Project.nsproj.in");
    const std::string directory = isolated.path().generic_string();
    for (std::size_t at = project.find("@FIXTURE@"); at != std::string::npos; at = project.find("@FIXTURE@", at))
    {
        project.replace(at, 9, directory);
        at += directory.size();
    }
    const fs::path projectFile = isolated.path() / "Project.nsproj";
    {
        std::ofstream stream(projectFile, std::ios::binary | std::ios::trunc);
        stream << project;
    }
    const std::vector<std::wstring> arguments = {L"build", projectFile.wstring(), L"-O0", debugInformation ? L"-g" : L"-g0",
        L"--linker", host_portability::suiteLinkerSelection(NSC_SUITE_NSLINK_EXECUTABLE),
        L"--cpp-clang-root=" + fs::path(NSC_SUITE_CLANG_ROOT).wstring()};
    // EN: NativeSharp links only with nslink: the suite's nslink is configured explicitly (as
    //     LanguageCoreLibraryE2eModule does), so the cases do not depend on the caller's NSC_LINKER.
    // ES: NativeSharp enlaza solo con nslink: se configura explicitamente el nslink de la suite (como
    //     LanguageCoreLibraryE2eModule), asi los casos no dependen del NSC_LINKER de quien los corre.
    const std::vector<std::pair<std::wstring, std::wstring>> environment = {
        {L"NSC_LINKER", fs::path(NSC_SUITE_NSLINK_EXECUTABLE).wstring()},
        {L"NSC_WINDOWS_RUNTIME_LIBRARY", fs::path(NSC_SUITE_WINDOWS_RUNTIME_LIBRARY).wstring()}};
    built.compilation = external_program_support::run(
        fs::path(NSC_SUITE_NSC_EXECUTABLE), arguments, {}, isolated.path(), environment);
    // Linux (S1-15): the published executable has no extension on Linux.
    built.executable = isolated.path() / "bin/Debug" /
        (std::string("InteropLimitation") + host_portability::kExecutableSuffix);
    return built;
}

// The fixture builds and its executable ends with `expectedExit`. / El fixture compila y su ejecutable termina con
// `expectedExit`.
void expectExit(TestContext& context, std::string_view caseId, std::string_view fixtureName, DWORD expectedExit,
    bool debugInformation = false)
{
    const IsolatedFixture isolated(caseId);
    const Built built = build(isolated, fixtureName, debugInformation);
    std::error_code error;
    const bool ready = built.failure.empty() && built.compilation.started && built.compilation.exitCode == 0 &&
        fs::is_regular_file(built.executable, error) && !error;
    context.expect(ready, std::string(caseId) + " fixture must build (" + built.failure + " " +
        describe("compile", built.compilation) + ")");
    if (!ready) return;
    const Result execution = external_program_support::run(built.executable, {}, {}, isolated.path());
    context.expect(execution.started && execution.exitCode == expectedExit && execution.error.empty(),
        std::string(caseId) + " executable must exit with " + std::to_string(expectedExit) + " (" +
            describe("execute", execution) + ")");
}

// The fixture (a library) builds. / El fixture (una biblioteca) compila.
void expectBuilds(TestContext& context, std::string_view caseId, std::string_view fixtureName)
{
    const IsolatedFixture isolated(caseId);
    const Built built = build(isolated, fixtureName);
    context.expect(built.failure.empty() && built.compilation.started && built.compilation.exitCode == 0,
        std::string(caseId) + " fixture must build (" + built.failure + " " + describe("compile", built.compilation) +
            ")");
}

// The fixture is rejected with a diagnostic that contains `expected`. / El fixture se rechaza con un diagnostico
// que contiene `expected`.
void expectDiagnostic(TestContext& context, std::string_view caseId, std::string_view fixtureName,
    std::string_view expected)
{
    const IsolatedFixture isolated(caseId);
    const Built built = build(isolated, fixtureName);
    context.expect(built.failure.empty() && built.compilation.started && built.compilation.exitCode != 0 &&
            built.compilation.output.find(expected) != std::string::npos,
        std::string(caseId) + " fixture must be rejected with '" + std::string(expected) + "' (" + built.failure +
            " " + describe("compile", built.compilation) + ")");
}

void addCase(TestRegistry& registry, std::string id, std::vector<std::string> tags, TestFunction function)
{
    registry.add(TestCase{std::move(id), "CF-INTEROP-051", "Host.Interop", "integration", "PR", std::move(tags),
        std::move(function)});
}
}

void registerInteropLimitationsE2eModule(TestRegistry& registry)
{
    addCase(registry, "TF-INTEROP-401", {"interop", "cpp", "inline", "l-020", "l-026", "e2e"},
        [](TestContext& context) { expectExit(context, "TF-INTEROP-401", "inline-referenced", 42); });
    addCase(registry, "TF-INTEROP-402", {"interop", "cpp", "template", "l-020", "e2e"},
        [](TestContext& context) { expectExit(context, "TF-INTEROP-402", "template-on-demand", 42); });
    addCase(registry, "TF-INTEROP-403", {"interop", "cpp", "reference", "l-020", "e2e"},
        [](TestContext& context) { expectExit(context, "TF-INTEROP-403", "const-ref-place", 42); });
    addCase(registry, "TF-INTEROP-404", {"interop", "cpp", "template", "overload", "l-020", "e2e"},
        [](TestContext& context) { expectExit(context, "TF-INTEROP-404", "partial-ordering", 42); });
    addCase(registry, "TF-INTEROP-405", {"interop", "cpp", "function-pointer", "l-019", "e2e"},
        [](TestContext& context) { expectExit(context, "TF-INTEROP-405", "static-fnptr", 42); });
    addCase(registry, "TF-INTEROP-406", {"interop", "cpp", "sessions", "l-018", "e2e"},
        [](TestContext& context) { expectExit(context, "TF-INTEROP-406", "shared-header", 42); });
    addCase(registry, "TF-INTEROP-407", {"interop", "c", "implementation", "l-016", "e2e"},
        [](TestContext& context) { expectExit(context, "TF-INTEROP-407", "c-single-file", 42); });
    addCase(registry, "TF-INTEROP-408", {"interop", "c", "function-pointer", "l-012", "l-004", "l-015", "l-008", "e2e"},
        [](TestContext& context) { expectExit(context, "TF-INTEROP-408", "c-fnptr-boundary", 33); });
    addCase(registry, "TF-INTEROP-409", {"interop", "c", "namespace-state", "l-022", "l-001", "l-002", "e2e"},
        [](TestContext& context) { expectExit(context, "TF-INTEROP-409", "namespace-constants", 42); });
    addCase(registry, "TF-INTEROP-411", {"interop", "language", "array", "l-027", "e2e"},
        [](TestContext& context) { expectExit(context, "TF-INTEROP-411", "array-count-constant", 42); });
    addCase(registry, "TF-INTEROP-412", {"interop", "language", "default-argument", "l-021", "e2e"},
        [](TestContext& context) { expectExit(context, "TF-INTEROP-412", "default-named-constant", 42); });
    addCase(registry, "TF-INTEROP-413", {"interop", "c", "function-pointer", "cast", "l-006", "e2e"},
        [](TestContext& context) { expectExit(context, "TF-INTEROP-413", "function-pointer-cast", 42); });
    addCase(registry, "TF-INTEROP-414", {"interop", "lexer", "conditional-compilation", "l-011", "e2e"},
        [](TestContext& context) { expectExit(context, "TF-INTEROP-414", "conditional-compilation", 42); });
    addCase(registry, "TF-INTEROP-415", {"interop", "c", "string", "l-003", "e2e"},
        [](TestContext& context) { expectExit(context, "TF-INTEROP-415", "string-to-c-string", 42); });
    addCase(registry, "TF-INTEROP-416", {"interop", "language", "namespace-state", "l-023", "e2e"},
        [](TestContext& context) { expectExit(context, "TF-INTEROP-416", "namespace-dynamic-initializer", 42); });
    addCase(registry, "TF-INTEROP-417", {"language", "static-local", "ownership", "l-014", "e2e"},
        [](TestContext& context) { expectExit(context, "TF-INTEROP-417", "static-local-owned-string", 42); });
    addCase(registry, "TF-INTEROP-418", {"interop", "c", "string", "function-pointer", "l-003", "e2e"},
        [](TestContext& context) { expectExit(context, "TF-INTEROP-418", "string-through-c-function-pointer", 42); });
    addCase(registry, "TF-INTEROP-419", {"interop", "diagnostic", "c-enum", "e2e"},
        [](TestContext& context) {
            expectDiagnostic(context, "TF-INTEROP-419", "enum-demand-member-diagnostic",
                "Main.ns:8:48: error: required parameter 'factor' cannot follow a parameter with a default value");
        });
    addCase(registry, "TF-INTEROP-420", {"language", "default-argument", "l-021", "e2e"},
        [](TestContext& context) { expectExit(context, "TF-INTEROP-420", "constructed-default-arguments", 42); });
    addCase(registry, "TF-INTEROP-421", {"language", "enum", "operator", "cpp", "e2e"},
        [](TestContext& context) { expectExit(context, "TF-INTEROP-421", "enum-equality-with-cpp-operators", 42); });
    addCase(registry, "TF-INTEROP-422", {"language", "conversion", "constant", "c-macro", "e2e"},
        [](TestContext& context) { expectExit(context, "TF-INTEROP-422", "integer-constant-narrowing", 42); });
    addCase(registry, "TF-INTEROP-423", {"interop", "cpp", "template", "operator", "compound", "e2e"},
        [](TestContext& context) { expectExit(context, "TF-INTEROP-423", "cpp-member-template-compound", 42); });
    addCase(registry, "TF-INTEROP-424", {"interop", "cpp", "record", "temporary", "e2e"},
        [](TestContext& context) { expectExit(context, "TF-INTEROP-424", "cpp-trivial-record-temporary-argument", 42); });
    addCase(registry, "TF-INTEROP-425", {"interop", "cpp", "record", "library", "nsmeta", "e2e"},
        [](TestContext& context) { expectBuilds(context, "TF-INTEROP-425", "cpp-record-two-sessions-library"); });
    addCase(registry, "TF-INTEROP-426", {"language", "delegate", "method-group", "constructor", "e2e"},
        [](TestContext& context) { expectExit(context, "TF-INTEROP-426", "method-group-constructor-argument", 42); });
    addCase(registry, "TF-INTEROP-427", {"language", "parser", "statement", "l-030", "e2e"},
        [](TestContext& context) { expectExit(context, "TF-INTEROP-427", "empty-statement", 42); });
    addCase(registry, "TF-INTEROP-428", {"language", "parser", "literal", "l-032", "e2e"},
        [](TestContext& context) { expectExit(context, "TF-INTEROP-428", "c-floating-literal-forms", 42); });
    addCase(registry, "TF-INTEROP-429", {"language", "namespace-state", "array", "l-039", "e2e"},
        [](TestContext& context) { expectExit(context, "TF-INTEROP-429", "namespace-array-initializer", 42); });
    addCase(registry, "TF-INTEROP-430", {"language", "namespace-state", "constant", "l-058", "e2e"},
        [](TestContext& context) { expectExit(context, "TF-INTEROP-430", "namespace-const-from-const", 42); });
    addCase(registry, "TF-INTEROP-431", {"language", "switch", "constant", "l-048", "l-070", "e2e"},
        [](TestContext& context) { expectExit(context, "TF-INTEROP-431", "switch-named-constant-labels", 42); });
    addCase(registry, "TF-INTEROP-432", {"language", "string", "literal", "l-063", "e2e"},
        [](TestContext& context) { expectExit(context, "TF-INTEROP-432", "literal-to-ns-c-string-param", 42); });
    addCase(registry, "TF-INTEROP-433", {"language", "delegate", "field", "l-067", "e2e"},
        [](TestContext& context) { expectExit(context, "TF-INTEROP-433", "delegate-field-null-initializer", 42); });
    addCase(registry, "TF-INTEROP-434", {"language", "foreach", "array", "l-065", "e2e"},
        [](TestContext& context) { expectExit(context, "TF-INTEROP-434", "foreach-over-fixed-array", 42); });
    addCase(registry, "TF-INTEROP-435", {"language", "pointer", "qualifier", "l-069", "e2e"},
        [](TestContext& context) { expectExit(context, "TF-INTEROP-435", "address-of-const-pointer-array-element", 42); });
    addCase(registry, "TF-INTEROP-436", {"language", "struct", "this", "l-066", "e2e"},
        [](TestContext& context) { expectExit(context, "TF-INTEROP-436", "assign-this-in-struct-method", 42); });
    addCase(registry, "TF-INTEROP-437", {"language", "conversion", "operator", "l-059", "e2e"},
        [](TestContext& context) { expectExit(context, "TF-INTEROP-437", "user-conversion-in-arithmetic", 42); });
    addCase(registry, "TF-INTEROP-438", {"interop", "c", "string", "literal", "l-078", "e2e"},
        [](TestContext& context) { expectExit(context, "TF-INTEROP-438", "literal-to-const-char-place", 42); });
    addCase(registry, "TF-INTEROP-439", {"interop", "c", "function-pointer", "callback", "l-036", "e2e"},
        [](TestContext& context) { expectExit(context, "TF-INTEROP-439", "function-to-c-callback-through-pointer", 42); });
    addCase(registry, "TF-INTEROP-440", {"interop", "c", "variadic", "string", "nullability", "l-064", "e2e"},
        [](TestContext& context) { expectExit(context, "TF-INTEROP-440", "variadic-c-string-arguments", 42); });
    addCase(registry, "TF-INTEROP-441", {"interop", "c", "macro", "system-header", "l-047", "e2e"},
        [](TestContext& context) { expectExit(context, "TF-INTEROP-441", "system-header-call-macros", 42); });
    addCase(registry, "TF-INTEROP-442", {"language", "namespace-state", "debug-info", "codeview", "l-052", "e2e"},
        [](TestContext& context) {
            expectExit(context, "TF-INTEROP-442", "large-namespace-array-debug-info", 42, true);
        });
    addCase(registry, "TF-INTEROP-443", {"interop", "c", "inline", "sessions", "l-035", "e2e"},
        [](TestContext& context) { expectExit(context, "TF-INTEROP-443", "c-function-two-references", 42); });
    addCase(registry, "TF-INTEROP-444", {"language", "string", "comparison", "l-046", "e2e"},
        [](TestContext& context) { expectExit(context, "TF-INTEROP-444", "string-ordinal-comparison", 42); });
    addCase(registry, "TF-INTEROP-445", {"interop", "c", "builtin", "msvc", "l-057", "e2e"},
#if defined(_WIN32)
        [](TestContext& context) { expectExit(context, "TF-INTEROP-445", "c-builtin-declared", 42); });
#else
        // Linux (S1-23): __debugbreak and __lzcnt are Clang builtins only in Microsoft compatibility mode (the
        // Windows MSVC target); for x86_64-unknown-linux-gnu they are ordinary undeclared C functions.
        std::bind(notApplicableOnLinux, std::placeholders::_1, "TF-INTEROP-445",
            "MSVC intrinsics (__debugbreak, __lzcnt) declared without a definition; Linux destination: the GCC/Clang "
            "builtins (__builtin_trap, __builtin_clz) through the same C wrapper"));
#endif
    addCase(registry, "TF-INTEROP-446", {"language", "borrow", "borrowed-return", "l-044", "e2e"},
        [](TestContext& context) { expectExit(context, "TF-INTEROP-446", "borrowed-method-return", 42); });
    addCase(registry, "TF-INTEROP-447", {"language", "borrow", "borrowed-return", "diagnostic", "l-044", "e2e"},
        [](TestContext& context) { expectDiagnostic(context, "TF-INTEROP-447", "borrowed-return-freezes-owner", "Main.ns:22:9: error: cannot call a method of owner 'owner' while a borrowed result of one of its calls is alive; end that borrow first (a block)"); });
    addCase(registry, "TF-INTEROP-448", {"language", "borrow", "reassignment", "l-038", "e2e"},
        [](TestContext& context) { expectExit(context, "TF-INTEROP-448", "borrowed-repoint-from-call", 42); });
    addCase(registry, "TF-INTEROP-449", {"interop", "cpp", "function-pointer", "l-034", "l-053", "e2e"},
        [](TestContext& context) { expectExit(context, "TF-INTEROP-449", "cpp-member-function-pointer", 42); });
    addCase(registry, "TF-INTEROP-450", {"interop", "cpp", "operator", "member-template", "l-034", "e2e"},
        [](TestContext& context) { expectExit(context, "TF-INTEROP-450", "cpp-call-operator-template", 42); });
    addCase(registry, "TF-INTEROP-451", {"interop", "cpp", "anonymous-union", "inheritance", "l-051", "e2e"},
        [](TestContext& context) { expectExit(context, "TF-INTEROP-451", "cpp-anonymous-union-derived", 42); });
    addCase(registry, "TF-INTEROP-452", {"language", "conversion", "operator", "l-059", "e2e"},
        [](TestContext& context) { expectExit(context, "TF-INTEROP-452", "user-conversion-both-operands", 42); });
    addCase(registry, "TF-INTEROP-453", {"interop", "c", "cpp", "l-047", "e2e"},
        [](TestContext& context) { expectExit(context, "TF-INTEROP-453", "c-struct-c-and-cpp-references", 42); });
    addCase(registry, "TF-INTEROP-410", {"interop", "diagnostic", "l-009", "e2e"},
        [](TestContext& context) {
            expectDiagnostic(context, "TF-INTEROP-410", "using-diagnostic",
                "using directives of the file: NativeSharp.Core");
        });
}
}
