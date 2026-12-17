#include "Internal/DriverInternal.h"
#include "nativesharp/Interop/CppBinaryDependencies.h"
#include "../Frontend/Internal/IndexShadowCheckSwitch.h"
#include "../Frontend/Internal/IndexShadowMismatch.h"

#include <cctype>
#include <fstream>
#include <iterator>
#include <memory>

namespace nativesharp::driver
{
using target::BuiltinLayoutKind;

bool filesHaveEqualContents(const std::filesystem::path& left, const std::filesystem::path& right);

static bool hasEquivalentCppLibrary(const std::vector<std::filesystem::path>& libraries,
                                    const std::filesystem::path& candidate)
{
    for (const auto& library : libraries)
    {
        if (foldedPathKey(library.filename()) == foldedPathKey(candidate.filename()) &&
            filesHaveEqualContents(library, candidate))
        {
            return true;
        }
    }
    return false;
}

bool precompiledReferenceRequiresLld(const compilation::LibraryReference& reference,
                                     const compilation::ProjectLoadOptions& options)
{
    interop::LibraryMetadataCodec codec;
    std::string error;
    std::vector<compilation::LibraryReference> pending{reference};
    std::unordered_set<std::string> visited;
    while (!pending.empty())
    {
        const auto current = std::move(pending.back());
        pending.pop_back();
        if (!visited.insert(foldedPathKey(current.metadataPath)).second)
        {
            continue;
        }
        interop::LibraryMetadata metadata;
        if (!codec.read(current.metadataPath, metadata, error))
        {
            return true;
        }
        std::vector<interop::ResolvedCppBinaryDependency> dependencies;
        if (!interop::resolveCppBinaryMetadataDependencies(metadata.cppBinaryDependencies,
                                                           current.metadataPath.parent_path(), dependencies, error))
        {
            return true;
        }
        for (const auto& dependency : dependencies)
        {
            if (!dependency.runtimePath.empty())
            {
                continue;
            }
            bool required = false;
            if (!llvm_backend::ProjectOopObjectGenerator::requiresLldForStaticInput(dependency.libraryPath, required,
                                                                                    error) ||
                required)
            {
                return true;
            }
        }
        for (const auto& dependency : metadata.binaryDependencies)
        {
            const std::filesystem::path libraryName(dependency.libraryFileName);
            const std::filesystem::path metadataName(dependency.metadataFileName);
            const std::filesystem::path runtimeName(dependency.runtimeFileName);
            if (libraryName.empty() || libraryName.has_parent_path() || metadataName.empty() ||
                metadataName.has_parent_path() || runtimeName.has_parent_path())
            {
                return true;
            }
            std::vector<std::filesystem::path> roots{current.metadataPath.parent_path()};
            if (options.libraryReferenceRoot)
            {
                roots.push_back(*options.libraryReferenceRoot);
            }
            if (options.libraryReferenceFallbackRoot)
            {
                roots.push_back(*options.libraryReferenceFallbackRoot);
            }
            std::optional<compilation::LibraryReference> resolved;
            for (const auto& directory : roots)
            {
                compilation::LibraryReference candidate{directory / libraryName,
                                                        directory / metadataName,
                                                        runtimeName.empty() ? std::filesystem::path{}
                                                                            : directory / runtimeName,
                                                        {}};
                std::error_code fileError;
                if (!std::filesystem::is_regular_file(candidate.libraryPath, fileError))
                {
                    continue;
                }
                fileError.clear();
                if (!std::filesystem::is_regular_file(candidate.metadataPath, fileError))
                {
                    continue;
                }
                fileError.clear();
                if (!candidate.runtimePath.empty() &&
                    !std::filesystem::is_regular_file(candidate.runtimePath, fileError))
                {
                    continue;
                }
                resolved = std::move(candidate);
                break;
            }
            if (!resolved)
            {
                return true;
            }
            if (dependency.runtimeFileName.empty())
            {
                bool required = false;
                if (!llvm_backend::ProjectOopObjectGenerator::requiresLldForStaticInput(resolved->libraryPath, required,
                                                                                        error) ||
                    required)
                {
                    return true;
                }
            }
            pending.push_back(std::move(*resolved));
        }
    }
    return false;
}

// EN: T08-D04. The Windows loader initializes the static TLS of a DLL (assigns _tls_index and copies the
//     template) only when the image has an import directory; the descriptor table may hold only its null
//     terminator. Without one, the DLL's own code reads index 0, the TLS block of the executable. NSC cannot
//     repair a third-party image without changing it, so such a Runtime is rejected with the cause, unless the
//     reference opts into an adapted copy with RuntimeTls="ImportDirectory" (T08-D04b, ProjectLoader).
// ES: T08-D04. El cargador de Windows inicializa el TLS estatico de una DLL (asigna _tls_index y copia la
//     plantilla) solo si la imagen tiene directorio de importacion; basta la tabla con su terminador nulo. Sin
//     el, el codigo de la DLL lee el indice 0, el bloque TLS del ejecutable. NSC no puede reparar una imagen de
//     terceros sin modificarla, asi que ese Runtime se rechaza con la causa, salvo que la referencia pida una copia
//     adaptada con RuntimeTls="ImportDirectory" (T08-D04b, ProjectLoader).
static bool verifyRuntimeTlsInitialization(const std::filesystem::path& runtime, const linker::PeExecutableInfo& info,
                                           std::string& error)
{
    if (info.tlsDirectoryRva == 0 || info.importDirectoryRva != 0)
    {
        return true;
    }
    error = "runtime DLL '" + pathToUtf8(runtime) +
            "' has static thread-local storage but no import directory: "
            "the Windows loader does not initialize the static TLS of such a DLL, so its thread-local variables "
            "would use another module's storage; rebuild the DLL with an import directory, or set "
            "RuntimeTls=\"ImportDirectory\" on the CppLibraryReference to use an adapted copy (NSC does not "
            "modify the original DLL)";
    return false;
}

bool validateCppImportRuntimes(std::span<const std::pair<std::filesystem::path, std::filesystem::path>> references,
                               std::string& error)
{
    using Reference = std::pair<std::filesystem::path, std::filesystem::path>;
    std::unordered_map<std::string, std::vector<Reference>> groups;
    std::unordered_set<std::string> inspectedRuntimes;
    for (const auto& [library, runtime] : references)
    {
        if (runtime.empty())
        {
            continue;
        }
        groups[foldedPathKey(library)].emplace_back(library, runtime);
        // EN: an unreadable or missing Runtime keeps its existing diagnostics; only a valid DLL is inspected.
        // ES: un Runtime ilegible o ausente conserva sus diagnosticos; solo se inspecciona una DLL valida.
        if (!inspectedRuntimes.insert(foldedPathKey(runtime)).second)
        {
            continue;
        }
        std::error_code status;
        if (!std::filesystem::is_regular_file(runtime, status))
        {
            continue;
        }
        linker::PeExecutableVerifier verifier;
        if (verifier.verifyDynamicLibrary(runtime) && !verifyRuntimeTlsInitialization(runtime, verifier.info(), error))
        {
            return false;
        }
    }
    for (const auto& [key, group] : groups)
    {
        (void)key;
        const auto& library = group.front().first;
        linker::CoffArchiveVerifier verifier;
        std::vector<std::string> names;
        if (!verifier.readImportDllNames(library, names))
        {
            error = "cannot inspect C/C++ import library '" + library.string() + "': " + verifier.error();
            return false;
        }
        if (names.empty())
        {
            error = "cannot establish Runtime identity from C/C++ import library '" + library.string() +
                    "': no supported import entries";
            return false;
        }
        std::unordered_set<std::string> expected;
        std::unordered_set<std::string> imported;
        for (const auto& [unused, runtime] : group)
        {
            (void)unused;
            expected.insert(foldedPathKey(runtime.filename()));
        }
        for (const auto& name : names)
        {
            const auto folded = foldedName(name);
            imported.insert(folded);
            if (expected.contains(folded))
            {
                continue;
            }
            if (expected.size() == 1)
            {
                error = "C/C++ import library '" + library.string() + "' names DLL '" + name + "' but Runtime is '" +
                        pathToUtf8(group.front().second.filename()) + "'";
            }
            else
            {
                error = "C/C++ import library '" + library.string() + "' requires undeclared DLL '" + name + "'";
            }
            return false;
        }
        for (const auto& [unused, runtime] : group)
        {
            (void)unused;
            if (imported.contains(foldedPathKey(runtime.filename())))
            {
                continue;
            }
            error = "C/C++ import library '" + library.string() + "' does not name declared Runtime '" +
                    pathToUtf8(runtime.filename()) + "'";
            return false;
        }
    }
    return true;
}

void appendExternalImport(std::vector<linker::ExternalImportModule>& modules, const std::string& dllName,
                          const std::string& symbol)
{
    auto module = std::ranges::find_if(modules,
                                       [&](const auto& candidate)
                                       {
                                           return foldedName(candidate.dllName) == foldedName(dllName);
                                       });
    if (module == modules.end())
    {
        modules.push_back(linker::ExternalImportModule{dllName, {}});
        module = std::prev(modules.end());
    }
    if (std::ranges::find(module->symbols, symbol) == module->symbols.end())
    {
        module->symbols.push_back(symbol);
    }
}

ExternalImportListBuilder::ExternalImportListBuilder(std::vector<linker::ExternalImportModule>& modules)
    : modules_(modules)
{
    // emplace keeps the first module of a folded name, the one find_if would return.
    symbolsByModule_.reserve(modules_.size());
    for (std::size_t index = 0; index < modules_.size(); ++index)
    {
        moduleByFoldedName_.emplace(foldedName(modules_[index].dllName), index);
        symbolsByModule_.emplace_back(modules_[index].symbols.begin(), modules_[index].symbols.end());
    }
}

void ExternalImportListBuilder::append(const std::string& dllName, const std::string& symbol)
{
    if constexpr (frontend::internal::kIndexShadowCheckEnabled)
    {
        // The DLL index and the symbol sets must answer like appendExternalImport's scans.
        const std::string foldedDll = foldedName(dllName);
        const auto scannedModule = std::ranges::find_if(modules_,
                                                        [&](const auto& candidate)
                                                        {
                                                            return foldedName(candidate.dllName) == foldedDll;
                                                        });
        const auto indexedModule = moduleByFoldedName_.find(foldedDll);
        const bool sameModule =
            indexedModule == moduleByFoldedName_.end()
                ? scannedModule == modules_.end()
                : scannedModule != modules_.end() &&
                      static_cast<std::size_t>(scannedModule - modules_.begin()) == indexedModule->second;
        if (!sameModule)
        {
            frontend::internal::reportIndexShadowMismatch("ExternalImportListBuilder::append", dllName);
        }
        if (scannedModule != modules_.end() &&
            (std::ranges::find(scannedModule->symbols, symbol) != scannedModule->symbols.end()) !=
                symbolsByModule_[indexedModule->second].contains(symbol))
        {
            frontend::internal::reportIndexShadowMismatch("ExternalImportListBuilder::append", symbol);
        }
    }
    const auto [module, inserted] = moduleByFoldedName_.emplace(foldedName(dllName), modules_.size());
    if (inserted)
    {
        modules_.push_back(linker::ExternalImportModule{dllName, {}});
        symbolsByModule_.emplace_back();
    }
    if (symbolsByModule_[module->second].insert(symbol).second)
    {
        modules_[module->second].symbols.push_back(symbol);
    }
}

bool loadLibraryReferenceMetadata(const compilation::LibraryReference& reference,
                                  const compilation::LibraryMetadataRepository& repository,
                                  interop::LibraryMetadataCodec& metadataCodec,
                                  linker::CoffArchiveVerifier& archiveVerifier,
                                  std::shared_ptr<const interop::LibraryMetadata>& metadata, std::string& error)
{
    if (!archiveVerifier.verify(reference.libraryPath))
    {
        error = "precompiled library '" + reference.libraryPath.string() +
                "' is not a valid COFF archive: " + archiveVerifier.error();
        return false;
    }
    std::string metadataError;
    std::shared_ptr<const interop::LibraryMetadata> decoded = repository.decode(
        reference.metadataPath,
        [&metadataCodec](std::span<const std::uint8_t> bytes, interop::LibraryMetadata& result,
                         std::string& decodeError)
        {
            return metadataCodec.read(bytes, result, decodeError);
        },
        metadataError);
    if (decoded == nullptr)
    {
        error =
            "cannot read metadata for precompiled library '" + reference.libraryPath.string() + "': " + metadataError;
        return false;
    }
    if (!repository.verify(
            reference.metadataPath,
            [&metadataCodec](const interop::LibraryMetadata& candidate, std::string& verificationError)
            {
                return metadataCodec.verifyCurrentCompiler(candidate, verificationError);
            },
            metadataError))
    {
        error =
            "incompatible metadata for precompiled library '" + reference.libraryPath.string() + "': " + metadataError;
        return false;
    }
    if (decoded->moduleName.empty())
    {
        error = "precompiled library metadata has an empty module identity: '" + reference.metadataPath.string() + "'";
        return false;
    }
    metadata = std::move(decoded);
    return true;
}

bool validateLibraryReferenceSymbols(const compilation::LibraryReference& reference,
                                     const linker::CoffArchiveVerifier& archiveVerifier,
                                     const interop::LibraryMetadata& metadata,
                                     std::unordered_map<std::string, std::string>& publishedNativeMethods,
                                     std::vector<std::string>& nativeSymbols, std::string& error)
{
    const std::unordered_set<std::string> archiveSymbols(archiveVerifier.info().symbolNames.begin(),
                                                         archiveVerifier.info().symbolNames.end());
    for (const interop::LibraryMetadataExport& exportRecord : metadata.exports)
    {
        if (archiveSymbols.contains(exportRecord.cAbiName))
        {
            continue;
        }
        error = "precompiled library '" + reference.libraryPath.string() + "' does not contain C ABI symbol '" +
                exportRecord.cAbiName + "' published by metadata module '" + metadata.moduleName + "'";
        return false;
    }
    nativeSymbols = publishedNativeSymbols(metadata);
    for (const std::string& symbol : nativeSymbols)
    {
        if (!archiveSymbols.contains(symbol))
        {
            error = "precompiled library '" + reference.libraryPath.string() +
                    "' does not contain NativeSharp symbol '" + symbol + "' published by metadata module '" +
                    metadata.moduleName + "'";
            return false;
        }
        const auto [ownerIterator, inserted] = publishedNativeMethods.emplace(symbol, metadata.moduleName);
        if (!inserted && ownerIterator->second != metadata.moduleName)
        {
            error = "NativeSharp symbol '" + symbol + "' is published by both module '" + ownerIterator->second +
                    "' and '" + metadata.moduleName + "'";
            return false;
        }
    }
    // Provisional static-archive support for NativeSharp template helpers.
    if (reference.runtimePath.empty() && !metadata.genericTemplates.empty())
    {
        constexpr std::uint8_t kMethod = 2U;
        constexpr std::uint8_t kField = 0U;
        constexpr std::uint8_t kPublic = 3U;
        constexpr std::uint32_t kStatic = 1U << 0U;
        constexpr std::uint32_t kExternC = 1U << 8U;
        constexpr std::uint32_t kImportedC = 1U << 20U;
        std::unordered_set<std::string> templateOwners;
        std::unordered_set<std::string> receiverCandidates;
        for (const auto& generic : metadata.genericTemplates)
        {
            std::string owner = metadata.moduleName + "::";
            if (!generic.namespaceName.empty())
            {
                owner += generic.namespaceName + ".";
            }
            owner += generic.ownerName;
            templateOwners.insert(std::move(owner));
            receiverCandidates.insert(generic.candidateReceiverTypeKeys.begin(),
                                      generic.candidateReceiverTypeKeys.end());
        }
        // EN: A template body reaches the methods of the types of its owner's fields, static or instance
        //     (`this.store.Read(...)` through a private instance field), so both kinds are collected.
        // ES: El cuerpo de una plantilla alcanza los métodos de los tipos de los campos de su dueño, estáticos o
        //     de instancia (`this.store.Read(...)` mediante un campo privado de instancia); se recogen ambos.
        std::unordered_set<std::string> templateFieldTypes;
        for (const auto& field : metadata.members)
        {
            if (field.kind == kField && field.declaringTypeKey.starts_with("type:") &&
                templateOwners.contains(field.declaringTypeKey.substr(5)))
            {
                templateFieldTypes.insert(field.declaredTypeKey);
            }
        }
        for (const auto& member : metadata.members)
        {
            if (!member.declaringTypeKey.starts_with("type:"))
            {
                continue;
            }
            std::string ownerIdentity = member.declaringTypeKey.substr(5);
            const bool method =
                member.kind == kMethod && (member.accessibility == kPublic || templateOwners.contains(ownerIdentity));
            const bool staticField = member.kind == kField && (member.flags & kStatic) != 0U;
            if ((!method && !staticField) || member.mangledName.empty() ||
                (member.flags & (kExternC | kImportedC)) != 0U || !archiveSymbols.contains(member.mangledName))
            {
                continue;
            }
            std::string writtenOwner = ownerIdentity;
            std::ranges::replace(writtenOwner, '+', '.');
            const bool usedByTemplate =
                templateOwners.contains(ownerIdentity) ||
                (method && receiverCandidates.contains(member.declaringTypeKey)) ||
                (method && (std::ranges::any_of(metadata.genericTemplates,
                                                [&](const auto& generic)
                                                {
                                                    return generic.sourceText.find(writtenOwner) != std::string::npos;
                                                }) ||
                            templateFieldTypes.contains(member.declaringTypeKey)));
            if (!usedByTemplate)
            {
                continue;
            }
            const auto [owner, inserted] = publishedNativeMethods.emplace(member.mangledName, metadata.moduleName);
            if (!inserted && owner->second != metadata.moduleName)
            {
                error = "NativeSharp symbol '" + member.mangledName + "' is published by more than one module";
                return false;
            }
        }
    }
    return true;
}

bool validateLibraryReferenceRuntime(const compilation::LibraryReference& reference,
                                     const interop::LibraryMetadata& metadata,
                                     std::span<const std::string> nativeSymbols,
                                     std::unordered_map<std::string, std::filesystem::path>& runtimeNames,
                                     std::unordered_map<std::string, std::filesystem::path>& runtimeByModule,
                                     std::string& error)
{
    if (reference.runtimePath.empty())
    {
        return true;
    }
    linker::PeExecutableVerifier peVerifier;
    if (!peVerifier.verifyDynamicLibrary(reference.runtimePath))
    {
        error = "runtime '" + reference.runtimePath.string() + "' is not a valid DLL: " + peVerifier.error();
        return false;
    }
    if (!verifyRuntimeTlsInitialization(reference.runtimePath, peVerifier.info(), error))
    {
        return false;
    }
    std::vector<std::string> expectedExports;
    expectedExports.reserve(metadata.exports.size() + nativeSymbols.size());
    for (const interop::LibraryMetadataExport& exportRecord : metadata.exports)
    {
        expectedExports.push_back(exportRecord.cAbiName);
    }
    expectedExports.insert(expectedExports.end(), nativeSymbols.begin(), nativeSymbols.end());
    std::sort(expectedExports.begin(), expectedExports.end());
    expectedExports.erase(std::unique(expectedExports.begin(), expectedExports.end()), expectedExports.end());
    std::vector<std::string> actualExports = peVerifier.info().exportedSymbols;
    std::sort(actualExports.begin(), actualExports.end());
    actualExports.erase(std::unique(actualExports.begin(), actualExports.end()), actualExports.end());
    if (actualExports != expectedExports)
    {
        const std::vector<std::string> missing = missingSymbols(expectedExports, actualExports);
        const std::vector<std::string> unexpected = missingSymbols(actualExports, expectedExports);
        error = "runtime DLL export table does not match metadata contract for module '" + metadata.moduleName + "'";
        if (!missing.empty())
        {
            error += "; missing " + std::to_string(missing.size()) + ": " + describeSymbols(missing);
        }
        if (!unexpected.empty())
        {
            error += "; unexpected " + std::to_string(unexpected.size()) + ": " + describeSymbols(unexpected);
        }
        return false;
    }
    const std::string runtimeName = foldedPathKey(reference.runtimePath.filename());
    const auto runtimeOwner = runtimeNames.find(runtimeName);
    if (runtimeOwner != runtimeNames.end() &&
        foldedPathKey(runtimeOwner->second) != foldedPathKey(reference.runtimePath) &&
        !filesHaveEqualContents(runtimeOwner->second, reference.runtimePath))
    {
        error = "two precompiled library references require different DLLs named '" +
                pathToUtf8(reference.runtimePath.filename()) + "'";
        return false;
    }
    if (runtimeOwner == runtimeNames.end())
    {
        runtimeNames.emplace(runtimeName, reference.runtimePath);
    }
    runtimeByModule.emplace(metadata.moduleName, reference.runtimePath);
    return true;
}

bool validateLibraryReference(const compilation::LibraryReference& reference,
                              const compilation::LibraryMetadataRepository& repository,
                              interop::LibraryMetadataCodec& metadataCodec,
                              std::unordered_set<std::string>& linkedLibraries,
                              std::vector<std::filesystem::path>& linkedCppLibraries,
                              std::unordered_map<std::string, std::string>& validatedReferences,
                              std::unordered_map<std::string, std::filesystem::path>& runtimeNames,
                              std::unordered_map<std::string, std::filesystem::path>& runtimeByModule,
                              std::unordered_map<std::string, std::filesystem::path>& moduleOwners,
                              std::unordered_map<std::string, std::vector<PrecompiledExportContract>>& publishedExports,
                              std::unordered_map<std::string, std::string>& publishedNativeMethods,
                              std::vector<std::filesystem::path>& libraries,
                              ExternalImportListBuilder* inheritedImports, std::string& error)
{
    const std::string libraryKey = foldedPathKey(reference.libraryPath);
    // EN: LKF-251: a repeated library is skipped only when it repeats with the same metadata and runtime;
    //     the same archive paired with another .nsmeta or DLL would otherwise escape their validation.
    // ES: LKF-251: una biblioteca repetida se omite solo si se repite con la misma metadata y el mismo
    //     runtime; el mismo archivo con otro .nsmeta u otra DLL escaparía de su validación.
    const std::string companionKey =
        foldedPathKey(reference.metadataPath) + '\n' +
        (reference.runtimePath.empty() ? std::string() : foldedPathKey(reference.runtimePath));
    if (const auto validated = validatedReferences.find(libraryKey); validated != validatedReferences.end())
    {
        if (validated->second == companionKey)
        {
            return true;
        }
        error = "precompiled library '" + reference.libraryPath.string() +
                "' is referenced with different metadata or runtime files";
        return false;
    }
    linker::CoffArchiveVerifier archiveVerifier;
    std::shared_ptr<const interop::LibraryMetadata> metadata;
    if (!loadLibraryReferenceMetadata(reference, repository, metadataCodec, archiveVerifier, metadata, error))
    {
        return false;
    }
    if (inheritedImports != nullptr)
    {
        for (const interop::LibraryMetadataPlatformImport& importRecord : metadata->platformImports)
        {
            inheritedImports->append(importRecord.dllName, importRecord.symbolName);
        }
    }
    std::vector<std::string> nativeSymbols;
    if (!validateLibraryReferenceSymbols(reference, archiveVerifier, *metadata, publishedNativeMethods, nativeSymbols,
                                         error))
    {
        return false;
    }
    const auto owner = moduleOwners.find(metadata->moduleName);
    if (owner != moduleOwners.end() && foldedPathKey(owner->second) != foldedPathKey(reference.metadataPath))
    {
        error = "duplicate module name '" + metadata->moduleName + "' in precompiled library '" +
                reference.libraryPath.string() + "' and '" + owner->second.string() + "'";
        return false;
    }
    if (owner == moduleOwners.end())
    {
        moduleOwners.emplace(metadata->moduleName, reference.libraryPath);
    }
    const std::string runtimeName =
        reference.runtimePath.empty() ? std::string() : foldedPathKey(reference.runtimePath.filename());
    for (const interop::LibraryMetadataExport& exportRecord : metadata->exports)
    {
        publishedExports[exportRecord.cAbiName].push_back(
            {metadata->moduleName, runtimeName, exportRecord.returnTypeKey, exportRecord.parameterTypeKeys});
    }
    if (!validateLibraryReferenceRuntime(reference, *metadata, nativeSymbols, runtimeNames, runtimeByModule, error))
    {
        return false;
    }
    std::vector<interop::ResolvedCppBinaryDependency> cppDependencies;
    if (!metadata->cppBinaryDependencies.empty() &&
        !interop::resolveCppBinaryMetadataDependencies(metadata->cppBinaryDependencies,
                                                       reference.metadataPath.parent_path(), cppDependencies, error))
    {
        return false;
    }
    std::vector<std::pair<std::filesystem::path, std::filesystem::path>> cppRuntimeReferences;
    for (const auto& dependency : cppDependencies)
    {
        cppRuntimeReferences.emplace_back(dependency.libraryPath, dependency.runtimePath);
    }
    if (!validateCppImportRuntimes(cppRuntimeReferences, error))
    {
        return false;
    }
    validatedReferences.emplace(libraryKey, companionKey);
    if (!linkedLibraries.contains(libraryKey))
    {
        linkedLibraries.insert(libraryKey);
        libraries.push_back(reference.libraryPath);
    }
    // Preserve order and repetitions within this producer while avoiding an input
    // already supplied by a previous producer or the enclosing project.
    std::vector<std::string> currentCppDependencies;
    std::vector<std::filesystem::path> currentCppLibraries;
    for (const auto& dependency : cppDependencies)
    {
        const std::string key = foldedPathKey(dependency.libraryPath);
        if (!linkedLibraries.contains(key) && !hasEquivalentCppLibrary(linkedCppLibraries, dependency.libraryPath))
        {
            libraries.push_back(dependency.libraryPath);
            currentCppDependencies.push_back(key);
            currentCppLibraries.push_back(dependency.libraryPath);
        }
    }
    for (const auto& key : currentCppDependencies)
    {
        linkedLibraries.insert(key);
    }
    linkedCppLibraries.insert(linkedCppLibraries.end(), currentCppLibraries.begin(), currentCppLibraries.end());
    return true;
}

// RT3: one MSVC or Windows SDK runtime library added to the link once, when it exists.
static void addLinkedRuntimeLibrary(const std::filesystem::path& path, std::unordered_set<std::string>& linkedLibraries,
                                    std::vector<std::filesystem::path>& libraries)
{
    std::error_code ec;
    if (std::filesystem::is_regular_file(path, ec) && linkedLibraries.insert(foldedPathKey(path)).second)
    {
        libraries.push_back(path);
    }
}

bool validateProjectLibraryReferences(
    const frontend::ProjectCompilation& compilation, std::vector<std::filesystem::path>& libraries,
    std::unordered_set<std::string>& linkedLibraries,
    std::unordered_map<std::string, std::filesystem::path>& runtimeNames,
    std::unordered_map<std::string, std::filesystem::path>& runtimeByModule,
    std::unordered_map<std::string, std::filesystem::path>& moduleOwners,
    std::unordered_map<std::string, std::vector<PrecompiledExportContract>>& publishedExports,
    std::unordered_map<std::string, std::string>& publishedNativeMethods,
    std::vector<linker::ExternalImportModule>* inheritedImports, std::string& error)
{
    for (const std::filesystem::path& library : libraries)
    {
        linkedLibraries.insert(foldedPathKey(library));
    }
    for (const compilation::Project& project : compilation.projectGraph()->projects())
    {
        moduleOwners.emplace(project.moduleName(), project.projectFile());
    }
    std::unordered_map<std::string, std::string> validatedReferences;
    std::vector<std::filesystem::path> linkedCppLibraries;
    interop::LibraryMetadataCodec metadataCodec;
    // One builder for the whole inherited list, so its indexes span every reference.
    std::optional<ExternalImportListBuilder> inheritedImportList;
    if (inheritedImports != nullptr)
    {
        inheritedImportList.emplace(*inheritedImports);
    }
    ExternalImportListBuilder* const inheritedImportBuilder =
        inheritedImportList.has_value() ? &*inheritedImportList : nullptr;
    for (const compilation::Project& project : compilation.projectGraph()->projects())
    {
        for (const compilation::LibraryReference& reference : project.libraryReferences())
        {
            if (!validateLibraryReference(reference, compilation.libraryMetadataRepository(), metadataCodec,
                                          linkedLibraries, linkedCppLibraries, validatedReferences, runtimeNames,
                                          runtimeByModule, moduleOwners, publishedExports, publishedNativeMethods,
                                          libraries, inheritedImportBuilder, error))
            {
                return false;
            }
        }
    }
    // RT3: whether a precompiled NativeSharp library brought C/C++ libraries of its own into the link.
    const bool precompiledCppLibraries = !linkedCppLibraries.empty();
    std::vector<std::pair<std::filesystem::path, std::filesystem::path>> cppRuntimeReferences;
    for (const compilation::Project& project : compilation.projectGraph()->projects())
    {
        for (const compilation::CppLibraryReference& reference : project.cppLibraryReferences())
        {
            cppRuntimeReferences.emplace_back(reference.libraryPath, reference.runtimePath);
            if (!reference.libraryPath.empty() && linkedLibraries.insert(foldedPathKey(reference.libraryPath)).second &&
                !hasEquivalentCppLibrary(linkedCppLibraries, reference.libraryPath))
            {
                libraries.push_back(reference.libraryPath);
                linkedCppLibraries.push_back(reference.libraryPath);
            }
            // Item 18.8: the further libraries of the reference. / Las demas bibliotecas de la referencia.
            for (const auto& additional : reference.additionalLibraryPaths)
            {
                if (linkedLibraries.insert(foldedPathKey(additional)).second)
                {
                    libraries.push_back(additional);
                }
            }
        }
    }
    // System include directories also identify the matching Windows SDK and MSVC
    // toolset. Link their dynamic runtime import libraries for code instantiated
    // from C/C++ headers, rather than guessing individual runtime symbols.
    // CR5: resolve the Windows SDK library root from an `ucrt` include directory, supporting both the
    //     installed Windows Kits layout (`Include/<version>/ucrt` -> `Lib/<version>`) and the flattened
    //     layout (`include/ucrt` -> `lib`).
    const auto resolveWindowsSdkLibraryRoot = [](const std::filesystem::path& ucrtInclude)
    {
        std::error_code ec;
        const auto versioned = ucrtInclude.parent_path();
        const auto kit = versioned.parent_path();
        std::string folder = kit.filename().string();
        for (char& c : folder)
        {
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        }
        if (folder == "include" &&
            std::filesystem::is_directory(kit.parent_path() / "Lib" / versioned.filename() / "ucrt", ec))
        {
            return kit.parent_path() / "Lib" / versioned.filename();
        }
        return kit / "lib";
    };
    // RT2: the Windows SDK user-mode library directory of the first system include directory that identifies it, and
    //     whether an MSVC runtime library was linked.
    std::filesystem::path sdkUserLibraries;
    bool msvcRuntimeLinked = false;
    for (const compilation::Project& project : compilation.projectGraph()->projects())
    {
        for (const compilation::CppLibraryReference& reference : project.cppLibraryReferences())
        {
            for (const auto& include : reference.includePaths)
            {
                if (include.kind != interop::CppIncludeKind::System)
                {
                    continue;
                }
                const auto addRuntime = [&](const std::filesystem::path& path)
                {
                    std::error_code ec;
                    if (std::filesystem::is_regular_file(path, ec) &&
                        linkedLibraries.insert(foldedPathKey(path)).second)
                    {
                        libraries.push_back(path);
                    }
                };
                std::error_code ec;
                if (std::filesystem::is_regular_file(include.path / "corecrt.h", ec))
                {
                    const auto sdkLibRoot = resolveWindowsSdkLibraryRoot(include.path);
                    addRuntime(sdkLibRoot / "ucrt" / "x64" / "ucrt.lib");
                    if (sdkUserLibraries.empty())
                    {
                        sdkUserLibraries = sdkLibRoot / "um" / "x64";
                    }
                }
                ec.clear();
                // RT1: a static C or C++ library (a Library with no Runtime DLL: its code is linked into the image)
                //     compiled against the dynamic MSVC runtime (/MD, the default of MSVC and clang-cl) references the
                //     vcruntime exports (memcmp, memcpy) and, from the static part of msvcrt.lib, the /GS stack
                //     cookie (__security_cookie, __security_check_cookie) and the TLS support (_tls_index). They come
                //     from the toolset of the include directory. An import library of a DLL brings no such code, so
                //     its link is unchanged. The executable link places NativeSharp's runtime before these archives
                //     (WindowsExecutableBuilder), so a symbol both define (_fltused) stays NativeSharp's.
                //     C++ references keep msvcprt.lib and vcruntime.lib as before.
                const bool staticLibrary = !reference.libraryPath.empty() && reference.runtimePath.empty();
                if (std::filesystem::is_regular_file(include.path / "vcruntime.h", ec))
                {
                    const auto runtime = include.path.parent_path() / "lib" / "x64";
                    if (reference.language == interop::CppLanguageMode::Cpp)
                    {
                        addRuntime(runtime / "msvcprt.lib");
                    }
                    // L06: link msvcrt.lib before vcruntime.lib (canonical MSVC /MD order) so static
                    // /GS helpers (gs_report.obj: __report_gsfailure + __report_rangecheckfailure) do not
                    // collide with vcruntime.lib under lld-link /debug:full.
                    if (staticLibrary)
                    {
                        addRuntime(runtime / "msvcrt.lib");
                    }
                    if (reference.language == interop::CppLanguageMode::Cpp || staticLibrary)
                    {
                        addRuntime(runtime / "vcruntime.lib");
                    }
                    msvcRuntimeLinked =
                        msvcRuntimeLinked || reference.language == interop::CppLanguageMode::Cpp || staticLibrary;
                }
            }
        }
    }
    // RT3: C/C++ libraries that reach the link only through a precompiled NativeSharp library (its metadata lists
    //     them) were compiled by its producer against the MSVC dynamic runtime, C++ standard library included. The
    //     compilation's system include directories (--cpp-system-include) identify the toolset and Windows SDK whose
    //     runtime libraries they need, as a reference's system include directories do above. An archive member is
    //     linked only when a symbol needs it, so a C-only library gains nothing from the C++ runtime libraries.
    if (precompiledCppLibraries && activeExecutionScope != nullptr &&
        activeExecutionScope->cppSessionEnvironment.has_value())
    {
        for (const auto& include : activeExecutionScope->cppSessionEnvironment->systemIncludePaths)
        {
            std::error_code ec;
            if (std::filesystem::is_regular_file(include / "corecrt.h", ec))
            {
                const auto sdkLibRoot = resolveWindowsSdkLibraryRoot(include);
                addLinkedRuntimeLibrary(sdkLibRoot / "ucrt" / "x64" / "ucrt.lib", linkedLibraries, libraries);
                if (sdkUserLibraries.empty())
                {
                    sdkUserLibraries = sdkLibRoot / "um" / "x64";
                }
            }
            ec.clear();
            if (std::filesystem::is_regular_file(include / "vcruntime.h", ec))
            {
                const auto runtime = include.parent_path() / "lib" / "x64";
                addLinkedRuntimeLibrary(runtime / "msvcprt.lib", linkedLibraries, libraries);
                addLinkedRuntimeLibrary(runtime / "msvcrt.lib", linkedLibraries, libraries);
                addLinkedRuntimeLibrary(runtime / "vcruntime.lib", linkedLibraries, libraries);
                msvcRuntimeLinked = true;
            }
        }
    }
    // EN: RT2. The static members of the MSVC runtime libraries (the startup and processor-feature support of
    //     msvcrt.lib, among others) import Windows functions such as IsProcessorFeaturePresent from KERNEL32.dll,
    //     which the MSVC linker resolves through kernel32.lib of its default libraries. The import library NativeSharp
    //     generates for its own runtime covers only the functions that runtime calls, so the SDK's kernel32.lib is
    //     linked with any MSVC runtime library. It comes after NativeSharp's runtime, so a function both import keeps
    //     NativeSharp's import.
    if (msvcRuntimeLinked && !sdkUserLibraries.empty())
    {
        const auto kernel32 = sdkUserLibraries / "kernel32.lib";
        std::error_code ec;
        if (std::filesystem::is_regular_file(kernel32, ec) && linkedLibraries.insert(foldedPathKey(kernel32)).second)
        {
            libraries.push_back(kernel32);
        }
    }
    if (!validateCppImportRuntimes(cppRuntimeReferences, error))
    {
        return false;
    }
    return true;
}

void collectReferencedCallees(const frontend::ProjectOopMirNode* node,
                              std::unordered_set<std::string>& referencedCallees,
                              std::unordered_set<std::size_t>& referencedStaticFields)
{
    if (node == nullptr)
    {
        return;
    }
    if (!node->calleeName.empty())
    {
        referencedCallees.insert(node->calleeName);
    }
    if ((node->kind == frontend::ProjectOopMirNodeKind::StaticFieldLoad ||
         node->kind == frontend::ProjectOopMirNodeKind::StaticFieldAddress) &&
        node->memberOrdinal.has_value())
    {
        referencedStaticFields.insert(*node->memberOrdinal);
    }
    for (const auto& child : node->children)
    {
        collectReferencedCallees(child.get(), referencedCallees, referencedStaticFields);
    }
}

void collectProjectRuntimeReferences(const frontend::ProjectOopMirModel& model,
                                     std::unordered_set<std::string>& referencedCallees,
                                     std::unordered_set<std::size_t>& referencedStaticFields)
{
    for (const frontend::ProjectOopMirFunction& function : model.functions())
    {
        collectReferencedCallees(function.body.get(), referencedCallees, referencedStaticFields);
    }
    for (const frontend::ProjectOopMirFieldInitializer& initializer : model.fieldInitializers())
    {
        collectReferencedCallees(initializer.value.get(), referencedCallees, referencedStaticFields);
    }
}

void selectRuntimeForModule(const std::string& moduleName,
                            const std::unordered_map<std::string, std::filesystem::path>& runtimeByModule,
                            std::unordered_set<std::string>& selectedRuntimePaths,
                            std::vector<std::filesystem::path>& runtimeLibraries)
{
    const auto runtime = runtimeByModule.find(moduleName);
    if (runtime == runtimeByModule.end())
    {
        return;
    }
    const std::string key = foldedPathKey(runtime->second);
    if (selectedRuntimePaths.insert(key).second)
    {
        runtimeLibraries.push_back(runtime->second);
    }
}

bool validateImportedFunctionRuntime(
    const frontend::ProjectOopMirFunction& function, const std::unordered_set<std::string>& referencedCallees,
    const std::unordered_map<std::string, std::string>& publishedNativeMethods,
    const std::unordered_map<std::string, std::vector<PrecompiledExportContract>>& publishedExports,
    const std::unordered_map<std::string, std::filesystem::path>& runtimeByModule,
    std::unordered_set<std::string>& selectedRuntimePaths, std::vector<std::filesystem::path>& runtimeLibraries,
    std::string& error)
{
    if (function.isCppExternal)
    {
        return true;
    }
    if (function.isImportedNative)
    {
        if (!referencedCallees.contains(function.mangledName))
        {
            return true;
        }
        const auto owner = publishedNativeMethods.find(function.mangledName);
        if (owner == publishedNativeMethods.end())
        {
            error = "metadata-backed NativeSharp call resolved to unpublished symbol '" + function.mangledName + "'";
            return false;
        }
        selectRuntimeForModule(owner->second, runtimeByModule, selectedRuntimePaths, runtimeLibraries);
        return true;
    }
    if (!function.isImportedC || !referencedCallees.contains(function.mangledName))
    {
        return true;
    }
    const auto found = publishedExports.find(function.cAbiName);
    if (found == publishedExports.end())
    {
        return true;
    }
    const PrecompiledExportContract* contract = nullptr;
    if (!function.importDllName.empty())
    {
        const std::string requestedRuntime = foldedPathKey(pathFromUtf8(function.importDllName).filename());
        for (const PrecompiledExportContract& candidate : found->second)
        {
            if (candidate.runtimeName != requestedRuntime)
            {
                continue;
            }
            if (contract != nullptr)
            {
                error = "extern C import '" + function.cAbiName + "' is published more than once by runtime DLL '" +
                        function.importDllName + "'";
                return false;
            }
            contract = &candidate;
        }
        // This symbol may belong to a foreign DLL that happens to share its name
        // with an unrelated LibraryReference export. Only metadata for the
        // requested DLL is binding.
        if (contract == nullptr)
        {
            return true;
        }
    }
    else
    {
        if (found->second.size() != 1)
        {
            error = "extern C import '" + function.cAbiName +
                    "' is ambiguous across precompiled library metadata; qualify the DLL import";
            return false;
        }
        contract = &found->second.front();
    }
    if (function.returnTypeKey != contract->returnTypeKey || function.parameterTypeKeys != contract->parameterTypeKeys)
    {
        error = "extern C import '" + function.cAbiName +
                "' does not match the metadata signature published by module '" + contract->moduleName + "'";
        return false;
    }
    // A C export implemented by the NativeSharp producer reaches that producer's runtime.
    // A reconstructed `extern C from "kernel32.dll"` import never enters metadata.exports
    // and therefore does not select the otherwise valid but unused NativeSharp DLL.
    selectRuntimeForModule(contract->moduleName, runtimeByModule, selectedRuntimePaths, runtimeLibraries);
    return true;
}

bool appendReferencedRuntimeLibraries(
    const frontend::ProjectOopMirModel& model,
    const std::unordered_map<std::string, std::string>& publishedNativeMethods,
    const std::unordered_map<std::string, std::vector<PrecompiledExportContract>>& publishedExports,
    const std::unordered_map<std::string, std::filesystem::path>& runtimeByModule,
    std::vector<std::filesystem::path>& runtimeLibraries, std::string& error)
{
    std::unordered_set<std::string> referencedCallees;
    std::unordered_set<std::size_t> referencedStaticFields;
    collectProjectRuntimeReferences(model, referencedCallees, referencedStaticFields);
    std::unordered_set<std::string> selectedRuntimePaths;
    for (const frontend::ProjectOopMirFunction& function : model.functions())
    {
        if (!validateImportedFunctionRuntime(function, referencedCallees, publishedNativeMethods, publishedExports,
                                             runtimeByModule, selectedRuntimePaths, runtimeLibraries, error))
        {
            return false;
        }
    }
    for (const frontend::ProjectOopMirStaticField& field : model.staticFields())
    {
        if (!field.isImported || field.isConst || !referencedStaticFields.contains(field.memberOrdinal))
        {
            continue;
        }
        const auto owner = publishedNativeMethods.find(field.accessorName);
        if (owner == publishedNativeMethods.end())
        {
            error = "metadata-backed NativeSharp static field resolved to unpublished accessor '" + field.accessorName +
                    "'";
            return false;
        }
        selectRuntimeForModule(owner->second, runtimeByModule, selectedRuntimePaths, runtimeLibraries);
    }
    return true;
}

// CR6: one system include directory of the C/C++ configuration, inspected for the MSVC toolset (vcruntime.h) and
//     the Windows SDK (corecrt.h) whose C runtime startup libraries an executable links. The first directory that
//     identifies each one wins.
static void identifyCrtStartupDirectories(const std::filesystem::path& include, std::filesystem::path& toolsetLibraries,
                                          std::filesystem::path& sdkLibraries)
{
    std::error_code ec;
    if (toolsetLibraries.empty() && std::filesystem::is_regular_file(include / "vcruntime.h", ec))
    {
        toolsetLibraries = include.parent_path() / "lib" / "x64";
    }
    ec.clear();
    if (sdkLibraries.empty() && std::filesystem::is_regular_file(include / "corecrt.h", ec))
    {
        // CR5: an installed Windows SDK keeps `Include/<version>/ucrt` next to
        //     `Lib/<version>/ucrt/x64`; a flattened one keeps `include/ucrt` next to `lib/ucrt/x64`.
        const auto versioned = include.parent_path();
        const auto kit = versioned.parent_path();
        std::string folder = kit.filename().string();
        for (char& c : folder)
        {
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        }
        sdkLibraries = folder == "include" && std::filesystem::is_directory(
                                                  kit.parent_path() / "Lib" / versioned.filename() / "ucrt", ec)
                           ? kit.parent_path() / "Lib" / versioned.filename()
                           : kit / "lib";
    }
}

// CR3: the C runtime startup libraries of the target, for an executable that starts through the C runtime. C and
//     C++ sessions for an MSVC target are compiled for the DLL runtime (MR1) and their references link the DLL
//     runtime's import libraries (RT1), so the startup is the DLL runtime's one: the static startup part of that
//     runtime (msvcrt.lib) and vcruntime.lib from the MSVC toolset of the referenced system include directory, and
//     ucrt.lib and kernel32.lib from the Windows SDK of the referenced system include directory. A library already
//     in the list is not added again. When no reference names that toolset or SDK, or a library is missing, the
//     error says which.
bool appendCrtStartupLibraries(const frontend::ProjectCompilation& compilation,
                               std::vector<std::filesystem::path>& libraries, std::string& error)
{
    std::filesystem::path toolsetLibraries;
    std::filesystem::path sdkLibraries;
    for (const compilation::Project& project : compilation.projectGraph()->projects())
    {
        for (const compilation::CppLibraryReference& reference : project.cppLibraryReferences())
        {
            for (const auto& include : reference.includePaths)
            {
                if (include.kind != interop::CppIncludeKind::System)
                {
                    continue;
                }
                identifyCrtStartupDirectories(include.path, toolsetLibraries, sdkLibraries);
            }
        }
    }
    // CR6: the system include directories of the compilation (--cpp-system-include) identify them too. An executable
    //     that links C/C++ static libraries only through a precompiled module has no C/C++ reference of its own.
    if (activeExecutionScope != nullptr && activeExecutionScope->cppSessionEnvironment.has_value())
    {
        for (const auto& include : activeExecutionScope->cppSessionEnvironment->systemIncludePaths)
        {
            identifyCrtStartupDirectories(include, toolsetLibraries, sdkLibraries);
        }
    }
    if (toolsetLibraries.empty() || sdkLibraries.empty())
    {
        error = std::string("no referenced C/C++ system include directory identifies the ") +
                (toolsetLibraries.empty() ? "MSVC toolset" : "Windows SDK") +
                " whose C runtime startup libraries the "
                "executable needs; pass --crt-startup with those libraries (--link-lib)";
        return false;
    }
    const std::filesystem::path required[] = {
        toolsetLibraries / "msvcrt.lib",
        toolsetLibraries / "vcruntime.lib",
        sdkLibraries / "ucrt" / "x64" / "ucrt.lib",
        sdkLibraries / "um" / "x64" / "kernel32.lib",
    };
    std::unordered_set<std::string> present;
    for (const auto& library : libraries)
    {
        present.insert(foldedPathKey(library));
    }
    for (const auto& library : required)
    {
        std::error_code ec;
        if (!std::filesystem::is_regular_file(library, ec))
        {
            error = "the C runtime startup library '" + library.string() + "' does not exist";
            return false;
        }
        if (present.insert(foldedPathKey(library)).second)
        {
            libraries.push_back(library);
        }
    }
    return true;
}

bool appendValidatedLibraryReferences(const frontend::ProjectCompilation& compilation,
                                      std::vector<std::filesystem::path>& libraries,
                                      std::vector<std::filesystem::path>& runtimeLibraries, std::string& error,
                                      std::vector<linker::ExternalImportModule>* inheritedImports)
{
    error.clear();
    if (compilation.projectGraph() == nullptr)
    {
        error = "precompiled library validation requires a project graph";
        return false;
    }

    std::unordered_set<std::string> linkedLibraries;
    std::unordered_map<std::string, std::filesystem::path> runtimeNames;
    std::unordered_map<std::string, std::filesystem::path> runtimeByModule;
    std::unordered_map<std::string, std::filesystem::path> moduleOwners;
    std::unordered_map<std::string, std::vector<PrecompiledExportContract>> publishedExports;
    std::unordered_map<std::string, std::string> publishedNativeMethods;
    if (!validateProjectLibraryReferences(compilation, libraries, linkedLibraries, runtimeNames, runtimeByModule,
                                          moduleOwners, publishedExports, publishedNativeMethods, inheritedImports,
                                          error))
    {
        return false;
    }

    if (compilation.oopMirModel() == nullptr)
    {
        return true;
    }
    return appendReferencedRuntimeLibraries(*compilation.oopMirModel(), publishedNativeMethods, publishedExports,
                                            runtimeByModule, runtimeLibraries, error);
}

namespace
{
bool hasNonAsciiFileName(const std::filesystem::path& path)
{
    const std::u8string encoded = path.filename().u8string();
    for (const char8_t character : encoded)
    {
        if (static_cast<unsigned char>(character) >= 0x80U)
        {
            return true;
        }
    }
    return false;
}

// EN: True when the bytes of `imagePath` contain the NUL-terminated UTF-16LE file name of `runtime`, the
//     constant the Unicode loader passes to LoadLibraryExW (T08-D01).
// ES: Verdadero cuando los bytes de `imagePath` contienen el nombre de archivo UTF-16LE terminado en NUL de
//     `runtime`, la constante que el cargador Unicode pasa a LoadLibraryExW (T08-D01).
bool imageCarriesUnicodeLoader(const std::filesystem::path& imagePath, const std::filesystem::path& runtime)
{
    std::ifstream input(imagePath, std::ios::binary);
    if (!input)
    {
        return false;
    }
    const std::string bytes((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
    std::string needle;
    for (const char16_t unit : runtime.filename().u16string())
    {
        needle.push_back(static_cast<char>(unit & 0xFFU));
        needle.push_back(static_cast<char>((unit >> 8U) & 0xFFU));
    }
    needle.append(2, '\0');
    return bytes.find(needle) != std::string::npos;
}
} // namespace

bool verifyLinkedRuntimeLibraries(std::span<const std::filesystem::path> runtimeLibraries,
                                  const linker::PeExecutableInfo& image, const std::filesystem::path& imagePath,
                                  std::span<const std::filesystem::path> dynamicallyLoadedRuntimes, std::string& error)
{
    std::unordered_set<std::string> reachable;
    for (const std::string& imported : image.importedLibraries)
    {
        reachable.insert(foldedName(imported));
    }
    for (const auto& runtime : dynamicallyLoadedRuntimes)
    {
        reachable.insert(foldedPathKey(runtime.filename()));
    }
    for (const std::filesystem::path& runtime : runtimeLibraries)
    {
        if (hasNonAsciiFileName(runtime) && imageCarriesUnicodeLoader(imagePath, runtime))
        {
            reachable.insert(foldedPathKey(runtime.filename()));
        }
    }

    // An import archive is lazy: a runtime whose types are used only in another DLL's public
    // signature need not contribute a direct EXE import. Follow the declared runtime DLLs so a
    // valid transitive edge (Consumer -> Api.dll -> Types.dll) is certified without weakening
    // the Runtime identity check for libraries that do contribute symbols.
    std::unordered_set<std::string> expanded;
    bool changed = true;
    while (changed)
    {
        changed = false;
        for (const std::filesystem::path& runtime : runtimeLibraries)
        {
            const std::string runtimeName = foldedPathKey(runtime.filename());
            if (!reachable.contains(runtimeName) || !expanded.insert(runtimeName).second)
            {
                continue;
            }
            linker::PeExecutableVerifier verifier;
            if (!verifier.verifyDynamicLibrary(runtime))
            {
                error = "runtime '" + runtime.string() + "' is not a valid DLL: " + verifier.error();
                return false;
            }
            for (const std::string& imported : verifier.info().importedLibraries)
            {
                changed = reachable.insert(foldedName(imported)).second || changed;
            }
        }
    }

    for (const std::filesystem::path& runtime : runtimeLibraries)
    {
        const std::string expected = foldedPathKey(runtime.filename());
        const bool dynamic = std::any_of(dynamicallyLoadedRuntimes.begin(), dynamicallyLoadedRuntimes.end(),
                                         [&](const auto& path)
                                         {
                                             return foldedPathKey(path) == foldedPathKey(runtime);
                                         });
        if (!reachable.contains(expected) && !dynamic)
        {
            error = "linked PE does not import declared runtime DLL '" + pathToUtf8(runtime.filename()) +
                    "' directly or transitively; the import .lib does not match Runtime";
            return false;
        }
    }
    return true;
}
} // namespace nativesharp::driver
