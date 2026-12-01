#include "Internal/DriverInternal.h"
#include "nativesharp/Interop/CppBinaryDependencies.h"
#include "nativesharp/Platform/Linux/Linker/ElfDynamicSymbols.h"

#include <memory>

namespace nativesharp::driver
{
using target::BuiltinLayoutKind;

bool filesHaveEqualContents(const std::filesystem::path &left, const std::filesystem::path &right);

static bool hasEquivalentCppLibrary(const std::vector<std::filesystem::path> &libraries,
                                    const std::filesystem::path &candidate)
{
    for (const auto &library : libraries)
        if (foldedPathKey(library.filename()) == foldedPathKey(candidate.filename()) &&
            filesHaveEqualContents(library, candidate))
            return true;
    return false;
}

bool precompiledReferenceRequiresLld(const compilation::LibraryReference &reference,
                                     const compilation::ProjectLoadOptions &options)
{
    interop::LibraryMetadataCodec codec;
    std::string error;
    std::vector<compilation::LibraryReference> pending{reference};
    std::unordered_set<std::string> visited;
    while (!pending.empty())
    {
        const auto current = std::move(pending.back());
        pending.pop_back();
        if (!visited.insert(foldedPathKey(current.metadataPath)).second) continue;
        interop::LibraryMetadata metadata;
        if (!codec.read(current.metadataPath, metadata, error)) return true;
        std::vector<interop::ResolvedCppBinaryDependency> dependencies;
        if (!interop::resolveCppBinaryMetadataDependencies(
                metadata.cppBinaryDependencies, current.metadataPath.parent_path(), dependencies, error)) return true;
        for (const auto &dependency : dependencies)
        {
            bool required = false;
            if (!llvm_backend::ProjectOopObjectGenerator::requiresLldForStaticInput(
                    dependency.libraryPath, required, error) || required) return true;
        }
        for (const auto &dependency : metadata.binaryDependencies)
        {
            const std::filesystem::path libraryName(dependency.libraryFileName);
            const std::filesystem::path metadataName(dependency.metadataFileName);
            const std::filesystem::path runtimeName(dependency.runtimeFileName);
            if (libraryName.empty() || libraryName.has_parent_path() || metadataName.empty() ||
                metadataName.has_parent_path() || runtimeName.has_parent_path()) return true;
            std::vector<std::filesystem::path> roots{current.metadataPath.parent_path()};
            if (options.libraryReferenceRoot) roots.push_back(*options.libraryReferenceRoot);
            if (options.libraryReferenceFallbackRoot) roots.push_back(*options.libraryReferenceFallbackRoot);
            std::optional<compilation::LibraryReference> resolved;
            for (const auto &directory : roots)
            {
                compilation::LibraryReference candidate{directory / libraryName, directory / metadataName,
                    runtimeName.empty() ? std::filesystem::path{} : directory / runtimeName, {}};
                std::error_code fileError;
                if (!std::filesystem::is_regular_file(candidate.libraryPath, fileError)) continue;
                fileError.clear();
                if (!std::filesystem::is_regular_file(candidate.metadataPath, fileError)) continue;
                fileError.clear();
                if (!candidate.runtimePath.empty() &&
                    !std::filesystem::is_regular_file(candidate.runtimePath, fileError)) continue;
                resolved = std::move(candidate);
                break;
            }
            if (!resolved) return true;
            if (dependency.runtimeFileName.empty())
            {
                bool required = false;
                if (!llvm_backend::ProjectOopObjectGenerator::requiresLldForStaticInput(
                        resolved->libraryPath, required, error) || required) return true;
            }
            pending.push_back(std::move(*resolved));
        }
    }
    return false;
}

bool loadLibraryReferenceMetadata(const compilation::LibraryReference &reference,
                                   const compilation::LibraryMetadataRepository &repository,
                                  interop::LibraryMetadataCodec &metadataCodec,
                                   linker::TargetArchiveVerifier &archiveVerifier,
                                   std::shared_ptr<const interop::LibraryMetadata> &metadata,
                                  std::string &error)
{
    if (!archiveVerifier.verify(reference.libraryPath))
    {
        error = "precompiled library '" + reference.libraryPath.string() +
                "' is not a valid " + std::string(archiveVerifier.formatName()) + " library: " +
                archiveVerifier.error();
        return false;
    }
    std::string metadataError;
    std::shared_ptr<const interop::LibraryMetadata> decoded = repository.decode(
        reference.metadataPath,
        [&metadataCodec](std::span<const std::uint8_t> bytes,
                         interop::LibraryMetadata &result,
                         std::string &decodeError)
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
            [&metadataCodec](
                const interop::LibraryMetadata &candidate,
                std::string &verificationError)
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

bool validateLibraryReferenceSymbols(const compilation::LibraryReference &reference,
                                     const linker::TargetArchiveVerifier &archiveVerifier,
                                     const interop::LibraryMetadata &metadata,
                                     std::unordered_map<std::string, std::string> &publishedNativeMethods,
                                     std::vector<std::string> &nativeSymbols, std::string &error)
{
    const std::unordered_set<std::string> archiveSymbols(archiveVerifier.info().symbolNames.begin(),
                                                         archiveVerifier.info().symbolNames.end());
    for (const interop::LibraryMetadataExport &exportRecord : metadata.exports)
    {
        if (archiveSymbols.contains(exportRecord.cAbiName))
            continue;
        error = "precompiled library '" + reference.libraryPath.string() + "' does not contain C ABI symbol '" +
                exportRecord.cAbiName + "' published by metadata module '" + metadata.moduleName + "'";
        return false;
    }
    nativeSymbols = publishedNativeSymbols(metadata);
    for (const std::string &symbol : nativeSymbols)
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
            if (!generic.namespaceName.empty()) owner += generic.namespaceName + ".";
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
            if (field.kind == kField && field.declaringTypeKey.starts_with("type:") &&
                templateOwners.contains(field.declaringTypeKey.substr(5)))
                templateFieldTypes.insert(field.declaredTypeKey);
        for (const auto &member : metadata.members)
        {
            if (!member.declaringTypeKey.starts_with("type:")) continue;
            std::string ownerIdentity = member.declaringTypeKey.substr(5);
            const bool method = member.kind == kMethod &&
                (member.accessibility == kPublic || templateOwners.contains(ownerIdentity));
            const bool staticField = member.kind == kField && (member.flags & kStatic) != 0U;
            if ((!method && !staticField) || member.mangledName.empty() ||
                (member.flags & (kExternC | kImportedC)) != 0U || !archiveSymbols.contains(member.mangledName))
                continue;
            std::string writtenOwner = ownerIdentity;
            std::ranges::replace(writtenOwner, '+', '.');
            const bool usedByTemplate = templateOwners.contains(ownerIdentity) ||
                (method && receiverCandidates.contains(member.declaringTypeKey)) ||
                (method && (std::ranges::any_of(metadata.genericTemplates, [&](const auto &generic) {
                    return generic.sourceText.find(writtenOwner) != std::string::npos;
                }) || templateFieldTypes.contains(member.declaringTypeKey)));
            if (!usedByTemplate) continue;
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

bool validateLibraryReferenceRuntime(const compilation::LibraryReference &reference,
                                     const interop::LibraryMetadata &metadata,
                                     std::span<const std::string> nativeSymbols,
                                     std::unordered_map<std::string, std::filesystem::path> &runtimeNames,
                                     std::unordered_map<std::string, std::filesystem::path> &runtimeByModule,
                                     std::string &error)
{
    if (reference.runtimePath.empty())
        return true;
    // On Linux the runtime of a library reference is an x86-64 ELF shared library that exports every symbol the
    // metadata publishes; it may export more (symbols of the libraries it carries).
    linker::ElfDynamicSymbols runtimeSymbols;
    if (!runtimeSymbols.read(reference.runtimePath))
    {
        error = "runtime '" + reference.runtimePath.string() + "' is not a valid shared library: " +
                runtimeSymbols.error();
        return false;
    }
    std::vector<std::string> expectedExports;
    expectedExports.reserve(metadata.exports.size() + nativeSymbols.size());
    for (const interop::LibraryMetadataExport &exportRecord : metadata.exports)
    {
        expectedExports.push_back(exportRecord.cAbiName);
    }
    expectedExports.insert(expectedExports.end(), nativeSymbols.begin(), nativeSymbols.end());
    std::sort(expectedExports.begin(), expectedExports.end());
    expectedExports.erase(std::unique(expectedExports.begin(), expectedExports.end()), expectedExports.end());
    std::vector<std::string> actualExports = runtimeSymbols.definedSymbols();
    std::sort(actualExports.begin(), actualExports.end());
    actualExports.erase(std::unique(actualExports.begin(), actualExports.end()), actualExports.end());
    const std::vector<std::string> missing = missingSymbols(expectedExports, actualExports);
    if (!missing.empty())
    {
        error = "runtime shared library '" + reference.runtimePath.string() +
                "' does not export the metadata contract of module '" + metadata.moduleName + "'; missing " +
                std::to_string(missing.size()) + ": " + describeSymbols(missing);
        return false;
    }
    const std::string runtimeName = foldedPathKey(reference.runtimePath.filename());
    const auto runtimeOwner = runtimeNames.find(runtimeName);
    if (runtimeOwner != runtimeNames.end() &&
        foldedPathKey(runtimeOwner->second) != foldedPathKey(reference.runtimePath) &&
        !filesHaveEqualContents(runtimeOwner->second, reference.runtimePath))
    {
        error = "two precompiled library references require different runtime libraries named '" +
                pathToUtf8(reference.runtimePath.filename()) + "'";
        return false;
    }
    if (runtimeOwner == runtimeNames.end())
        runtimeNames.emplace(runtimeName, reference.runtimePath);
    runtimeByModule.emplace(metadata.moduleName, reference.runtimePath);
    return true;
}

bool validateLibraryReference(const compilation::LibraryReference &reference,
                               const compilation::LibraryMetadataRepository &repository,
                              interop::LibraryMetadataCodec &metadataCodec,
                              std::unordered_set<std::string> &linkedLibraries,
                              std::vector<std::filesystem::path> &linkedCppLibraries,
                              std::unordered_map<std::string, std::string> &validatedReferences,
                              std::unordered_map<std::string, std::filesystem::path> &runtimeNames,
                              std::unordered_map<std::string, std::filesystem::path> &runtimeByModule,
                              std::unordered_map<std::string, std::filesystem::path> &moduleOwners,
                              std::unordered_map<std::string, std::vector<PrecompiledExportContract>> &publishedExports,
                              std::unordered_map<std::string, std::string> &publishedNativeMethods,
                              std::vector<std::filesystem::path> &libraries, std::string &error)
{
    const std::string libraryKey = foldedPathKey(reference.libraryPath);
    // EN: LKF-251: a repeated library is skipped only when it repeats with the same metadata and runtime;
    //     the same archive paired with another .nsmeta or runtime would otherwise escape their validation.
    // ES: LKF-251: una biblioteca repetida se omite solo si se repite con la misma metadata y el mismo
    //     runtime; el mismo archivo con otro .nsmeta u otro runtime escaparía de su validación.
    const std::string companionKey = foldedPathKey(reference.metadataPath) + '\n' +
                                     (reference.runtimePath.empty() ? std::string()
                                                                    : foldedPathKey(reference.runtimePath));
    if (const auto validated = validatedReferences.find(libraryKey); validated != validatedReferences.end())
    {
        if (validated->second == companionKey)
            return true;
        error = "precompiled library '" + reference.libraryPath.string() +
                "' is referenced with different metadata or runtime files";
        return false;
    }
    linker::TargetArchiveVerifier archiveVerifier;
    std::shared_ptr<const interop::LibraryMetadata> metadata;
    if (!loadLibraryReferenceMetadata(
            reference, repository, metadataCodec, archiveVerifier, metadata, error))
        return false;
    std::vector<std::string> nativeSymbols;
    if (!validateLibraryReferenceSymbols(reference, archiveVerifier, *metadata, publishedNativeMethods, nativeSymbols,
                                         error))
        return false;
    const auto owner = moduleOwners.find(metadata->moduleName);
    if (owner != moduleOwners.end() && foldedPathKey(owner->second) != foldedPathKey(reference.metadataPath))
    {
        error = "duplicate module name '" + metadata->moduleName + "' in precompiled library '" +
                reference.libraryPath.string() + "' and '" + owner->second.string() + "'";
        return false;
    }
    if (owner == moduleOwners.end())
        moduleOwners.emplace(metadata->moduleName, reference.libraryPath);
    const std::string runtimeName =
        reference.runtimePath.empty() ? std::string() : foldedPathKey(reference.runtimePath.filename());
    for (const interop::LibraryMetadataExport &exportRecord : metadata->exports)
        publishedExports[exportRecord.cAbiName].push_back(
            {metadata->moduleName, runtimeName, exportRecord.returnTypeKey, exportRecord.parameterTypeKeys});
    if (!validateLibraryReferenceRuntime(reference, *metadata, nativeSymbols, runtimeNames, runtimeByModule, error))
        return false;
    std::vector<interop::ResolvedCppBinaryDependency> cppDependencies;
    if (!metadata->cppBinaryDependencies.empty() &&
        !interop::resolveCppBinaryMetadataDependencies(metadata->cppBinaryDependencies,
            reference.metadataPath.parent_path(), cppDependencies, error))
        return false;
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
    for (const auto &dependency : cppDependencies)
    {
        const std::string key = foldedPathKey(dependency.libraryPath);
        if (!linkedLibraries.contains(key) && !hasEquivalentCppLibrary(linkedCppLibraries, dependency.libraryPath))
        {
            libraries.push_back(dependency.libraryPath);
            currentCppDependencies.push_back(key);
            currentCppLibraries.push_back(dependency.libraryPath);
        }
    }
    for (const auto &key : currentCppDependencies)
        linkedLibraries.insert(key);
    linkedCppLibraries.insert(linkedCppLibraries.end(), currentCppLibraries.begin(), currentCppLibraries.end());
    return true;
}

bool validateProjectLibraryReferences(
    const frontend::ProjectCompilation &compilation, std::vector<std::filesystem::path> &libraries,
    std::unordered_set<std::string> &linkedLibraries,
    std::unordered_map<std::string, std::filesystem::path> &runtimeNames,
    std::unordered_map<std::string, std::filesystem::path> &runtimeByModule,
    std::unordered_map<std::string, std::filesystem::path> &moduleOwners,
    std::unordered_map<std::string, std::vector<PrecompiledExportContract>> &publishedExports,
    std::unordered_map<std::string, std::string> &publishedNativeMethods, std::string &error)
{
    for (const std::filesystem::path &library : libraries)
        linkedLibraries.insert(foldedPathKey(library));
    for (const compilation::Project &project : compilation.projectGraph()->projects())
        moduleOwners.emplace(project.moduleName(), project.projectFile());
    std::unordered_map<std::string, std::string> validatedReferences;
    std::vector<std::filesystem::path> linkedCppLibraries;
    interop::LibraryMetadataCodec metadataCodec;
    for (const compilation::Project &project : compilation.projectGraph()->projects())
        for (const compilation::LibraryReference &reference : project.libraryReferences())
            if (!validateLibraryReference(reference, compilation.libraryMetadataRepository(), metadataCodec,
                                           linkedLibraries, linkedCppLibraries, validatedReferences, runtimeNames,
                                          runtimeByModule, moduleOwners, publishedExports, publishedNativeMethods,
                                          libraries, error))
                return false;
    for (const compilation::Project &project : compilation.projectGraph()->projects())
        for (const compilation::CppLibraryReference &reference : project.cppLibraryReferences())
        {
            if (!reference.libraryPath.empty() && linkedLibraries.insert(foldedPathKey(reference.libraryPath)).second &&
                !hasEquivalentCppLibrary(linkedCppLibraries, reference.libraryPath))
            {
                libraries.push_back(reference.libraryPath);
                linkedCppLibraries.push_back(reference.libraryPath);
            }
            // Item 18.8: the further libraries of the reference. / Las demas bibliotecas de la referencia.
            for (const auto& additional : reference.additionalLibraryPaths)
                if (linkedLibraries.insert(foldedPathKey(additional)).second) libraries.push_back(additional);
        }
    return true;
}

void collectReferencedCallees(const frontend::ProjectOopMirNode *node,
                              std::unordered_set<std::string> &referencedCallees,
                              std::unordered_set<std::size_t> &referencedStaticFields)
{
    if (node == nullptr)
        return;
    if (!node->calleeName.empty())
        referencedCallees.insert(node->calleeName);
    if ((node->kind == frontend::ProjectOopMirNodeKind::StaticFieldLoad ||
         node->kind == frontend::ProjectOopMirNodeKind::StaticFieldAddress) &&
        node->memberOrdinal.has_value())
        referencedStaticFields.insert(*node->memberOrdinal);
    for (const auto &child : node->children)
        collectReferencedCallees(child.get(), referencedCallees, referencedStaticFields);
}

void collectProjectRuntimeReferences(const frontend::ProjectOopMirModel &model,
                                     std::unordered_set<std::string> &referencedCallees,
                                     std::unordered_set<std::size_t> &referencedStaticFields)
{
    for (const frontend::ProjectOopMirFunction &function : model.functions())
        collectReferencedCallees(function.body.get(), referencedCallees, referencedStaticFields);
    for (const frontend::ProjectOopMirFieldInitializer &initializer : model.fieldInitializers())
        collectReferencedCallees(initializer.value.get(), referencedCallees, referencedStaticFields);
}

void selectRuntimeForModule(const std::string &moduleName,
                            const std::unordered_map<std::string, std::filesystem::path> &runtimeByModule,
                            std::unordered_set<std::string> &selectedRuntimePaths,
                            std::vector<std::filesystem::path> &runtimeLibraries)
{
    const auto runtime = runtimeByModule.find(moduleName);
    if (runtime == runtimeByModule.end())
        return;
    const std::string key = foldedPathKey(runtime->second);
    if (selectedRuntimePaths.insert(key).second)
        runtimeLibraries.push_back(runtime->second);
}

bool validateImportedFunctionRuntime(
    const frontend::ProjectOopMirFunction &function, const std::unordered_set<std::string> &referencedCallees,
    const std::unordered_map<std::string, std::string> &publishedNativeMethods,
    const std::unordered_map<std::string, std::vector<PrecompiledExportContract>> &publishedExports,
    const std::unordered_map<std::string, std::filesystem::path> &runtimeByModule,
    std::unordered_set<std::string> &selectedRuntimePaths, std::vector<std::filesystem::path> &runtimeLibraries,
    std::string &error)
{
    if (function.isCppExternal) return true;
    if (function.isImportedNative)
    {
        if (!referencedCallees.contains(function.mangledName))
            return true;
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
        return true;
    const auto found = publishedExports.find(function.cAbiName);
    if (found == publishedExports.end())
        return true;
    const PrecompiledExportContract *contract = nullptr;
    if (!function.importDllName.empty())
    {
        const std::string requestedRuntime =
            foldedPathKey(pathFromUtf8(function.importDllName).filename());
        for (const PrecompiledExportContract &candidate : found->second)
        {
            if (candidate.runtimeName != requestedRuntime)
                continue;
            if (contract != nullptr)
            {
                error = "extern C import '" + function.cAbiName + "' is published more than once by runtime library '" +
                        function.importDllName + "'";
                return false;
            }
            contract = &candidate;
        }
        // This symbol may belong to a foreign library that happens to share its name
        // with an unrelated LibraryReference export. Only metadata for the
        // requested library is binding.
        if (contract == nullptr)
            return true;
    }
    else
    {
        if (found->second.size() != 1)
        {
            error = "extern C import '" + function.cAbiName +
                    "' is ambiguous across precompiled library metadata; qualify the library of the import";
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
    // A reconstructed `extern C from "<library>"` import never enters metadata.exports
    // and therefore does not select the otherwise valid but unused NativeSharp runtime.
    selectRuntimeForModule(contract->moduleName, runtimeByModule, selectedRuntimePaths, runtimeLibraries);
    return true;
}

bool appendReferencedRuntimeLibraries(
    const frontend::ProjectOopMirModel &model,
    const std::unordered_map<std::string, std::string> &publishedNativeMethods,
    const std::unordered_map<std::string, std::vector<PrecompiledExportContract>> &publishedExports,
    const std::unordered_map<std::string, std::filesystem::path> &runtimeByModule,
    std::vector<std::filesystem::path> &runtimeLibraries, std::string &error)
{
    std::unordered_set<std::string> referencedCallees;
    std::unordered_set<std::size_t> referencedStaticFields;
    collectProjectRuntimeReferences(model, referencedCallees, referencedStaticFields);
    std::unordered_set<std::string> selectedRuntimePaths;
    for (const frontend::ProjectOopMirFunction &function : model.functions())
        if (!validateImportedFunctionRuntime(function, referencedCallees, publishedNativeMethods, publishedExports,
                                             runtimeByModule, selectedRuntimePaths, runtimeLibraries, error))
            return false;
    for (const frontend::ProjectOopMirStaticField &field : model.staticFields())
    {
        if (!field.isImported || field.isConst || !referencedStaticFields.contains(field.memberOrdinal))
            continue;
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

// Validates the precompiled and C/C++ library references of the compilation and appends their link inputs.
bool appendValidatedLibraryReferences(const frontend::ProjectCompilation &compilation,
                                      std::vector<std::filesystem::path> &libraries,
                                      std::vector<std::filesystem::path> &runtimeLibraries, std::string &error)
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
                                          moduleOwners, publishedExports, publishedNativeMethods, error))
        return false;

    if (compilation.oopMirModel() == nullptr)
        return true;
    return appendReferencedRuntimeLibraries(*compilation.oopMirModel(), publishedNativeMethods, publishedExports,
                                            runtimeByModule, runtimeLibraries, error);
}

} // namespace nativesharp::driver
