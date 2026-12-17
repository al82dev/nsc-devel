#include "CompilerInvocation.h"
#include "Internal/InvocationCapabilities.h"
#include "Internal/ProjectCommandSupport.h"

#include "nativesharp/Compilation/Project.h"
#include "nativesharp/Driver/CompilerConsole.h"
#include "nativesharp/LLVM/CompilationArtifactCache.h"
#include "nativesharp/Linker/LldLinker.h"

#include <cstdlib>
#include <ostream>
#include <algorithm>
#include <cctype>
#include <filesystem>
#include <string>

namespace nativesharp::driver
{
namespace
{
bool isProjectBuildAction(std::span<const std::string_view> arguments) noexcept
{
    return arguments.size() >= 2U &&
           (arguments[0] == "--emit-project-oop-obj" || arguments[0] == "--emit-project-oop-exe" ||
            arguments[0] == "--emit-project-oop-lib" || arguments[0] == "--emit-project-oop-dll");
}

bool isProjectSettingsAction(std::span<const std::string_view> arguments)
{
    return arguments.size() >= 2U && std::filesystem::path(std::string(arguments[1])).extension() == ".nsproj";
}

void applyProjectOptimization(const compilation::ProjectBuildSettings& settings, CompilerInvocation& invocation)
{
    if (invocation.optimizationLevelSeen || invocation.compilationProfileSeen ||
        !settings.optimizationLevel.has_value())
    {
        return;
    }
    switch (*settings.optimizationLevel)
    {
    case 0U:
        invocation.optimizationLevel = llvm_backend::LlvmOptimizationLevel::O0;
        break;
    case 1U:
        invocation.optimizationLevel = llvm_backend::LlvmOptimizationLevel::O1;
        break;
    case 2U:
        invocation.optimizationLevel = llvm_backend::LlvmOptimizationLevel::O2;
        break;
    case 3U:
        invocation.optimizationLevel = llvm_backend::LlvmOptimizationLevel::O3;
        break;
    default:
        break;
    }
    invocation.optimizationLevelSeen = true;
}

void applyEnvironmentLibraryRoot(CompilerInvocation& invocation)
{
    if (invocation.libraryReferenceRootSeen || invocation.projectLoadOptions.libraryReferenceRoot.has_value())
    {
        return;
    }
#if defined(_WIN32)
    char* environmentRoot = nullptr;
    std::size_t environmentRootLength = 0;
    if (_dupenv_s(&environmentRoot, &environmentRootLength, "NS_LIB_ROOT") == 0 && environmentRoot != nullptr &&
        *environmentRoot != '\0')
    {
        const std::filesystem::path root{environmentRoot};
        if (root.is_absolute())
        {
            invocation.projectLoadOptions.libraryReferenceFallbackRoot = root.lexically_normal();
        }
    }
    std::free(environmentRoot);
#else
    const char* environmentRoot = std::getenv("NS_LIB_ROOT");
    if (environmentRoot != nullptr && *environmentRoot != '\0')
    {
        const std::filesystem::path root{environmentRoot};
        if (root.is_absolute())
        {
            invocation.projectLoadOptions.libraryReferenceFallbackRoot = root.lexically_normal();
        }
    }
#endif
}

void applyProjectSettings(const compilation::ProjectBuildSettings& settings, CompilerInvocation& invocation)
{
    applyProjectOptimization(settings, invocation);
    if (!invocation.cpuLevelSeen && settings.cpuLevel.has_value())
    {
        invocation.cpuLevel = settings.cpuLevel;
    }
    if (!invocation.jobCountSeen && settings.compilerJobs.has_value())
    {
        invocation.requestedJobs = settings.compilerJobs;
    }
    if (!invocation.libraryReferenceRootSeen && settings.libraryReferenceRoot.has_value())
    {
        invocation.projectLoadOptions.libraryReferenceRoot = settings.libraryReferenceRoot->lexically_normal();
    }
    else
    {
        applyEnvironmentLibraryRoot(invocation);
    }
    if (!invocation.genericInstantiationDepthSeen && settings.genericInstantiationDepth.has_value())
    {
        invocation.projectLoadOptions.genericInstantiationDepth = settings.genericInstantiationDepth;
    }
    if (!invocation.genericInstantiationCountSeen && settings.genericInstantiationCount.has_value())
    {
        invocation.projectLoadOptions.genericInstantiationCount = settings.genericInstantiationCount;
    }
}

ExitCode applyConfiguredOutput(const compilation::ProjectBuildSettings& settings, CompilerInvocation& invocation,
                               std::ostream& error)
{
    if (!isProjectBuildAction(invocation.arguments) || invocation.arguments.size() != 2U ||
        !settings.outputPath.has_value())
    {
        return ExitCode::Success;
    }
    std::error_code directoryError;
    const std::filesystem::path parent = settings.outputPath->parent_path();
    if (!parent.empty())
    {
        std::filesystem::create_directories(parent, directoryError);
    }
    if (directoryError)
    {
        error << "nsc: error: cannot create project OutputPath directory '" << parent.string()
              << "': " << directoryError.message() << '\n';
        return ExitCode::CompilationError;
    }
    invocation.projectConfiguredOutput = settings.outputPath->string();
    invocation.arguments.push_back("-o");
    invocation.arguments.push_back(invocation.projectConfiguredOutput);
    return ExitCode::Success;
}

ExitCode loadProjectDefaults(compilation::ProjectLoader& projectLoader, CompilerInvocation& invocation,
                             std::ostream& error)
{
    if (!isProjectSettingsAction(invocation.arguments))
    {
        return ExitCode::Success;
    }
    std::string settingsError;
    const auto projectArgument = invocation.arguments[1];
    const auto settings = projectLoader.loadBuildSettings(
        std::filesystem::path(std::u8string(projectArgument.begin(), projectArgument.end())), settingsError);
    if (!settings.has_value())
    {
        error << "nsc: error: " << settingsError << '\n';
        return ExitCode::CompilationError;
    }
    applyProjectSettings(*settings, invocation);
    return applyConfiguredOutput(*settings, invocation, error);
}

void applyProfileDefaults(CompilerInvocation& invocation)
{
    const CompilationProfileSettings settings = resolveCompilationProfile(
        invocation.compilationProfile,
        invocation.optimizationLevelSeen
            ? std::optional<llvm_backend::LlvmOptimizationLevel>{invocation.optimizationLevel}
            : std::nullopt,
        invocation.debugInformationSeen ? std::optional<llvm_backend::DebugInformationKind>{invocation.debugInformation}
                                        : std::nullopt);
    invocation.optimizationLevel = settings.optimizationLevel;
    invocation.debugInformation = settings.debugInformation;
    if (!invocation.fmaContractPolicySeen && invocation.floatingPointMode == llvm_backend::FloatingPointMode::Fast)
    {
        invocation.fmaContractPolicy = llvm_backend::FmaContractPolicy::Fast;
    }
    if (!invocation.floatingPointRoundingModeSeen &&
        (invocation.floatingPointMode == llvm_backend::FloatingPointMode::Deterministic ||
         invocation.floatingPointMode == llvm_backend::FloatingPointMode::Strict))
    {
        invocation.floatingPointRoundingMode = llvm_backend::FloatingPointRoundingMode::NearestEven;
    }
}

InvocationCapabilities classifyInvocation(std::span<const std::string_view> arguments) noexcept
{
    const bool projectOutput = arguments.size() == 4U && arguments[2] == "-o";
    const bool executable =
        (arguments.size() == 3U && arguments[1] == "-o" && !arguments[0].empty() && arguments[0].front() != '-') ||
        (projectOutput && (arguments[0] == "--emit-exe" || arguments[0] == "--emit-project-oop-exe"));
    const bool debug =
        projectOutput && (arguments[0] == "--emit-project-oop-obj" || arguments[0] == "--emit-project-oop-exe" ||
                          arguments[0] == "--emit-project-oop-lib" || arguments[0] == "--emit-project-oop-dll");
    const bool artifactCache =
        projectOutput && (arguments[0] == "--emit-project-oop-exe" || arguments[0] == "--emit-project-oop-lib" ||
                          arguments[0] == "--emit-project-oop-dll");
    return {executable, debug, artifactCache};
}

ExitCode validateActionOptions(const CompilerInvocation& invocation, const InvocationCapabilities capabilities,
                               std::ostream& error)
{
    if (invocation.subsystemSeen && !capabilities.executable)
    {
        error << "nsc: error: /subsystem is only valid when emitting an executable\n";
        return ExitCode::CommandLineError;
    }
    if (invocation.debugInformationSeen && !capabilities.debug)
    {
        error << "nsc: error: debug information is currently supported when emitting "
                 "a project OOP object, executable, static library, or DLL\n";
        return ExitCode::CommandLineError;
    }
    if (!invocation.debugPrefixMaps.empty() && !capabilities.debug)
    {
        error << "nsc: error: debug prefix maps are currently supported when emitting "
                 "a project OOP object, executable, static library, or DLL\n";
        return ExitCode::CommandLineError;
    }
    if (invocation.compilationProfileSeen && !capabilities.debug)
    {
        error << "nsc: error: compilation profiles are supported when emitting a project "
                 "OOP object, executable, static library, or DLL\n";
        return ExitCode::CommandLineError;
    }
    const bool explicitCache =
        invocation.artifactCacheSeen || invocation.artifactCacheDisabled || invocation.artifactCacheMaximumSeen;
    if (explicitCache && !capabilities.artifactCache)
    {
        error << "nsc: error: artifact-cache options are supported when emitting a project "
                 "OOP executable, static library, or DLL\n";
        return ExitCode::CommandLineError;
    }
    return ExitCode::Success;
}

ExitCode applyDefaultArtifactCache(CompilerInvocation& invocation, bool artifactCacheCapable, std::ostream& error)
{
    if (!artifactCacheCapable || invocation.artifactCacheSeen || invocation.artifactCacheDisabled)
    {
        return ExitCode::Success;
    }
    std::error_code pathError;
    const auto projectArgument = invocation.arguments[1];
    const std::filesystem::path projectFile = std::filesystem::absolute(
        std::filesystem::path(std::u8string(projectArgument.begin(), projectArgument.end())), pathError);
    if (pathError)
    {
        error << "nsc: error: cannot resolve project path for artifact cache: " << pathError.message() << '\n';
        return ExitCode::CommandLineError;
    }
    invocation.artifactCacheRoot = llvm_backend::defaultProjectArtifactCacheRoot(projectFile);
    invocation.defaultArtifactCache = true;
    if (!invocation.artifactCacheMaximumSeen)
    {
        invocation.artifactCacheMaximumBytes = 2ULL * 1024ULL * 1024ULL * 1024ULL;
    }
    return ExitCode::Success;
}
} // namespace

ExitCode parseCompilerInvocation(std::span<const std::string_view> arguments, compilation::ProjectLoader& projectLoader,
                                 CompilerInvocation& invocation, std::ostream& error)
{
    const ExitCode optionsResult = parseCompilerOptions(arguments, invocation, error);
    if (optionsResult != ExitCode::Success)
    {
        return optionsResult;
    }
    if (invocation.artifactCacheDisabled && invocation.artifactCacheMaximumSeen)
    {
        error << "nsc: error: "
              << compilerText("conflicting artifact-cache policy\n",
                              "la política de caché de artefactos tiene opciones incompatibles\n");
        return ExitCode::CommandLineError;
    }
    if (invocation.cppHeaderCacheDisabled && !invocation.cppHeaderCacheDirs.empty())
    {
        error << "nsc: error: --no-cpp-header-cache cannot be combined with --cpp-header-cache\n";
        return ExitCode::CommandLineError;
    }
#if 0  // INSTRUMENTATION CODE: preserve automatic opening before project settings load.
    if (isProjectSettingsAction(invocation.arguments) && !invocation.genericsTraceSeen)
    {
        const ExitCode traceResult = openCompilerGenericsTrace({}, {}, true, error);
        if (traceResult != ExitCode::Success) return traceResult;
    }
#endif // INSTRUMENTATION CODE
    const ExitCode defaultsResult = loadProjectDefaults(projectLoader, invocation, error);
    if (defaultsResult != ExitCode::Success)
    {
        return defaultsResult;
    }
    applyProfileDefaults(invocation);
    const std::filesystem::path compiler = compilerExecutablePath();
    if (!compiler.empty())
    {
        invocation.projectLoadOptions.standardPackageRoot = compiler.parent_path().parent_path() / "packages";
        invocation.projectLoadOptions.standardPackageOptimization =
            std::string(llvm_backend::llvmOptimizationLevelName(invocation.optimizationLevel));
#if defined(NSC_ENABLE_CPP_INTEROP)
        // EN: AB0 I3 (T140). Without --cpp-clang-root the root is the installation of nsc itself (the parent of
        //     bin), when it carries Clang's resource headers (installed by CMake, T138): Clang is linked into nsc,
        //     and those headers are all the interop needs from a Clang root. An installation without them keeps
        //     today's behavior (no root, so the C/C++ interop asks for --cpp-clang-root).
        // ES: AB0 I3 (T140). Sin --cpp-clang-root la raiz es la propia instalacion de nsc, si trae las cabeceras.
        if (!invocation.cppClangRoot.has_value())
        {
            const std::filesystem::path installation = compiler.parent_path().parent_path();
            std::error_code installationError;
            if (std::filesystem::is_directory(installation / "lib" / "clang" / "23" / "include", installationError) &&
                !installationError)
            {
                invocation.cppClangRoot = installation.lexically_normal();
            }
        }
#endif
    }
    // ThinLTO runs its summaries, imports and backends at -O1 to -O3 (optimization part 2, item 44).
    // At -O0 it would only add cost, so the build stays partitioned; say so instead of letting the
    // option promise cross-partition optimization. The level is known only after every option.
    // ThinLTO ejecuta resumenes, imports y backends de -O1 a -O3 (parte 2, punto 44). En -O0 solo
    // agregaria costo, asi que el build sigue particionado; se dice en lugar de dejar que la opcion
    // prometa optimizacion entre particiones. El nivel solo se conoce despues de todas las opciones.
    if (invocation.linkTimeOptimization == llvm_backend::LinkTimeOptimizationMode::Thin &&
        invocation.optimizationLevel == llvm_backend::LlvmOptimizationLevel::O0)
    {
        error << "nsc: warning: "
              << compilerText(
                     "-flto=thin at -O0 builds the ordinary partitioned code; ThinLTO runs at -O1 to -O3\n",
                     "-flto=thin en -O0 compila el código particionado normal; ThinLTO se ejecuta de -O1 a -O3\n");
    }
    return ExitCode::Success;
}

ExitCode validateCompilerInvocation(CompilerInvocation& invocation, std::ostream& error)
{
    const bool sanitizerPaths =
        !invocation.addressSanitizerClang.empty() || !invocation.addressSanitizerRuntime.empty();
    if (sanitizerPaths && !invocation.addressSanitizer)
    {
        error << "nsc: error: ASan dependency paths require --sanitize-address\n";
        return ExitCode::CommandLineError;
    }
    if (invocation.addressSanitizer)
    {
        const auto& args = invocation.arguments;
        if (args.size() != 4U || args[0] != "--emit-project-oop-exe" || args[2] != "-o" ||
            invocation.linkTimeOptimizationSeen || invocation.incrementalLink ||
            invocation.debugInformation != llvm_backend::DebugInformationKind::None ||
            invocation.subsystem != linker::WindowsExecutableSubsystem::Console || invocation.artifactCacheSeen ||
            invocation.artifactCacheMaximumSeen)
        {
            error << "nsc: error: --sanitize-address requires a project OOP console executable without LTO, PDB, "
                     "incremental link or artifact cache\n";
            return ExitCode::CommandLineError;
        }
        if (!std::filesystem::is_regular_file(invocation.addressSanitizerClang) ||
            !std::filesystem::is_regular_file(invocation.addressSanitizerRuntime) ||
            invocation.addressSanitizerRuntime.filename() != "clang_rt.asan_dynamic-x86_64.dll")
        {
            error << "nsc: error: --sanitize-address requires --asan-clang=<clang.exe> and "
                     "--asan-runtime=<clang_rt.asan_dynamic-x86_64.dll>\n";
            return ExitCode::CommandLineError;
        }
        std::string sanitizerError;
        if (!linker::LldLinker::validateAddressSanitizerRuntime(invocation.addressSanitizerClang,
                                                                invocation.addressSanitizerRuntime, sanitizerError))
        {
            error << "nsc: error: " << sanitizerError << '\n';
            return ExitCode::CommandLineError;
        }
        invocation.artifactCacheDisabled = true;
    }
    const bool isBuildCppCache = !invocation.arguments.empty() && invocation.arguments[0] == "--build-cpp-cache";
    if (invocation.buildCppCacheOutDir.has_value() && !isBuildCppCache)
    {
        error << "nsc: error: --out-cache is only valid with --build-cpp-cache\n";
        return ExitCode::CommandLineError;
    }
    if (isBuildCppCache)
    {
        if (invocation.arguments.size() != 2U)
        {
            error << "nsc: error: --build-cpp-cache requires <file.nsproj|manifest> and --out-cache=<dir>\n";
            return ExitCode::CommandLineError;
        }
        if (!invocation.buildCppCacheOutDir.has_value())
        {
            error << "nsc: error: --build-cpp-cache requires --out-cache=<dir>\n";
            return ExitCode::CommandLineError;
        }
        if (!invocation.cppClangRoot.has_value())
        {
            error << "nsc: error: --build-cpp-cache requires --cpp-clang-root=<absolute-directory>\n";
            return ExitCode::CommandLineError;
        }
    }
    const InvocationCapabilities capabilities = classifyInvocation(invocation.arguments);
    const ExitCode validation = validateActionOptions(invocation, capabilities, error);
    if (validation != ExitCode::Success)
    {
        return validation;
    }
    return applyDefaultArtifactCache(invocation, capabilities.artifactCache, error);
}

ExitCode validateCompilerLinkOptions(const CompilerInvocation& invocation, std::ostream& error)
{
    const std::span<const std::string_view> arguments(invocation.arguments);
    const bool linkTimeOptimizationCapableInvocation =
        arguments.size() == 4U && arguments[2] == "-o" &&
        (arguments[0] == "--emit-project-oop-exe" || arguments[0] == "--emit-project-oop-lib" ||
         arguments[0] == "--emit-project-oop-dll");
    const bool incrementalLinkCapableInvocation =
        arguments.size() == 4U && arguments[2] == "-o" && arguments[0] == "--emit-project-oop-exe";
    if (invocation.linkTimeOptimizationSeen && !linkTimeOptimizationCapableInvocation)
    {
        error << "nsc: error: -flto is supported when emitting a project OOP executable, "
                 "static library, or DLL\n";
        return ExitCode::CommandLineError;
    }
    if (invocation.incrementalLink && !incrementalLinkCapableInvocation)
    {
        error << "nsc: error: --incremental-link is supported when emitting a project "
                 "OOP executable\n";
        return ExitCode::CommandLineError;
    }
    // EN: Freeze DEC-13: only a linked executable or DLL imports from DLLs at load time.
    // ES: Congelamiento DEC-13: solo un ejecutable o DLL enlazado importa de DLL al cargar.
    const bool fileExecutableInvocation =
        arguments.size() == 3U && arguments[1] == "-o" && !arguments[0].empty() && arguments[0].front() != '-';
    const bool systemImportCapableInvocation =
        fileExecutableInvocation || (arguments.size() == 4U && arguments[2] == "-o" &&
                                     (arguments[0] == "--emit-project-oop-exe" ||
                                      arguments[0] == "--emit-project-oop-dll" || arguments[0] == "--emit-exe"));
    if (invocation.validateSystemImports && !systemImportCapableInvocation)
    {
        error << "nsc: error: --validate-system-imports is supported when emitting an executable "
                 "or a project OOP DLL\n";
        return ExitCode::CommandLineError;
    }
    // EN: T15: only a project executable has an entry that the C runtime startup can call.
    // ES: T15: solo un ejecutable de proyecto tiene una entrada que el arranque del runtime de C puede llamar.
    if (invocation.crtStartup &&
        !(arguments.size() == 4U && arguments[2] == "-o" && arguments[0] == "--emit-project-oop-exe"))
    {
        error << "nsc: error: --crt-startup is supported when emitting a project OOP executable\n";
        return ExitCode::CommandLineError;
    }
    // EN: T15: the C runtime is linked with lld-link; NSLink does not accept the MSVC C runtime.
    // ES: T15: el runtime de C se enlaza con lld-link; NSLink no acepta el runtime de C de MSVC.
    // EN: `_dupenv_s`, as applyEnvironmentLibraryRoot reads the environment. / ES: `_dupenv_s`, como lee el
    //     entorno applyEnvironmentLibraryRoot.
    if (invocation.crtStartup)
    {
#if defined(_WIN32)
        char* configured = nullptr;
        std::size_t configuredLength = 0;
        const bool present = _dupenv_s(&configured, &configuredLength, "NSC_LINKER") == 0 && configured != nullptr &&
                             *configured != '\0';
        const std::string linker = present ? std::string(configured) : std::string();
        std::free(configured);
#else
        const char* configured = std::getenv("NSC_LINKER");
        const bool present = configured != nullptr && *configured != '\0';
        const std::string linker = present ? std::string(configured) : std::string();
#endif
        if (present)
        {
            std::string name = std::filesystem::path(linker).filename().string();
            std::transform(name.begin(), name.end(), name.begin(),
                           [](unsigned char c)
                           {
                               return static_cast<char>(std::tolower(c));
                           });
            // AB0 I2 (T128): a linker that declares `crt-startup` (`--nsc-capabilities`) links it too.
            if (name != "lld-link" && name != "lld-link.exe" &&
                !nativesharp::linker::LldLinker::configuredLinkerDeclares("crt-startup"))
            {
                error << "nsc: error: --crt-startup links with lld-link, but NSC_LINKER selects '" << linker
                      << "', which does not declare the 'crt-startup' capability\n";
                return ExitCode::CommandLineError;
            }
        }
    }
    return ExitCode::Success;
}
} // namespace nativesharp::driver
