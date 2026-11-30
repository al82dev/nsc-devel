#include "Internal/DriverInternal.h"
#include "nativesharp/Interop/CppBinaryDependencies.h"
#include "nativesharp/Basic/Sha256.h"
#include "../LLVM/Internal/CppTlsDllAlias.h"

#include <fstream>
#include <unordered_set>

namespace nativesharp::driver
{
using target::BuiltinLayoutKind;

bool collectCppRuntimeCandidates(const frontend::ProjectCompilation &compilation,
                                 std::vector<std::filesystem::path> &candidates,
                                 std::string &error)
{
    if (!compilation.projectGraph()) { error = "C/C++ runtime selection requires a project graph"; return false; }
    interop::LibraryMetadataCodec codec;
    std::vector<std::filesystem::path> result;
    for (const auto &project : compilation.projectGraph()->projects())
    {
        for (const auto &reference : project.cppLibraryReferences())
            if (!reference.runtimePath.empty()) result.push_back(reference.runtimePath);
        for (const auto &reference : project.libraryReferences())
        {
            const auto metadata = compilation.libraryMetadataRepository().decode(
                reference.metadataPath,
                [&codec](std::span<const std::uint8_t> bytes, interop::LibraryMetadata &model,
                         std::string &why) { return codec.read(bytes, model, why); }, error);
            if (!metadata) return false;
            if (metadata->cppBinaryDependencies.empty()) continue;
            std::vector<interop::ResolvedCppBinaryDependency> dependencies;
            if (!interop::resolveCppBinaryMetadataDependencies(metadata->cppBinaryDependencies,
                    reference.metadataPath.parent_path(), dependencies, error)) return false;
            for (const auto &dependency : dependencies)
                if (!dependency.runtimePath.empty()) result.push_back(dependency.runtimePath);
        }
    }
    candidates = std::move(result);
    return true;
}

bool collectCppRuntimesRequiringIsolation(const frontend::ProjectCompilation &compilation,
                                          std::unordered_set<std::string> &identities, std::string &error)
{
    // EN: T08-D05b. Same closure as the packaging (a dependency is a sibling DLL that the PE names), evaluated
    //     before HIR. A root needs isolation when a DLL of its closure, other than the root itself, has a
    //     homonym with other contents in some closure. An invalid DLL is skipped here: the packaging reports it.
    // ES: T08-D05b. El mismo cierre que el empaquetado (una dependencia es una DLL hermana que nombra el PE),
    //     evaluado antes de HIR. Una raiz necesita aislamiento si una DLL de su cierre, distinta de la propia raiz,
    //     tiene un homonimo con otro contenido en algun cierre. Una DLL invalida se omite aqui: la informa el
    //     empaquetado.
    identities.clear();
    if (!compilation.projectGraph()) return true;
    std::vector<std::filesystem::path> candidates;
    if (!collectCppRuntimeCandidates(compilation, candidates, error)) return false;
    std::vector<std::filesystem::path> files;
    std::vector<std::vector<std::size_t>> imports;
    std::unordered_map<std::string, std::size_t> index;
    const auto addFile = [&](const std::filesystem::path &path) -> std::size_t
    {
        const auto [found, inserted] = index.emplace(foldedPathKey(path), files.size());
        if (inserted)
        {
            files.push_back(path);
            imports.emplace_back();
        }
        return found->second;
    };
    std::vector<std::size_t> roots;
    for (const auto &candidate : candidates) roots.push_back(addFile(candidate));
    if (roots.size() < 2) return true;
    for (std::size_t position = 0; position < files.size(); ++position)
    {
        linker::PeExecutableVerifier verifier;
        if (!verifier.verifyDynamicLibrary(files[position])) continue;
        for (const std::string &importedName : verifier.info().importedLibraries)
        {
            const std::filesystem::path sibling = files[position].parent_path() / importedName;
            std::error_code existsError;
            if (!std::filesystem::is_regular_file(sibling, existsError)) continue;
            const std::size_t imported = addFile(sibling);
            imports[position].push_back(imported);
        }
    }
    std::vector<std::string> digests(files.size());
    std::unordered_map<std::string, std::unordered_set<std::string>> contentsByName;
    for (std::size_t position = 0; position < files.size(); ++position)
    {
        basic::Sha256Digest digest{};
        std::uintmax_t size = 0;
        if (!basic::sha256File(files[position], digest, size, error)) return false;
        digests[position] = basic::sha256Hex(digest);
        contentsByName[foldedPathKey(files[position].filename())].insert(digests[position]);
    }
    for (const std::size_t root : roots)
    {
        std::vector<std::size_t> closure{root};
        std::unordered_set<std::size_t> seen{root};
        bool conflict = false;
        for (std::size_t position = 0; position < closure.size(); ++position)
            for (const std::size_t imported : imports[closure[position]])
                if (seen.insert(imported).second)
                {
                    closure.push_back(imported);
                    const std::string name = foldedPathKey(files[imported].filename());
                    if (name != foldedPathKey(files[root].filename()) && contentsByName[name].size() > 1)
                        conflict = true;
                }
        if (conflict) identities.insert(pathToUtf8(files[root].filename()) + ":" + digests[root]);
    }
    return true;
}

bool appendReferencedCppRuntimes(const frontend::ProjectCompilation &compilation,
                                 const linker::PeExecutableInfo &image,
                                 std::vector<std::filesystem::path> &runtimeLibraries,
                                 std::vector<std::filesystem::path> &dynamicallyLoadedRuntimes,
                                 std::string &error)
{
    std::vector<std::filesystem::path> candidates;
    if (!collectCppRuntimeCandidates(compilation, candidates, error)) return false;
    auto selected = runtimeLibraries;
    std::unordered_set<std::string> selectedPaths;
    for (const auto &path : selected) selectedPaths.insert(foldedPathKey(path));
    std::unordered_set<std::string> importedNames;
    std::unordered_set<std::string> dynamicIdentities;
    if (const auto *mir = compilation.oopMirModel())
    {
        const auto fields = mir->staticFields();
        for (const auto &field : fields)
        {
            if (!field.isCppExternal || !field.cppThreadLocal || !field.cppDllImport ||
                field.cppTlsRuntimeIdentity.empty()) continue;
            const bool collision = std::any_of(fields.begin(), fields.end(), [&](const auto &other) {
                return other.isCppExternal && other.cppThreadLocal && other.cppDllImport &&
                    other.storageSymbol == field.storageSymbol && !other.cppTlsRuntimeIdentity.empty() &&
                    other.cppTlsRuntimeIdentity != field.cppTlsRuntimeIdentity;
            });
            if (collision) dynamicIdentities.insert(field.cppTlsRuntimeIdentity);
        }
    }
    std::unordered_set<std::string> matchedIdentities;
    std::vector<std::filesystem::path> dynamicPaths;
    for (const auto &candidate : candidates)
    {
        if (dynamicIdentities.empty()) break;
        basic::Sha256Digest digest{};
        std::uintmax_t size = 0;
        if (!basic::sha256File(candidate, digest, size, error)) return false;
        const auto encodedName = candidate.filename().generic_u8string();
        const auto identity = std::string(reinterpret_cast<const char*>(encodedName.data()), encodedName.size()) +
            ":" + basic::sha256Hex(digest);
        if (!dynamicIdentities.contains(identity)) continue;
        matchedIdentities.insert(identity);
        if (selectedPaths.insert(foldedPathKey(candidate)).second) selected.push_back(candidate);
        dynamicPaths.push_back(candidate);
    }
    if (matchedIdentities.size() != dynamicIdentities.size())
    {
        error = "a dynamically resolved C TLS runtime is missing from the declared dependencies";
        return false;
    }
    for (const auto &name : image.importedLibraries) importedNames.insert(foldedName(name));
    std::size_t scanned = 0;
    bool changed = true;
    while (changed)
    {
        changed = false;
        while (scanned < selected.size())
        {
            linker::PeExecutableVerifier verifier;
            if (!verifier.verifyDynamicLibrary(selected[scanned]))
            {
                error = "runtime dependency '" + selected[scanned].string() + "' is not a valid AMD64 DLL: " + verifier.error();
                return false;
            }
            for (const auto &name : verifier.info().importedLibraries)
                importedNames.insert(foldedName(name));
            ++scanned;
        }
        for (const auto &candidate : candidates)
            if (importedNames.contains(foldedPathKey(candidate.filename())) &&
                selectedPaths.insert(foldedPathKey(candidate)).second)
            {
                selected.push_back(candidate);
                changed = true;
            }
    }
    runtimeLibraries = std::move(selected);
    dynamicallyLoadedRuntimes = std::move(dynamicPaths);
    return true;
}

bool selectCppTlsRuntimeAliases(const frontend::ProjectCompilation &compilation,
                                std::span<const std::filesystem::path> dynamicallyLoadedRuntimes,
                                CppTlsRuntimeAliases &aliases, std::string &error)
{
    aliases.clear();
    const auto *mir = compilation.oopMirModel();
    if (!mir) return true;
    const auto fields = mir->staticFields();
    std::unordered_set<std::string> identities;
    for (const auto &field : fields)
    {
        if (!field.isCppExternal || !field.cppThreadLocal || !field.cppDllImport ||
            field.cppTlsRuntimeIdentity.empty()) continue;
        if (std::any_of(fields.begin(), fields.end(), [&](const auto &other) {
                return other.isCppExternal && other.cppThreadLocal && other.cppDllImport &&
                    other.storageSymbol == field.storageSymbol &&
                    other.cppTlsRuntimeIdentity != field.cppTlsRuntimeIdentity &&
                    interop::cppTlsSameDllName(field.cppTlsRuntimeIdentity, other.cppTlsRuntimeIdentity);
            })) identities.insert(field.cppTlsRuntimeIdentity);
    }
    if (identities.empty()) return true;
    std::unordered_set<std::string> matched;
    for (const auto &path : dynamicallyLoadedRuntimes)
    {
        basic::Sha256Digest digest{};
        std::uintmax_t size = 0;
        if (!basic::sha256File(path, digest, size, error)) return false;
        const std::string identity = pathToUtf8(path.filename()) + ":" + basic::sha256Hex(digest);
        if (!identities.contains(identity)) continue;
        const std::string alias = interop::cppTlsDllAlias(identity);
        if (alias.empty()) { error = "invalid C TLS DLL identity"; return false; }
        aliases.emplace(foldedPathKey(path), alias);
        matched.insert(identity);
    }
    if (matched.size() != identities.size())
    {
        error = "cannot locate all DLLs needed for C TLS aliases";
        return false;
    }
    return true;
}

bool computeCppTlsRuntimeAliases(const frontend::ProjectCompilation &compilation,
                                 std::span<const std::filesystem::path> dynamicallyLoadedRuntimes,
                                 std::span<const std::filesystem::path> runtimeLibraries,
                                 const linker::PeExecutableInfo &image,
                                 CppTlsRuntimeAliases &aliases, std::string &error)
{
    if (!selectCppTlsRuntimeAliases(compilation, dynamicallyLoadedRuntimes, aliases, error)) return false;
    if (aliases.empty()) return true;
    std::unordered_set<std::string> renamedNames;
    for (const auto &path : dynamicallyLoadedRuntimes)
        if (aliases.contains(foldedPathKey(path))) renamedNames.insert(foldedPathKey(path.filename()));
    const auto hasAmbiguousImport = [&](const linker::PeExecutableInfo &info) {
        return std::any_of(info.importedLibraries.begin(), info.importedLibraries.end(),
            [&](const std::string &name) { return renamedNames.contains(foldedName(name)); });
    };
    if (hasAmbiguousImport(image))
    {
        error = "same-named C TLS DLLs are also imported directly and cannot yet be distinguished";
        return false;
    }
    for (const auto &path : runtimeLibraries)
    {
        linker::PeExecutableVerifier verifier;
        if (!verifier.verifyDynamicLibrary(path))
        {
            error = "cannot inspect C TLS runtime '" + pathToUtf8(path) + "': " + verifier.error();
            return false;
        }
        if (hasAmbiguousImport(verifier.info()))
        {
            error = "same-named C TLS DLLs are also imported transitively and cannot yet be distinguished";
            return false;
        }
    }
    return true;
}

bool validateCppRuntimeDestinations(const frontend::ProjectCompilation &compilation,
                                    std::span<const std::filesystem::path> runtimeLibraries,
                                    const CppTlsRuntimeAliases &aliases,
                                    const std::filesystem::path &destinationDirectory,
                                    std::string &error)
{
    std::vector<std::filesystem::path> candidates;
    if (!collectCppRuntimeCandidates(compilation, candidates, error)) return false;
    std::unordered_set<std::string> selected;
    for (const auto &path : runtimeLibraries) selected.insert(foldedPathKey(path));
    for (const auto &source : candidates)
        {
            if (source.empty() || !selected.contains(foldedPathKey(source))) continue;
            const auto alias = aliases.find(foldedPathKey(source));
            const auto destination = destinationDirectory /
                (alias == aliases.end() ? source.filename() : pathFromUtf8(alias->second));
            std::error_code ec;
            const bool exists = std::filesystem::exists(destination, ec);
            if (ec)
            {
                error = "cannot inspect C/C++ runtime destination '" + pathToUtf8(destination) + "': " + ec.message();
                return false;
            }
            if (exists && !filesHaveEqualContents(source, destination))
            {
                error = "runtime package destination already contains a different '" + pathToUtf8(destination.filename()) + "': '" + pathToUtf8(destination) + "'";
                return false;
            }
        }
    return true;
}

bool validatePackagedCppRuntimeDestinations(const frontend::ProjectCompilation &compilation,
                                            std::span<const std::filesystem::path> runtimeLibraries,
                                            std::span<const std::filesystem::path> stagedRuntimes,
                                            const std::filesystem::path &destinationDirectory,
                                            bool &protectExisting,
                                            std::string &error)
{
    std::vector<std::filesystem::path> candidates;
    if (!collectCppRuntimeCandidates(compilation, candidates, error)) return false;
    std::unordered_set<std::string> selected;
    for (const auto &path : runtimeLibraries) selected.insert(foldedPathKey(path));
    bool hasCppRuntime = false;
    for (const auto &candidate : candidates)
        hasCppRuntime |= selected.contains(foldedPathKey(candidate));
    protectExisting = hasCppRuntime;
    if (!hasCppRuntime) return true;
    for (const auto &source : stagedRuntimes)
    {
        const auto destination = destinationDirectory / runtimePackageRelativePath(source);
        std::error_code ec;
        const bool exists = std::filesystem::exists(destination, ec);
        if (ec)
        {
            error = "cannot inspect runtime destination '" + pathToUtf8(destination) + "': " + ec.message();
            return false;
        }
        if (exists && !filesHaveEqualContents(source, destination))
        {
            error = "runtime package destination already contains a different '" + pathToUtf8(destination.filename()) + "': '" + pathToUtf8(destination) + "'";
            return false;
        }
    }
    return true;
}

namespace
{
// EN: T08-D05. Names of the isolation artifacts: one private assembly folder per alias and the activation
//     context manifest that the alias loader (`__nsc_cpp_dll_tls_export`) activates around LoadLibraryExW.
// ES: T08-D05. Nombres de los artefactos de aislamiento: una carpeta de ensamblado privado por alias y el
//     manifiesto de contexto de activacion que el cargador del alias activa alrededor de LoadLibraryExW.
constexpr std::string_view kIsolationAssemblyPrefix = "NativeSharp.Isolation.";

} // namespace

std::filesystem::path runtimePackageRelativePath(const std::filesystem::path &stagedRuntime)
{
    const std::filesystem::path folder = stagedRuntime.parent_path().filename();
    if (pathToUtf8(folder).starts_with(kIsolationAssemblyPrefix)) return folder / stagedRuntime.filename();
    return stagedRuntime.filename();
}


} // namespace nativesharp::driver
