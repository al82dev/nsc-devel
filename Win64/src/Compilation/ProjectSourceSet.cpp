#include "nativesharp/Compilation/ProjectSourceSet.h"

#include "../Frontend/Internal/IndexShadowCheckSwitch.h"
#include "../Frontend/Internal/IndexShadowMismatch.h"

#include <algorithm>
#include <cctype>
#include <numeric>
#include <system_error>

namespace nativesharp::compilation
{
namespace
{
std::string utf8Path(const std::filesystem::path& path)
{
    const auto encoded = path.generic_u8string();
    return std::string(reinterpret_cast<const char*>(encoded.data()), encoded.size());
}
} // namespace

ProjectSourceSet::ProjectSourceSet(std::filesystem::path projectDirectory)
    : projectDirectory_(std::filesystem::absolute(std::move(projectDirectory)).lexically_normal())
{
}

bool ProjectSourceSet::add(const std::filesystem::path& sourcePath, std::string& error)
{
    if (finalized_)
    {
        error = "cannot add a source after the project source set was finalized";
        return false;
    }

    std::error_code filesystemError;
    if (!canonicalProjectDirectory_)
    {
        const std::filesystem::path resolvedProject =
            std::filesystem::weakly_canonical(projectDirectory_, filesystemError);
        if (filesystemError || !std::filesystem::is_directory(resolvedProject))
        {
            error = "project directory does not exist: '" + projectDirectory_.string() + "'";
            return false;
        }
        canonicalProjectDirectory_ = resolvedProject;
    }
    const std::filesystem::path& canonicalProject = *canonicalProjectDirectory_;

    const std::filesystem::path unresolved = sourcePath.is_absolute() ? sourcePath : canonicalProject / sourcePath;
    const std::filesystem::path canonicalSource = std::filesystem::weakly_canonical(unresolved, filesystemError);
    if (filesystemError || !std::filesystem::is_regular_file(canonicalSource))
    {
        error = "project source does not exist or is not a regular file: '" + unresolved.string() + "'";
        return false;
    }

    const std::filesystem::path relative =
        std::filesystem::relative(canonicalSource, canonicalProject, filesystemError).lexically_normal();
    if (filesystemError || relative.empty() || escapesProject(relative))
    {
        error = "project source escapes the project directory: '" + canonicalSource.string() + "'";
        return false;
    }

    if (relative.extension() != ".ns")
    {
        error = "project source must use the canonical .ns extension: '" + relative.generic_string() + "'";
        return false;
    }

    const std::string candidateKey = comparisonKey(relative);
    if constexpr (frontend::internal::kIndexShadowCheckEnabled)
    {
        shadowCheckDuplicateKey(candidateKey, "ProjectSourceSet::add");
    }
    if (!sourceKeys_.insert(candidateKey).second)
    {
        error = "duplicate project source: '" + relative.generic_string() + "'";
        return false;
    }

    sources_.push_back(ProjectSource{canonicalSource, relative, 0});
    return true;
}

bool ProjectSourceSet::addCanonical(const std::filesystem::path& canonicalSource,
                                    const std::filesystem::path& projectRelativePath, std::string& error)
{
    if (finalized_)
    {
        error = "cannot add a source after the project source set was finalized";
        return false;
    }
    const std::string candidateKey = comparisonKey(projectRelativePath);
    if constexpr (frontend::internal::kIndexShadowCheckEnabled)
    {
        shadowCheckDuplicateKey(candidateKey, "ProjectSourceSet::addCanonical");
    }
    if (!sourceKeys_.insert(candidateKey).second)
    {
        error = "duplicate project source: '" + projectRelativePath.generic_string() + "'";
        return false;
    }

    sources_.push_back(ProjectSource{canonicalSource, projectRelativePath, 0});
    return true;
}

bool ProjectSourceSet::finalize(std::string& error, bool allowEmpty)
{
    if (finalized_)
    {
        return true;
    }
    if (sources_.empty() && !allowEmpty)
    {
        error = "a NativeSharp project must contain at least one .ns source";
        return false;
    }

    // Same order as comparing (comparisonKey, generic spelling) pairs, but each key is computed
    // once per source instead of once per comparison. The order is total (duplicate keys are
    // rejected by add), so sorting indices yields exactly the historical sequence.
    std::vector<std::string> keys;
    std::vector<std::string> spellings;
    keys.reserve(sources_.size());
    spellings.reserve(sources_.size());
    for (const ProjectSource& source : sources_)
    {
        keys.push_back(comparisonKey(source.projectRelativePath));
        spellings.push_back(utf8Path(source.projectRelativePath));
    }
    std::vector<std::size_t> order(sources_.size());
    std::iota(order.begin(), order.end(), std::size_t{0});
    std::sort(order.begin(), order.end(),
              [&keys, &spellings](std::size_t left, std::size_t right)
              {
                  if (keys[left] != keys[right])
                  {
                      return keys[left] < keys[right];
                  }
                  return spellings[left] < spellings[right];
              });
    std::vector<ProjectSource> sorted;
    sorted.reserve(sources_.size());
    for (const std::size_t index : order)
    {
        sorted.push_back(std::move(sources_[index]));
    }
    sources_ = std::move(sorted);

    for (std::size_t index = 0; index < sources_.size(); ++index)
    {
        sources_[index].ordinal = index;
    }
    finalized_ = true;
    return true;
}

const std::filesystem::path& ProjectSourceSet::projectDirectory() const noexcept
{
    return projectDirectory_;
}

std::span<const ProjectSource> ProjectSourceSet::sources() const noexcept
{
    return sources_;
}

bool ProjectSourceSet::isFinalized() const noexcept
{
    return finalized_;
}

std::string ProjectSourceSet::comparisonKey(const std::filesystem::path& path)
{
    std::string key = utf8Path(path);
    std::transform(key.begin(), key.end(), key.begin(),
                   [](unsigned char value)
                   {
                       return static_cast<char>(std::tolower(value));
                   });
    return key;
}

void ProjectSourceSet::shadowCheckDuplicateKey(const std::string& key, std::string_view function) const
{
    // Validation builds only: the key set must answer like the former scan of every source.
    if constexpr (frontend::internal::kIndexShadowCheckEnabled)
    {
        const bool scanned = std::ranges::any_of(sources_,
                                                 [&key](const ProjectSource& source)
                                                 {
                                                     return comparisonKey(source.projectRelativePath) == key;
                                                 });
        if (scanned != sourceKeys_.contains(key))
        {
            frontend::internal::reportIndexShadowMismatch(function, key);
        }
    }
}

bool ProjectSourceSet::escapesProject(const std::filesystem::path& relativePath) noexcept
{
    const auto first = relativePath.begin();
    return first != relativePath.end() && *first == "..";
}
} // namespace nativesharp::compilation
