#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace nativesharp::interop
{
enum class CppLanguageMode
{
    C,
    Cpp
};
enum class CppIncludeKind
{
    User,
    System
};
enum class CppMacroAction
{
    Define,
    Undefine
};
enum class CppVolatileMode
{
    Default,
    Microsoft,
    Iso
};

struct CppIncludePath
{
    std::filesystem::path path;
    CppIncludeKind kind = CppIncludeKind::User;
};

struct CppMacroOption
{
    CppMacroAction action = CppMacroAction::Define;
    // A definition may include its value, e.g. NAME=VALUE.
    std::string text;
};

struct CppFileInput
{
    std::filesystem::path path;
};

struct CppBufferInput
{
    std::filesystem::path virtualPath;
    std::string contents;
};

// All strings, paths and ordered options are owned by the receiving session.
struct CppSessionOptions
{
    CppLanguageMode language = CppLanguageMode::Cpp;
    std::string languageStandard;
    std::string targetTriple;
    // EN: T19-036. Clang's -march for the compilation's CPU level; empty for the base target.
    // ES: T19-036. El -march de Clang del nivel de CPU de la compilacion; vacio para el destino base.
    std::string targetCpu{};
    std::filesystem::path driverReferencePath;
    std::filesystem::path resourceDirectory;
    std::filesystem::path workingDirectory;
    std::vector<CppIncludePath> includePaths;
    std::vector<CppMacroOption> macros;
    std::variant<CppFileInput, CppBufferInput> input;
    CppVolatileMode volatileMode = CppVolatileMode::Default;
    // Rtti="false" of the reference: `-fno-rtti`. / `-fno-rtti` de la referencia.
    bool rtti = true;
    // Exceptions="false" of the reference: `-fno-exceptions`. / `-fno-exceptions` de la referencia.
    bool exceptions = true;
    // Optional because ordinary compilation does not need the extra token tracing.
    bool capturePreprocessingFingerprint = false;
    // EN: T19-003. A session over the preprocessed source a precompiled producer carries, used only to expand
    //     the C function-like macros its published templates call: it reports only those macros and their
    //     wrappers; every other declaration comes from the producer's catalogue.
    // ES: T19-003. Una sesion sobre la fuente preprocesada que lleva un productor precompilado, usada solo para
    //     expandir las macros de funcion C que llaman sus plantillas publicadas: informa solo esas macros y sus
    //     envoltorios; cualquier otra declaracion viene del catalogo del productor.
    bool macroExpansionOnly = false;
    // AB0 V1 (C2): where this session may keep the .pch it compiles its snippets over (the adapters, the
    //     inline emission): the project-local C++ cache directory, set by CppCachedSessionFactory. Empty
    //     turns the reuse off, because NSC must not choose a place of its own to write it. Excluded from
    //     cppSessionConfigurationIdentity() for the same reason as the field below: it accelerates the
    //     compilation without changing what the session means.
    std::filesystem::path snippetCacheDirectory;
    // T15-02: Optional precompiled header (.pch) accelerator passed as `-include-pch <path>`.
    // Deliberately excluded from cppSessionConfigurationIdentity() because it accelerates loading
    // without changing semantic identity.
    std::optional<std::filesystem::path> precompiledHeaderPath;
};

// Stable identity of these option values. It is not a complete cache key: file
// contents, toolchain binaries and transitive include state are not captured.
std::string cppSessionConfigurationIdentity(const CppSessionOptions& options);

// EN: MR1. A C or C++ session for an MSVC target is compiled for the DLL runtime (`-fms-runtime-lib=dll`: `_MT`
//     and `_DLL`, as clang-cl `/MD`), the runtime whose import libraries the references are linked with (RT1). C and
//     C++ sessions get the same selection, so a runtime function seen by both has one declaration, and the
//     standard library's data comes from its DLL instead of the static runtime's definitions. Other targets are
//     unchanged. A reference's own `<Define>`/`<Undefine>` options follow it in the invocation and still apply.
// ES: MR1. Una sesion C o C++ para un destino MSVC se compila para el runtime DLL (`_MT` y `_DLL`, como clang-cl
//     `/MD`), el runtime con cuyas bibliotecas de importacion se enlazan las referencias (RT1). Las sesiones C y C++
//     reciben la misma seleccion, asi una funcion del runtime vista por ambas tiene una sola declaracion.
inline bool cppSessionUsesMsvcDllRuntime(const CppSessionOptions& options) noexcept
{
    return options.targetTriple.find("-windows-msvc") != std::string::npos;
}
} // namespace nativesharp::interop
