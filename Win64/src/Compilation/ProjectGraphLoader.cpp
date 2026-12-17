#include "nativesharp/Compilation/ProjectGraphLoader.h"

#include "Internal/GraphLoadState.h"
#include "Internal/LoadedProject.h"
#include "Internal/VisitState.h"

#include "../Frontend/Internal/IndexShadowCheckSwitch.h"
#include "../Frontend/Internal/IndexShadowMismatch.h"

#include "nativesharp/Compilation/ProjectLoader.h"
#include "nativesharp/Driver/CompilationWorkerPool.h"
#include "nativesharp/Language/ModuleSemantics.h"

#include <algorithm>
#include <cctype>
#include <exception>
#include <map>
#include <set>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace nativesharp::compilation
{
namespace
{
using detail::GraphLoadState;
using detail::LoadedProject;
using detail::VisitState;

std::string pathKey(const std::filesystem::path& path)
{
    const auto encoded = path.generic_u8string();
    std::string key(reinterpret_cast<const char*>(encoded.data()), encoded.size());
    std::transform(key.begin(), key.end(), key.begin(),
                   [](unsigned char value)
                   {
                       return static_cast<char>(std::tolower(value));
                   });
    return key;
}

// EN: T08-002: UTF-8 spelling of a file stem, comparable with module names (which are UTF-8). The
//     narrow `path::string()` used before threw for names the active code page cannot represent.
// ES: T08-002: escritura UTF-8 del nombre base de un archivo, comparable con los nombres de módulo
//     (UTF-8). `path::string()`, usado antes, lanzaba con nombres que la página de códigos no representa.
std::string stemUtf8(const std::filesystem::path& path)
{
    const auto encoded = path.stem().u8string();
    return std::string(reinterpret_cast<const char*>(encoded.data()), encoded.size());
}

std::filesystem::path canonicalPath(const std::filesystem::path& path)
{
    std::error_code errorCode;
    const std::filesystem::path canonical = std::filesystem::weakly_canonical(path, errorCode);
    if (errorCode)
    {
        return std::filesystem::absolute(path).lexically_normal();
    }
    return canonical;
}

std::string cycleMessage(const GraphLoadState& state, const std::filesystem::path& repeatedPath)
{
    const std::string repeatedKey = pathKey(repeatedPath);
    std::size_t begin = 0;
    while (begin < state.pathStack.size() && pathKey(state.pathStack[begin]) != repeatedKey)
    {
        ++begin;
    }

    std::string message = "project reference cycle: ";
    for (std::size_t index = begin; index < state.moduleStack.size(); ++index)
    {
        if (index != begin)
        {
            message += " -> ";
        }
        message += state.moduleStack[index];
    }
    if (begin < state.moduleStack.size())
    {
        message += " -> " + state.moduleStack[begin];
    }
    else
    {
        message += repeatedPath.generic_string();
    }
    return message;
}

bool visitProject(const std::filesystem::path& projectFile, const std::map<std::string, Project>& projects,
                  GraphLoadState& state, std::string& error)
{
    const std::filesystem::path canonical = canonicalPath(projectFile);
    const std::string key = pathKey(canonical);
    const auto visit = state.visits.find(key);
    if (visit != state.visits.end())
    {
        if (visit->second == VisitState::Complete)
        {
            return true;
        }
        error = cycleMessage(state, canonical);
        return false;
    }

    const auto loaded = projects.find(key);
    if (loaded == projects.end())
    {
        error = "internal error: discovered project was not loaded: '" + canonical.generic_string() + "'";
        return false;
    }
    const Project& project = loaded->second;
    state.visits.emplace(key, VisitState::Visiting);
    state.pathStack.push_back(project.projectFile());
    state.moduleStack.push_back(project.moduleName());

    std::vector<std::filesystem::path> references(project.projectReferences().begin(),
                                                  project.projectReferences().end());
    std::ranges::sort(references, {},
                      [](const std::filesystem::path& path)
                      {
                          return pathKey(canonicalPath(path));
                      });
    for (const std::filesystem::path& reference : references)
    {
        const auto dependency = projects.find(pathKey(canonicalPath(reference)));
        if (dependency == projects.end())
        {
            error = "internal error: project reference was not loaded: '" + reference.generic_string() + "'";
            return false;
        }
        if (!visitProject(reference, projects, state, error))
        {
            return false;
        }
    }

    state.pathStack.pop_back();
    state.moduleStack.pop_back();
    state.visits[key] = VisitState::Complete;
    state.orderedProjects.push_back(project);
    return true;
}

bool normalizeTransitiveSourceOwnership(std::vector<Project>& projects, std::string& error)
{
    // A source file has one semantic module owner even when broad globs in several referenced
    // projects discover it. Dependency-first graph order preserves the historical owner.
    // The key of each source is computed once here and reused by the second pass.
    std::unordered_map<std::string, std::size_t> sourceOwner;
    std::vector<std::vector<std::string>> sourceKeys(projects.size());
    for (std::size_t ordinal = 0; ordinal < projects.size(); ++ordinal)
    {
        sourceKeys[ordinal].reserve(projects[ordinal].sourceSet().sources().size());
        for (const ProjectSource& source : projects[ordinal].sourceSet().sources())
        {
            sourceKeys[ordinal].push_back(pathKey(canonicalPath(source.absolutePath)));
            sourceOwner.try_emplace(sourceKeys[ordinal].back(), ordinal);
        }
    }

    std::vector<Project> normalized;
    normalized.reserve(projects.size());
    for (std::size_t ordinal = 0; ordinal < projects.size(); ++ordinal)
    {
        const Project& project = projects[ordinal];
        ProjectSourceSet ownSources(project.sourceSet().projectDirectory());
        const std::span<const ProjectSource> sources = project.sourceSet().sources();
        for (std::size_t index = 0; index < sources.size(); ++index)
        {
            const ProjectSource& source = sources[index];
            const auto owner = sourceOwner.find(sourceKeys[ordinal][index]);
            if (owner == sourceOwner.end() || owner->second != ordinal)
            {
                continue;
            }
            // The source comes from a set of the same project directory: it is canonical and
            // already validated.
            if (!ownSources.addCanonical(source.absolutePath, source.projectRelativePath, error))
            {
                return false;
            }
        }
        if (!ownSources.finalize(error, true))
        {
            return false;
        }
        normalized.emplace_back(
            project.projectFile(), project.moduleName(), project.outputKind(), std::move(ownSources),
            std::vector<std::filesystem::path>(project.projectReferences().begin(), project.projectReferences().end()),
            std::vector<LibraryReference>(project.libraryReferences().begin(), project.libraryReferences().end()),
            std::vector<SdkManifest>(project.sdkReferences().begin(), project.sdkReferences().end()),
            project.panicProfile(), std::string(project.panicHandler()), std::string(project.packageName()),
            std::vector<std::string>(project.friendModules().begin(), project.friendModules().end()),
            std::vector<CppLibraryReference>(project.cppLibraryReferences().begin(),
                                             project.cppLibraryReferences().end()),
            project.cppConsumerVolatileMode());
    }

    projects = std::move(normalized);
    return true;
}

/// Sorts values by a string key computed once per value. The same std::ranges::sort runs over
/// (key, value) pairs and compares only the keys, so the comparisons and therefore the resulting
/// order (including the order of equal keys) are those of sorting the values with the key as
/// projection, without recomputing the key in every comparison.
template <typename Value, typename KeyFunction> void sortByPrecomputedKey(std::vector<Value>& values, KeyFunction key)
{
    std::vector<std::pair<std::string, Value>> keyed;
    keyed.reserve(values.size());
    for (Value& value : values)
    {
        std::string valueKey = key(value);
        keyed.emplace_back(std::move(valueKey), std::move(value));
    }
    std::ranges::sort(keyed, {}, &std::pair<std::string, Value>::first);
    for (std::size_t index = 0; index < keyed.size(); ++index)
    {
        values[index] = std::move(keyed[index].second);
    }
}

void preferExactSourceModuleArtifacts(std::map<std::string, Project>& projects,
                                      const std::map<std::string, std::filesystem::path>& moduleOwners)
{
    std::map<std::string, Project> rewired;
    for (const auto& [key, project] : projects)
    {
        std::vector<std::filesystem::path> projectReferences(project.projectReferences().begin(),
                                                             project.projectReferences().end());
        std::vector<LibraryReference> libraryReferences;
        libraryReferences.reserve(project.libraryReferences().size());
        const std::string projectKey = pathKey(canonicalPath(project.projectFile()));
        std::unordered_set<std::string> referencedKeys;
        for (const std::filesystem::path& path : projectReferences)
        {
            referencedKeys.insert(pathKey(canonicalPath(path)));
        }
        for (const LibraryReference& reference : project.libraryReferences())
        {
            const std::string libraryStem = stemUtf8(reference.libraryPath);
            const std::string metadataStem = stemUtf8(reference.metadataPath);
            const auto source = libraryStem == metadataStem
                                    ? moduleOwners.find(language::canonicalWindowsModuleIdentity({}, libraryStem))
                                    : moduleOwners.end();
            const std::string sourceKey =
                source == moduleOwners.end() ? std::string() : pathKey(canonicalPath(source->second));
            if (source == moduleOwners.end() || sourceKey == projectKey)
            {
                libraryReferences.push_back(reference);
                continue;
            }

            if constexpr (frontend::internal::kIndexShadowCheckEnabled)
            {
                const bool scanned = std::ranges::any_of(projectReferences,
                                                         [&](const std::filesystem::path& path)
                                                         {
                                                             return pathKey(canonicalPath(path)) == sourceKey;
                                                         });
                if (scanned != referencedKeys.contains(sourceKey))
                {
                    frontend::internal::reportIndexShadowMismatch("preferExactSourceModuleArtifacts", sourceKey);
                }
            }
            if (referencedKeys.insert(sourceKey).second)
            {
                projectReferences.push_back(source->second);
            }
        }
        sortByPrecomputedKey(projectReferences,
                             [](const std::filesystem::path& path)
                             {
                                 return pathKey(canonicalPath(path));
                             });
        sortByPrecomputedKey(libraryReferences,
                             [](const LibraryReference& reference)
                             {
                                 return pathKey(canonicalPath(reference.libraryPath));
                             });
        rewired.emplace(
            key,
            Project(project.projectFile(), project.moduleName(), project.outputKind(), project.sourceSet(),
                    std::move(projectReferences), std::move(libraryReferences),
                    std::vector<SdkManifest>(project.sdkReferences().begin(), project.sdkReferences().end()),
                    project.panicProfile(), std::string(project.panicHandler()), std::string(project.packageName()),
                    std::vector<std::string>(project.friendModules().begin(), project.friendModules().end()),
                    std::vector<CppLibraryReference>(project.cppLibraryReferences().begin(),
                                                     project.cppLibraryReferences().end()),
                    project.cppConsumerVolatileMode()));
    }
    projects = std::move(rewired);
}

} // namespace

ProjectGraphLoader::ProjectGraphLoader(std::size_t workerCount, ProjectLoadFunction projectLoader,
                                       ProjectLoadOptions options)
    : ProjectGraphLoader(workerCount, std::move(projectLoader), std::move(options), nullptr)
{
    ownedWorkerPool_ = std::make_shared<driver::CompilationWorkerPool>(workerCount_);
    workerPool_ = ownedWorkerPool_.get();
}

ProjectGraphLoader::ProjectGraphLoader(std::size_t workerCount, ProjectLoadFunction projectLoader,
                                       ProjectLoadOptions options, driver::CompilationWorkerPool* workerPool)
    : workerCount_(std::max<std::size_t>(1, workerCount)), projectLoader_(std::move(projectLoader)),
      workerPool_(workerPool)
{
    if (!projectLoader_)
    {
        projectLoader_ = [options = std::move(options)](const std::filesystem::path& path, std::string& error)
        {
            return ProjectLoader{}.load(path, options, error);
        };
    }
}

std::optional<ProjectGraph> ProjectGraphLoader::load(const std::filesystem::path& rootProjectFile,
                                                     std::string& error) const
{
    error.clear();
    const std::filesystem::path root = canonicalPath(rootProjectFile);
    std::set<std::string> discovered;
    discovered.insert(pathKey(root));
    std::vector<std::filesystem::path> frontier = {root};
    std::map<std::string, Project> projects;
    std::map<std::string, std::filesystem::path> moduleOwners;
    driver::CompilationWorkerPool& pool = *workerPool_;

    while (!frontier.empty())
    {
        std::ranges::sort(frontier, {},
                          [](const std::filesystem::path& path)
                          {
                              return pathKey(path);
                          });
        std::vector<LoadedProject> loaded(frontier.size());
        for (std::size_t index = 0; index < frontier.size(); ++index)
        {
            loaded[index].path = frontier[index];
            pool.submit(
                [&, index](std::size_t)
                {
                    loaded[index].project = projectLoader_(loaded[index].path, loaded[index].error);
                });
        }
        try
        {
            pool.wait();
        }
        catch (const std::exception& exception)
        {
            error = "project reference loading failed: " + std::string(exception.what());
            return std::nullopt;
        }
        catch (...)
        {
            error = "project reference loading failed with a non-standard exception";
            return std::nullopt;
        }

        std::vector<std::filesystem::path> next;
        for (LoadedProject& entry : loaded)
        {
            if (!entry.project.has_value())
            {
                error = entry.error;
                return std::nullopt;
            }
            const std::string key = pathKey(entry.path);
            const std::string& moduleName = entry.project->moduleName();
            const std::string moduleKey = language::canonicalWindowsModuleIdentity({}, moduleName);
            const auto owner = moduleOwners.find(moduleKey);
            if (owner != moduleOwners.end() && pathKey(owner->second) != key)
            {
                error = "duplicate module name '" + moduleName + "' in projects '" + owner->second.generic_string() +
                        "' and '" + entry.project->projectFile().generic_string() + "'";
                return std::nullopt;
            }
            moduleOwners[moduleKey] = entry.project->projectFile();
            for (const std::filesystem::path& reference : entry.project->projectReferences())
            {
                const std::filesystem::path canonicalReference = canonicalPath(reference);
                if (discovered.insert(pathKey(canonicalReference)).second)
                {
                    next.push_back(canonicalReference);
                }
            }
            projects.emplace(key, std::move(*entry.project));
        }
        frontier = std::move(next);
    }

    // Direct frontend clients do not run the Driver's NSMETA closure pass. Preserve source
    // precedence for the unambiguous convention where both artifact stems exactly equal a
    // source module already present in the graph. Non-matching package names remain untouched
    // for the Driver's authoritative metadata-identity resolution.
    preferExactSourceModuleArtifacts(projects, moduleOwners);

    GraphLoadState state;
    if (!visitProject(root, projects, state, error))
    {
        return std::nullopt;
    }

    if (state.orderedProjects.empty())
    {
        error = "project graph contains no projects";
        return std::nullopt;
    }
    if (!normalizeTransitiveSourceOwnership(state.orderedProjects, error))
    {
        return std::nullopt;
    }

    const std::filesystem::path canonicalRoot = state.orderedProjects.back().projectFile();
    return ProjectGraph(canonicalRoot, std::move(state.orderedProjects));
}
} // namespace nativesharp::compilation
