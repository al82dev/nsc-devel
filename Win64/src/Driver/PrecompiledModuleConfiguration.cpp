#include "Internal/CompilationInputManifestFactory.h"
#include "Internal/DriverInternal.h"
#include "../Compilation/Internal/ManifestIdentity.h"

#include "nativesharp/Compilation/FileDigestCache.h"
#include "nativesharp/Compilation/PrecompiledProjectPreparation.h"
#include "nativesharp/Compilation/PrecompiledProductSidecarPath.h"
#include "nativesharp/LLVM/ThinLtoLibrarySidecarCodec.h"
#include "nativesharp/Linker/LldLinker.h"
#include "nativesharp/Linker/WindowsRuntimeImports.h"
#include "nativesharp/Linker/WindowsRuntimeLibrary.h"
#include "nativesharp/Interop/CppBinaryDependencies.h"
#include "nativesharp/Basic/Sha256.h"
#if defined(NSC_ENABLE_CPP_INTEROP)
#include "nativesharp/Frontend/CppDiagnosticAdapter.h"
#include "nativesharp/Interop/CppNamespaceInventory.h"
#include "nativesharp/Interop/CppSemanticFunctionGroups.h"
#include "nativesharp/Interop/CppSemanticInventory.h"
#include "nativesharp/Interop/CppSemanticFunction.h"
#include "nativesharp/Interop/CppSemanticRecord.h"
#include "nativesharp/Interop/CppVariadicAbiReconciliation.h"
#include "../Interop/Internal/CppCRecordMetadataCodec.h"
#include "../Interop/Cpp/CppPathTokens.h"
#endif

#include <algorithm>
#include <atomic>
#include <iostream>
#include <memory>
#include <mutex>
#include <string>
#include <system_error>
#include <unordered_set>
#include <vector>

namespace nativesharp::driver
{
std::optional<compilation::CompilationInputManifest>
loadCompilationInputManifest(const std::filesystem::path& projectFile, std::string& error)
{
    if (activeExecutionScope != nullptr && activeExecutionScope->preparedInputManifest != nullptr &&
        foldedPathKey(activeExecutionScope->preparedInputManifest->projectGraph().rootProjectFile()) ==
            foldedPathKey(projectFile))
    {
        compilation::CompilationInputManifest manifest = std::move(*activeExecutionScope->preparedInputManifest);
        activeExecutionScope->preparedInputManifest = nullptr;
        return manifest;
    }
    const CompilationJobPolicy* const jobs = activeCompilationJobPolicy();
    compilation::ProjectLoader& projectLoader = activeProjectLoader();
    const compilation::ProjectLoadOptions loadOptions = activeProjectLoadOptions();
    compilation::ProjectGraphLoader loader(
        jobs != nullptr ? jobs->effectiveJobs() : 1,
        [&projectLoader, loadOptions](const std::filesystem::path& path, std::string& loadError)
        {
            return projectLoader.load(path, loadOptions, loadError);
        },
        {}, activeExecutionScope != nullptr ? &activeExecutionScope->compilationLifetime.workerPool() : nullptr);
    std::optional<compilation::ProjectGraph> graph = measureDriverPhase("project-graph",
                                                                        [&]
                                                                        {
                                                                            return loader.load(projectFile, error);
                                                                        });
    if (!graph.has_value())
    {
        return std::nullopt;
    }
    return createCompilationInputManifest(std::move(*graph), std::move(loadOptions));
}

void addCompilationProductIdentity(compilation::CompilationInputManifest& manifest, std::string_view productKind,
                                   const std::filesystem::path& outputPath)
{
    manifest.addIdentityField("product", std::string(productKind));
    manifest.setBundleProductKind(std::string(productKind));
    if (!outputPath.empty())
    {
        // EN: T08-002: UTF-8, like every other path in the manifest. The narrow conversion used before
        //     threw for names the active code page cannot represent (a combining accent).
        // ES: T08-002: UTF-8, como las demás rutas del manifiesto. La conversión estrecha anterior
        //     lanzaba una excepción con nombres que la página de códigos activa no representa.
        manifest.addIdentityField("output-name", pathToUtf8(outputPath.filename()));
        manifest.setBundleOutputPath(outputPath);
        if (productKind == "static-library" || productKind == "dynamic-library")
        {
            std::filesystem::path header = outputPath;
            header.replace_extension(".h");
            manifest.addRequiredBundleOutput(std::move(header));
            std::filesystem::path metadata = outputPath;
            metadata.replace_extension(".nsmeta");
            manifest.addRequiredBundleOutput(metadata);
            manifest.addRequiredBundleOutput(compilation::precompiledProductSidecarPath(metadata));
        }
        if (productKind == "library-metadata")
        {
            manifest.addRequiredBundleOutput(compilation::precompiledProductSidecarPath(outputPath));
        }
        if (productKind == "dynamic-library")
        {
            std::filesystem::path importLibrary = outputPath;
            importLibrary.replace_extension(".lib");
            if (importLibrary == outputPath)
            {
                importLibrary += ".import.lib";
            }
            manifest.addRequiredBundleOutput(std::move(importLibrary));
        }
    }
}

void addCompilationCodegenIdentity(compilation::CompilationInputManifest& manifest,
                                   llvm_backend::LlvmOptimizationLevel optimizationLevel,
                                   llvm_backend::DebugInformationKind debugInformation,
                                   std::span<const llvm_backend::DebugPrefixMap> debugPrefixMaps,
                                   llvm_backend::LinkTimeOptimizationMode linkTimeOptimization)
{
    manifest.addIdentityField("optimization", std::string(llvm_backend::llvmOptimizationLevelName(optimizationLevel)));
    manifest.addIdentityField("debug-information",
                              std::string(llvm_backend::debugInformationKindName(debugInformation)));
    manifest.addIdentityField("link-time-optimization",
                              std::string(llvm_backend::linkTimeOptimizationModeName(linkTimeOptimization)));
    for (std::size_t index = 0; index < debugPrefixMaps.size(); ++index)
    {
        const std::string prefix = "debug-prefix-" + std::to_string(index);
        manifest.addIdentityField(prefix + "-source", pathToUtf8(debugPrefixMaps[index].sourcePrefix));
        manifest.addIdentityField(prefix + "-replacement", pathToUtf8(debugPrefixMaps[index].replacementPrefix));
    }
    // A static library with real ThinLTO publishes its sidecar, so restoring the bundle requires it
    // (optimization part 2, item 48). Una biblioteca estatica con ThinLTO real publica su sidecar, asi
    // que restaurar el bundle lo exige (parte 2, punto 48).
    if (manifest.bundleProductKind() == "static-library" &&
        llvm_backend::ProjectOopObjectGenerator::thinLtoRuns(linkTimeOptimization, optimizationLevel) &&
        !linker::configuredWindowsRuntimeLibrary().empty() && !manifest.requiredBundleOutputNames().empty())
    {
        manifest.addRequiredBundleOutput(
            llvm_backend::ThinLtoLibrarySidecarCodec::pathFor(manifest.requiredBundleOutputNames().front()));
    }
    if (debugInformation != llvm_backend::DebugInformationKind::None)
    {
        manifest.addIdentityField("debug-source-root", pathToUtf8(manifest.rootDirectory()));
        if ((manifest.bundleProductKind() == "executable" || manifest.bundleProductKind() == "dynamic-library") &&
            !manifest.requiredBundleOutputNames().empty())
        {
            std::filesystem::path pdb = manifest.requiredBundleOutputNames().front();
            pdb.replace_extension(".pdb");
            manifest.addRequiredBundleOutput(std::move(pdb));
        }
    }
}

namespace
{
/// EN: Adds one file read by the link step to the bundle identity: `role` names it as an
///     identity field and the file itself becomes a manifest input, so the identity covers its
///     size and SHA-256 (served by the input digest cache on repeated builds).
///     Parameters: `manifest`, the identity being built; `role`, a stable field suffix such as
///     "linker"; `path`, the file the link step would use, empty when it was not found.
///     Effects: a missing file is recorded as "unavailable" instead of failing here; the link
///     step itself still reports the real error when the bundle misses.
///     Why: a restored bundle replaces the link step, so its key must change whenever the
///     linker or a toolchain file it reads changes (2026-10-24: a new NSLink was never run
///     for unchanged sources).
/// ES: Agrega a la identidad del bundle un archivo que lee el paso de enlace: `role` lo nombra
///     como campo de identidad y el archivo se vuelve entrada del manifiesto, de modo que la
///     identidad cubre su tamano y su SHA-256 (con el cache de digests en builds repetidos).
///     Parametros: `manifest`, la identidad en construccion; `role`, un sufijo estable como
///     "linker"; `path`, el archivo que usaria el enlace, vacio si no se encontro.
///     Efectos: un archivo ausente se registra como "unavailable" en vez de fallar aqui; el
///     paso de enlace sigue reportando el error real cuando el bundle falla.
///     Motivo: un bundle restaurado sustituye al enlace, asi que su llave debe cambiar cuando
///     cambia el linker o un archivo del toolchain que lee (2026-10-24: un NSLink nuevo no se
///     ejecutaba con fuentes sin cambios).
void addLinkToolInput(compilation::CompilationInputManifest& manifest, const std::string& role,
                      const std::filesystem::path& path)
{
    std::error_code filesystemError;
    if (path.empty() || !std::filesystem::is_regular_file(path, filesystemError) || filesystemError)
    {
        manifest.addIdentityField("link-tool-" + role, "unavailable");
        return;
    }
    // EN: UTF-8 for the same reason as "output-name" (T08-002). ES: UTF-8 por la misma razon que "output-name".
    manifest.addIdentityField("link-tool-" + role, pathToUtf8(path.filename()));
    manifest.addInputFile(path);
}
} // namespace

/// EN: Adds the link tools of the manifest's product to its bundle identity, resolved exactly
///     as the link step resolves them: NSLink (NSC_LINKER, beside nsc.exe, PATH), the
///     librarian for static libraries and DLLs, the configured Windows runtime library, and
///     the canonical Windows import libraries for executables and DLLs.
///     Precondition: addCompilationProductIdentity already set the bundle product kind.
/// ES: Agrega a la identidad del bundle las herramientas de enlace del producto, resueltas igual
///     que las resuelve el enlace: NSLink (NSC_LINKER, junto a nsc.exe, PATH), el
///     bibliotecario para bibliotecas estaticas y DLLs, la biblioteca de runtime de Windows
///     configurada y las import libraries canonicas de Windows para ejecutables y DLLs.
///     Precondicion: addCompilationProductIdentity ya fijo el tipo de producto del bundle.
void addCompilationLinkToolIdentity(compilation::CompilationInputManifest& manifest, std::string_view linkerSelection)
{
    const std::string product(manifest.bundleProductKind());
    std::string linkerError;
    const std::unique_ptr<linker::LldLinker> linkTool =
        linker::LldLinker::discoverSelected(linkerSelection, linkerError);
    addLinkToolInput(manifest, "linker", linkTool != nullptr ? linkTool->executablePath() : std::filesystem::path());
    if (product == "static-library" || product == "dynamic-library")
    {
        addLinkToolInput(manifest, "librarian",
                         linkTool != nullptr ? linkTool->librarianExecutablePath() : std::filesystem::path());
    }
    addLinkToolInput(manifest, "runtime-library", linker::configuredWindowsRuntimeLibrary());
    if (product == "static-library")
    {
        return;
    }
    std::vector<std::filesystem::path> importLibraries;
    std::string importError;
    if (!linker::findCanonicalWindowsImportLibraries(importLibraries, importError))
    {
        manifest.addIdentityField("link-tool-import-libraries", "unavailable");
        return;
    }
    for (std::size_t index = 0; index < importLibraries.size(); ++index)
    {
        addLinkToolInput(manifest, "import-library-" + std::to_string(index), importLibraries[index]);
    }
}

void addCompilationLinkIdentity(compilation::CompilationInputManifest& manifest, bool incrementalLink,
                                linker::WindowsExecutableSubsystem subsystem,
                                std::span<const std::filesystem::path> extraLinkLibraries,
                                std::string_view linkerSelection)
{
    manifest.addIdentityField("incremental-link", incrementalLink ? "true" : "false");
    manifest.addIdentityField("subsystem", std::string(subsystemDisplayName(subsystem)));
    if (incrementalLink && !manifest.requiredBundleOutputNames().empty())
    {
        manifest.addRequiredBundleOutput(manifest.requiredBundleOutputNames().front() + ".nslinc");
    }
    for (std::size_t index = 0; index < extraLinkLibraries.size(); ++index)
    {
        manifest.addInputFile(extraLinkLibraries[index]);
        manifest.addIdentityField("extra-link-library-" + std::to_string(index),
                                  pathToUtf8(extraLinkLibraries[index].filename()));
    }
    // EN: Freeze DEC-13: a bundle built without the host-DLL check must not satisfy a build that
    //     asks for it. The field exists only when requested, so default identities do not change.
    // ES: Congelamiento DEC-13: un bundle construido sin la comprobacion contra DLL del host no
    //     debe satisfacer una compilacion que la pide. El campo solo existe cuando se pide, asi que
    //     las identidades por defecto no cambian.
    if (activeExecutionScope != nullptr && activeExecutionScope->validateSystemImports)
    {
        manifest.addIdentityField("validate-system-imports", "true");
    }
    // T15: a product started through the C runtime has another entry. / Un producto con otra entrada.
    if (activeExecutionScope != nullptr && activeExecutionScope->crtStartup)
    {
        manifest.addIdentityField("crt-startup", "true");
    }
    addCompilationLinkToolIdentity(manifest, linkerSelection);
}

namespace
{
/// EN: Calculates the manifest identity from the closed project graph and looks up a verified
///     compilation bundle for it.
///     Parameters: `manifest`, whose graph inputs, identity and bundle lookup are filled;
///     `compilation`, whose metadata repository supplies reference digests; `closedGraph`, the
///     graph after the precompiled dependency closure; `deferrable`, true when the caller
///     restores a verified bundle instead of compiling; `skipMaterialization` becomes true
///     exactly when `deferrable` and the bundle is verified; `error`, the failure text.
///     Returns false on an identity or cache I/O failure. Effects: may quarantine a corrupt bundle
///     entry (inside CompilationBundleCache) and writes the `compilation-bundle-cache:` report
///     line under --time.
///     Why: this used to run after the precompiled modules were materialized; running it first
///     lets a verified hit skip that work (audit 2026-10-22).
/// ES: Calcula la identidad del manifiesto desde el grafo cerrado y busca un bundle de compilacion
///     verificado para ella.
///     Parametros: `manifest`, al que se agregan entradas del grafo, identidad y busqueda;
///     `compilation`, cuyo repositorio de metadata da los digests de referencias; `closedGraph`, el grafo despues de la
///     clausura precompilada; `deferrable`, true cuando el llamador restaura un bundle verificado
///     en vez de compilar; `skipMaterialization` queda en true exactamente cuando `deferrable` y
///     el bundle esta verificado; `error`, el texto de falla.
///     Retorno: false ante una falla de identidad o de E/S del cache. Efectos: puede poner en
///     cuarentena una entrada corrupta (dentro de CompilationBundleCache) y escribe la linea
///     `compilation-bundle-cache:` con --time.
///     Motivo: antes esto corria despues de materializar los modulos precompilados; correrlo antes
///     permite que un acierto verificado omita ese trabajo (auditoria 2026-10-22).
// Capture sibling runtime dependencies before lookup: packaging discovers the same
// closure later, so a bundle must change when a sibling appears, disappears or changes.
bool addCppRuntimeClosureInputs(compilation::CompilationInputManifest& manifest,
                                std::vector<std::filesystem::path> pending)
{
    std::unordered_set<std::string> seen;
    for (std::size_t index = 0; index < pending.size(); ++index)
    {
        const auto runtime = pending[index].lexically_normal();
        if (!seen.insert(foldedPathKey(runtime)).second)
        {
            continue;
        }
        linker::PeExecutableVerifier verifier;
        if (!verifier.verifyDynamicLibrary(runtime))
        {
            return false;
        }
        manifest.addInputFile(runtime);
        for (const auto& imported : verifier.info().importedLibraries)
        {
            const auto leaf = pathFromUtf8(imported);
            if (leaf.empty() || leaf != leaf.filename() || leaf.has_root_name())
            {
                return false;
            }
            const auto sibling = (runtime.parent_path() / leaf).lexically_normal();
            std::error_code ec;
            const bool present = std::filesystem::is_regular_file(sibling, ec);
            if (ec && ec != std::errc::no_such_file_or_directory && ec != std::errc::not_a_directory)
            {
                return false;
            }
            manifest.addIdentityField("cpp-runtime-sibling:" + foldedPathKey(sibling), present ? "present" : "absent");
            if (present)
            {
                pending.push_back(sibling);
            }
        }
    }
    return true;
}

bool lookupCompilationBundle(compilation::CompilationInputManifest& manifest, frontend::ProjectCompilation& compilation,
                             const compilation::ProjectGraph& closedGraph, bool deferrable, bool cppInputsComplete,
                             const std::vector<std::pair<std::string, std::size_t>>& cppSessionOwners,
                             bool& skipMaterialization, std::string& error)
{
    manifest.addProjectGraphInputs(closedGraph);
    manifest.addIdentityField("receiver-contract-guards", std::string(compilation.receiverProductIdentity()));
    compilation::CompilationBundleCache bundleCache;
    const llvm_backend::CompilationArtifactCache* const artifactCache = llvm_backend::activeCompilationArtifactCache();
    // Only the bundle cache uses the identity. Without it the inputs are not hashed: the lookup
    // below reports the cache as disabled and the sources are read again by the syntax phase.
    for (const auto& project : closedGraph.projects())
    {
        if (project.cppLibraryReferences().empty())
        {
            continue;
        }
        const auto owner = std::make_pair(foldedPathKey(project.projectFile()), project.cppLibraryReferences().size());
        if (std::find(cppSessionOwners.begin(), cppSessionOwners.end(), owner) == cppSessionOwners.end())
        {
            cppInputsComplete = false;
        }
    }
    if (artifactCache != nullptr && artifactCache->enabled() && cppInputsComplete)
    {
        interop::LibraryMetadataCodec codec;
        std::vector<std::filesystem::path> cppRuntimeRoots;
        for (const auto& project : closedGraph.projects())
        {
            for (const auto& reference : project.cppLibraryReferences())
            {
                if (!reference.runtimePath.empty())
                {
                    cppRuntimeRoots.push_back(reference.runtimePath);
                }
            }
            for (const auto& reference : project.libraryReferences())
            {
                const auto metadata = compilation.libraryMetadataRepository().decode(
                    reference.metadataPath,
                    [&codec](std::span<const std::uint8_t> bytes, interop::LibraryMetadata& model,
                             std::string& decodeError)
                    {
                        return codec.read(bytes, model, decodeError);
                    },
                    error);
                if (!metadata)
                {
                    return false;
                }
                if (!metadata->cppBinaryDependencies.empty())
                {
                    std::vector<interop::ResolvedCppBinaryDependency> dependencies;
                    if (!interop::resolveCppBinaryMetadataDependencies(
                            metadata->cppBinaryDependencies, reference.metadataPath.parent_path(), dependencies, error))
                    {
                        return false;
                    }
                    for (const auto& dependency : dependencies)
                    {
                        manifest.addInputFile(dependency.libraryPath);
                        if (!dependency.runtimePath.empty())
                        {
                            manifest.addInputFile(dependency.runtimePath);
                            cppRuntimeRoots.push_back(dependency.runtimePath);
                        }
                    }
                }
            }
        }
        if (addCppRuntimeClosureInputs(manifest, std::move(cppRuntimeRoots)))
        {
            manifest.setCppSessionInputsCaptured();
            bundleCache.setRoot(artifactCache->root() / "compilation-bundles");
            manifest.setInputDigestCacheRoot(artifactCache->root() / "input-digests");
            auto* pool =
                activeExecutionScope != nullptr ? &activeExecutionScope->compilationLifetime.workerPool() : nullptr;
            if (!compilation::ManifestIdentity::calculate(manifest, compilation.libraryMetadataRepository(), pool,
                                                          error))
            {
                return false;
            }
        }
    }
    compilation::CompilationBundleLookup lookup;
    if (!bundleCache.lookup(manifest.identity(), lookup, error))
    {
        return false;
    }
    bool hit = false;
    if (!bundleCache.verify(manifest.identity(), manifest.bundleOutputDirectory(), manifest.requiredBundleOutputNames(),
                            lookup, hit, error))
    {
        return false;
    }
    if (activeExecutionScope != nullptr && activeExecutionScope->reportTiming)
    {
        activeExecutionScope->output << "compilation-bundle-cache: "
                                     << compilation::compilationBundleMissReasonName(lookup.reason);
        if (!lookup.detail.empty())
        {
            activeExecutionScope->output << " detail=" << lookup.detail;
        }
        activeExecutionScope->output << '\n';
    }
    skipMaterialization = deferrable && hit;
    manifest.setBundleLookup(std::move(lookup));
    return true;
}

#if defined(NSC_ENABLE_CPP_INTEROP)
struct ExpectedCppSessionEntry final
{
    std::string ownerKey;
    std::size_t referenceIndex = 0;
    std::string optionsIdentity;
    std::string virtualInputPathKey;
    // AB0 I3 (T152): this machine's prefixes for the session, to resolve the symbolic sources of its record.
    interop::CppPathTokens tokens;
};

// AB0 S2 (T042): the options identity stored in and checked against .cppdeps. It is the session configuration
// identity minus the fields that cannot change what the headers mean:
// - workingDirectory, when no path of the session is relative. It is the process current directory
//   (CompilerSession.cpp), so building the same project from another directory missed the sidecar. Clang runs with
//   -nostdinc and explicit -resource-dir/-isystem/-I (ClangInvocationBuilder.cpp), and quoted includes resolve
//   against the including file, so with absolute paths the current directory selects no file.
// Every other field stays: language, standard, target, CPU, volatile mode, RTTI, exceptions, runtime library,
// macros, input, resource directory and include paths all change which files are read or how they are parsed.
// driverReferencePath stays too: its file name can select the Clang driver mode; T142/T143 deal with it.
bool cppSessionHasRelativePath(const interop::CppSessionOptions& options)
{
    if (options.driverReferencePath.is_relative() || options.resourceDirectory.is_relative())
    {
        return true;
    }
    for (const auto& include : options.includePaths)
    {
        if (include.path.is_relative())
        {
            return true;
        }
    }
    if (const auto* file = std::get_if<interop::CppFileInput>(&options.input))
    {
        return file->path.is_relative();
    }
    return std::get<interop::CppBufferInput>(options.input).virtualPath.is_relative();
}

std::string cppDepsOptionsIdentity(const interop::CppSessionOptions& options)
{
    if (cppSessionHasRelativePath(options))
    {
        return interop::cppSessionConfigurationIdentity(options);
    }
    interop::CppSessionOptions withoutWorkingDirectory = options;
    withoutWorkingDirectory.workingDirectory.clear();
    return interop::cppSessionConfigurationIdentity(withoutWorkingDirectory);
}

std::string computeCppDepsOptionsKey(const compilation::ProjectGraph& graph,
                                     const interop::CppProjectSessionEnvironment& environment,
                                     std::vector<ExpectedCppSessionEntry>& expected)
{
    expected.clear();
    // AB0 S2 (T042): v2, because the options identity no longer includes the working directory (see above).
    std::string material = "nsc-cppdeps-v2\n";
    for (const auto& project : graph.projects())
    {
        const auto& references = project.cppLibraryReferences();
        if (references.empty())
        {
            continue;
        }
        const std::string owner = foldedPathKey(project.projectFile());
        for (std::size_t index = 0; index < references.size(); ++index)
        {
            const interop::CppSessionOptions options =
                interop::buildCppLibraryReferenceOptions(references[index], environment);
            const std::string identity = cppDepsOptionsIdentity(options);
            std::string virtualInputPathKey;
            if (const auto* bufferInput = std::get_if<interop::CppBufferInput>(&options.input))
            {
                virtualInputPathKey = foldedPathKey(bufferInput->virtualPath);
            }
            material += owner;
            material.push_back('\t');
            material += std::to_string(index);
            material.push_back('\t');
            material += identity;
            material.push_back('\n');
            expected.push_back({owner, index, identity, std::move(virtualInputPathKey),
                                interop::CppPathTokens::fromSessionOptions(options)});
        }
    }
    if (expected.empty())
    {
        return {};
    }
    const auto bytes =
        std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(material.data()), material.size());
    return basic::sha256Hex(basic::sha256(bytes));
}

// AB0 S2 (T026): one "trace <kind> <reason> [<detail>]" line of the --time report, so a .cppdeps miss or an
// incomplete capture says why instead of failing silently.
void traceCppDeps(std::string_view kind, std::string_view reason, std::string_view detail)
{
    if (activeExecutionScope == nullptr || !activeExecutionScope->reportTiming)
    {
        return;
    }
    std::ostream& output = activeExecutionScope->output;
    output << "trace " << kind << ' ' << reason;
    if (!detail.empty())
    {
        output << ' ' << detail;
    }
    output << '\n';
}

bool tryResolveCachedCppInputs(compilation::CompilationInputManifest& manifest,
                               const llvm_backend::CompilationArtifactCache& artifactCache,
                               const interop::CppProjectSessionEnvironment& environment,
                               driver::CompilationWorkerPool* workerPool,
                               std::vector<std::pair<std::string, std::size_t>>& cppSessionOwners)
{
    std::vector<ExpectedCppSessionEntry> expected;
    const std::string optionsKey = computeCppDepsOptionsKey(manifest.projectGraph(), environment, expected);
    if (optionsKey.empty() || expected.empty())
    {
        traceCppDeps("cppdeps-miss", "empty-key", "no-cpp-library-references");
        return false;
    }

    compilation::CompilationBundleCache bundleCache;
    bundleCache.setRoot(artifactCache.root() / "compilation-bundles");
    std::vector<compilation::CppSessionDependencyRecord> records;
    if (!bundleCache.loadCppDeps(optionsKey, records))
    {
        traceCppDeps("cppdeps-miss", "no-entry", "key=" + optionsKey);
        return false;
    }
    if (records.size() != expected.size())
    {
        traceCppDeps("cppdeps-miss", "record-count",
                     "stored=" + std::to_string(records.size()) + " expected=" + std::to_string(expected.size()));
        return false;
    }
    for (std::size_t i = 0; i < records.size(); ++i)
    {
        // AB0 S2 (T029): one trace per field of the record that differs from what this build expects.
        const std::string recordTag = "record=" + std::to_string(i);
        bool recordDiffers = false;
        if (records[i].ownerKey != expected[i].ownerKey)
        {
            traceCppDeps("cppdeps-miss", "owner",
                         recordTag + " field=owner-key stored=" + records[i].ownerKey +
                             " expected=" + expected[i].ownerKey);
            recordDiffers = true;
        }
        if (records[i].referenceIndex != expected[i].referenceIndex)
        {
            traceCppDeps("cppdeps-miss", "owner",
                         recordTag + " field=reference-index stored=" + std::to_string(records[i].referenceIndex) +
                             " expected=" + std::to_string(expected[i].referenceIndex));
            recordDiffers = true;
        }
        if (records[i].optionsIdentity != expected[i].optionsIdentity)
        {
            traceCppDeps("cppdeps-miss", "options-identity",
                         recordTag + " owner=" + expected[i].ownerKey + " stored=" + records[i].optionsIdentity +
                             " expected=" + expected[i].optionsIdentity);
            recordDiffers = true;
        }
        if (recordDiffers)
        {
            return false;
        }
        if (records[i].sources.empty())
        {
            // AB0 S2 (T030): a record without sources cannot prove its headers are unchanged.
            traceCppDeps("cppdeps-miss", "empty-sources", recordTag + " owner=" + records[i].ownerKey);
            return false;
        }
    }

    struct UniqueSourceCheck
    {
        std::filesystem::path path;
        std::uintmax_t expectedSize = 0;
        std::string expectedSha256;
    };

    std::vector<UniqueSourceCheck> uniqueSources;
    std::unordered_map<std::string, std::size_t> seenPaths;
    for (std::size_t recIdx = 0; recIdx < records.size(); ++recIdx)
    {
        const auto& record = records[recIdx];
        const std::string& virtualInputKey = expected[recIdx].virtualInputPathKey;
        for (const auto& source : record.sources)
        {
            // AB0 I3 (T152): a symbolic source (`<name>/rest`) resolves against this machine's prefixes; a name
            // this machine does not have is a miss.
            std::filesystem::path sourcePath = pathFromUtf8(source.utf8Path);
            if (!source.utf8Path.empty() && source.utf8Path.front() == '<')
            {
                const auto resolved = expected[recIdx].tokens.toReal(source.utf8Path);
                if (!resolved)
                {
                    traceCppDeps("cppdeps-miss", "unknown-prefix",
                                 "record=" + std::to_string(recIdx) + " path=" + source.utf8Path);
                    return false;
                }
                sourcePath = *resolved;
            }
            // AB0 T184: the virtual input is recognized on the resolved path; a symbolic record of the virtual
            // header group (`<winsdk>/.../__nsc_header_group.h`) did not match the real key and was checked on
            // disk as a missing file (T161, cppdeps-miss missing-file).
            if (source.mtimeTicks == 0 && !virtualInputKey.empty() && foldedPathKey(sourcePath) == virtualInputKey)
            {
                std::error_code existEc;
                if (!std::filesystem::exists(sourcePath, existEc) && !existEc)
                {
                    continue;
                }
            }
            const std::uintmax_t checkSize = source.diskSha256Hex.empty() ? source.size : source.diskSize;
            const std::string& checkSha256 = source.diskSha256Hex.empty() ? source.sha256Hex : source.diskSha256Hex;
            const auto [it, inserted] = seenPaths.emplace(source.utf8Path, uniqueSources.size());
            if (inserted)
            {
                uniqueSources.push_back({std::move(sourcePath), checkSize, checkSha256});
            }
            else if (uniqueSources[it->second].expectedSize != checkSize ||
                     uniqueSources[it->second].expectedSha256 != checkSha256)
            {
                // AB0 S2 (T031): two records claim different contents for the same path.
                traceCppDeps("cppdeps-miss", "contradictory-digest",
                             "record=" + std::to_string(recIdx) + " path=" + source.utf8Path);
                return false;
            }
        }
    }

    compilation::FileDigestCache digestCache;
    digestCache.setRoot(artifactCache.root() / "input-digests");
    std::atomic_bool allFresh = true;
    // AB0 S2 (T032): verifyOne may run on worker threads, so a failure is collected here as (reason, detail)
    // and traced from this thread once every check has finished.
    std::mutex missTracesMutex;
    std::vector<std::pair<std::string, std::string>> missTraces;
    const auto verifyOne = [&](std::size_t index)
    {
        if (!allFresh.load(std::memory_order_acquire))
        {
            return;
        }
        const auto& check = uniqueSources[index];
        std::error_code ec;
        if (!std::filesystem::is_regular_file(check.path, ec) || ec)
        {
            allFresh.store(false, std::memory_order_release);
            const std::lock_guard<std::mutex> lock(missTracesMutex);
            missTraces.emplace_back("missing-file", "path=" + pathToUtf8(check.path));
            return;
        }
        basic::Sha256Digest digest{};
        std::uintmax_t actualSize = 0;
        std::string hashError;
        const bool digested = digestCache.digest(check.path, digest, actualSize, hashError);
        if (!digested || actualSize != check.expectedSize || basic::sha256Hex(digest) != check.expectedSha256)
        {
            allFresh.store(false, std::memory_order_release);
            // AB0 S2 (T033): the file changed (or could not be hashed) since the sidecar was written.
            std::string detail = "path=" + pathToUtf8(check.path);
            if (!digested)
            {
                detail += " hash-error=" + hashError;
            }
            else
            {
                detail += " size=" + std::to_string(actualSize) + "/" + std::to_string(check.expectedSize);
            }
            const std::lock_guard<std::mutex> lock(missTracesMutex);
            missTraces.emplace_back("digest-mismatch", std::move(detail));
        }
    };
    if (workerPool != nullptr && workerPool->workerCount() > 1U && uniqueSources.size() > 1U)
    {
        for (std::size_t i = 0; i < uniqueSources.size(); ++i)
        {
            workerPool->submit(
                [&verifyOne, i](std::size_t)
                {
                    verifyOne(i);
                });
        }
        workerPool->wait();
    }
    else
    {
        for (std::size_t i = 0; i < uniqueSources.size(); ++i)
        {
            verifyOne(i);
        }
    }
    for (const auto& [reason, detail] : missTraces)
    {
        traceCppDeps("cppdeps-miss", reason, detail);
    }
    if (!allFresh.load(std::memory_order_acquire))
    {
        return false;
    }

    cppSessionOwners.clear();
    std::unordered_map<std::string, std::size_t> ownerCounts;
    std::vector<std::string> ownerOrder;
    for (const auto& record : records)
    {
        const auto [it, inserted] = ownerCounts.emplace(record.ownerKey, 0);
        if (inserted)
        {
            ownerOrder.push_back(record.ownerKey);
        }
        ++it->second;
        const std::string key = "clang-session:" + record.ownerKey + ":" + std::to_string(record.referenceIndex);
        manifest.addIdentityField(key + ":options", record.optionsIdentity);
        manifest.addIdentityField(key + ":preprocessing", record.preprocessingHex);
        for (const auto& source : record.sources)
        {
            manifest.addIdentityField(key + ":source:" + source.utf8Path,
                                      std::to_string(source.size) + ":" + source.sha256Hex);
        }
        if (!record.driverReferencePathUtf8.empty())
        {
            manifest.addInputFile(pathFromUtf8(record.driverReferencePathUtf8));
        }
    }
    for (const std::string& owner : ownerOrder)
    {
        cppSessionOwners.emplace_back(owner, ownerCounts[owner]);
    }
    manifest.setCppDependencySnapshot(optionsKey, std::move(records));
    return true;
}
#endif
} // namespace

/// EN: Prepares the precompiled project of `manifest` in `compilation` and looks up its bundle.
///     A verified bundle hit for a caller that restores outputs (one with required bundle
///     outputs) skips materializing the precompiled modules, which only a compilation would use.
///     Every caller with required outputs restores on a verified hit and never compiles; a
///     caller without required outputs keeps the previous full preparation. Returns false with
///     `error` on failure.
/// ES: Prepara el proyecto precompilado de `manifest` en `compilation` y busca su bundle. Un
///     acierto verificado para un llamador que restaura salidas (con salidas requeridas) omite
///     materializar los modulos precompilados, que solo usaria una compilacion. Todo llamador con
///     salidas requeridas restaura ante un acierto verificado y no compila; un llamador sin
///     salidas requeridas conserva la preparacion completa anterior. Devuelve false con `error`.
bool configurePrecompiledModules(compilation::CompilationInputManifest& manifest,
                                 frontend::ProjectCompilation& compilation, std::string& error,
                                 bool materializeDemandedSurface)
{
    bool hasCppReferences = false;
    for (const auto& project : manifest.projectGraph().projects())
    {
        hasCppReferences = hasCppReferences || !project.cppLibraryReferences().empty();
    }
#if defined(NSC_ENABLE_CPP_INTEROP)
    if (hasCppReferences &&
        (activeExecutionScope == nullptr || !activeExecutionScope->cppSessionEnvironment.has_value()))
    {
        error = "C/C++ project references require --cpp-clang-root";
        return false;
    }
#else
    if (hasCppReferences)
    {
        error = "C/C++ project references require a compiler built with C/C++ interoperability";
        return false;
    }
#endif
    const auto* artifactCache = llvm_backend::activeCompilationArtifactCache();
    // EN: Read only by the C/C++ interoperability path. / ES: Solo lo lee la ruta de interoperabilidad C/C++.
    [[maybe_unused]] const bool captureCppInputs = artifactCache != nullptr && artifactCache->enabled();
    const bool deferrable = !manifest.requiredBundleOutputNames().empty();
    bool cppInputsComplete = true;
    std::vector<std::pair<std::string, std::size_t>> cppSessionOwners;
    [[maybe_unused]] bool cppSessionsOpened = false;
#if defined(NSC_ENABLE_CPP_INTEROP)
    const auto openAndRegisterCppSessions = [&](const compilation::ProjectGraph& graph, bool recordManifestInputs,
                                                std::string& openError) -> bool
    {
        if (activeExecutionScope == nullptr || !activeExecutionScope->cppSessionEnvironment.has_value())
        {
            return true;
        }
        if (activeExecutionScope->cppSessionFactory == nullptr)
        {
            openError = "C/C++ session environment requires a session factory";
            return false;
        }
        interop::CppCancellationToken cancellation;
        if (activeExecutionScope->expired())
        {
            cancellation.cancel();
        }
        auto environment = *activeExecutionScope->cppSessionEnvironment;
        environment.capturePreprocessingFingerprint = captureCppInputs;
        const auto openSessionsStart = activeExecutionScope->reportTiming ? std::chrono::steady_clock::now()
                                                                          : std::chrono::steady_clock::time_point{};
        auto opened =
            interop::openCppGraphSessions(graph, environment, *activeExecutionScope->cppSessionFactory, cancellation,
                                          &activeExecutionScope->compilationLifetime.workerPool());
        if (activeExecutionScope->reportTiming)
        {
            activeExecutionScope->recordPhase("precompiled-metadata.open-cpp-sessions",
                                              std::chrono::steady_clock::now() - openSessionsStart);
        }
        if (auto* failure = std::get_if<interop::CppGraphSessionFailure>(&opened))
        {
            openError = "C/C++ session failed for project '" + pathToUtf8(failure->projectFile) + "', reference " +
                        std::to_string(failure->projectFailure.referenceIndex) + ": " +
                        failure->projectFailure.failure.message;
            frontend::appendCppDiagnostics(failure->projectFailure.failure.diagnostics, compilation.diagnostics());
            return false;
        }
        // EN: Item 1.1. A session that opened correctly can still carry Clang warnings (`#warning`, deprecated
        //     declarations...). They are reported with the rest of the compilation instead of being dropped.
        // ES: Item 1.1. Una sesion que abrio bien puede traer avisos de Clang (`#warning`, declaraciones
        //     obsoletas...). Se informan con el resto de la compilacion en lugar de descartarse.
        for (const auto& group : std::get<interop::CppGraphSessions>(opened).projects)
        {
            for (const auto& session : group.sessions)
            {
                if (!session)
                {
                    continue;
                }
                std::vector<interop::CppSessionDiagnostic> warnings;
                for (auto& diagnostic : session->diagnosticsSnapshot())
                {
                    if (diagnostic.severity == interop::CppSessionDiagnosticSeverity::Warning)
                    {
                        warnings.push_back(std::move(diagnostic));
                    }
                }
                frontend::appendCppDiagnostics(warnings, compilation.diagnostics());
            }
        }
        const bool hasSessions = !std::get<interop::CppGraphSessions>(opened).projects.empty();
        if (captureCppInputs)
        {
            std::vector<compilation::CppSessionDependencyRecord> depsRecords;
            bool depsComplete = true;
            // AB0 S2 (T041): same digest store as tryResolveCachedCppInputs.
            compilation::FileDigestCache captureDigests;
            captureDigests.setRoot(artifactCache->root() / "input-digests");
            for (const auto& group : std::get<interop::CppGraphSessions>(opened).projects)
            {
                const auto owner = foldedPathKey(group.projectFile);
                if (recordManifestInputs)
                {
                    cppSessionOwners.emplace_back(owner, group.sessions.size());
                }
                for (std::size_t index = 0; index < group.sessions.size(); ++index)
                {
                    const auto& session = group.sessions[index];
                    // AB0 S2 (T034): every reason the sidecar is left unwritten names the session that caused it.
                    const std::string sessionTag = owner + ":" + std::to_string(index);
                    if (!session)
                    {
                        traceCppDeps("cppdeps-incomplete", sessionTag, "no-session");
                        if (recordManifestInputs)
                        {
                            cppInputsComplete = false;
                        }
                        depsComplete = false;
                        continue;
                    }
                    const auto options = session->optionsSnapshot();
                    const auto fingerprint = session->preprocessingFingerprint();
                    const auto sources = session->sourceFileContentsSnapshot();
                    // EN: T17-011. C and C++ sessions alike: the session never reads a precompiled header or a
                    //     module interface (T14-009, T14-010), so the files Clang loaded are all its inputs.
                    // ES: T17-011. Sesiones C y C++ por igual: la sesion nunca lee un encabezado precompilado ni
                    //     una interfaz de modulo (T14-009, T14-010), asi que los archivos que cargo Clang son
                    //     todas sus entradas.
                    if (!fingerprint || !sources || sources->empty())
                    {
                        traceCppDeps("cppdeps-incomplete", sessionTag, !fingerprint ? "no-fingerprint" : "no-sources");
                        if (recordManifestInputs)
                        {
                            cppInputsComplete = false;
                        }
                        depsComplete = false;
                        continue;
                    }
                    const std::string optionsIdentity = cppDepsOptionsIdentity(options);
                    const std::string preprocessingHex = basic::sha256Hex(*fingerprint);
                    const std::string key = "clang-session:" + owner + ":" + std::to_string(index);
                    if (recordManifestInputs)
                    {
                        manifest.addIdentityField(key + ":options", optionsIdentity);
                        manifest.addIdentityField(key + ":preprocessing", preprocessingHex);
                    }
                    compilation::CppSessionDependencyRecord depRecord;
                    depRecord.ownerKey = owner;
                    depRecord.referenceIndex = index;
                    depRecord.optionsIdentity = optionsIdentity;
                    depRecord.preprocessingHex = preprocessingHex;
                    depRecord.driverReferencePathUtf8 = pathToUtf8(options.driverReferencePath);
                    depRecord.sources.reserve(sources->size());
                    // AB0 I3 (T152): sources under a prefix of the session are recorded as `<name>/rest`, with
                    // their spelling (CppPathTokens); others as the absolute path, as before.
                    const interop::CppPathTokens sourceTokens = interop::CppPathTokens::fromSessionOptions(options);
                    for (const auto& source : *sources)
                    {
                        const std::string path = sourceTokens.toSymbolic(source.path, true);
                        const std::string digestHex = basic::sha256Hex(source.digest);
                        if (recordManifestInputs)
                        {
                            manifest.addIdentityField(key + ":source:" + path,
                                                      std::to_string(source.size) + ":" + digestHex);
                        }
                        std::error_code mtimeEc;
                        const auto writeTime = std::filesystem::last_write_time(source.path, mtimeEc);
                        const std::int64_t mtimeTicks =
                            mtimeEc ? 0 : static_cast<std::int64_t>(writeTime.time_since_epoch().count());
                        std::uintmax_t diskSize = 0;
                        std::string diskSha256Hex;
                        if (!mtimeEc)
                        {
                            // AB0 S2 (T041): the disk contents are recorded whenever they differ from the buffer
                            // Clang read (a virtual input or a remapped header), not only when the size differs:
                            // a remapped header of the same size but other bytes used to fail verification on
                            // every build. The digest goes through the same FileDigestCache the verification uses
                            // (input-digests), so the warm verification finds it cached.
                            basic::Sha256Digest rawDigest{};
                            std::uintmax_t hashedSize = 0;
                            std::string hashErr;
                            if (captureDigests.digest(source.path, rawDigest, hashedSize, hashErr))
                            {
                                std::string rawHex = basic::sha256Hex(rawDigest);
                                if (hashedSize != source.size || rawHex != digestHex)
                                {
                                    diskSize = hashedSize;
                                    diskSha256Hex = std::move(rawHex);
                                }
                            }
                        }
                        depRecord.sources.push_back(
                            {path, source.size, mtimeTicks, digestHex, diskSize, std::move(diskSha256Hex)});
                    }
                    if (recordManifestInputs)
                    {
                        manifest.addInputFile(options.driverReferencePath);
                    }
                    depsRecords.push_back(std::move(depRecord));
                }
            }
            if (depsComplete && !depsRecords.empty())
            {
                std::vector<ExpectedCppSessionEntry> expectedEntries;
                const std::string optionsKey = computeCppDepsOptionsKey(graph, environment, expectedEntries);
                if (!optionsKey.empty())
                {
                    manifest.setCppDependencySnapshot(optionsKey, std::move(depsRecords));
                }
            }
        }
        bool hasCppSessions = false;
        for (const auto& group : std::get<interop::CppGraphSessions>(opened).projects)
        {
            for (const auto& session : group.sessions)
            {
                if (session && session->optionsSnapshot().language == interop::CppLanguageMode::Cpp)
                {
                    hasCppSessions = true;
                }
            }
        }
        if (!compilation.setCppProjectSessions(std::move(std::get<interop::CppGraphSessions>(opened).projects),
                                               openError))
        {
            return false;
        }
        auto replayMutex = std::make_shared<std::mutex>();
        auto* replayFactory = activeExecutionScope->cppSessionFactory;
        if (!compilation.setCppVariadicCallPlanProvider(
                [&compilation, environment, replayMutex, replayFactory](
                    const frontend::NamespaceFunctionSymbol& function, std::span<const std::string> optionalTypes)
                {
                    const auto* currentGraph = compilation.projectGraph();
                    const auto* lookup = compilation.nameLookup();
                    if (!currentGraph || !lookup)
                    {
                        return std::shared_ptr<const interop::abi_plan::VariadicCallPlan>{};
                    }
                    if (auto plan = interop::planCppVariadicCall(*currentGraph, compilation.cppProjectSessions(),
                                                                 *lookup, function, optionalTypes))
                    {
                        return plan;
                    }
                    std::lock_guard lock(*replayMutex);
                    return interop::planPrecompiledCppVariadicCall(*currentGraph, compilation.precompiledModules(),
                                                                   *lookup, function, optionalTypes, environment,
                                                                   *replayFactory);
                },
                openError))
        {
            return false;
        }
        if (!compilation.setCppFunctionPointerPlanProvider(
                [&compilation, environment, replayMutex, replayFactory](const frontend::CppImportedTypeAlias& alias,
                                                                        std::string_view typeKey)
                {
                    const auto* currentGraph = compilation.projectGraph();
                    const auto* lookup = compilation.nameLookup();
                    if (!currentGraph || !lookup)
                    {
                        return std::shared_ptr<const interop::abi_plan::Plan>{};
                    }
                    if (auto plan = interop::planCppFunctionPointerForAlias(
                            *currentGraph, compilation.cppProjectSessions(), *lookup, alias, typeKey))
                    {
                        return plan;
                    }
                    std::lock_guard lock(*replayMutex);
                    return interop::planPrecompiledCppFunctionPointerForAlias(
                        *currentGraph, compilation.precompiledModules(), *lookup, alias, typeKey, environment,
                        *replayFactory);
                },
                openError))
        {
            return false;
        }
        if (!compilation.setCppVariadicFunctionPointerPlanProvider(
                [&compilation, environment, replayMutex, replayFactory](const frontend::CppImportedTypeAlias& alias,
                                                                        std::string_view typeKey,
                                                                        std::span<const std::string> optionalTypes)
                {
                    const auto* currentGraph = compilation.projectGraph();
                    const auto* lookup = compilation.nameLookup();
                    if (!currentGraph || !lookup)
                    {
                        return std::shared_ptr<const interop::abi_plan::VariadicCallPlan>{};
                    }
                    if (auto plan = interop::planCppVariadicFunctionPointerForAlias(
                            *currentGraph, compilation.cppProjectSessions(), *lookup, alias, typeKey, optionalTypes))
                    {
                        return plan;
                    }
                    std::lock_guard lock(*replayMutex);
                    return interop::planPrecompiledCppVariadicFunctionPointerForAlias(
                        *currentGraph, compilation.precompiledModules(), *lookup, alias, typeKey, optionalTypes,
                        environment, *replayFactory);
                },
                openError))
        {
            return false;
        }
        if (hasSessions &&
            !compilation.setCppMetadataCatalogProvider(interop::provideCppCRecordMetadataCatalog, openError))
        {
            return false;
        }
        if (hasSessions &&
            !compilation.setCppNamespaceProvider(
                [](const auto& currentGraph, auto projects, auto& output, auto& providerError)
                {
                    auto inventory = interop::collectCppNamespaces(currentGraph, projects);
                    if (const auto* failure = std::get_if<interop::CppNamespaceInventoryFailure>(&inventory))
                    {
                        providerError = "C/C++ namespace collection failed for project '" +
                                        pathToUtf8(failure->projectFile) + "', reference " +
                                        std::to_string(failure->referenceIndex) + ": " + failure->message;
                        return false;
                    }
                    auto names = interop::visibleCppNamespaces(
                        std::get<std::vector<interop::CppNamespaceInventoryEntry>>(inventory));
                    if (const auto* failure = std::get_if<interop::CppNamespaceInventoryFailure>(&names))
                    {
                        providerError = "C/C++ namespace conversion failed for project '" +
                                        pathToUtf8(failure->projectFile) + "', reference " +
                                        std::to_string(failure->referenceIndex) + ": " + failure->message;
                        return false;
                    }
                    auto& visible = std::get<std::vector<std::pair<std::size_t, std::string>>>(names);
                    output.insert(output.end(), visible.begin(), visible.end());
                    return true;
                },
                openError))
        {
            return false;
        }
        if (hasSessions && !compilation.setCppTypeAliasProvider(interop::provideCppTypeAliases, openError))
        {
            return false;
        }
        if (hasSessions && !hasCppSessions &&
            (!compilation.setExperimentalCppTypeProvider(interop::provideCppInteropTypes, openError) ||
             !compilation.setExperimentalCppTypeSelector(interop::selectExperimentalCppRecordTypesForCompilation,
                                                         openError) ||
             !compilation.setExperimentalCppInstanceFieldProvider(interop::provideExperimentalCppInstanceFields,
                                                                  openError) ||
             !compilation.enableCppImportedFieldLowering(openError)))
        {
            return false;
        }
        if (hasCppSessions &&
            (!compilation.setExperimentalCppTypeProvider(interop::provideCppInteropTypes, openError) ||
             !compilation.setExperimentalCppTypeSelector(interop::selectExperimentalCppRecordTypesForCompilation,
                                                         openError) ||
             !compilation.setExperimentalCppInstanceMethodProvider(interop::provideExperimentalCppInstanceMethods,
                                                                   openError) ||
             !compilation.setExperimentalCppStaticMethodProvider(interop::provideExperimentalCppStaticMethods,
                                                                 openError) ||
             !compilation.setExperimentalCppInstanceFieldProvider(interop::provideExperimentalCppInstanceFields,
                                                                  openError) ||
             !compilation.setExperimentalCppStaticFieldProvider(interop::provideExperimentalCppStaticFields,
                                                                openError) ||
             !compilation.setExperimentalCppLifetimeMethodProvider(interop::provideExperimentalCppLifetimeMethods,
                                                                   openError) ||
             !compilation.enableCppImportedMethodLowering(openError) ||
             !compilation.enableCppImportedFieldLowering(openError) ||
             !compilation.enableCppImportedNoexceptLocalLifetime(openError) ||
             !compilation.enableExperimentalCppDiscardedLifetimeLoweringForTests(openError)))
        {
            return false;
        }
        if (hasSessions && !compilation.setCppFunctionProvider(
                               [&compilation](const auto& currentGraph, auto projects, auto, auto demands,
                                              auto& projected, auto& deferred, auto& providerError)
                               {
                                   const auto* lookup = compilation.nameLookup();
                                   if (!lookup)
                                   {
                                       providerError = "C/C++ name lookup is unavailable";
                                       return false;
                                   }
                                   return interop::provideExperimentalCppFunctionsWithRecords(
                                       currentGraph, projects, *lookup, demands, projected, deferred, providerError);
                               },
                               openError))
        {
            return false;
        }
        if (hasSessions &&
            !compilation.setCppGlobalProvider(
                [&compilation](const auto& currentGraph, auto projects, auto demands, auto& states, auto& providerError)
                {
                    const auto* lookup = compilation.nameLookup();
                    if (!lookup)
                    {
                        providerError = "C/C++ name lookup is unavailable";
                        return false;
                    }
                    return interop::provideCppSemanticValuesWithLookup(currentGraph, projects, *lookup, demands, states,
                                                                       providerError);
                },
                openError))
        {
            return false;
        }
        cppSessionsOpened = true;
        return true;
    };

    // T13-02/T13-03: verify cached .cppdeps BEFORE opening Clang so a compilation-bundle-cache
    // hit finishes with 0 ms of Clang and 0 opened sessions.
    bool resolvedFromCppDeps = false;
    if (hasCppReferences && captureCppInputs && deferrable && activeExecutionScope != nullptr &&
        activeExecutionScope->cppSessionEnvironment.has_value())
    {
        auto envForKey = *activeExecutionScope->cppSessionEnvironment;
        envForKey.capturePreprocessingFingerprint = true;
        const auto verifyStart = activeExecutionScope->reportTiming ? std::chrono::steady_clock::now()
                                                                    : std::chrono::steady_clock::time_point{};
        resolvedFromCppDeps =
            tryResolveCachedCppInputs(manifest, *artifactCache, envForKey,
                                      &activeExecutionScope->compilationLifetime.workerPool(), cppSessionOwners);
        if (activeExecutionScope->reportTiming)
        {
            activeExecutionScope->recordPhase("precompiled-metadata.cppdeps-verify",
                                              std::chrono::steady_clock::now() - verifyStart);
        }
    }
    if (!resolvedFromCppDeps && activeExecutionScope != nullptr &&
        activeExecutionScope->cppSessionEnvironment.has_value())
    {
        if (!openAndRegisterCppSessions(manifest.projectGraph(), captureCppInputs, error))
        {
            return false;
        }
    }
#endif
    const compilation::PrecompiledMaterializationGate gate =
        [&manifest, &compilation, deferrable, cppInputsComplete, cppSessionOwners](
            const compilation::ProjectGraph& closedGraph, bool& skipMaterialization, std::string& gateError)
    {
        const bool recordBundle = activeExecutionScope != nullptr && activeExecutionScope->reportTiming;
        const auto bundleStart =
            recordBundle ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
        const bool ok = lookupCompilationBundle(manifest, compilation, closedGraph, deferrable, cppInputsComplete,
                                                cppSessionOwners, skipMaterialization, gateError);
        if (recordBundle)
        {
            activeExecutionScope->recordPhase("precompiled-metadata.bundle-lookup",
                                              std::chrono::steady_clock::now() - bundleStart);
        }
        return ok;
    };
    // Sources the manifest hashed for the bundle identity are served from memory; the others are
    // read from disk.
    const compilation::PrecompiledSurfaceSourceProvider surfaceSources = [&manifest](const std::filesystem::path& path)
    {
        return manifest.sourceBuffer(path);
    };
    if (!compilation::preparePrecompiledProject(manifest.releaseProjectGraph(), manifest.loadOptions(), compilation,
                                                error, gate, materializeDemandedSurface ? &surfaceSources : nullptr))
    {
        return false;
    }
    if (compilation.projectGraph() == nullptr)
    {
        error = "compilation input manifest requires a prepared project graph";
        return false;
    }
    if (deferrable && manifest.bundleLookup().kind == compilation::CompilationBundleLookupKind::Verified)
    {
        compilation.setSourceBufferProvider(
            [&manifest](const std::filesystem::path& path)
            {
                return manifest.sourceBuffer(path);
            });
        return true;
    }
#if defined(NSC_ENABLE_CPP_INTEROP)
    if (!cppSessionsOpened && activeExecutionScope != nullptr &&
        activeExecutionScope->cppSessionEnvironment.has_value())
    {
        if (!openAndRegisterCppSessions(*compilation.projectGraph(), false, error))
        {
            return false;
        }
    }
#endif
    bool hasPrecompiledCCatalog = false;
    for (const auto& module : compilation.precompiledModules())
    {
        hasPrecompiledCCatalog |= !module.cppCTypeCatalog.empty();
    }
    if (hasPrecompiledCCatalog)
    {
#if defined(NSC_ENABLE_CPP_INTEROP)
        if (!compilation.setCppTypeAliasProvider(
                [&compilation](const auto& graph, auto projects, auto& aliases, auto& why)
                {
                    return interop::provideCppTypeAliasesWithPrecompiledCatalogs(
                        graph, projects, compilation.precompiledModules(), aliases, why);
                },
                error) ||
            !compilation.setCppPrecompiledParserTypeProvider(interop::providePrecompiledCParserTypes, error) ||
            !compilation.setExperimentalCppTypeSelector(interop::selectCppTypesWithPrecompiledCatalogs, error) ||
            !compilation.setExperimentalCppInstanceFieldProvider(
                [&compilation](const auto& graph, auto projects, const auto& lookup, auto& fields, auto& why)
                {
                    return interop::provideCppFieldsWithPrecompiledCatalogs(
                        graph, projects, compilation.precompiledModules(), lookup, fields, why);
                },
                error) ||
            !compilation.setCppFunctionProvider(
                [&compilation](const auto& graph, auto projects, auto, auto demands, auto& functions, auto& deferred,
                               auto& why)
                {
                    const auto* lookup = compilation.nameLookup();
                    if (!lookup)
                    {
                        why = "C/C++ name lookup is unavailable";
                        return false;
                    }
                    return interop::provideCppFunctionsWithPrecompiledCatalogs(
                        graph, projects, compilation.precompiledModules(), *lookup, demands, functions, deferred, why);
                },
                error) ||
            !compilation.setCppGlobalProvider(
                [&compilation](const auto& graph, auto projects, auto demands, auto& values, auto& why)
                {
                    const auto* lookup = compilation.nameLookup();
                    if (!lookup)
                    {
                        why = "C/C++ name lookup is unavailable";
                        return false;
                    }
                    return interop::provideCppValuesWithPrecompiledCatalogs(
                        graph, projects, compilation.precompiledModules(), *lookup, demands, values, why);
                },
                error) ||
            !compilation.enableCppImportedFieldLowering(error))
        {
            return false;
        }
        bool hasPrecompiledStaticMethods = false;
        bool hasPrecompiledInstanceMethods = false;
        bool hasPrecompiledStaticFields = false;
        bool hasPrecompiledSourceSessions = false;
        for (const auto& module : compilation.precompiledModules())
        {
            if (module.cppCTypeCatalog.empty())
            {
                continue;
            }
            std::vector<interop::CppCRecordSnapshot> records;
            std::vector<interop::CppCEnumSnapshot> enums;
            interop::metadata_detail::CDependencyCatalog dependencies;
            if (!interop::metadata_detail::decodeCTypeCatalogAndDependencies(module.cppCTypeCatalog, records, enums,
                                                                             dependencies, error))
            {
                return false;
            }
            hasPrecompiledStaticMethods |= !dependencies.staticMethods.empty();
            hasPrecompiledInstanceMethods |= !dependencies.instanceMethods.empty();
            hasPrecompiledStaticFields |= !dependencies.staticFields.empty();
            // EN: T19-003. The C/C++ function-like macros a published template calls are expanded by a session
            //     over the producer's preprocessed source, owned by the precompiled project, with or without the
            //     header.
            // ES: T19-003. Las macros de funcion C/C++ que llama una plantilla publicada las expande una sesion
            //     sobre la fuente preprocesada del productor, propia del proyecto precompilado, con o sin el
            //     encabezado.
            if (dependencies.macroSources.empty())
            {
                continue;
            }
            if (activeExecutionScope == nullptr || !activeExecutionScope->cppSessionEnvironment.has_value() ||
                activeExecutionScope->cppSessionFactory == nullptr)
            {
                error = "the C macros of precompiled module '" + module.moduleName + "' require --cpp-clang-root";
                return false;
            }
            const auto& environment = *activeExecutionScope->cppSessionEnvironment;
            interop::CppProjectSessions group;
            // T19-003: a precompiled project is named by its metadata. / Un proyecto precompilado se nombra por su
            //     metadata.
            group.projectFile = module.metadataPath;
            for (const auto& macroSource : dependencies.macroSources)
            {
                interop::CppSessionOptions options;
                // T19-003: a C++ standard names a C++ source. / Un estandar C++ nombra una fuente C++.
                options.language = macroSource.languageStandard.find("++") != std::string::npos
                                       ? interop::CppLanguageMode::Cpp
                                       : interop::CppLanguageMode::C;
                options.languageStandard = macroSource.languageStandard;
                options.volatileMode = static_cast<interop::CppVolatileMode>(macroSource.volatileMode);
                options.targetTriple = environment.targetTriple;
                options.targetCpu = environment.targetCpu;
                options.driverReferencePath = environment.driverReferencePath;
                options.resourceDirectory = environment.resourceDirectory;
                options.workingDirectory = environment.workingDirectory;
                // EN: NSMeta X4-06. A marked source is a full source session (non-value C++ records).
                // ES: NSMeta X4-06. Una fuente marcada es una sesion de fuente completa (records C++ no valor).
                options.macroExpansionOnly =
                    std::find(macroSource.macros.begin(), macroSource.macros.end(),
                              interop::metadata_detail::cppSourceSessionMarker) == macroSource.macros.end();
                for (const auto& name : macroSource.macros)
                {
                    if (name == "option:rtti=0")
                    {
                        options.rtti = false;
                    }
                    if (name == "option:exceptions=0")
                    {
                        options.exceptions = false;
                    }
                }
                options.input = interop::CppBufferInput{
                    module.moduleName + "." +
                        macroSource.referenceIdentity.substr(macroSource.referenceIdentity.find(':') + 1) +
                        (options.language == interop::CppLanguageMode::Cpp ? ".nsc-macros.cpp" : ".nsc-macros.c"),
                    macroSource.source};
                interop::CppCancellationToken cancellation;
                auto opened = activeExecutionScope->cppSessionFactory->open(std::move(options), cancellation);
                if (auto* failure = std::get_if<interop::CppSessionOpenFailure>(&opened))
                {
                    error = "the C/C++ macro source of precompiled module '" + module.moduleName +
                            "' cannot be analyzed: " + failure->message;
                    frontend::appendCppDiagnostics(failure->diagnostics, compilation.diagnostics());
                    return false;
                }
                hasPrecompiledSourceSessions |=
                    !options.macroExpansionOnly &&
                    options.language == interop::CppLanguageMode::Cpp; // C sources need no C++ lifetime
                group.sessions.push_back(std::move(std::get<std::unique_ptr<interop::CppInteropSession>>(opened)));
            }
            std::vector<interop::CppProjectSessions> added;
            added.push_back(std::move(group));
            if (!compilation.appendCppProjectSessions(std::move(added), error))
            {
                return false;
            }
        }
        // EN: NSMeta X4-06. A source session imports non-value C++ records as a consumer with the header does: their
        //     lifetime members, methods and fields come from that session (the catalogue providers include it).
        // ES: NSMeta X4-06. Una sesion de fuente importa records C++ no valor como lo hace un consumidor con
        //     encabezado: sus miembros de vida, metodos y campos vienen de esa sesion (los proveedores con catalogo la
        //     incluyen).
        if (hasPrecompiledSourceSessions && !compilation.hasExperimentalCppLifetimeMethodProvider())
        {
            hasPrecompiledStaticMethods = hasPrecompiledInstanceMethods = hasPrecompiledStaticFields = true;
            if (!compilation.setExperimentalCppLifetimeMethodProvider(interop::provideExperimentalCppLifetimeMethods,
                                                                      error) ||
                !compilation.enableCppImportedMethodLowering(error) ||
                !compilation.enableCppImportedNoexceptLocalLifetime(error) ||
                !compilation.enableExperimentalCppDiscardedLifetimeLoweringForTests(error))
            {
                return false;
            }
        }
        // T19-036: C++ static fields that a precompiled template names. / Campos estaticos de una plantilla.
        if (hasPrecompiledStaticFields &&
            (!compilation.setExperimentalCppStaticFieldProvider(
                 [&compilation](const auto& graph, auto projects, const auto& lookup, auto& fields, auto& why)
                 {
                     return interop::provideCppStaticFieldsWithPrecompiledCatalogs(
                         graph, projects, compilation.precompiledModules(), lookup, fields, why);
                 },
                 error) ||
             !compilation.enableCppImportedFieldLowering(error)))
        {
            return false;
        }
        if (hasPrecompiledStaticMethods &&
            (!compilation.setExperimentalCppStaticMethodProvider(
                 [&compilation](const auto& graph, auto projects, const auto& lookup, auto& methods, auto& why)
                 {
                     return interop::provideCppStaticMethodsWithPrecompiledCatalogs(
                         graph, projects, compilation.precompiledModules(), lookup, methods, why);
                 },
                 error) ||
             !compilation.enableCppImportedMethodLowering(error)))
        {
            return false;
        }
        if (hasPrecompiledInstanceMethods &&
            (!compilation.setExperimentalCppInstanceMethodProvider(
                 [&compilation](const auto& graph, auto projects, const auto& lookup, auto& methods, auto& why)
                 {
                     return interop::provideCppInstanceMethodsWithPrecompiledCatalogs(
                         graph, projects, compilation.precompiledModules(), lookup, methods, why);
                 },
                 error) ||
             !compilation.enableCppImportedMethodLowering(error)))
        {
            return false;
        }
#else
        error = "precompiled C type catalogues require a compiler built with C/C++ interoperability";
        return false;
#endif
    }
    compilation.setSourceBufferProvider(
        [&manifest](const std::filesystem::path& path)
        {
            return manifest.sourceBuffer(path);
        });
    return true;
}

bool restoreCompilationBundle(const compilation::CompilationInputManifest& manifest, bool& restored, std::string& error)
{
    compilation::CompilationBundleCache bundleCache;
    return bundleCache.restore(manifest.bundleLookup(), restored, error);
}

void publishCompilationBundle(const compilation::CompilationInputManifest& manifest) noexcept
{
    try
    {
        const llvm_backend::CompilationArtifactCache* const artifactCache =
            llvm_backend::activeCompilationArtifactCache();
        if (artifactCache == nullptr || !artifactCache->enabled() || manifest.identity().empty())
        {
            return;
        }
        compilation::CompilationBundleCache bundleCache;
        bundleCache.setRoot(artifactCache->root() / "compilation-bundles");
        // EN: LKF-259: the build stays successful (the bundle is only a cache), but a publication that
        //     failed is reported as a warning. A manifest without identity is not cacheable, not a failure.
        // ES: LKF-259: la compilación sigue siendo exitosa (el bundle es solo caché), pero una publicación
        //     fallida se informa como advertencia. Un manifiesto sin identidad no es cacheable, no es fallo.
        if (manifest.identity().size() < 2)
        {
            return;
        }
        std::string storeError;
        if (!bundleCache.store(manifest.identity(), manifest.bundleOutputDirectory(),
                               manifest.requiredBundleOutputNames(), manifest.bundleResultOutput(), storeError))
        {
            std::cerr << "nsc: warning: compilation bundle cache entry was not published: " << storeError << '\n';
        }
        else if (!manifest.cppDepsOptionsKey().empty() && !manifest.cppDepsRecords().empty())
        {
            std::string cppDepsError;
            if (!bundleCache.storeCppDeps(manifest.cppDepsOptionsKey(), manifest.cppDepsRecords(), cppDepsError))
            {
                std::cerr << "nsc: warning: compilation bundle .cppdeps sidecar was not published: " << cppDepsError
                          << '\n';
            }
        }
    }
    catch (...)
    {
        try
        {
            std::cerr << "nsc: warning: compilation bundle cache entry was not published\n";
        }
        catch (...)
        {
        }
    }
}

void configureObjectGeneratorProgress(llvm_backend::ProjectOopObjectGenerator& generator)
{
    if (activeExecutionScope == nullptr || !activeExecutionScope->reportProgress)
    {
        return;
    }
    DriverExecutionScope* const scope = activeExecutionScope;
    generator.setProgressSink(
        [scope](const basic::CompilationEvent& event)
        {
            scope->writeProgress(event);
        });
}
} // namespace nativesharp::driver
