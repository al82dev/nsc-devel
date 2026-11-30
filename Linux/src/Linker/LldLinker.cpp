#include "nativesharp/Linker/LldLinker.h"

#include <cstdlib>
#include <system_error>
#include <vector>

namespace nativesharp::linker
{
namespace
{
std::string getEnvironmentVariable(const char* name)
{
    const char* value = std::getenv(name);
    if (value == nullptr)
    {
        return std::string();
    }
    return std::string(value);
}

bool containsQuote(const std::filesystem::path& path)
{
    return path.string().find('"') != std::string::npos;
}

// The candidates of an executable name in the folders of PATH.
std::vector<std::filesystem::path> pathCandidates(std::string_view fileName)
{
    std::vector<std::filesystem::path> result;
    const std::string pathText = getEnvironmentVariable("PATH");
    if (pathText.empty())
    {
        return result;
    }
    std::size_t begin = 0;
    while (begin <= pathText.size())
    {
        const std::size_t end = pathText.find(':', begin);
        std::string component;
        if (end == std::string::npos)
        {
            component = pathText.substr(begin);
        }
        else
        {
            component = pathText.substr(begin, end - begin);
        }
        std::filesystem::path directory = std::filesystem::current_path();
        if (!component.empty())
        {
            directory = std::filesystem::path(component);
        }
        result.push_back(directory / std::string(fileName));
        if (end == std::string::npos)
        {
            break;
        }
        begin = end + 1;
    }
    return result;
}

bool isNsLinkExecutable(const std::filesystem::path& executable)
{
    return executable.filename() == "nslink";
}

bool isLldExecutable(const std::filesystem::path& executable)
{
    return executable.filename() == "ld.lld";
}

std::filesystem::path currentExecutablePath()
{
    std::error_code error;
    const std::filesystem::path path = std::filesystem::read_symlink("/proc/self/exe", error);
    if (error)
    {
        return std::filesystem::path();
    }
    return path;
}

bool isRegularFile(const std::filesystem::path& path)
{
    std::error_code error;
    if (!std::filesystem::is_regular_file(path, error))
    {
        return false;
    }
    return !error;
}

// An executable named `name`, beside nsc first and then in PATH; empty when there is none.
std::filesystem::path findExecutable(std::string_view name)
{
    const std::filesystem::path compiler = currentExecutablePath();
    if (!compiler.empty())
    {
        const std::filesystem::path sibling = compiler.parent_path() / std::string(name);
        if (isRegularFile(sibling))
        {
            return sibling;
        }
    }
    for (const std::filesystem::path& candidate : pathCandidates(name))
    {
        if (isRegularFile(candidate))
        {
            return candidate;
        }
    }
    return std::filesystem::path();
}

// NSC_LINKER names the Linux NSLink (`nslink`) or LLD (`ld.lld`), as a path or a name looked up in PATH.
std::filesystem::path resolveConfiguredLinker(std::string_view configured, std::string& error)
{
    const std::filesystem::path candidate(configured);
    if (!isNsLinkExecutable(candidate))
    {
        if (!isLldExecutable(candidate))
        {
            error = "NSC_LINKER must name nslink or ld.lld: '" + std::string(configured) + "'";
            return std::filesystem::path();
        }
    }
    if (candidate.has_parent_path())
    {
        if (isRegularFile(candidate))
        {
            return candidate;
        }
        error = "NSC_LINKER executable does not exist: '" + candidate.string() + "'";
        return std::filesystem::path();
    }
    for (const std::filesystem::path& pathCandidate : pathCandidates(candidate.string()))
    {
        if (isRegularFile(pathCandidate))
        {
            return pathCandidate;
        }
    }
    error = "NSC_LINKER executable '" + std::string(configured) + "' was not found in PATH";
    return std::filesystem::path();
}

std::unique_ptr<LldLinker> rejectQuotedPath(const std::filesystem::path& path, std::string& error)
{
    if (containsQuote(path))
    {
        error = "linker executable path contains an unsupported quote character";
        return nullptr;
    }
    return nullptr;
}
}

LldLinker::LldLinker(std::filesystem::path executablePath) noexcept
    : executablePath_(std::move(executablePath))
{
}

std::unique_ptr<LldLinker> LldLinker::discover(std::string& error)
{
    error.clear();
    std::filesystem::path executable;
    const std::string configured = getEnvironmentVariable("NSC_LINKER");
    if (!configured.empty())
    {
        executable = resolveConfiguredLinker(configured, error);
        if (executable.empty())
        {
            return nullptr;
        }
    }
    else
    {
        executable = findExecutable("nslink");
    }
    if (executable.empty())
    {
        error = "NSLink was not found beside nsc or in PATH; set NSC_LINKER to nslink";
        return nullptr;
    }
    if (containsQuote(executable))
    {
        return rejectQuotedPath(executable, error);
    }
    return std::unique_ptr<LldLinker>(new LldLinker(executable));
}

std::unique_ptr<LldLinker> LldLinker::discoverSelected(std::string_view selection, std::string& error)
{
    error.clear();
    if (selection.empty())
    {
        return discover(error);
    }
    if (selection != "NSLink")
    {
        if (selection != "LLD")
        {
            error = "linker must be NSLink or LLD";
            return nullptr;
        }
    }
    const std::string configured = getEnvironmentVariable("NSC_LINKER");
    if (!configured.empty())
    {
        const std::filesystem::path path = resolveConfiguredLinker(configured, error);
        if (path.empty())
        {
            return nullptr;
        }
        if ((selection == "LLD") != isLldExecutable(path))
        {
            error = "project linker selection conflicts with NSC_LINKER";
            return nullptr;
        }
        if (containsQuote(path))
        {
            return rejectQuotedPath(path, error);
        }
        return std::unique_ptr<LldLinker>(new LldLinker(path));
    }
    if (selection == "NSLink")
    {
        return discover(error);
    }
    const std::filesystem::path path = findExecutable("ld.lld");
    if (path.empty())
    {
        error = "ld.lld was not found beside nsc or in PATH";
        return nullptr;
    }
    if (containsQuote(path))
    {
        return rejectQuotedPath(path, error);
    }
    return std::unique_ptr<LldLinker>(new LldLinker(path));
}

const std::filesystem::path& LldLinker::executablePath() const noexcept
{
    return executablePath_;
}
}
