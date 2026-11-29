// EN: Windows box. Products of the default target: PE executables with their DLL runtimes and PDB files, COFF
//     static libraries and NativeSharp DLLs. The common driver prepares the project and its objects
//     (DriverArtifactGeneration.cpp); this file links and publishes them.
// ES: Caja Windows. Productos del destino por defecto: ejecutables PE con sus runtimes DLL y archivos PDB,
//     bibliotecas estaticas COFF y DLL NativeSharp. El driver comun prepara el proyecto y sus objetos
//     (DriverArtifactGeneration.cpp); este archivo los enlaza y los publica.
#include "../../../Driver/Internal/DriverInternal.h"
#include "../../../Driver/Internal/ProductGeneration.h"
#include "../../../Driver/Internal/ProjectCommandSupport.h"
#include "../../../Driver/ThinLtoLibraryLinking.h"
#include "../../../LLVM/Internal/CppTlsDllAlias.h"

#include "nativesharp/Linker/ExternalImportValidation.h"
#include "nativesharp/Interop/CppBinaryDependencies.h"
#include "nativesharp/Basic/ArtifactTransaction.h"
#include "nativesharp/Basic/Sha256.h"
#include <map>
#include <algorithm>
#include <iterator>
#include <set>
#if defined(_WIN32)
#include "../../../Driver/ProductContractLock.h"
#include "nativesharp/Frontend/ClassImplicitLifecycleProof.h"
#include "nativesharp/Frontend/ClassReceiverContractManifest.h"
#include <algorithm>
#include <fstream>
#endif

namespace nativesharp::driver
{
void printExecutableGenerationResult(const frontend::ProjectOopMirFunction &entryFunction,
                                     const llvm_backend::ProjectOopObjectBundle &objectBundle,
                                     const linker::WindowsExecutableBuilder &builder,
                                     llvm_backend::LlvmOptimizationLevel optimizationLevel,
                                     llvm_backend::DebugInformationKind debugInformation,
                                     llvm_backend::LinkTimeOptimizationMode linkTimeOptimization, bool incrementalLink,
                                     linker::WindowsExecutableSubsystem subsystem, std::size_t linkedLibraryCount,
                                     std::size_t packagedRuntimeCount, std::ostream &output)
{
    output << "project OOP PE executable emission: ok\n"
           << "entry-symbol: " << entryFunction.mangledName << '\n'
           << "machine: AMD64 (0x8664)\n"
           << "format: PE32+\n"
           << "subsystem: " << subsystemDisplayName(subsystem) << '\n'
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
           << "incremental-link: "
           << (incrementalLink ? (builder.reusedIncrementalLink() ? "hit" : "miss") : "disabled") << '\n'
           << "linked-libraries: " << linkedLibraryCount << '\n'
           << "packaged-runtimes: " << packagedRuntimeCount << '\n'
           << "sections: " << builder.info().sectionCount << '\n'
           << "entry-rva: " << builder.info().entryPointRva << '\n'
           << "exception-directory-rva: " << builder.info().exceptionDirectoryRva << '\n'
           << "exception-directory-size: " << builder.info().exceptionDirectorySize << '\n'
           << "imports:";
    for (const std::string &library : builder.info().importedLibraries)
        output << ' ' << library;
    output << '\n';
    if (activeExecutionScope != nullptr && activeExecutionScope->reportTiming)
        appendCodeUnitTelemetry(output, objectBundle);
}

/// EN: Freeze DEC-13. Under --validate-system-imports, checks the complete import list (own and
///     inherited) against the DLLs found on this host; without the option it does nothing, so the
///     artifact never depends on the host. Returns false and reports on `error` when a symbol is not
///     exported by its DLL.
/// ES: Congelamiento DEC-13. Con --validate-system-imports comprueba la lista completa de
///     imports (propios y heredados) contra las DLL que se encuentran en este host; sin la opcion no
///     hace nada, asi que el artefacto nunca depende del host. Devuelve false y lo reporta en `error`
///     cuando la DLL no exporta un simbolo.

bool prepareExecutableBuilder(const frontend::ProjectCompilation &compilation,
                              const std::vector<std::filesystem::path> &extraLinkLibraries,
                              llvm_backend::DebugInformationKind debugInformation, bool incrementalLink,
                              linker::WindowsExecutableSubsystem subsystem,
                              std::vector<std::filesystem::path> &linkLibraries,
                              std::vector<std::filesystem::path> &runtimeLibraries,
                              linker::WindowsExecutableBuilder &builder, std::ostream &error)
{
    linkLibraries = extraLinkLibraries;
    std::vector<linker::ExternalImportModule> inheritedImports;
    std::string referenceError;
    if (!appendValidatedLibraryReferences(compilation, linkLibraries, runtimeLibraries, referenceError,
                                          &inheritedImports))
    {
        error << "nsc: error: precompiled library reference validation failed: " << referenceError << '\n';
        return false;
    }
    builder.setProgramObjectsVerified(true);
    builder.setRuntimeLibrary(linker::configuredWindowsRuntimeLibrary());
    builder.setSubsystem(subsystem);
    const bool crtStartup = activeExecutionScope != nullptr && activeExecutionScope->crtStartup;
    builder.setCrtStartup(crtStartup);
    builder.setDebugInformation(debugInformation);
    builder.setIncrementalLink(incrementalLink);
    std::vector<linker::ExternalImportModule> externalImports = collectExternalImports(*compilation.oopMirModel());
    ExternalImportListBuilder externalImportList(externalImports);
    for (const linker::ExternalImportModule &module : inheritedImports)
        for (const std::string &symbol : module.symbols)
            externalImportList.append(module.dllName, symbol);
    if (!validateSystemImportsWhenRequested(externalImports, error)) return false;
    if (!appendCppTlsAliasedFunctionImports(compilation, runtimeLibraries, externalImports, referenceError))
    {
        error << "nsc: error: C/C++ alias imports failed: " << referenceError << '\n';
        return false;
    }
    builder.setExternalImports(std::move(externalImports));
    builder.setExtraLinkLibraries(linkLibraries);
    return true;
}

// EN: The packaged runtimes a cached bundle must restore. A runtime already present with identical contents is
//     not staged again, but it is still part of the output. A name packaged only inside private assemblies
//     (T08-D05) has no copy next to the product.
// ES: Los runtimes empaquetados que un bundle de cache debe restaurar. Un runtime ya presente con el mismo
//     contenido no se vuelve a preparar, pero sigue formando parte de la salida. Un nombre empaquetado solo
//     dentro de ensamblados privados (T08-D05) no tiene copia junto al producto.
static void addRuntimeBundleOutputs(compilation::CompilationInputManifest &manifest,
                                    std::span<const std::filesystem::path> packagedRuntimes,
                                    std::span<const std::filesystem::path> runtimeLibraries,
                                    const CppTlsRuntimeAliases &aliases)
{
    std::unordered_set<std::string> rootNames;
    std::unordered_set<std::string> isolatedNames;
    for (const std::filesystem::path &runtime : packagedRuntimes)
    {
        const std::filesystem::path relative = runtimePackageRelativePath(runtime);
        manifest.addRequiredBundleRelativeOutput(relative);
        (relative.has_parent_path() ? isolatedNames : rootNames).insert(foldedPathKey(relative.filename()));
    }
    for (const std::filesystem::path &runtime : runtimeLibraries)
    {
        const auto alias = aliases.find(foldedPathKey(runtime));
        const std::filesystem::path name = alias == aliases.end() ? runtime.filename() : pathFromUtf8(alias->second);
        const std::string key = foldedPathKey(name);
        if (isolatedNames.contains(key) && !rootNames.contains(key)) continue;
        manifest.addRequiredBundleOutput(name);
    }
}

bool publishExecutableArtifact(std::string_view outputPath, const frontend::ProjectCompilation &compilation,
                               const frontend::ProjectOopMirFunction &entryFunction,
                               const llvm_backend::ProjectOopObjectBundle &objectBundle,
                               llvm_backend::LlvmOptimizationLevel optimizationLevel,
                               llvm_backend::DebugInformationKind debugInformation, bool incrementalLink,
                               std::vector<std::filesystem::path> &runtimeLibraries,
                               linker::WindowsExecutableBuilder &builder,
                               std::vector<std::filesystem::path> &packagedRuntimes,
                               CppTlsRuntimeAliases &aliases, std::ostream &error)
{
    std::string buildError;
    std::string referenceError;
    const std::filesystem::path destination = pathFromUtf8(outputPath);
    ArtifactPublisher artifactPublisher;
    ExecutablePublication publication;
    const bool publishPdb = debugInformation != llvm_backend::DebugInformationKind::None;
    if (!artifactPublisher.prepareExecutable(destination, publishPdb, incrementalLink, publication, buildError))
    {
        error << "nsc: error: executable output preflight failed: " << buildError << '\n';
        return false;
    }
    if (incrementalLink && !ArtifactPublisher::seedExecutable(publication, buildError))
    {
        error << "nsc: error: incremental-link staging failed: " << buildError << '\n';
        return false;
    }
    if (incrementalLink && publishPdb && !ArtifactPublisher::seedExecutablePdb(publication, buildError))
    {
        error << "nsc: error: incremental-link PDB staging failed: " << buildError << '\n';
        return false;
    }
    if (!measureDriverPhase("executable-build",
                            [&]
                            {
                                return builder.buildObjects(objectBundle.objectFiles(), objectBundle.combinedLlvmText(),
                                                            publication.stage, optimizationLevel,
                                                            entryFunction.mangledName, buildError);
                            }))
    {
        error << "nsc: error: OOP Windows executable generation failed: " << buildError << '\n';
        return false;
    }
    std::vector<std::filesystem::path> dynamicallyLoadedRuntimes;
    if (!appendReferencedCppRuntimes(compilation, builder.info(), runtimeLibraries, dynamicallyLoadedRuntimes, referenceError))
    {
        error << "nsc: error: C/C++ runtime selection failed: " << referenceError << '\n';
        return false;
    }
    if (!computeCppTlsRuntimeAliases(compilation, dynamicallyLoadedRuntimes, runtimeLibraries,
                                     builder.info(), aliases, referenceError))
    {
        error << "nsc: error: C/C++ runtime alias selection failed: " << referenceError << '\n';
        return false;
    }
    if (!verifyLinkedRuntimeLibraries(runtimeLibraries, builder.info(), publication.stage, dynamicallyLoadedRuntimes,
                                      referenceError))
    {
        error << "nsc: error: precompiled DLL/import-library mismatch: " << referenceError << '\n';
        return false;
    }
    std::vector<std::filesystem::path> runtimeClosure(runtimeLibraries.begin(), runtimeLibraries.end());
    if (activeExecutionScope != nullptr && !activeExecutionScope->addressSanitizerRuntime.empty())
        runtimeClosure.push_back(activeExecutionScope->addressSanitizerRuntime);
    if (!validateCppRuntimeDestinations(compilation, runtimeLibraries, aliases,
                                        destination.parent_path(), referenceError))
    {
        error << "nsc: error: C/C++ runtime output preflight failed: " << referenceError << '\n';
        return false;
    }
    if (!packageRuntimeClosure(runtimeClosure, dynamicallyLoadedRuntimes, aliases, publication.stage,
                               packagedRuntimes, referenceError))
    {
        removePackagedFiles(packagedRuntimes);
        error << "nsc: error: runtime packaging failed: " << referenceError << '\n';
        return false;
    }
    bool protectExistingRuntimes = false;
    if (!validatePackagedCppRuntimeDestinations(compilation, runtimeLibraries, packagedRuntimes,
                                                destination.parent_path(), protectExistingRuntimes, referenceError))
    {
        removePackagedFiles(packagedRuntimes);
        error << "nsc: error: C/C++ runtime output preflight failed: " << referenceError << '\n';
        return false;
    }
    if (publishPdb && !artifactPublisher.addExecutablePdb(publication, buildError))
    {
        error << "nsc: error: PDB output preflight failed: " << buildError << '\n';
        return false;
    }
    if (incrementalLink && !artifactPublisher.addExecutableState(publication, buildError))
    {
        error << "nsc: error: incremental-state output preflight failed: " << buildError << '\n';
        return false;
    }
    if (!artifactPublisher.addRuntimeArtifacts(destination.parent_path(), packagedRuntimes, buildError, protectExistingRuntimes))
    {
        error << "nsc: error: runtime output preflight failed: " << buildError << '\n';
        return false;
    }
    if (!artifactPublisher.commit(buildError))
    {
        error << "nsc: error: executable publication failed: " << buildError << '\n';
        return false;
    }
    return true;
}

ExitCode Driver::runProjectOopExecutableGeneration(std::string_view inputPath, std::string_view outputPath,
                                                   llvm_backend::LlvmOptimizationLevel optimizationLevel,
                                                   llvm_backend::DebugInformationKind debugInformation,
                                                   const std::vector<llvm_backend::DebugPrefixMap> &debugPrefixMaps,
                                                   llvm_backend::LinkTimeOptimizationMode linkTimeOptimization,
                                                   bool incrementalLink, linker::WindowsExecutableSubsystem subsystem,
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
    addCompilationProductIdentity(
        *manifest, "executable", pathFromUtf8(outputPath));
    addCompilationCodegenIdentity(
        *manifest, optimizationLevel, debugInformation,
        debugPrefixMaps, linkTimeOptimization);
    addCompilationLinkIdentity(
        *manifest, incrementalLink, subsystem, extraLinkLibraries, selectedLinker);
    frontend::ProjectCompilation compilation;
    compilation.setReceiverRequiresThinLtoSidecar(
        llvm_backend::ProjectOopObjectGenerator::thinLtoRuns(linkTimeOptimization, optimizationLevel));
    const frontend::ProjectOopMirFunction *entryFunction = nullptr;
    bool restored = false;
    if (!prepareExecutableProject(
            inputPath, *manifest, compilation, entryFunction, restored, error))
        return ExitCode::CompilationError;
    if (restored)
    {
        output << manifest->bundleLookup().resultOutput;
        return ExitCode::Success;
    }
    std::string codeGenerationError;
    ThinLtoLibraryLinking thinLtoLibraries;
    if (!thinLtoLibraries.collect(
            compilation, linkTimeOptimization, optimizationLevel, debugInformation, codeGenerationError))
    {
        error << "nsc: error: " << codeGenerationError << '\n';
        return ExitCode::CompilationError;
    }
    // The link inputs are known before code generation, so ThinLTO can keep visible exactly the
    // program symbols they need and internalize the rest (item 50).
    // Las entradas del enlace se conocen antes de generar codigo, asi que ThinLTO puede dejar visibles
    // exactamente los simbolos del programa que necesitan e internalizar el resto (punto 50).
    std::vector<std::filesystem::path> linkLibraries;
    std::vector<std::filesystem::path> runtimeLibraries;
    linker::WindowsExecutableBuilder builder;
    builder.setLinkerSelection(selectedLinker);
    std::vector<std::filesystem::path> packagedRuntimes;
    if (!prepareExecutableBuilder(compilation, extraLinkLibraries, debugInformation, incrementalLink, subsystem,
                                  linkLibraries, runtimeLibraries, builder, error))
        return ExitCode::CompilationError;
    builder.setMainArguments(!entryFunction->parameterTypeKeys.empty());
    if (activeExecutionScope != nullptr && !activeExecutionScope->addressSanitizerClang.empty())
        builder.setAddressSanitizerClang(activeExecutionScope->addressSanitizerClang);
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
    builder.setExtraLinkLibraries(linkLibraries);
    if (!rejectUnstartedCrtInitializers(objectBundle->objectFiles(), linkLibraries, true, error))
        return ExitCode::CompilationError;
    builder.setRemoveUnreferencedSections(objectBundle->thinLtoInternalized());
    CppTlsRuntimeAliases aliases;
    if (!publishExecutableArtifact(outputPath, compilation, *entryFunction, *objectBundle, optimizationLevel, debugInformation,
                                   incrementalLink, runtimeLibraries, builder, packagedRuntimes, aliases, error))
    {
        explainMissingCppSymbols(compilation, objectBundle->objectFiles(), linkLibraries, error);
        return ExitCode::CompilationError;
    }
    addRuntimeBundleOutputs(*manifest, packagedRuntimes, runtimeLibraries, aliases);
    std::ostringstream resultOutput;
    printExecutableGenerationResult(*entryFunction, *objectBundle, builder, optimizationLevel, debugInformation,
                                    linkTimeOptimization, incrementalLink, subsystem, linkLibraries.size(),
                                    packagedRuntimes.size(), resultOutput);
    thinLtoLibraries.printResult(resultOutput);
    if (activeExecutionScope != nullptr && !activeExecutionScope->addressSanitizerClang.empty())
        resultOutput << "address-sanitizer: enabled (precompiled libraries are not instrumented)\n";
    manifest->setBundleResultOutput(resultOutput.str());
    publishCompilationBundle(*manifest);
    output << resultOutput.str();
    return ExitCode::Success;
}

#if defined(_WIN32)
namespace
{
constexpr std::string_view kReceiverContractUnknown = "NSC-RECEIVER-UNKNOWN\n";

std::filesystem::path receiverContractPath(const std::filesystem::path& library)
{
    std::filesystem::path result = library;
    result += ".nsreceiver";
    return result;
}

bool receiverContractState(const std::filesystem::path& path, bool& exists, bool& marker, std::string& error)
{
    std::error_code ec;
    exists = std::filesystem::exists(path, ec);
    if (ec) { error = "cannot inspect previous receiver contract: " + ec.message(); return false; }
    marker = false;
    if (!exists) return true;
    const auto size = std::filesystem::file_size(path, ec);
    if (ec) { error = "cannot inspect previous receiver contract: " + ec.message(); return false; }
    if (size != kReceiverContractUnknown.size()) return true;
    std::ifstream input(path, std::ios::binary);
    if (!input) { error = "cannot read previous receiver contract"; return false; }
    std::string bytes(kReceiverContractUnknown.size(), '\0');
    input.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    if (!input) { error = "cannot read previous receiver contract"; return false; }
    marker = bytes == kReceiverContractUnknown;
    return true;
}

bool stageReceiverContract(const frontend::ProjectCompilation& compilation,
                           const StaticLibraryPublication& publication,
                           const linker::CoffArchiveInfo& archive, bool previousExists,
                           bool& staged, std::string& error)
{
    staged = false;
    frontend::ReceiverContractManifest contract;
    const auto* graph = compilation.projectGraph();
    const auto* names = compilation.nameLookup();
    if (graph != nullptr && names != nullptr && graph->rootProject() != nullptr)
    {
        const auto projects = graph->projects();
        std::optional<std::size_t> root;
        for (std::size_t i = 0; i < projects.size(); ++i)
            if (&projects[i] == graph->rootProject()) { root = i; break; }
        if (root.has_value())
            for (std::size_t i = 0; i < names->namedTypes().size(); ++i)
            {
                const auto proof = frontend::inspectImplicitLifecycleEvidence(compilation, i, *root);
                if (!proof.has_value()) continue;
                if (std::ranges::find(archive.symbolNames, proof->constructorSymbol) == archive.symbolNames.end() ||
                    std::ranges::find(archive.symbolNames, proof->objectDestructionSymbol) == archive.symbolNames.end())
                    continue;
                frontend::ReceiverContractRecord constructor{
                    frontend::ReceiverContractKind::Constructor, proof->typeIdentity};
                frontend::ReceiverContractRecord destructor{
                    frontend::ReceiverContractKind::Destructor, proof->typeIdentity};
                if (frontend::validReceiverContractRecord(constructor) &&
                    frontend::validReceiverContractRecord(destructor))
                {
                    contract.records.push_back(std::move(constructor));
                    contract.records.push_back(std::move(destructor));
                }
            }
    }
    std::ranges::sort(contract.records, frontend::receiverContractRecordLess);
    std::string bytes;
    if (!contract.records.empty())
    {
        std::uintmax_t size = 0;
        if (!basic::sha256File(publication.stage, contract.libraryDigest, size, error) ||
            !basic::sha256File(publication.metadataStage, contract.metadataDigest, size, error)) return false;
        const auto encoded = frontend::encodeReceiverContractManifest(contract);
        if (encoded.has_value()) bytes.assign(encoded->begin(), encoded->end());
    }
    // No complete representable proof: invalidate only an existing sidecar.
    if (bytes.empty() && previousExists) bytes = kReceiverContractUnknown;
    if (bytes.empty()) return true;
    std::ofstream output(publication.receiverContractStage, std::ios::binary | std::ios::trunc);
    if (!output) { error = "cannot stage receiver contract"; return false; }
    output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    output.close();
    if (!output) { error = "cannot finish receiver contract"; return false; }
    staged = true;
    return true;
}
}
#endif

bool publishStaticLibraryArtifact(std::string_view outputPath, const frontend::ProjectCompilation &compilation,
                                  const llvm_backend::ProjectOopObjectBundle &objectBundle,
                                  std::span<const std::filesystem::path> referencedLibraries,
                                  std::span<const linker::ExternalImportModule> inheritedImports,
                                  llvm_backend::LlvmOptimizationLevel optimizationLevel,
                                  linker::WindowsLibraryBuilder &builder, StaticLibraryPublication &publication,
                                  bool previousReceiverContract,
                                  std::ostream &error)
{
    builder.setProgramObjectsVerified(true);
    builder.setRuntimeLibrary(linker::configuredWindowsRuntimeLibrary());
    std::vector<linker::ExternalImportModule> externalImports = collectExternalImports(*compilation.oopMirModel());
    ExternalImportListBuilder externalImportList(externalImports);
    for (const linker::ExternalImportModule &module : inheritedImports)
        for (const std::string &symbol : module.symbols)
            externalImportList.append(module.dllName, symbol);
    builder.setExternalImports(std::move(externalImports));
    builder.setExtraLinkLibraries(
        std::vector<std::filesystem::path>(referencedLibraries.begin(), referencedLibraries.end()));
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
                                                                  optimizationLevel, buildError);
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
    // Sidecar v3 carries generated native objects alongside bitcode; otherwise
    // the writer keeps the existing v2 representation.
#if defined(_WIN32)
    if (!stageReceiverContract(compilation, publication, builder.archiveInfo(), previousReceiverContract,
                               publication.receiverContractStaged, buildError) ||
        (publication.receiverContractStaged &&
         !artifactPublisher.addStaticLibraryReceiverContract(publication, buildError)))
    {
        error << "nsc: error: static-library receiver contract staging failed: " << buildError << '\n';
        return false;
    }
#else
    (void)previousReceiverContract;
#endif
    if (!objectBundle.thinLtoUnitBitcode().empty())
    {
        // The sidecar binds the staged .lib and .nsmeta, so it is written after both (item 48).
        // El sidecar liga la .lib y la .nsmeta en staging, asi que se escribe despues de ambas.
        if (!ThinLtoLibraryLinking::writeSidecar(objectBundle, compilation, publication.stage,
                                                 publication.metadataStage, publication.thinLtoSidecarStage,
                                                 buildError) ||
            !artifactPublisher.addStaticLibraryThinLtoSidecar(publication, buildError))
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
        // A sidecar left by an earlier ThinLTO build would only be rejected; remove it anyway.
        // Un sidecar de un build ThinLTO anterior solo seria rechazado; se borra de todos modos.
        std::error_code staleError;
        std::filesystem::remove(publication.thinLtoSidecarDestination, staleError);
        // EN: LKF-246: the stale sidecar is harmless (its fingerprints reject it) but a removal
        //     that failed is reported instead of silently ignored.
        // ES: LKF-246: el sidecar viejo no hace daño (sus huellas lo rechazan), pero una eliminación
        //     fallida se informa en lugar de ignorarse.
        if (staleError)
            error << "nsc: warning: stale ThinLTO sidecar '"
                  << publication.thinLtoSidecarDestination.string() << "' could not be removed: "
                  << staleError.message() << '\n';
    }
    return true;
}

void printStaticLibraryGenerationResult(const llvm_backend::ProjectOopObjectBundle &objectBundle,
                                        const linker::WindowsLibraryBuilder &builder,
                                        const StaticLibraryPublication &publication,
                                        llvm_backend::LlvmOptimizationLevel optimizationLevel,
                                        llvm_backend::DebugInformationKind debugInformation,
                                        llvm_backend::LinkTimeOptimizationMode linkTimeOptimization,
                                        std::size_t referencedLibraryCount, std::ostream &output)
{
    output << "project OOP static library emission: ok\n"
           << "format: COFF archive (.lib)\n"
           << "machine-members: AMD64 COFF\n"
           << "optimization: " << llvm_backend::llvmOptimizationLevelName(optimizationLevel) << '\n'
           << "debug-information: " << llvm_backend::debugInformationKindName(debugInformation) << '\n'
           << "link-time-optimization: " << llvm_backend::linkTimeOptimizationModeName(linkTimeOptimization) << '\n'
           << "code-units: " << objectBundle.codeUnitCount() << '\n'
           << "artifact-cache-hits: " << objectBundle.cacheHitCount() << '\n'
           << "artifact-cache-misses: " << objectBundle.cacheMissCount() << '\n'
           << "runtime-object-cache: "
           << (!builder.runtimeObjectCacheAttempted() ? "disabled-or-external"
                                                      : (builder.reusedRuntimeObject() ? "hit" : "miss"))
           << '\n'
           << "static-archive-cache: "
           << (!builder.staticArchiveCacheAttempted() ? "disabled" : (builder.reusedStaticArchive() ? "hit" : "miss"))
           << '\n'
           << "thinlto-summaries: " << objectBundle.thinLtoSummaryCount() << '\n'
           << "thinlto-index: "
           << (objectBundle.thinLtoIndexDigest().empty() ? "none" : objectBundle.thinLtoIndexDigest()) << '\n'
           << "thinlto-imports: " << objectBundle.thinLtoImportCount() << '\n'
           << "thinlto-cached-backends: " << objectBundle.thinLtoCachedBackendCount() << '\n'
           << "debug-companion: "
           << (debugInformation == llvm_backend::DebugInformationKind::None ? "none"
                                                                            : "CodeView in COFF archive members")
           << '\n'
           << "library-references: " << referencedLibraryCount << '\n'
           << "archive-members: " << builder.archiveInfo().memberCount << '\n'
           << "host-header: " << pathToUtf8(publication.headerDestination) << '\n'
           << "library-metadata: " << pathToUtf8(publication.metadataDestination) << '\n';
    if (publication.thinLtoSidecarStaged)
        output << "thinlto-library-sidecar: " << pathToUtf8(publication.thinLtoSidecarDestination) << '\n';
    if (activeExecutionScope != nullptr && activeExecutionScope->reportTiming)
        appendCodeUnitTelemetry(output, objectBundle);
}

ExitCode Driver::runProjectOopStaticLibraryGeneration(std::string_view inputPath, std::string_view outputPath,
                                                      llvm_backend::LlvmOptimizationLevel optimizationLevel,
                                                      llvm_backend::DebugInformationKind debugInformation,
                                                      const std::vector<llvm_backend::DebugPrefixMap> &debugPrefixMaps,
                                                      llvm_backend::LinkTimeOptimizationMode linkTimeOptimization,
                                                      std::string_view linkerSelection,
                                                      std::ostream &output, std::ostream &error)
{
    bool previousReceiverContract = false;
#if defined(_WIN32)
    const std::filesystem::path receiverOutput = pathFromUtf8(outputPath);
    std::error_code receiverError;
    const auto absoluteOutput = std::filesystem::absolute(receiverOutput, receiverError);
    if (receiverError)
    {
        error << "nsc: error: cannot resolve static-library destination: " << receiverError.message() << '\n';
        return ExitCode::CompilationError;
    }
    std::filesystem::create_directories(absoluteOutput.parent_path(), receiverError);
    if (receiverError)
    {
        error << "nsc: error: cannot prepare static-library destination: " << receiverError.message() << '\n';
        return ExitCode::CompilationError;
    }
    contract_lock_prototype::ProductLock receiverLock;
    if (!receiverLock.acquire(receiverOutput, true))
    {
        error << "nsc: error: cannot acquire static-library receiver-contract lock\n";
        return ExitCode::CompilationError;
    }
    bool previousReceiverMarker = false;
    std::string receiverStateError;
    if (!receiverContractState(receiverContractPath(receiverOutput), previousReceiverContract,
                               previousReceiverMarker, receiverStateError))
    {
        error << "nsc: error: " << receiverStateError << '\n';
        return ExitCode::CompilationError;
    }
#endif
    std::string loadError;
    std::optional<compilation::CompilationInputManifest> manifest =
        loadCompilationInputManifest(pathFromUtf8(inputPath), loadError);
    if (!manifest.has_value())
    {
        error << "nsc: error: " << loadError << '\n';
        return ExitCode::CompilationError;
    }
    addCompilationProductIdentity(
        *manifest, "static-library", pathFromUtf8(outputPath));
#if defined(_WIN32)
    // The bundle must not reuse entries created before receiver sidecars were
    // part of the product. This is a cache identity, not a language version.
    manifest->addIdentityField("receiver-contract-transport", "implicit-root-v1");
    if (previousReceiverContract && !previousReceiverMarker)
        manifest->addRequiredBundleOutput(receiverContractPath(receiverOutput));
#endif
    addCompilationCodegenIdentity(
        *manifest, optimizationLevel, debugInformation,
        debugPrefixMaps, linkTimeOptimization);
    addCompilationLinkToolIdentity(*manifest, linkerSelection);
    frontend::ProjectCompilation compilation;
    compilation.setReceiverRequiresThinLtoSidecar(
        llvm_backend::ProjectOopObjectGenerator::thinLtoRuns(linkTimeOptimization, optimizationLevel));
    std::vector<std::filesystem::path> referencedLibraries;
    std::vector<std::filesystem::path> runtimeLibraries;
    std::vector<linker::ExternalImportModule> inheritedImports;
    bool restored = false;
    if (!prepareStaticLibraryProject(inputPath, *manifest, compilation, referencedLibraries,
                                     runtimeLibraries, inheritedImports, restored, error))
        return ExitCode::CompilationError;
    if (restored)
    {
        output << manifest->bundleLookup().resultOutput;
        return ExitCode::Success;
    }

    // A static library publishes a ThinLTO sidecar only when its archive holds exactly the objects of
    // its units, that is, with the NativeSharp runtime configured as a separate library (item 48).
    // Una biblioteca estatica publica sidecar ThinLTO solo cuando su archivo contiene exactamente los
    // objetos de sus unidades, es decir, con el runtime de NativeSharp configurado aparte (punto 48).
    const bool captureThinLtoUnits =
        llvm_backend::ProjectOopObjectGenerator::thinLtoRuns(linkTimeOptimization, optimizationLevel) &&
        !linker::configuredWindowsRuntimeLibrary().empty();
    std::string codeGenerationError;
    std::unique_ptr<llvm_backend::ProjectOopObjectBundle> objectBundle = generateProjectObjects(
        compilation, debugInformation, optimizationLevel, debugPrefixMaps, linkTimeOptimization, codeGenerationError,
        captureThinLtoUnits);
    if (objectBundle == nullptr)
    {
        error << "nsc: error: " << codeGenerationError << '\n';
        return ExitCode::CompilationError;
    }

    linker::WindowsLibraryBuilder builder;
    builder.setLinkerSelection(std::string(linkerSelection));
    StaticLibraryPublication publication;
    if (!publishStaticLibraryArtifact(outputPath, compilation, *objectBundle, referencedLibraries, inheritedImports,
                                      optimizationLevel, builder, publication, previousReceiverContract, error))
        return ExitCode::CompilationError;
#if defined(_WIN32)
    if (publication.receiverContractStaged)
        manifest->addRequiredBundleOutput(publication.receiverContractDestination);
#endif
    std::ostringstream resultOutput;
    printStaticLibraryGenerationResult(*objectBundle, builder, publication, optimizationLevel, debugInformation,
                                       linkTimeOptimization, referencedLibraries.size(), resultOutput);
    manifest->setBundleResultOutput(resultOutput.str());
    publishCompilationBundle(*manifest);
    output << resultOutput.str();
    return ExitCode::Success;
}

bool prepareDynamicLibraryBuilder(const frontend::ProjectCompilation &compilation,
                                  const std::vector<std::filesystem::path> &extraLinkLibraries,
                                  std::vector<std::filesystem::path> &linkLibraries,
                                  std::vector<std::filesystem::path> &runtimeLibraries,
                                  linker::WindowsLibraryBuilder &builder, std::ostream &error)
{
    linkLibraries = extraLinkLibraries;
    std::vector<linker::ExternalImportModule> inheritedImports;
    std::string referenceError;
    if (!appendValidatedLibraryReferences(compilation, linkLibraries, runtimeLibraries, referenceError,
                                          &inheritedImports))
    {
        error << "nsc: error: precompiled library reference validation failed: " << referenceError << '\n';
        return false;
    }
    builder.setProgramObjectsVerified(true);
    builder.setRuntimeLibrary(linker::configuredWindowsRuntimeLibrary());
    std::vector<linker::ExternalImportModule> externalImports = collectExternalImports(*compilation.oopMirModel());
    ExternalImportListBuilder externalImportList(externalImports);
    for (const linker::ExternalImportModule &module : inheritedImports)
        for (const std::string &symbol : module.symbols)
            externalImportList.append(module.dllName, symbol);
    if (!validateSystemImportsWhenRequested(externalImports, error)) return false;
    if (!appendCppTlsAliasedFunctionImports(compilation, runtimeLibraries, externalImports, referenceError))
    {
        error << "nsc: error: C/C++ alias imports failed: " << referenceError << '\n';
        return false;
    }
    builder.setExternalImports(std::move(externalImports));
    builder.setExtraLinkLibraries(linkLibraries);
    return true;
}

bool buildDynamicLibraryProduct(const std::filesystem::path &destination,
                                const frontend::ProjectCompilation &compilation,
                                const llvm_backend::ProjectOopObjectBundle &objectBundle,
                                std::span<const std::string> exportSymbols,
                                std::vector<std::filesystem::path> &runtimeLibraries,
                                CppTlsRuntimeAliases &aliases,
                                llvm_backend::LlvmOptimizationLevel optimizationLevel,
                                llvm_backend::DebugInformationKind debugInformation,
                                linker::WindowsLibraryBuilder &builder, ArtifactPublisher &artifactPublisher,
                                DynamicLibraryPublication &publication, std::string &buildError,
                                std::vector<std::filesystem::path> &dynamicallyLoadedRuntimes, std::ostream &error)
{
    const bool publishPdb = debugInformation != llvm_backend::DebugInformationKind::None;
    if (!artifactPublisher.prepareDynamicLibrary(destination, publishPdb, publication, buildError))
    {
        error << "nsc: error: DLL output preflight failed: " << buildError << '\n';
        return false;
    }
    if (!measureDriverPhase("dynamic-library-build",
                            [&]
                            {
                                return builder.buildDynamicObjects(objectBundle.objectFiles(),
                                                                   objectBundle.combinedLlvmText(), exportSymbols,
                                                                   publication.stage, publication.importLibraryStage,
                                                                   optimizationLevel, debugInformation, buildError);
                            }))
    {
        error << "nsc: error: NativeSharp DLL generation failed: " << buildError << '\n';
        return false;
    }
    std::string referenceError;
    dynamicallyLoadedRuntimes.clear();
    if (!appendReferencedCppRuntimes(compilation, builder.dynamicLibraryInfo(), runtimeLibraries, dynamicallyLoadedRuntimes, referenceError))
    {
        error << "nsc: error: C/C++ runtime selection failed: " << referenceError << '\n';
        return false;
    }
    if (!computeCppTlsRuntimeAliases(compilation, dynamicallyLoadedRuntimes, runtimeLibraries,
                                     builder.dynamicLibraryInfo(), aliases, referenceError))
    {
        error << "nsc: error: C/C++ runtime alias selection failed: " << referenceError << '\n';
        return false;
    }
    if (!validateCppRuntimeDestinations(compilation, runtimeLibraries, aliases,
                                        destination.parent_path(), referenceError))
    {
        error << "nsc: error: C/C++ runtime output preflight failed: " << referenceError << '\n';
        return false;
    }
    if (!verifyLinkedRuntimeLibraries(runtimeLibraries, builder.dynamicLibraryInfo(), publication.stage,
                                      dynamicallyLoadedRuntimes, referenceError))
    {
        error << "nsc: error: precompiled DLL/import-library mismatch: " << referenceError << '\n';
        return false;
    }
    interop::CHeaderGenerator headerGenerator;
    std::string headerError;
    if (!measureDriverPhase("host-header", [&]
                            { return headerGenerator.writeHeader(compilation, publication.headerStage, headerError); }))
    {
        error << "nsc: error: Stage 48.1 DLL C header generation failed: " << headerError << '\n';
        return false;
    }
    std::string metadataError;
    if (!measureDriverPhase(
            "library-metadata",
            [&] { return writeVerifiedLibraryMetadata(compilation, publication.metadataStage, metadataError); }))
    {
        error << "nsc: error: Stage 48.2 DLL metadata generation failed: " << metadataError << '\n';
        return false;
    }
    publishPrecompiledSnapshot(compilation, publication.metadataStage);
    return true;
}

bool commitDynamicLibraryProduct(const std::filesystem::path &destination,
                                 const frontend::ProjectCompilation &compilation,
                                 std::span<const std::filesystem::path> runtimeLibraries,
                                 std::span<const std::filesystem::path> dynamicallyLoadedRuntimes,
                                 const CppTlsRuntimeAliases &aliases, bool publishPdb,
                                 ArtifactPublisher &artifactPublisher, DynamicLibraryPublication &publication,
                                 std::string &buildError, std::vector<std::filesystem::path> &packagedRuntimes,
                                 std::ostream &error)
{
    std::string referenceError;
    if (!packageRuntimeClosure(runtimeLibraries, dynamicallyLoadedRuntimes, aliases, publication.stage,
                               packagedRuntimes, referenceError))
    {
        removePackagedFiles(packagedRuntimes);
        error << "nsc: error: runtime packaging failed: " << referenceError << '\n';
        return false;
    }
    bool protectExistingRuntimes = false;
    if (!validatePackagedCppRuntimeDestinations(compilation, runtimeLibraries, packagedRuntimes,
                                                destination.parent_path(), protectExistingRuntimes, referenceError))
    {
        removePackagedFiles(packagedRuntimes);
        error << "nsc: error: C/C++ runtime output preflight failed: " << referenceError << '\n';
        return false;
    }
    if (publishPdb && !artifactPublisher.addDynamicLibraryPdb(publication, buildError))
    {
        error << "nsc: error: DLL PDB output preflight failed: " << buildError << '\n';
        return false;
    }
    if (!artifactPublisher.addRuntimeArtifacts(destination.parent_path(), packagedRuntimes, buildError, protectExistingRuntimes))
    {
        error << "nsc: error: DLL runtime output preflight failed: " << buildError << '\n';
        return false;
    }
    if (!artifactPublisher.commit(buildError))
    {
        error << "nsc: error: DLL publication failed: " << buildError << '\n';
        return false;
    }
    return true;
}

void printDynamicLibraryGenerationResult(const llvm_backend::ProjectOopObjectBundle &objectBundle,
                                         const linker::WindowsLibraryBuilder &builder,
                                         const DynamicLibraryPublication &publication,
                                         llvm_backend::LlvmOptimizationLevel optimizationLevel,
                                         llvm_backend::DebugInformationKind debugInformation,
                                         std::size_t linkLibraryCount, std::size_t packagedRuntimeCount,
                                         std::ostream &output)
{
    output << "project OOP DLL emission: ok\n"
           << "format: PE32+ DLL\n"
           << "machine: AMD64 (0x8664)\n"
           << "optimization: " << llvm_backend::llvmOptimizationLevelName(optimizationLevel) << '\n'
           << "debug-information: " << llvm_backend::debugInformationKindName(debugInformation) << '\n'
           << "code-units: " << objectBundle.codeUnitCount() << '\n'
           << "artifact-cache-hits: " << objectBundle.cacheHitCount() << '\n'
           << "artifact-cache-misses: " << objectBundle.cacheMissCount() << '\n'
           << "program-database: "
           << (debugInformation == llvm_backend::DebugInformationKind::None
                   ? "none"
                   : pathToUtf8(publication.pdbDestination))
           << '\n'
           << "linked-libraries: " << linkLibraryCount << '\n'
           << "packaged-runtimes: " << packagedRuntimeCount << '\n'
           << "import-library: " << pathToUtf8(publication.importLibraryDestination) << '\n'
           << "host-header: " << pathToUtf8(publication.headerDestination) << '\n'
           << "library-metadata: " << pathToUtf8(publication.metadataDestination) << '\n'
           << "exports: " << builder.dynamicLibraryInfo().exportedSymbols.size() << '\n';
    for (const std::string &symbol : builder.dynamicLibraryInfo().exportedSymbols)
        output << "  " << symbol << '\n';
    output << "exception-directory-rva: " << builder.dynamicLibraryInfo().exceptionDirectoryRva << '\n'
           << "exception-directory-size: " << builder.dynamicLibraryInfo().exceptionDirectorySize << '\n'
           << "clr-header-rva: " << builder.dynamicLibraryInfo().clrDirectoryRva << '\n';
    if (activeExecutionScope != nullptr && activeExecutionScope->reportTiming)
        appendCodeUnitTelemetry(output, objectBundle);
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
    addCompilationProductIdentity(
        *manifest, "dynamic-library", pathFromUtf8(outputPath));
    addCompilationCodegenIdentity(
        *manifest, optimizationLevel, debugInformation,
        debugPrefixMaps, linkTimeOptimization);
    addCompilationLinkIdentity(
        *manifest, false, linker::WindowsExecutableSubsystem::Console,
        extraLinkLibraries, selectedLinker);
    frontend::ProjectCompilation compilation;
    compilation.setReceiverRequiresThinLtoSidecar(
        llvm_backend::ProjectOopObjectGenerator::thinLtoRuns(linkTimeOptimization, optimizationLevel));
    bool restored = false;
    if (!prepareDynamicLibraryProject(
            inputPath, *manifest, compilation, restored, error))
        return ExitCode::CompilationError;
    if (restored)
    {
        output << manifest->bundleLookup().resultOutput;
        return ExitCode::Success;
    }

    std::vector<std::string> exportSymbols;
    if (!collectDynamicLibraryExports(compilation, exportSymbols, error))
        return ExitCode::CompilationError;
    std::string codeGenerationError;
    ThinLtoLibraryLinking thinLtoLibraries;
    if (!thinLtoLibraries.collect(
            compilation, linkTimeOptimization, optimizationLevel, debugInformation, codeGenerationError))
    {
        error << "nsc: error: " << codeGenerationError << '\n';
        return ExitCode::CompilationError;
    }
    // As for an executable, the link inputs come first so ThinLTO knows what to keep visible (item 50).
    // Igual que en un ejecutable, las entradas del enlace van primero para que ThinLTO sepa que dejar
    // visible (punto 50).
    const std::filesystem::path destination = pathFromUtf8(outputPath);
    std::vector<std::filesystem::path> linkLibraries;
    std::vector<std::filesystem::path> runtimeLibraries;
    linker::WindowsLibraryBuilder builder;
    builder.setLinkerSelection(selectedLinker);
    if (!prepareDynamicLibraryBuilder(compilation, extraLinkLibraries, linkLibraries, runtimeLibraries, builder, error))
        return ExitCode::CompilationError;
    std::optional<std::vector<std::string>> preservedSymbols =
        thinLtoLibraries.preservedSymbols(linkLibraries, exportSymbols);
    std::unique_ptr<llvm_backend::ProjectOopObjectBundle> objectBundle = generateProjectObjects(
        compilation, debugInformation, optimizationLevel, debugPrefixMaps, linkTimeOptimization, codeGenerationError,
        false, thinLtoLibraries.takeLibraries(), std::move(preservedSymbols));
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
    builder.setExtraLinkLibraries(linkLibraries);
    if (!rejectUnstartedCrtInitializers(objectBundle->objectFiles(), linkLibraries, false, error))
        return ExitCode::CompilationError;
    builder.setRemoveUnreferencedSections(objectBundle->thinLtoInternalized());

    std::string buildError;
    ArtifactPublisher artifactPublisher;
    DynamicLibraryPublication publication;
    CppTlsRuntimeAliases aliases;
    std::vector<std::filesystem::path> dynamicallyLoadedRuntimes;
    if (!buildDynamicLibraryProduct(destination, compilation, *objectBundle, exportSymbols, runtimeLibraries,
                                    aliases, optimizationLevel, debugInformation, builder, artifactPublisher, publication,
                                    buildError, dynamicallyLoadedRuntimes, error))
    {
        explainMissingCppSymbols(compilation, objectBundle->objectFiles(), linkLibraries, error);
        return ExitCode::CompilationError;
    }

    const bool publishPdb = debugInformation != llvm_backend::DebugInformationKind::None;
    std::vector<std::filesystem::path> packagedRuntimes;
    if (!commitDynamicLibraryProduct(destination, compilation, runtimeLibraries, dynamicallyLoadedRuntimes, aliases,
                                     publishPdb, artifactPublisher, publication, buildError, packagedRuntimes, error))
        return ExitCode::CompilationError;
    addRuntimeBundleOutputs(*manifest, packagedRuntimes, runtimeLibraries, aliases);
    std::ostringstream resultOutput;
    printDynamicLibraryGenerationResult(*objectBundle, builder, publication, optimizationLevel, debugInformation,
                                        linkLibraries.size(), packagedRuntimes.size(), resultOutput);
    thinLtoLibraries.printResult(resultOutput);
    manifest->setBundleResultOutput(resultOutput.str());
    publishCompilationBundle(*manifest);
    output << resultOutput.str();
    return ExitCode::Success;
}
} // namespace nativesharp::driver
