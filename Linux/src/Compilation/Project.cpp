#include "nativesharp/Compilation/Project.h"

#include <utility>

namespace nativesharp::compilation
{
Project::Project(
    std::filesystem::path projectFile,
    std::string moduleName,
    ProjectOutputKind outputKind,
    ProjectSourceSet sourceSet,
    std::vector<std::filesystem::path> projectReferences,
    std::vector<LibraryReference> libraryReferences,
    std::vector<SdkManifest> sdkReferences,
    language::PanicProfile panicProfile,
    std::string panicHandler,
    std::string packageName,
    std::vector<std::string> friendModules,
    std::vector<CppLibraryReference> cppLibraryReferences,
    std::optional<CppConsumerVolatileMode> cppConsumerVolatileMode)
    : projectFile_(std::move(projectFile)),
      moduleName_(std::move(moduleName)),
      outputKind_(outputKind),
      sourceSet_(std::move(sourceSet)),
      projectReferences_(std::move(projectReferences)),
      libraryReferences_(std::move(libraryReferences)),
      cppLibraryReferences_(std::move(cppLibraryReferences)),
      cppConsumerVolatileMode_(cppConsumerVolatileMode),
      sdkReferences_(std::move(sdkReferences)),
      panicProfile_(panicProfile),
      panicHandler_(std::move(panicHandler)),
      packageName_(packageName.empty() ? moduleName_ : std::move(packageName)),
      friendModules_(std::move(friendModules))
{
}

const std::filesystem::path& Project::projectFile() const noexcept
{
    return projectFile_;
}

const std::string& Project::moduleName() const noexcept
{
    return moduleName_;
}

const std::string& Project::version() const noexcept
{
    return version_;
}

void Project::setVersion(std::string value)
{
    version_ = std::move(value);
}

void Project::copySettingsFrom(const Project& other)
{
    staticExecutable_ = other.staticExecutable_;
    version_ = other.version_;
}

bool Project::staticExecutable() const noexcept
{
    return staticExecutable_;
}

void Project::setStaticExecutable(bool value) noexcept
{
    staticExecutable_ = value;
}

ProjectOutputKind Project::outputKind() const noexcept
{
    return outputKind_;
}

const ProjectSourceSet& Project::sourceSet() const noexcept
{
    return sourceSet_;
}

std::span<const std::filesystem::path> Project::projectReferences() const noexcept
{
    return projectReferences_;
}

std::span<const LibraryReference> Project::libraryReferences() const noexcept
{
    return libraryReferences_;
}

std::span<const CppLibraryReference> Project::cppLibraryReferences() const noexcept
{
    return cppLibraryReferences_;
}

std::optional<CppConsumerVolatileMode> Project::cppConsumerVolatileMode() const noexcept
{
    return cppConsumerVolatileMode_;
}

std::span<const SdkManifest> Project::sdkReferences() const noexcept
{
    return sdkReferences_;
}

language::PanicProfile Project::panicProfile() const noexcept
{
    return panicProfile_;
}

std::string_view Project::panicHandler() const noexcept
{
    return panicHandler_;
}

std::string_view Project::packageName() const noexcept
{
    return packageName_;
}

std::span<const std::string> Project::friendModules() const noexcept
{
    return friendModules_;
}
}
