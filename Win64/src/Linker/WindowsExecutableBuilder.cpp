#include "nativesharp/Linker/WindowsExecutableBuilder.h"
#include "Internal/LinkToolIdentity.h"
#include "Internal/ScopedTemporaryDirectory.h"

#include "nativesharp/Linker/WindowsRuntimeImports.h"

#include "nativesharp/Basic/Sha256.h"
#include "nativesharp/LLVM/CodegenIdentity.h"
#include "nativesharp/LLVM/CoffObjectVerifier.h"
#include "nativesharp/LLVM/CompilationArtifactCache.h"
#include "nativesharp/LLVM/LinkTimeOptimizationMode.h"
#include "nativesharp/LLVM/LlvmModule.h"
#include "nativesharp/LLVM/LlvmOptimizer.h"
#include "nativesharp/LLVM/LlvmTargetMachine.h"
#include "nativesharp/LLVM/ProjectOopObjectGenerator.h"
#include "nativesharp/Linker/LldLinker.h"
#include "nativesharp/Linker/WindowsRuntimeLibrary.h"
#include "nativesharp/Runtime/WindowsRuntimeBuilder.h"

#include "../LLVM/Internal/CacheVerifySwitch.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
// <cstdlib> por getenv/_dupenv_s y free -- ver linkTemporaryRootOverride mas abajo.
#include <cstdlib>
#include <fstream>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace nativesharp::linker
{
namespace
{
// NSL-ACT-001. `NSC_KEEP_LINK_TEMPS` -- la peticion 001 de quien desarrolla NSLink, y lo que
// hace falta para atenderla.
//
// EL PROBLEMA, dicho por ellos y comprobado aqui. Un enlace de ejecutable produce TRES entradas y
// las tres viven en este directorio temporal:
//
//     program.obj    el objeto del programa
//     runtime.obj    el runtime, construido A PARTIR DEL SIMBOLO DE ENTRADA de ESE programa
//     *.lib          las bibliotecas de importacion de ESA invocacion
//
// El destructor de abajo borra las tres al terminar. `corpus/llvm/` de NSLink tiene tres objetos
// de NativeSharp y NINGUNO trae su runtime, asi que sus pruebas no pueden enlazar un ejecutable
// completo por su cuenta: les faltan nueve simbolos (__nativesharp_alloc, memcpy, _fltused...) y
// la unica prueba de que un ejecutable NativeSharp enlaza vive FUERA de su arbol.
//
// QUE LA VARIABLE SEA LA RAIZ Y NO UN BOOLEANO, y esto no es un detalle. Con un booleano habria
// que averiguar DONDE quedo el directorio --el nombre lleva un sello de reloj-- y con dieciseis
// trabajos en paralelo eso es adivinar. Con la variable como raiz, quien llama decide el sitio y
// sabe exactamente donde mirar. El sello sigue puesto para que dos enlaces del mismo trabajo no
// se pisen.
//
// EL EMPAREJAMIENTO ES LO QUE SE ESTABA PIDIENDO. Un `runtime.obj` de un caso y un
// `program.obj` de otro no tienen por que enlazar juntos: el runtime se construye con
// `build(mainSymbol, ...)`. Guardar el directorio entero conserva los tres artefactos de UNA
// invocacion, que es justo lo que la peticion pedia y lo que un fichero suelto no puede dar.
//
// APAGADA POR OMISION. Sin la variable, esto es byte por byte lo de siempre: %TEMP% y borrar.
std::string linkTemporaryRootOverride()
{
#ifdef _WIN32
    char* value = nullptr;
    std::size_t length = 0;
    if (_dupenv_s(&value, &length, "NSC_KEEP_LINK_TEMPS") != 0 || value == nullptr)
    {
        return {};
    }
    std::string result(value);
    std::free(value);
    return result;
#else
    const char* value = std::getenv("NSC_KEEP_LINK_TEMPS");
    return value != nullptr ? std::string(value) : std::string();
#endif
}

std::unique_ptr<ScopedTemporaryDirectory> createScopedTemporaryDirectory(std::string& error)
{
    // Con la variable puesta, la raiz la elige quien llama y el directorio SOBREVIVE. Se crea el
    // arbol si no existe: pedir que exista de antemano solo mueve el fallo de sitio.
    const std::string keepRoot = linkTemporaryRootOverride();
    return ScopedTemporaryDirectory::create("nativesharp-stage20-", "Stage 20", keepRoot, error);
}

bool verifyObject(const std::filesystem::path& path, std::string_view label, std::string& error)
{
    llvm_backend::CoffObjectVerifier verifier;
    if (!verifier.verify(path))
    {
        error = std::string(label) + " COFF verification failed: " + verifier.error();
        return false;
    }
    return true;
}

std::filesystem::path incrementalStatePath(const std::filesystem::path& outputPath)
{
    std::filesystem::path state = outputPath;
    state += ".nslinc";
    return state;
}

bool appendFileIdentity(const std::filesystem::path& path, std::string& keyMaterial, std::string& error)
{
    basic::Sha256Digest digest{};
    std::uintmax_t size = 0;
    if (!basic::sha256File(path, digest, size, error))
    {
        return false;
    }
    keyMaterial +=
        path.filename().generic_string() + ":" + std::to_string(size) + ":" + basic::sha256Hex(digest) + "\n";
    return true;
}

/// EN: Appends the link tools of an executable to the incremental link key: NSLink (as
///     LldLinker::discover resolves it) and the canonical Windows import libraries. Unavailable
///     tools are recorded as such, so the state never matches and the link step reports the
///     real error. Returns false with `error` only on a hashing failure.
///     Why: the v2 key did not cover them, so a different NSLink reused the old executable.
/// ES: Agrega a la llave de enlace incremental las herramientas de enlace de un ejecutable:
///     NSLink (como lo resuelve LldLinker::discover) y las import libraries canonicas de Windows.
///     Las herramientas no disponibles se registran asi, de modo que el estado nunca coincide y
///     el enlace reporta el error real. Devuelve false con `error` solo si falla un hash.
///     Motivo: la llave v2 no las cubria, y otro NSLink reutilizaba el ejecutable viejo.
bool appendIncrementalLinkTools(std::string_view selection, std::string& material, std::string& error)
{
    std::string discoveryError;
    const std::unique_ptr<LldLinker> linker = LldLinker::discoverSelected(selection, discoveryError);
    const std::filesystem::path linkerPath = linker != nullptr ? linker->executablePath() : std::filesystem::path();
    if (!appendLinkToolIdentity("linker", linkerPath, material, error))
    {
        return false;
    }
    std::vector<std::filesystem::path> importLibraries;
    std::string importError;
    if (!findCanonicalWindowsImportLibraries(importLibraries, importError))
    {
        material += "link-tool import-libraries unavailable\n";
        return true;
    }
    for (std::size_t index = 0; index < importLibraries.size(); ++index)
    {
        const std::string role = "import-library-" + std::to_string(index);
        if (!appendLinkToolIdentity(role, importLibraries[index], material, error))
        {
            return false;
        }
    }
    return true;
}

std::string incrementalLinkKey(std::span<const std::filesystem::path> programObjects, std::string_view programLlvmText,
                               std::string_view runtimeKey, std::span<const std::filesystem::path> extraLibraries,
                               std::span<const ExternalImportModule> externalImports,
                               llvm_backend::LlvmOptimizationLevel optimizationLevel,
                               llvm_backend::DebugInformationKind debugInformation,
                               WindowsExecutableSubsystem subsystem, std::string_view mainSymbol,
                               bool removeUnreferencedSections, std::string_view linkerSelection, std::string& error)
{
    // v4: NSLink receives stable input and PDB spellings, so a v3 product embeds temporary paths.
    // v4: NSLink recibe nombres estables de entradas y PDB; un producto v3 lleva rutas temporales.
    std::string material = "NativeSharp.IncrementalLink.v4\n";
    material += std::to_string(static_cast<unsigned>(optimizationLevel)) + ":" +
                std::to_string(static_cast<unsigned>(debugInformation)) + ":" +
                std::to_string(static_cast<unsigned>(subsystem)) + ":" + std::string(mainSymbol) + "\n";
    // Only links with /opt:ref add the line, so every other key stays as before (item 50).
    // Solo los enlaces con /opt:ref agregan la linea; toda otra llave queda como antes (punto 50).
    if (removeUnreferencedSections)
    {
        material += "opt:ref\n";
    }
    material.append(programLlvmText);
    material.push_back('\n');
    material.append(runtimeKey);
    material.push_back('\n');
    if (!appendIncrementalLinkTools(linkerSelection, material, error))
    {
        return {};
    }
    for (const auto& module : externalImports)
    {
        material += module.dllName + "\n";
        for (const std::string& symbol : module.symbols)
        {
            material += symbol + "\n";
        }
    }
    for (const std::filesystem::path& object : programObjects)
    {
        if (!appendFileIdentity(object, material, error))
        {
            return {};
        }
    }
    for (const std::filesystem::path& library : extraLibraries)
    {
        if (!appendFileIdentity(library, material, error))
        {
            return {};
        }
    }
    const auto bytes =
        std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(material.data()), material.size());
    return basic::sha256Hex(basic::sha256(bytes));
}

std::string readIncrementalState(const std::filesystem::path& path)
{
    std::ifstream file(path, std::ios::binary);
    std::string value;
    if (file)
    {
        std::getline(file, value);
    }
    return value;
}

bool writeIncrementalState(const std::filesystem::path& path, std::string_view key, std::string& error)
{
    const std::filesystem::path temporary = path.string() + ".tmp";
    {
        std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
        if (!file)
        {
            error = "could not write incremental link state: " + temporary.string();
            return false;
        }
        file << key << '\n';
        if (!file)
        {
            error = "could not finish incremental link state: " + temporary.string();
            return false;
        }
    }
    std::error_code filesystemError;
    std::filesystem::remove(path, filesystemError);
    filesystemError.clear();
    std::filesystem::rename(temporary, path, filesystemError);
    if (filesystemError)
    {
        error = "could not publish incremental link state: " + filesystemError.message();
        return false;
    }
    return true;
}

bool validateExecutableRequest(const std::filesystem::path& outputPath, std::string_view mainSymbol, std::string& error)
{
    if (outputPath.empty())
    {
        error = "Windows executable output path is empty";
        return false;
    }
    if (mainSymbol.empty())
    {
        error = "Windows executable entry symbol is empty";
        return false;
    }
    const std::filesystem::path parent = outputPath.parent_path();
    if (parent.empty() || std::filesystem::is_directory(parent))
    {
        return true;
    }
    error = "Windows executable output directory does not exist: " + parent.string();
    return false;
}

bool createExecutableTargetMachine(llvm_backend::LlvmOptimizationLevel optimizationLevel,
                                   std::unique_ptr<llvm_backend::LlvmTargetMachine>& targetMachine, std::string& error)
{
    std::string targetError;
    targetMachine = llvm_backend::LlvmTargetMachine::createWindowsX64(optimizationLevel, targetError);
    if (targetMachine != nullptr)
    {
        return true;
    }
    error = "could not create the Windows x64 TargetMachine: " + targetError;
    return false;
}

/// True when the executable links a prebuilt runtime library and only the entry module is built.
/// Decided from the configured library alone, so a cached runtime object needs no runtime build.
bool executableUsesIndependentRuntime(const std::filesystem::path& runtimeLibrary, bool genei)
{
    return !genei && !runtimeLibrary.empty();
}

bool linksCRuntimeLibrary(std::span<const std::filesystem::path> extraLinkLibraries)
{
    for (const std::filesystem::path& library : extraLinkLibraries)
    {
        std::string name = library.filename().string();
        std::transform(name.begin(), name.end(), name.begin(),
                       [](unsigned char c)
                       {
                           return static_cast<char>(std::tolower(c));
                       });
        if (name == "ucrt.lib" || name == "ucrtd.lib" || name == "libucrt.lib" || name == "libucrtd.lib" ||
            name == "ucrtbase.lib" || name == "msvcrt.lib" || name == "msvcrtd.lib" || name == "libcmt.lib" ||
            name == "libcmtd.lib")
        {
            return true;
        }
    }
    return false;
}

/// Identity of the executable runtime object: a fixed format version, the entry symbol, which
/// runtime builder entry point runs (`build` or `buildEntry`) and, for an independent runtime,
/// the size and SHA-256 of the runtime library. Everything the runtime object is built from.
bool executableRuntimeIdentity(const std::filesystem::path& runtimeLibrary, std::string_view mainSymbol,
                               bool crtStartup, bool includeFallbackPuts, bool mainArguments, bool genei,
                               std::string& identity, std::string& error)
{
    identity = "NativeSharp.ExecutableRuntime.v1\n";
    identity += "entry " + std::string(mainSymbol) + "\n";
    // T15: only a C runtime startup adds the line, so every other identity stays as before.
    // T15: solo un arranque por el runtime de C agrega la linea; toda otra identidad queda igual.
    if (crtStartup)
    {
        identity += "startup crt\n";
    }
    if (!includeFallbackPuts && !crtStartup)
    {
        identity += "fallback-puts no\n";
    }
    identity += mainArguments ? "entry-arguments yes\n" : "entry-arguments no\n";
    if (genei)
    {
        identity += "genei yes\n";
    }
    if (!executableUsesIndependentRuntime(runtimeLibrary, genei))
    {
        // Invalidate embedded byte-at-a-time readers. Independent runtimes use their file identity.
        identity += "mode build\nconsole-input block-preview\n";
        return true;
    }
    identity += "mode buildEntry\n";
    return appendFileIdentity(runtimeLibrary, identity, error);
}

/// Artifact-cache key of the executable runtime object. It is computed with the compiler's codegen
/// identity even when no artifact cache is active, because the incremental link state records it
/// too. inputObjectKey adds the LLVM version, the optimization pipeline and the floating-point policy.
std::string executableRuntimeKey(std::string_view runtimeIdentity,
                                 llvm_backend::LlvmOptimizationLevel optimizationLevel)
{
    llvm_backend::CompilationArtifactCache keySource;
    keySource.setCodegenIdentity(std::string(llvm_backend::kCodegenCacheIdentity));
    return keySource.inputObjectKey(
        runtimeIdentity, "windows-x64-msvc-runtime-exe",
        llvm_backend::codeGenerationPolicyIdentity(llvm_backend::LinkTimeOptimizationMode::None), optimizationLevel,
        llvm_backend::DebugInformationKind::None);
}

/// Verifies the independent runtime library when one is configured. Callers run it before any
/// runtime work, so a cached runtime object or a reused link never skips the verification.
bool verifyExecutableRuntimeLibrary(const std::filesystem::path& runtimeLibrary, bool genei, std::string& error)
{
    return !executableUsesIndependentRuntime(runtimeLibrary, genei) ||
           verifyWindowsRuntimeLibrary(runtimeLibrary, error);
}

bool buildExecutableRuntime(const std::filesystem::path& runtimeLibrary, std::string_view mainSymbol, bool crtStartup,
                            bool includeFallbackPuts, bool mainArguments, bool genei,
                            std::unique_ptr<llvm_backend::LlvmModule>& runtimeModule, std::string& error)
{
    const bool independentRuntime = executableUsesIndependentRuntime(runtimeLibrary, genei);
    runtime::WindowsRuntimeBuilder runtimeBuilder;
    runtimeBuilder.setCrtStartup(crtStartup);
    runtimeBuilder.setIncludeFallbackPuts(includeFallbackPuts);
    runtimeBuilder.setMainArguments(mainArguments);
    runtimeBuilder.setGenei(genei);
    std::string runtimeError;
    runtimeModule = independentRuntime ? runtimeBuilder.buildEntry(mainSymbol, runtimeError)
                                       : runtimeBuilder.build(mainSymbol, runtimeError);
    if (runtimeModule != nullptr)
    {
        return true;
    }
    error = "could not construct the NativeSharp runtime: " + runtimeError;
    return false;
}

/// Optimizes the program module; the runtime module is optimized on its own (or restored).
bool optimizeExecutableProgram(llvm_backend::LlvmModule& programModule,
                               const llvm_backend::LlvmTargetMachine& targetMachine,
                               llvm_backend::LlvmOptimizationLevel optimizationLevel, std::string& error)
{
    // NSC-LIMIT-005. La observacion va SIEMPRE, no bajo bandera. Un fallo del optimizador que no
    // dice contra que LLVM, con que pipeline ni por donde iba obliga a REPRODUCIRLO para poder
    // diagnosticarlo, y eso es exactamente lo que no se pudo hacer con `c38_enum_ancho`: cuando el
    // sintoma es un codigo de salida distinto a -O2, la corrida que fallo ya termino. Ver
    // LlvmOptimizer.h y LlvmOptimizationObservation.h.
    //
    // COSTE MEDIDO: ~3% del tiempo de compilacion completo a -O2 y 0% a -O0, y el IR resultante es
    // byte a byte el mismo con y sin observar --hay una prueba que lo compara en los tres
    // niveles--. Se paga en cada construccion a cambio de que el PRIMER fallo sea legible.
    llvm_backend::LlvmOptimizer optimizer;
    llvm_backend::LlvmOptimizationObservation programObservation;
    std::string optimizationError;
    if (optimizer.optimize(programModule, targetMachine, optimizationLevel, &programObservation, optimizationError))
    {
        return true;
    }
    error = "program LLVM optimization failed: " + optimizationError;
    return false;
}

bool optimizeExecutableRuntime(llvm_backend::LlvmModule& runtimeModule,
                               const llvm_backend::LlvmTargetMachine& targetMachine,
                               llvm_backend::LlvmOptimizationLevel optimizationLevel, std::string& error)
{
    llvm_backend::LlvmOptimizer optimizer;
    // NSC-LIMIT-005: observada, igual que la de arriba.
    llvm_backend::LlvmOptimizationObservation runtimeObservation;
    std::string targetError;
    if (optimizer.optimize(runtimeModule, targetMachine, optimizationLevel, &runtimeObservation, targetError))
    {
        return true;
    }
    error = "runtime LLVM optimization failed: " + targetError;
    return false;
}

/// Emits and verifies program.obj.
bool emitProgramObject(llvm_backend::LlvmModule& programModule, const llvm_backend::LlvmTargetMachine& targetMachine,
                       const std::filesystem::path& programObject, std::string& error)
{
    std::string emissionError;
    if (!targetMachine.emit(programModule, programObject, llvm_backend::LlvmCodeGenFileType::Object, emissionError))
    {
        error = "program object emission failed: " + emissionError;
        return false;
    }
    return verifyObject(programObject, "program", error);
}

// HISTORICAL NOTE: the following comment records why both modules were once serialized.
// The canonical import closure now makes that scan obsolete, and the compatibility parameter
// retained by createWindowsImportLibraries is intentionally ignored.
// Stage 53.2b bug fix: this scan MUST cover both modules that actually get linked into the
// final executable, not just the user's program module. Before this fix, only programText
// was scanned -- which missed the case (introduced by Environment.GetEnvironmentVariable/
// SetEnvironmentVariable's hand-rolled byte-copy loop in WindowsRuntimeBuilder.cpp) where
// LLVM's own LoopIdiomRecognize optimization pass rewrites a plain copy loop into a call to
// the @llvm.memcpy intrinsic *inside the runtime module*, at any optimization level above
// O0. That intrinsic call lowers to a real "memcpy" symbol reference in runtime.obj, and
// without this fix nothing ever told the linker to import it -- "undefined symbol: memcpy"
// at link time, for EVERY executable (not just ones that call GetEnvironmentVariable),
// because every executable links against the same runtime module. Concatenating both
// modules' IR text before scanning is the minimal, honest fix: it makes no assumption about
// which module a future runtime helper's copy/fill loop might get idiom-recognized in.

bool discoverExecutableImports(const std::filesystem::path& temporaryDirectory, std::string_view programText,
                               std::span<const ExternalImportModule> externalImports,
                               std::span<const std::filesystem::path> extraLinkLibraries,
                               const std::filesystem::path& runtimeLibrary, bool independentRuntime,
                               std::string_view linkerSelection, std::unique_ptr<LldLinker>& linker,
                               std::vector<std::filesystem::path>& importLibraries, std::string& error)
{
    std::string linkerError;
    linker = LldLinker::discoverSelected(linkerSelection, linkerError);
    if (linker == nullptr)
    {
        error = linkerError;
        return false;
    }
    // Import libraries -- runtime surface plus the project's external `extern C from` imports
    // -- come from the ONE shared table (see WindowsRuntimeImports.h for the history of why a
    // single source of truth replaced the duplicated arrays that used to live right here).
    if (!createWindowsImportLibraries(*linker, temporaryDirectory, programText, externalImports, importLibraries,
                                      error))
    {
        return false;
    }
    // RT1: NativeSharp's runtime comes before the libraries of the references, so a symbol that both NativeSharp's
    //     runtime and an MSVC runtime archive define (_fltused) resolves to NativeSharp's definition, and those
    //     archives only supply the objects NativeSharp does not define (the /GS cookie, TLS support).
    if (independentRuntime)
    {
        importLibraries.push_back(runtimeLibrary);
    }
    importLibraries.insert(importLibraries.end(), extraLinkLibraries.begin(), extraLinkLibraries.end());
    // L06: Ensure canonical MSVC /MD order (msvcrt.lib before vcruntime.lib) even across multiple
    // CppLibraryReferences so lld-link /debug:full resolves __report_gsfailure and
    // __report_rangecheckfailure from msvcrt.lib(gs_report.obj) without symbol replacement.
    auto lowerFilename = [](const std::filesystem::path& path)
    {
        std::string name = path.filename().string();
        for (char& c : name)
        {
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        }
        return name;
    };
    auto vcruntimeIt = std::find_if(importLibraries.begin(), importLibraries.end(),
                                    [&](const auto& p)
                                    {
                                        const auto name = lowerFilename(p);
                                        return name == "vcruntime.lib" || name == "vcruntimed.lib";
                                    });
    auto msvcrtIt = std::find_if(importLibraries.begin(), importLibraries.end(),
                                 [&](const auto& p)
                                 {
                                     const auto name = lowerFilename(p);
                                     return name == "msvcrt.lib" || name == "msvcrtd.lib";
                                 });
    if (vcruntimeIt != importLibraries.end() && msvcrtIt != importLibraries.end() && vcruntimeIt < msvcrtIt)
    {
        std::filesystem::path msvcrtPath = std::move(*msvcrtIt);
        importLibraries.erase(msvcrtIt);
        importLibraries.insert(vcruntimeIt, std::move(msvcrtPath));
    }
    return true;
}

bool verifySanitizerRuntimeSymbols(const std::filesystem::path& file, bool adapted, std::string& error)
{
    std::vector<std::string> symbols;
    if (!llvm_backend::ProjectOopObjectGenerator::collectUndefinedSymbols(file, symbols, error))
    {
        error = "cannot inspect AddressSanitizer runtime heap references: " + error;
        return false;
    }
    constexpr std::array<std::string_view, 3> original = {"HeapAlloc", "HeapReAlloc", "HeapFree"};
    constexpr std::array<std::string_view, 3> replacements = {"nsc_asan_heap_alloc", "nsc_asan_heap_realloc",
                                                              "nsc_asan_heap_free"};
    const auto contains = [&](std::string_view name)
    {
        return std::find(symbols.begin(), symbols.end(), name) != symbols.end();
    };
    for (std::size_t i = 0; i < original.size(); ++i)
    {
        if ((adapted && (contains(original[i]) || !contains(replacements[i]))) || (!adapted && !contains(original[i])))
        {
            error = "AddressSanitizer runtime has incompatible heap references: " + file.string();
            return false;
        }
    }
    return true;
}

bool verifySanitizerRuntimeIdentity(const std::filesystem::path& runtimeLibrary,
                                    const std::filesystem::path& temporaryDirectory, std::string& error)
{
    const auto expected = temporaryDirectory / "sanitizer-expected-runtime.lib";
    if (!writeWindowsRuntimeLibrary(expected, error))
    {
        error = "cannot generate the AddressSanitizer reference runtime: " + error;
        return false;
    }
    basic::Sha256Digest expectedHash{};
    basic::Sha256Digest actualHash{};
    std::uintmax_t expectedSize = 0;
    std::uintmax_t actualSize = 0;
    if (!basic::sha256File(expected, expectedHash, expectedSize, error) ||
        !basic::sha256File(runtimeLibrary, actualHash, actualSize, error))
    {
        error = "cannot compare the AddressSanitizer runtime: " + error;
        return false;
    }
    if (expectedSize == actualSize && expectedHash == actualHash)
    {
        return true;
    }
    error = "AddressSanitizer requires the Windows runtime generated by this compiler; "
            "the configured runtime has an unverified allocation contract";
    return false;
}

std::filesystem::path executablePdbPath(const std::filesystem::path& outputPath,
                                        llvm_backend::DebugInformationKind debugInformation)
{
    if (debugInformation == llvm_backend::DebugInformationKind::None)
    {
        return {};
    }
    std::filesystem::path pdbPath = outputPath;
    pdbPath.replace_extension(".pdb");
    return pdbPath;
}

bool linkAndVerifyExecutable(const LldLinker& linker, std::span<const std::filesystem::path> objectFiles,
                             std::span<const std::filesystem::path> importLibraries,
                             const std::filesystem::path& outputPath, WindowsExecutableSubsystem subsystem,
                             const std::filesystem::path& pdbPath, PeExecutableInfo& info, std::string& error)
{
    std::string linkerError;
    if (!linker.linkExecutable(objectFiles, importLibraries, outputPath, subsystem, pdbPath, linkerError))
    {
        error = linkerError;
        return false;
    }
    PeExecutableVerifier verifier;
    if (!verifier.verify(outputPath))
    {
        std::error_code cleanupError;
        std::filesystem::remove(outputPath, cleanupError);
        if (!pdbPath.empty())
        {
            std::filesystem::remove(pdbPath, cleanupError);
        }
        error = "linked PE verification failed: " + verifier.error();
        return false;
    }
    info = verifier.info();
    return true;
}

/// Builds, optimizes and emits the executable runtime object to runtimeObject (cache miss path).
bool buildExecutableRuntimeObject(const std::filesystem::path& runtimeLibrary, std::string_view mainSymbol,
                                  bool crtStartup, bool includeFallbackPuts, bool mainArguments, bool genei,
                                  llvm_backend::LlvmOptimizationLevel optimizationLevel,
                                  const std::filesystem::path& runtimeObject, std::string& error)
{
    std::unique_ptr<llvm_backend::LlvmTargetMachine> targetMachine;
    if (!createExecutableTargetMachine(optimizationLevel, targetMachine, error))
    {
        return false;
    }
    std::unique_ptr<llvm_backend::LlvmModule> runtimeModule;
    if (!buildExecutableRuntime(runtimeLibrary, mainSymbol, crtStartup, includeFallbackPuts, mainArguments, genei,
                                runtimeModule, error))
    {
        return false;
    }
    if (!optimizeExecutableRuntime(*runtimeModule, *targetMachine, optimizationLevel, error))
    {
        return false;
    }
    std::string targetError;
    if (!targetMachine->emit(*runtimeModule, runtimeObject, llvm_backend::LlvmCodeGenFileType::Object, targetError))
    {
        error = "runtime object emission failed: " + targetError;
        return false;
    }
    return verifyObject(runtimeObject, "runtime", error);
}

/// Restores the executable runtime object from the active artifact cache. A restored object that
/// fails COFF verification counts as a miss; the rebuild then overwrites it.
bool restoreExecutableRuntimeObject(const llvm_backend::CompilationArtifactCache* cache, std::string_view runtimeKey,
                                    const std::filesystem::path& runtimeObject, bool& hit, std::string& error)
{
    hit = false;
    if (cache == nullptr || !cache->enabled())
    {
        return true;
    }
    if (!cache->restoreObject(runtimeKey, runtimeObject, hit, error))
    {
        return false;
    }
    if (hit && !verifyObject(runtimeObject, "cached runtime", error))
    {
        hit = false;
        error.clear();
    }
    return true;
}

/// Validation builds only (kCacheVerifyEnabled): rebuilds the runtime object next to the restored
/// one and aborts when their contents differ, so a wrong cache hit cannot pass unnoticed.
bool verifyRestoredRuntimeObject(const std::filesystem::path& runtimeLibrary, std::string_view mainSymbol,
                                 bool crtStartup, bool includeFallbackPuts, bool mainArguments, bool genei,
                                 llvm_backend::LlvmOptimizationLevel optimizationLevel,
                                 const std::filesystem::path& runtimeObject, std::string& error)
{
    const std::filesystem::path rebuilt = runtimeObject.parent_path() / "runtime.verify.obj";
    if (!buildExecutableRuntimeObject(runtimeLibrary, mainSymbol, crtStartup, includeFallbackPuts, mainArguments, genei,
                                      optimizationLevel, rebuilt, error))
    {
        return false;
    }
    basic::Sha256Digest restoredDigest{};
    basic::Sha256Digest rebuiltDigest{};
    std::uintmax_t restoredSize = 0;
    std::uintmax_t rebuiltSize = 0;
    if (!basic::sha256File(runtimeObject, restoredDigest, restoredSize, error))
    {
        return false;
    }
    if (!basic::sha256File(rebuilt, rebuiltDigest, rebuiltSize, error))
    {
        return false;
    }
    if (restoredSize == rebuiltSize && restoredDigest == rebuiltDigest)
    {
        return true;
    }
    std::fprintf(stderr, "nsc: cache verification failed: cached runtime object differs from a rebuild\n");
    std::fflush(stderr);
    std::abort();
}

/// Puts runtime.obj into a new temporary directory: restored from the artifact cache on a hit,
/// otherwise built, optimized, emitted and then stored under runtimeKey.
bool provideExecutableRuntimeObject(const std::filesystem::path& runtimeLibrary, std::string_view mainSymbol,
                                    bool crtStartup, bool includeFallbackPuts, bool mainArguments, bool genei,
                                    llvm_backend::LlvmOptimizationLevel optimizationLevel, std::string_view runtimeKey,
                                    std::unique_ptr<ScopedTemporaryDirectory>& temporaryDirectory,
                                    std::filesystem::path& runtimeObject, std::string& error)
{
    temporaryDirectory = createScopedTemporaryDirectory(error);
    if (temporaryDirectory == nullptr)
    {
        return false;
    }
    runtimeObject = temporaryDirectory->path() / "runtime.obj";
    const llvm_backend::CompilationArtifactCache* const cache = llvm_backend::activeCompilationArtifactCache();
    bool hit = false;
    if (!restoreExecutableRuntimeObject(cache, runtimeKey, runtimeObject, hit, error))
    {
        return false;
    }
    if (hit)
    {
        if (llvm_backend::kCacheVerifyEnabled)
        {
            return verifyRestoredRuntimeObject(runtimeLibrary, mainSymbol, crtStartup, includeFallbackPuts,
                                               mainArguments, genei, optimizationLevel, runtimeObject, error);
        }
        return true;
    }
    if (!buildExecutableRuntimeObject(runtimeLibrary, mainSymbol, crtStartup, includeFallbackPuts, mainArguments, genei,
                                      optimizationLevel, runtimeObject, error))
    {
        return false;
    }
    return cache == nullptr || !cache->enabled() || cache->storeObject(runtimeKey, runtimeObject, error);
}
} // namespace

bool WindowsExecutableBuilder::build(llvm_backend::LlvmModule& programModule, const std::filesystem::path& outputPath,
                                     std::string& error)
{
    return build(programModule, outputPath, llvm_backend::LlvmOptimizationLevel::O0, error);
}

bool WindowsExecutableBuilder::build(llvm_backend::LlvmModule& programModule, const std::filesystem::path& outputPath,
                                     llvm_backend::LlvmOptimizationLevel optimizationLevel, std::string& error)
{
    return build(programModule, outputPath, optimizationLevel, "Main", error);
}

bool WindowsExecutableBuilder::build(llvm_backend::LlvmModule& programModule, const std::filesystem::path& outputPath,
                                     llvm_backend::LlvmOptimizationLevel optimizationLevel, std::string_view mainSymbol,
                                     std::string& error)
{
    info_ = {};
    error.clear();
    if (!addressSanitizerClang_.empty())
    {
        error = "AddressSanitizer requires instrumented project objects";
        return false;
    }
    if (!validateExecutableRequest(outputPath, mainSymbol, error))
    {
        return false;
    }
    if (!verifyExecutableRuntimeLibrary(runtimeLibrary_, genei_, error))
    {
        return false;
    }
    std::unique_ptr<llvm_backend::LlvmTargetMachine> targetMachine;
    if (!createExecutableTargetMachine(optimizationLevel, targetMachine, error))
    {
        return false;
    }
    if (!optimizeExecutableProgram(programModule, *targetMachine, optimizationLevel, error))
    {
        return false;
    }
    const bool includeFallbackPuts = !crtStartup_ && !linksCRuntimeLibrary(extraLinkLibraries_);
    std::string runtimeIdentity;
    if (!executableRuntimeIdentity(runtimeLibrary_, mainSymbol, crtStartup_, includeFallbackPuts, mainArguments_,
                                   genei_, runtimeIdentity, error))
    {
        return false;
    }
    const std::string runtimeKey = executableRuntimeKey(runtimeIdentity, optimizationLevel);
    const bool independentRuntime = executableUsesIndependentRuntime(runtimeLibrary_, genei_);
    std::unique_ptr<ScopedTemporaryDirectory> temporaryDirectory;
    std::filesystem::path runtimeObject;
    if (!provideExecutableRuntimeObject(runtimeLibrary_, mainSymbol, crtStartup_, includeFallbackPuts, mainArguments_,
                                        genei_, optimizationLevel, runtimeKey, temporaryDirectory, runtimeObject,
                                        error))
    {
        return false;
    }
    const std::filesystem::path programObject = temporaryDirectory->path() / "program.obj";
    if (!emitProgramObject(programModule, *targetMachine, programObject, error))
    {
        return false;
    }
    std::unique_ptr<LldLinker> linker;
    std::vector<std::filesystem::path> importLibraries;
    if (!discoverExecutableImports(temporaryDirectory->path(), {}, externalImports_, extraLinkLibraries_,
                                   runtimeLibrary_, independentRuntime, linkerSelection_, linker, importLibraries,
                                   error))
    {
        return false;
    }
    linker->setEntrySymbol(crtStartup_ ? "mainCRTStartup" : "__nativesharp_start");
    const std::array<std::filesystem::path, 2> objectFiles = {programObject, runtimeObject};
    const std::filesystem::path pdbPath = executablePdbPath(outputPath, debugInformation_);
    return linkAndVerifyExecutable(*linker, objectFiles, importLibraries, outputPath, subsystem_, pdbPath, info_,
                                   error);
}

namespace
{
bool validatePartitionedExecutableRequest(std::span<const std::filesystem::path> programObjects,
                                          bool programObjectsVerified, const std::filesystem::path& outputPath,
                                          std::string_view mainSymbol, std::string& error)
{
    if (programObjects.empty())
    {
        error = "partitioned executable has no program objects";
        return false;
    }
    if (outputPath.empty() || mainSymbol.empty())
    {
        error = "partitioned executable output path or entry symbol is empty";
        return false;
    }
    const std::filesystem::path parent = outputPath.parent_path();
    if (!parent.empty() && !std::filesystem::is_directory(parent))
    {
        error = "Windows executable output directory does not exist: " + parent.string();
        return false;
    }
    for (std::size_t ordinal = 0; ordinal < programObjects.size(); ++ordinal)
    {
        if (!programObjectsVerified && !verifyObject(programObjects[ordinal], "program code unit", error))
        {
            return false;
        }
    }
    return true;
}

bool prepareIncrementalExecutable(
    std::span<const std::filesystem::path> programObjects, std::string_view programLlvmText,
    std::string_view runtimeKey, std::span<const std::filesystem::path> extraLinkLibraries,
    const std::filesystem::path& runtimeLibrary, std::span<const ExternalImportModule> externalImports,
    llvm_backend::LlvmOptimizationLevel optimizationLevel, llvm_backend::DebugInformationKind debugInformation,
    WindowsExecutableSubsystem subsystem, std::string_view mainSymbol, bool removeUnreferencedSections,
    std::string_view linkerSelection, const std::filesystem::path& outputPath, bool incrementalLink,
    std::string& incrementalKey, std::filesystem::path& statePath, PeExecutableInfo& info, bool& reused,
    std::string& error)
{
    statePath = incrementalStatePath(outputPath);
    if (!incrementalLink)
    {
        return true;
    }
    std::vector<std::filesystem::path> runtimeAwareLibraries(extraLinkLibraries.begin(), extraLinkLibraries.end());
    if (!runtimeLibrary.empty())
    {
        runtimeAwareLibraries.push_back(runtimeLibrary);
    }
    incrementalKey = incrementalLinkKey(programObjects, programLlvmText, runtimeKey, runtimeAwareLibraries,
                                        externalImports, optimizationLevel, debugInformation, subsystem, mainSymbol,
                                        removeUnreferencedSections, linkerSelection, error);
    if (incrementalKey.empty())
    {
        return false;
    }
    std::filesystem::path pdbPath = outputPath;
    pdbPath.replace_extension(".pdb");
    const bool debugCompanionExists =
        debugInformation == llvm_backend::DebugInformationKind::None || std::filesystem::is_regular_file(pdbPath);
    if (!debugCompanionExists || readIncrementalState(statePath) != incrementalKey)
    {
        return true;
    }
    PeExecutableVerifier verifier;
    if (!verifier.verify(outputPath))
    {
        return true;
    }
    info = verifier.info();
    reused = true;
    return true;
}
} // namespace

bool WindowsExecutableBuilder::buildObjects(std::span<const std::filesystem::path> programObjects,
                                            std::string_view programLlvmText, const std::filesystem::path& outputPath,
                                            llvm_backend::LlvmOptimizationLevel optimizationLevel,
                                            std::string_view mainSymbol, std::string& error)
{
    info_ = {};
    reusedIncrementalLink_ = false;
    error.clear();
    if (!validatePartitionedExecutableRequest(programObjects, programObjectsVerified_, outputPath, mainSymbol, error))
    {
        return false;
    }
    if (!addressSanitizerClang_.empty() &&
        (incrementalLink_ || debugInformation_ != llvm_backend::DebugInformationKind::None ||
         subsystem_ != WindowsExecutableSubsystem::Console))
    {
        error = "AddressSanitizer currently supports console executables without PDB or incremental link";
        return false;
    }
    if (!verifyExecutableRuntimeLibrary(runtimeLibrary_, genei_, error))
    {
        return false;
    }
    const bool includeFallbackPuts = !crtStartup_ && !linksCRuntimeLibrary(extraLinkLibraries_);
    std::string runtimeIdentity;
    if (!executableRuntimeIdentity(runtimeLibrary_, mainSymbol, crtStartup_, includeFallbackPuts, mainArguments_,
                                   genei_, runtimeIdentity, error))
    {
        return false;
    }
    const std::string runtimeKey = executableRuntimeKey(runtimeIdentity, optimizationLevel);
    std::string incrementalKey;
    std::filesystem::path statePath;
    if (!prepareIncrementalExecutable(programObjects, programLlvmText, runtimeKey, extraLinkLibraries_, runtimeLibrary_,
                                      externalImports_, optimizationLevel, debugInformation_, subsystem_, mainSymbol,
                                      removeUnreferencedSections_, linkerSelection_, outputPath, incrementalLink_,
                                      incrementalKey, statePath, info_, reusedIncrementalLink_, error))
    {
        return false;
    }
    if (reusedIncrementalLink_)
    {
        return true;
    }
    const bool independentRuntime = executableUsesIndependentRuntime(runtimeLibrary_, genei_);
    std::unique_ptr<ScopedTemporaryDirectory> temporaryDirectory;
    std::filesystem::path runtimeObject;
    if (!provideExecutableRuntimeObject(runtimeLibrary_, mainSymbol, crtStartup_, includeFallbackPuts, mainArguments_,
                                        genei_, optimizationLevel, runtimeKey, temporaryDirectory, runtimeObject,
                                        error))
    {
        return false;
    }
    std::unique_ptr<LldLinker> linker;
    std::vector<std::filesystem::path> importLibraries;
    // The import closure is canonical and external imports are explicit. The retained IR-text
    // parameter is intentionally ignored by createWindowsImportLibraries, so serializing both
    // optimized modules here only adds latency and peak memory.
    if (!discoverExecutableImports(temporaryDirectory->path(), {}, externalImports_, extraLinkLibraries_,
                                   runtimeLibrary_, independentRuntime, linkerSelection_, linker, importLibraries,
                                   error))
    {
        return false;
    }
    linker->setRemoveUnreferencedSections(removeUnreferencedSections_);
    linker->setEntrySymbol(crtStartup_ ? "mainCRTStartup" : "__nativesharp_start");
    std::vector<std::filesystem::path> objectFiles(programObjects.begin(), programObjects.end());
    objectFiles.push_back(runtimeObject);
    if (!addressSanitizerClang_.empty())
    {
        runtime::WindowsRuntimeBuilder runtimeBuilder;
        auto adapter = runtimeBuilder.buildSanitizerEntryAdapter(error);
        auto targetMachine = llvm_backend::LlvmTargetMachine::createWindowsX64(optimizationLevel, error);
        const auto adapterPath = temporaryDirectory->path() / "sanitizer-entry.obj";
        if (adapter == nullptr || targetMachine == nullptr ||
            !targetMachine->emit(*adapter, adapterPath, llvm_backend::LlvmCodeGenFileType::Object, error))
        {
            return false;
        }
        objectFiles.push_back(adapterPath);
        const auto runtimeInput = independentRuntime ? runtimeLibrary_ : runtimeObject;
        const auto adaptedRuntime =
            temporaryDirectory->path() / (independentRuntime ? "sanitizer-runtime.lib" : "sanitizer-runtime.obj");
        if (!verifySanitizerRuntimeSymbols(runtimeInput, false, error) ||
            (independentRuntime && !verifySanitizerRuntimeIdentity(runtimeInput, temporaryDirectory->path(), error)) ||
            !LldLinker::adaptAddressSanitizerRuntime(runtimeInput, adaptedRuntime, error) ||
            !verifySanitizerRuntimeSymbols(adaptedRuntime, true, error))
        {
            return false;
        }
        if (independentRuntime)
        {
            if (!verifyWindowsRuntimeLibrary(adaptedRuntime, error))
            {
                return false;
            }
            importLibraries.back() = adaptedRuntime;
        }
        else
        {
            if (!verifyObject(adaptedRuntime, "AddressSanitizer runtime", error))
            {
                return false;
            }
            objectFiles[programObjects.size()] = adaptedRuntime;
        }
        auto heapAdapter = runtimeBuilder.buildSanitizerHeapAdapter(error);
        const auto heapAdapterPath = temporaryDirectory->path() / "sanitizer-heap.obj";
        if (heapAdapter == nullptr ||
            !targetMachine->emit(*heapAdapter, heapAdapterPath, llvm_backend::LlvmCodeGenFileType::Object, error) ||
            !verifyObject(heapAdapterPath, "AddressSanitizer heap adapter", error))
        {
            return false;
        }
        objectFiles.push_back(heapAdapterPath);
        if (!LldLinker::linkAddressSanitizedExecutable(addressSanitizerClang_, objectFiles, importLibraries, outputPath,
                                                       error))
        {
            return false;
        }
        PeExecutableVerifier verifier;
        if (!verifier.verify(outputPath))
        {
            error = "linked ASan PE verification failed: " + verifier.error();
            std::error_code cleanupError;
            std::filesystem::remove(outputPath, cleanupError);
            return false;
        }
        info_ = verifier.info();
        return true;
    }
    const std::filesystem::path pdbPath = executablePdbPath(outputPath, debugInformation_);
    if (!linkAndVerifyExecutable(*linker, objectFiles, importLibraries, outputPath, subsystem_, pdbPath, info_, error))
    {
        return false;
    }
    if (incrementalLink_ && !writeIncrementalState(statePath, incrementalKey, error))
    {
        return false;
    }
    return true;
}

void WindowsExecutableBuilder::setExternalImports(std::vector<ExternalImportModule> externalImports)
{
    externalImports_ = std::move(externalImports);
}

void WindowsExecutableBuilder::setExtraLinkLibraries(std::vector<std::filesystem::path> extraLibraries)
{
    extraLinkLibraries_ = std::move(extraLibraries);
}

void WindowsExecutableBuilder::setRuntimeLibrary(std::filesystem::path runtimeLibrary)
{
    runtimeLibrary_ = std::move(runtimeLibrary);
}

void WindowsExecutableBuilder::setLinkerSelection(std::string selection)
{
    linkerSelection_ = std::move(selection);
}

void WindowsExecutableBuilder::setMainArguments(bool enabled) noexcept
{
    mainArguments_ = enabled;
}

void WindowsExecutableBuilder::setAddressSanitizerClang(std::filesystem::path clang)
{
    addressSanitizerClang_ = std::move(clang);
}

void WindowsExecutableBuilder::setDebugInformation(llvm_backend::DebugInformationKind debugInformation) noexcept
{
    debugInformation_ = debugInformation;
}

void WindowsExecutableBuilder::setIncrementalLink(bool enabled) noexcept
{
    incrementalLink_ = enabled;
}

void WindowsExecutableBuilder::setCrtStartup(bool crtStartup) noexcept
{
    crtStartup_ = crtStartup;
}

void WindowsExecutableBuilder::setGenei(bool enabled) noexcept
{
    genei_ = enabled;
}

void WindowsExecutableBuilder::setRemoveUnreferencedSections(bool remove) noexcept
{
    removeUnreferencedSections_ = remove;
}

void WindowsExecutableBuilder::setProgramObjectsVerified(bool verified) noexcept
{
    programObjectsVerified_ = verified;
}

bool WindowsExecutableBuilder::reusedIncrementalLink() const noexcept
{
    return reusedIncrementalLink_;
}

void WindowsExecutableBuilder::setSubsystem(WindowsExecutableSubsystem subsystem) noexcept
{
    subsystem_ = subsystem;
}

const PeExecutableInfo& WindowsExecutableBuilder::info() const noexcept
{
    return info_;
}
} // namespace nativesharp::linker
