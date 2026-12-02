// EN: Linux box. Products of the default target: static ELF executables linked by LLD inside nsc, and static
//     libraries as GNU archives of ELF objects. The common driver prepares the project and its objects
//     (DriverArtifactGeneration.cpp); this file links and publishes them.
// ES: Caja Linux. Productos del destino por defecto: ejecutables ELF estaticos enlazados por LLD dentro de nsc, y
//     bibliotecas estaticas como archivos GNU de objetos ELF. El driver comun prepara el proyecto y sus objetos
//     (DriverArtifactGeneration.cpp); este archivo los enlaza y los publica.
#include "../../../Driver/Internal/DriverInternal.h"
#include "../../../Driver/Internal/ProductGeneration.h"
#include "../../../Driver/Internal/ProjectCommandSupport.h"
#include "../../../Driver/ThinLtoLibraryLinking.h"

#include "nativesharp/Platform/Linux/Linker/LinuxExecutableBuilder.h"
#include "nativesharp/Platform/Linux/Linker/LinuxLibraryBuilder.h"
#include "nativesharp/Platform/Linux/Linker/LinuxSharedLibraryBuilder.h"
#include "nativesharp/Compilation/ProjectLoader.h"

#include <algorithm>

namespace nativesharp::driver
{
namespace
{
// EN: True when the project file asks for a static executable (OutputType StaticExecutable). The project is loaded
//     with the options of the invocation (library reference root), as it is for compiling, so a project with
//     library references is read too. A project that cannot be loaded here reports its error later, when it is
//     compiled.
// ES: Verdadero cuando el proyecto pide un ejecutable estatico (OutputType StaticExecutable). Un proyecto que no
//     se puede cargar aqui reporta su error despues, al compilarse.
// EN: The C names of the `export extern C` functions of the root project: the only symbols a shared library
//     exports.
// ES: Los nombres C de las funciones `export extern C` del proyecto raiz: los unicos simbolos que exporta una
//     biblioteca compartida.
std::vector<std::string> collectSharedLibraryExports(const frontend::ProjectCompilation &compilation)
{
    std::vector<std::string> symbols;
    const auto types = compilation.nameLookup()->namedTypes();
    const std::size_t rootProjectOrdinal = compilation.projectGraph()->projects().size() - 1;
    for (const frontend::ProjectOopMirFunction &function : compilation.oopMirModel()->functions())
    {
        if (function.cAbiName.empty())
        {
            continue;
        }
        if (function.isImportedC)
        {
            continue;
        }
        if (function.isImportedNative)
        {
            continue;
        }
        if (function.declaringTypeOrdinal >= types.size())
        {
            continue;
        }
        if (types[function.declaringTypeOrdinal].projectOrdinal != rootProjectOrdinal)
        {
            continue;
        }
        symbols.push_back(function.cAbiName);
    }
    std::sort(symbols.begin(), symbols.end());
    symbols.erase(std::unique(symbols.begin(), symbols.end()), symbols.end());
    return symbols;
}

// EN: The shared libraries that referenced packages need at run time are copied beside the executable, which finds
//     them through its $ORIGIN run path (the Windows compiler copies their DLLs beside the program the same way).
// ES: Las bibliotecas compartidas que los paquetes referenciados necesitan al ejecutar se copian junto al ejecutable,
//     que las encuentra por su ruta de ejecucion $ORIGIN (el compilador de Windows copia sus DLL igual).
bool copyRuntimeLibrariesBesideExecutable(const std::filesystem::path &executable,
                                          const std::vector<std::filesystem::path> &runtimeLibraries,
                                          std::string &error)
{
    const std::filesystem::path folder = std::filesystem::absolute(executable).parent_path();
    for (const std::filesystem::path &runtime : runtimeLibraries)
    {
        const std::filesystem::path target = folder / runtime.filename();
        std::error_code failure;
        if (std::filesystem::equivalent(runtime, target, failure))
        {
            continue;
        }
        failure.clear();
        std::filesystem::copy_file(runtime, target, std::filesystem::copy_options::overwrite_existing, failure);
        if (failure)
        {
            error = "cannot copy '" + pathToUtf8(runtime) + "' beside the executable: " + failure.message();
            return false;
        }
        // lib<name>.so.M.m.p is loaded by its soname lib<name>.so.M, which names the copy too.
        const std::string name = runtime.filename().string();
        const std::size_t so = name.find(".so.");
        if (so == std::string::npos)
        {
            continue;
        }
        const std::size_t majorEnd = name.find('.', so + 4);
        if (majorEnd == std::string::npos)
        {
            continue;
        }
        std::filesystem::copy_file(runtime, folder / name.substr(0, majorEnd),
                                   std::filesystem::copy_options::overwrite_existing, failure);
        if (failure)
        {
            error = "cannot copy '" + pathToUtf8(runtime) + "' under its soname: " + failure.message();
            return false;
        }
    }
    return true;
}

bool projectAsksForStaticExecutable(std::string_view inputPath)
{
    std::string loadError;
    const std::optional<compilation::Project> project =
        activeProjectLoader().load(pathFromUtf8(inputPath), activeProjectLoadOptions(), loadError);
    if (!project.has_value())
    {
        return false;
    }
    return project->staticExecutable();
}

// EN: The program objects, the precompiled libraries and the runtime module are linked into an ELF executable (a
//     PIE, or static with -static). Its report carries the artifact cache and ThinLTO counters, as the other
//     products do.
// ES: Los objetos del programa, las bibliotecas precompiladas y el modulo del runtime se enlazan en un ejecutable
//     ELF (un PIE, o estatico con -static). Su reporte lleva los contadores de la cache de artefactos y de ThinLTO,
//     como los otros productos.
bool publishLinuxExecutableArtifact(std::string_view outputPath, linker::LinuxLinkMode linkMode,
                                    const frontend::ProjectOopMirFunction &entryFunction,
                                    const llvm_backend::ProjectOopObjectBundle &objectBundle,
                                    llvm_backend::LlvmOptimizationLevel optimizationLevel,
                                    llvm_backend::DebugInformationKind debugInformation,
                                    llvm_backend::LinkTimeOptimizationMode linkTimeOptimization,
                                    bool incrementalLink,
                                    const std::vector<std::filesystem::path> &linkLibraries,
                                    std::ostream &output, std::ostream &error)
{
    std::string buildError;
    const std::filesystem::path destination = pathFromUtf8(outputPath);
    ArtifactPublisher artifactPublisher;
    ExecutablePublication publication;
    if (!artifactPublisher.prepareExecutable(destination, incrementalLink, publication, buildError))
    {
        error << "nsc: error: executable output preflight failed: " << buildError << '\n';
        return false;
    }
    // EN: An incremental link starts from the published executable and its state, so the builder can keep them.
    // ES: Un enlace incremental parte del ejecutable publicado y de su estado, para que el builder pueda conservarlos.
    if (incrementalLink)
    {
        if (!ArtifactPublisher::seedExecutable(publication, buildError))
        {
            error << "nsc: error: incremental-link staging failed: " << buildError << '\n';
            return false;
        }
    }
    linker::LinuxExecutableBuilder builder;
    builder.setMainArguments(!entryFunction.parameterTypeKeys.empty());
    builder.setLinkMode(linkMode);
    builder.setRuntimeLibraryDirectory(std::filesystem::absolute(destination).parent_path());
    builder.setLinkLibraries(linkLibraries);
    builder.setIncrementalLink(incrementalLink);
    if (!measureDriverPhase("executable-build",
                            [&]
                            {
                                return builder.buildObjects(objectBundle.objectFiles(), publication.stage,
                                                            optimizationLevel, entryFunction.mangledName,
                                                            buildError);
                            }))
    {
        error << "nsc: error: OOP linux-x64 executable generation failed: " << buildError << '\n';
        return false;
    }
    if (incrementalLink)
    {
        if (!artifactPublisher.addExecutableState(publication, buildError))
        {
            error << "nsc: error: incremental-state output preflight failed: " << buildError << '\n';
            return false;
        }
    }
    if (!artifactPublisher.commit(buildError))
    {
        error << "nsc: error: executable publication failed: " << buildError << '\n';
        return false;
    }
    const char *incrementalLinkResult = "disabled";
    if (incrementalLink)
    {
        incrementalLinkResult = "miss";
        if (builder.reusedIncrementalLink())
        {
            incrementalLinkResult = "hit";
        }
    }
    output << "project OOP executable emission: ok\n"
           << "format: "
           << (linkMode == linker::LinuxLinkMode::Static ? "static ELF executable"
                                                         : "ELF position-independent executable")
           << " (linux-x64)\n"
           << "entry: " << entryFunction.mangledName << '\n'
           << "optimization: " << llvm_backend::llvmOptimizationLevelName(optimizationLevel) << '\n'
           << "debug-information: " << llvm_backend::debugInformationKindName(debugInformation) << '\n'
           << "link-time-optimization: " << llvm_backend::linkTimeOptimizationModeName(linkTimeOptimization) << '\n'
           << "code-units: " << objectBundle.codeUnitCount() << '\n'
           << "artifact-cache-hits: " << objectBundle.cacheHitCount() << '\n'
           << "artifact-cache-misses: " << objectBundle.cacheMissCount() << '\n'
           << "thinlto-summaries: " << objectBundle.thinLtoSummaryCount() << '\n'
           << "thinlto-index: "
           << (objectBundle.thinLtoIndexDigest().empty() ? "none" : objectBundle.thinLtoIndexDigest()) << '\n'
           << "thinlto-imports: " << objectBundle.thinLtoImportCount() << '\n'
           << "thinlto-cached-backends: " << objectBundle.thinLtoCachedBackendCount() << '\n'
           << "incremental-link: " << incrementalLinkResult << '\n'
           << "link-libraries: " << linkLibraries.size() << '\n';
    if (!builder.linkerMessages().empty())
    {
        error << builder.linkerMessages();
    }
    if (activeExecutionScope != nullptr)
    {
        if (activeExecutionScope->reportTiming)
        {
            appendCodeUnitTelemetry(output, objectBundle);
        }
    }
    return true;
}

// EN: A GNU archive of the ELF program objects, its C header, its metadata and, with ThinLTO, its sidecar. The
//     runtime stays out of the archive; the executable that links the library adds it once.
// ES: Un archivo GNU de los objetos ELF del programa, su encabezado C, su metadata y, con ThinLTO, su sidecar.
//     El runtime queda fuera del archivo; el ejecutable que enlaza la biblioteca lo agrega una vez.
bool publishLinuxStaticLibraryArtifact(std::string_view outputPath, const frontend::ProjectCompilation &compilation,
                                       const llvm_backend::ProjectOopObjectBundle &objectBundle,
                                       linker::LinuxLibraryBuilder &builder, StaticLibraryPublication &publication,
                                       std::ostream &error)
{
    std::string buildError;
    ArtifactPublisher artifactPublisher;
    if (!artifactPublisher.prepareStaticLibrary(pathFromUtf8(outputPath), publication, buildError))
    {
        error << "nsc: error: static-library output preflight failed: " << buildError << '\n';
        return false;
    }
    if (!measureDriverPhase("static-library-build",
                            [&]
                            {
                                return builder.buildStaticObjects(objectBundle.objectFiles(), publication.stage,
                                                                  buildError);
                            }))
    {
        error << "nsc: error: NativeSharp static-library generation failed: " << buildError << '\n';
        return false;
    }
    interop::CHeaderGenerator headerGenerator;
    std::string headerError;
    if (!measureDriverPhase("host-header", [&]
                            { return headerGenerator.writeHeader(compilation, publication.headerStage, headerError); }))
    {
        error << "nsc: error: Stage 48.1 static-library C header generation failed: " << headerError << '\n';
        return false;
    }
    std::string metadataError;
    if (!measureDriverPhase(
            "library-metadata",
            [&] { return writeVerifiedLibraryMetadata(compilation, publication.metadataStage, metadataError); }))
    {
        error << "nsc: error: Stage 48.2 static-library metadata generation failed: " << metadataError << '\n';
        return false;
    }
    publishPrecompiledSnapshot(compilation, publication.metadataStage);
    if (!objectBundle.thinLtoUnitBitcode().empty())
    {
        if (!ThinLtoLibraryLinking::writeSidecar(objectBundle, compilation, publication.stage,
                                                 publication.metadataStage, publication.thinLtoSidecarStage,
                                                 buildError))
        {
            error << "nsc: error: static-library ThinLTO sidecar generation failed: " << buildError << '\n';
            return false;
        }
        if (!artifactPublisher.addStaticLibraryThinLtoSidecar(publication, buildError))
        {
            error << "nsc: error: static-library ThinLTO sidecar generation failed: " << buildError << '\n';
            return false;
        }
        publication.thinLtoSidecarStaged = true;
    }
    if (!stageCppStaticDependencies(compilation, publication, artifactPublisher, buildError))
    {
        error << "nsc: error: C/C++ static dependency staging failed: " << buildError << '\n';
        return false;
    }
    if (!artifactPublisher.commit(buildError))
    {
        error << "nsc: error: static-library publication failed: " << buildError << '\n';
        return false;
    }
    if (!publication.thinLtoSidecarStaged)
    {
        std::error_code staleError;
        std::filesystem::remove(publication.thinLtoSidecarDestination, staleError);
        if (staleError)
        {
            error << "nsc: warning: stale ThinLTO sidecar '" << publication.thinLtoSidecarDestination.string()
                  << "' could not be removed: " << staleError.message() << '\n';
        }
    }
    return true;
}

void printLinuxStaticLibraryGenerationResult(const llvm_backend::ProjectOopObjectBundle &objectBundle,
                                             const linker::LinuxLibraryBuilder &builder,
                                             const StaticLibraryPublication &publication,
                                             llvm_backend::LlvmOptimizationLevel optimizationLevel,
                                             llvm_backend::DebugInformationKind debugInformation,
                                             llvm_backend::LinkTimeOptimizationMode linkTimeOptimization,
                                             std::size_t referencedLibraryCount, std::ostream &output)
{
    output << "project OOP static library emission: ok\n"
           << "format: GNU archive\n"
           << "machine-members: x86-64 ELF\n"
           << "optimization: " << llvm_backend::llvmOptimizationLevelName(optimizationLevel) << '\n'
           << "debug-information: " << llvm_backend::debugInformationKindName(debugInformation) << '\n'
           << "link-time-optimization: " << llvm_backend::linkTimeOptimizationModeName(linkTimeOptimization) << '\n'
           << "code-units: " << objectBundle.codeUnitCount() << '\n'
           << "artifact-cache-hits: " << objectBundle.cacheHitCount() << '\n'
           << "artifact-cache-misses: " << objectBundle.cacheMissCount() << '\n'
           << "thinlto-summaries: " << objectBundle.thinLtoSummaryCount() << '\n'
           << "thinlto-index: "
           << (objectBundle.thinLtoIndexDigest().empty() ? "none" : objectBundle.thinLtoIndexDigest()) << '\n'
           << "thinlto-imports: " << objectBundle.thinLtoImportCount() << '\n'
           << "thinlto-cached-backends: " << objectBundle.thinLtoCachedBackendCount() << '\n'
           << "library-references: " << referencedLibraryCount << '\n'
           << "archive-members: " << builder.archiveInfo().memberCount << '\n'
           << "host-header: " << pathToUtf8(publication.headerDestination) << '\n'
           << "library-metadata: " << pathToUtf8(publication.metadataDestination) << '\n';
    if (publication.thinLtoSidecarStaged)
    {
        output << "thinlto-library-sidecar: " << pathToUtf8(publication.thinLtoSidecarDestination) << '\n';
    }
    if (activeExecutionScope != nullptr)
    {
        if (activeExecutionScope->reportTiming)
        {
            appendCodeUnitTelemetry(output, objectBundle);
        }
    }
}
}

ExitCode Driver::runProjectOopExecutableGeneration(std::string_view inputPath, std::string_view outputPath,
                                                   llvm_backend::LlvmOptimizationLevel optimizationLevel,
                                                   llvm_backend::DebugInformationKind debugInformation,
                                                   const std::vector<llvm_backend::DebugPrefixMap> &debugPrefixMaps,
                                                   llvm_backend::LinkTimeOptimizationMode linkTimeOptimization,
                                                   bool incrementalLink,
                                                   const std::vector<std::filesystem::path> &extraLinkLibraries,
                                                   std::string_view linkerSelection, std::string_view linkMode,
                                                   std::ostream &output, std::ostream &error)
{
    std::string loadError;
    std::optional<compilation::CompilationInputManifest> manifest =
        loadCompilationInputManifest(pathFromUtf8(inputPath), loadError);
    if (!manifest.has_value())
    {
        error << "nsc: error: " << loadError << '\n';
        return ExitCode::CompilationError;
    }
    const std::string selectedLinker = selectDirectLinkedProductLinker(*manifest, linkerSelection, extraLinkLibraries);
    // EN: -static or -pie on the command line, else the OutputType of the project; a PIE by default (L13).
    linker::LinuxLinkMode selectedLinkMode = linker::LinuxLinkMode::Dynamic;
    if (linkMode == "static")
    {
        selectedLinkMode = linker::LinuxLinkMode::Static;
    }
    else if (linkMode.empty())
    {
        if (projectAsksForStaticExecutable(inputPath))
        {
            selectedLinkMode = linker::LinuxLinkMode::Static;
        }
    }
    const char *productKind = "executable";
    if (selectedLinkMode == linker::LinuxLinkMode::Static)
    {
        productKind = "static-executable";
    }
    addCompilationProductIdentity(*manifest, productKind, pathFromUtf8(outputPath));
    addCompilationCodegenIdentity(*manifest, optimizationLevel, debugInformation, debugPrefixMaps,
                                  linkTimeOptimization);
    addCompilationLinkIdentity(*manifest, incrementalLink, extraLinkLibraries, selectedLinker);
    frontend::ProjectCompilation compilation;
    compilation.setReceiverRequiresThinLtoSidecar(
        llvm_backend::ProjectOopObjectGenerator::thinLtoRuns(linkTimeOptimization, optimizationLevel));
    const frontend::ProjectOopMirFunction *entryFunction = nullptr;
    bool restored = false;
    if (!prepareExecutableProject(inputPath, *manifest, compilation, entryFunction, restored, error))
    {
        return ExitCode::CompilationError;
    }
    if (restored)
    {
        // EN: A restored bundle keeps the executable without linking it again: for an incremental link that is a
        //     reuse, whatever the build that stored the bundle reported.
        // ES: Un bundle restaurado conserva el ejecutable sin volver a enlazarlo: para un enlace incremental es un
        //     reuso, sin importar lo que reporto la compilacion que guardo el bundle.
        std::string restoredOutput = manifest->bundleLookup().resultOutput;
        if (incrementalLink)
        {
            const std::string missLine = "incremental-link: miss\n";
            const std::size_t missPosition = restoredOutput.find(missLine);
            if (missPosition != std::string::npos)
            {
                restoredOutput.replace(missPosition, missLine.size(), "incremental-link: hit\n");
            }
        }
        output << restoredOutput;
        return ExitCode::Success;
    }
    std::string codeGenerationError;
    ThinLtoLibraryLinking thinLtoLibraries;
    if (!thinLtoLibraries.collect(compilation, linkTimeOptimization, optimizationLevel, debugInformation,
                                  codeGenerationError))
    {
        error << "nsc: error: " << codeGenerationError << '\n';
        return ExitCode::CompilationError;
    }
    std::vector<std::filesystem::path> linkLibraries = extraLinkLibraries;
    std::vector<std::filesystem::path> runtimeLibraries;
    std::string referenceError;
    if (!appendValidatedLibraryReferences(compilation, linkLibraries, runtimeLibraries, referenceError))
    {
        error << "nsc: error: precompiled library reference validation failed: " << referenceError << '\n';
        return ExitCode::CompilationError;
    }
    const std::vector<std::string> entrySymbols = {entryFunction->mangledName};
    std::optional<std::vector<std::string>> preservedSymbols =
        thinLtoLibraries.preservedSymbols(linkLibraries, entrySymbols);
    std::unique_ptr<llvm_backend::ProjectOopObjectBundle> objectBundle = generateProjectObjects(
        compilation, debugInformation, optimizationLevel, debugPrefixMaps, linkTimeOptimization, codeGenerationError,
        false, thinLtoLibraries.takeLibraries(), std::move(preservedSymbols), true);
    if (objectBundle == nullptr)
    {
        error << "nsc: error: " << codeGenerationError << '\n';
        return ExitCode::CompilationError;
    }
    if (!thinLtoLibraries.replaceLinkLibraries(*objectBundle, linkLibraries, codeGenerationError))
    {
        error << "nsc: error: ThinLTO library linking failed: " << codeGenerationError << '\n';
        return ExitCode::CompilationError;
    }
    std::ostringstream resultOutput;
    if (!publishLinuxExecutableArtifact(outputPath, selectedLinkMode, *entryFunction, *objectBundle, optimizationLevel,
                                        debugInformation, linkTimeOptimization, incrementalLink, linkLibraries,
                                        resultOutput, error))
    {
        explainMissingCppSymbols(compilation, objectBundle->objectFiles(), linkLibraries, error);
        return ExitCode::CompilationError;
    }
    if (!copyRuntimeLibrariesBesideExecutable(pathFromUtf8(outputPath), runtimeLibraries, referenceError))
    {
        error << "nsc: error: runtime library publication failed: " << referenceError << '\n';
        return ExitCode::CompilationError;
    }
    thinLtoLibraries.printResult(resultOutput);
    manifest->setBundleResultOutput(resultOutput.str());
    publishCompilationBundle(*manifest);
    output << resultOutput.str();
    return ExitCode::Success;
}

ExitCode Driver::runProjectOopStaticLibraryGeneration(std::string_view inputPath, std::string_view outputPath,
                                                      llvm_backend::LlvmOptimizationLevel optimizationLevel,
                                                      llvm_backend::DebugInformationKind debugInformation,
                                                      const std::vector<llvm_backend::DebugPrefixMap> &debugPrefixMaps,
                                                      llvm_backend::LinkTimeOptimizationMode linkTimeOptimization,
                                                      std::string_view linkerSelection,
                                                      std::ostream &output, std::ostream &error)
{
    std::string loadError;
    std::optional<compilation::CompilationInputManifest> manifest =
        loadCompilationInputManifest(pathFromUtf8(inputPath), loadError);
    if (!manifest.has_value())
    {
        error << "nsc: error: " << loadError << '\n';
        return ExitCode::CompilationError;
    }
    addCompilationProductIdentity(*manifest, "static-library", pathFromUtf8(outputPath));
    addCompilationCodegenIdentity(*manifest, optimizationLevel, debugInformation, debugPrefixMaps,
                                  linkTimeOptimization);
    addCompilationLinkToolIdentity(*manifest, linkerSelection);
    frontend::ProjectCompilation compilation;
    compilation.setReceiverRequiresThinLtoSidecar(
        llvm_backend::ProjectOopObjectGenerator::thinLtoRuns(linkTimeOptimization, optimizationLevel));
    std::vector<std::filesystem::path> referencedLibraries;
    std::vector<std::filesystem::path> runtimeLibraries;
    bool restored = false;
    if (!prepareStaticLibraryProject(inputPath, *manifest, compilation, referencedLibraries, runtimeLibraries,
                                     restored, error))
    {
        return ExitCode::CompilationError;
    }
    if (restored)
    {
        output << manifest->bundleLookup().resultOutput;
        return ExitCode::Success;
    }
    // EN: The runtime is never inside the archive, so the archive holds exactly the objects of the units and a
    //     ThinLTO sidecar can describe them whenever ThinLTO runs.
    // ES: El runtime nunca esta dentro del archivo, asi que el archivo contiene exactamente los objetos de las
    //     unidades y un sidecar ThinLTO puede describirlos siempre que ThinLTO corre.
    const bool captureThinLtoUnits =
        llvm_backend::ProjectOopObjectGenerator::thinLtoRuns(linkTimeOptimization, optimizationLevel);
    std::string codeGenerationError;
    std::unique_ptr<llvm_backend::ProjectOopObjectBundle> objectBundle = generateProjectObjects(
        compilation, debugInformation, optimizationLevel, debugPrefixMaps, linkTimeOptimization, codeGenerationError,
        captureThinLtoUnits);
    if (objectBundle == nullptr)
    {
        error << "nsc: error: " << codeGenerationError << '\n';
        return ExitCode::CompilationError;
    }
    linker::LinuxLibraryBuilder builder;
    StaticLibraryPublication publication;
    if (!publishLinuxStaticLibraryArtifact(outputPath, compilation, *objectBundle, builder, publication, error))
    {
        return ExitCode::CompilationError;
    }
    std::ostringstream resultOutput;
    printLinuxStaticLibraryGenerationResult(*objectBundle, builder, publication, optimizationLevel, debugInformation,
                                            linkTimeOptimization, referencedLibraries.size(), resultOutput);
    manifest->setBundleResultOutput(resultOutput.str());
    publishCompilationBundle(*manifest);
    output << resultOutput.str();
    return ExitCode::Success;
}

ExitCode Driver::runProjectOopDynamicLibraryGeneration(std::string_view inputPath, std::string_view outputPath,
                                                       llvm_backend::LlvmOptimizationLevel optimizationLevel,
                                                       llvm_backend::DebugInformationKind debugInformation,
                                                       const std::vector<llvm_backend::DebugPrefixMap> &debugPrefixMaps,
                                                       llvm_backend::LinkTimeOptimizationMode linkTimeOptimization,
                                                       const std::vector<std::filesystem::path> &extraLinkLibraries,
                                                       std::string_view linkerSelection,
                                                       std::ostream &output, std::ostream &error)
{
    std::string loadError;
    std::optional<compilation::CompilationInputManifest> manifest =
        loadCompilationInputManifest(pathFromUtf8(inputPath), loadError);
    if (!manifest.has_value())
    {
        error << "nsc: error: " << loadError << '\n';
        return ExitCode::CompilationError;
    }
    const std::string selectedLinker = selectDirectLinkedProductLinker(*manifest, linkerSelection, extraLinkLibraries);
    addCompilationProductIdentity(*manifest, "shared-library", pathFromUtf8(outputPath));
    addCompilationCodegenIdentity(*manifest, optimizationLevel, debugInformation, debugPrefixMaps,
                                  linkTimeOptimization);
    addCompilationLinkIdentity(*manifest, false, extraLinkLibraries, selectedLinker);
    frontend::ProjectCompilation compilation;
    bool restored = false;
    if (!prepareDynamicLibraryProject(inputPath, *manifest, compilation, restored, error))
    {
        return ExitCode::CompilationError;
    }
    if (restored)
    {
        output << manifest->bundleLookup().resultOutput;
        return ExitCode::Success;
    }
    std::vector<std::filesystem::path> linkLibraries = extraLinkLibraries;
    std::vector<std::filesystem::path> runtimeLibraries;
    std::string referenceError;
    if (!appendValidatedLibraryReferences(compilation, linkLibraries, runtimeLibraries, referenceError))
    {
        error << "nsc: error: precompiled library reference validation failed: " << referenceError << '\n';
        return ExitCode::CompilationError;
    }
    // EN: The public NativeSharp surface of the root project and its `export extern C` functions (L15).
    // ES: La superficie publica NativeSharp del proyecto raiz y sus funciones `export extern C` (L15).
    std::vector<std::string> exports = collectSharedLibraryExports(compilation);
    std::ostringstream exportError;
    std::vector<std::string> surface;
    if (!collectDynamicLibraryExports(compilation, surface, exportError))
    {
        if (exports.empty())
        {
            error << exportError.str();
            return ExitCode::CompilationError;
        }
    }
    exports.insert(exports.end(), surface.begin(), surface.end());
    std::sort(exports.begin(), exports.end());
    exports.erase(std::unique(exports.begin(), exports.end()), exports.end());
    std::string codeGenerationError;
    std::unique_ptr<llvm_backend::ProjectOopObjectBundle> objectBundle = generateProjectObjects(
        compilation, debugInformation, optimizationLevel, debugPrefixMaps, linkTimeOptimization, codeGenerationError,
        false, {}, exports, true);
    if (objectBundle == nullptr)
    {
        error << "nsc: error: " << codeGenerationError << '\n';
        return ExitCode::CompilationError;
    }
    const std::filesystem::path destination = pathFromUtf8(outputPath);
    std::error_code directoryError;
    if (destination.has_parent_path())
    {
        std::filesystem::create_directories(destination.parent_path(), directoryError);
    }
    linker::LinuxSharedLibraryBuilder builder;
    builder.setLinkLibraries(linkLibraries);
    builder.setExports(exports);
    builder.setVersion(compilation.projectGraph()->projects().back().version());
    std::string buildError;
    if (!builder.buildObjects(objectBundle->objectFiles(), destination, optimizationLevel, buildError))
    {
        error << "nsc: error: OOP linux-x64 shared library generation failed: " << buildError << '\n';
        return ExitCode::CompilationError;
    }
    // EN: The metadata of the library, next to it (lib<name>.nsmeta), so NativeSharp projects can reference it.
    // ES: La metadata de la biblioteca, junto a ella (lib<nombre>.nsmeta), para que la referencien proyectos
    //     NativeSharp.
    std::filesystem::path metadataPath = destination;
    metadataPath.replace_extension(".nsmeta");
    std::string metadataError;
    if (!writeVerifiedLibraryMetadata(compilation, metadataPath, metadataError))
    {
        error << "nsc: error: shared library metadata generation failed: " << metadataError << '\n';
        return ExitCode::CompilationError;
    }
    publishPrecompiledSnapshot(compilation, metadataPath);
    // EN: The C header of its exported surface, next to it (lib<name>.h), as for a static library.
    // ES: El encabezado C de su superficie exportada, junto a ella (lib<nombre>.h), como para una biblioteca estatica.
    std::filesystem::path headerPath = destination;
    headerPath.replace_extension(".h");
    interop::CHeaderGenerator headerGenerator;
    std::string headerError;
    if (!headerGenerator.writeHeader(compilation, headerPath, headerError))
    {
        error << "nsc: error: shared library C header generation failed: " << headerError << '\n';
        return ExitCode::CompilationError;
    }
    std::ostringstream resultOutput;
    resultOutput << "linux-x64 shared library: ok\n"
                 << "host-header: " << pathToUtf8(headerPath) << '\n'
                 << "library-metadata: " << pathToUtf8(metadataPath) << '\n'
                 << "soname: " << builder.info().soname << '\n'
                 << "version: " << compilation.projectGraph()->projects().back().version() << '\n'
                 << "exports: " << exports.size() << '\n'
                 << "objects: " << objectBundle->objectFiles().size() << '\n';
    // EN: A shared library is not stored as a compilation bundle: its versioned file and links depend on the
    //     project version, which the bundle outputs do not name.
    // ES: Una biblioteca compartida no se guarda como bundle de compilacion: su archivo versionado y sus enlaces
    //     dependen de la version del proyecto, que las salidas del bundle no nombran.
    output << resultOutput.str();
    return ExitCode::Success;
}
} // namespace nativesharp::driver
