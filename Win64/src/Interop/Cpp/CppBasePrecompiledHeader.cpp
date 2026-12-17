#include "CppBasePrecompiledHeader.h"

#include "../../Basic/PhaseCounters.h"
#include "nativesharp/Interop/CppHeaderCacheKey.h"
#include "nativesharp/Interop/CppPrecompiledHeader.h"

#include <cstdlib>
#include <system_error>
#include <variant>

namespace nativesharp::interop
{
namespace
{
std::string_view trimmed(std::string_view line)
{
    while (!line.empty() && (line.front() == ' ' || line.front() == '\t'))
    {
        line.remove_prefix(1);
    }
    while (!line.empty() && (line.back() == ' ' || line.back() == '\t' || line.back() == '\r'))
    {
        line.remove_suffix(1);
    }
    return line;
}

// `#include <...>` with nothing after the closing bracket but blanks or a `//` comment.
bool isAngleInclude(std::string_view line)
{
    if (!line.starts_with('#'))
    {
        return false;
    }
    line = trimmed(line.substr(1));
    if (!line.starts_with("include"))
    {
        return false;
    }
    line = trimmed(line.substr(7));
    if (!line.starts_with('<'))
    {
        return false;
    }
    const auto close = line.find('>');
    if (close == std::string_view::npos || close == 1)
    {
        return false;
    }
    const auto after = trimmed(line.substr(close + 1));
    return after.empty() || after.starts_with("//");
}
} // namespace

bool cppBasePchEnabled()
{
#ifdef _WIN32
    char* value = nullptr;
    std::size_t length = 0;
    const bool enabled =
        _dupenv_s(&value, &length, "NSC_CPP_BASE_PCH") == 0 && value != nullptr && value[0] != '\0' && value[0] != '0';
    std::free(value);
    return enabled;
#else
    const char* value = std::getenv("NSC_CPP_BASE_PCH");
    return value != nullptr && value[0] != '\0' && value[0] != '0';
#endif
}

std::optional<CppBasePchPlan> planCppBasePch(const CppSessionOptions& options, std::string_view compilerBuildId,
                                             std::string_view clangVersion)
{
    const auto* buffer = std::get_if<CppBufferInput>(&options.input);
    if (!buffer || (options.precompiledHeaderPath && !options.precompiledHeaderPath->empty()))
    {
        return std::nullopt;
    }
    const std::string_view text = buffer->contents;
    std::size_t position = 0;
    std::size_t baseEnd = 0;
    std::size_t headers = 0;
    while (position < text.size())
    {
        const auto newline = text.find('\n', position);
        const auto next = newline == std::string_view::npos ? text.size() : newline + 1;
        const auto line = trimmed(text.substr(position, next - position));
        if (isAngleInclude(line))
        {
            ++headers;
            baseEnd = next;
        }
        else if (!line.empty() && !line.starts_with("//"))
        {
            break;
        }
        position = next;
    }
    if (headers == 0 || baseEnd >= text.size())
    {
        return std::nullopt;
    }
    CppBasePchPlan plan;
    plan.baseSource.assign(text.substr(0, baseEnd));
    plan.restSource.assign(text.substr(baseEnd));
    plan.baseHeaderCount = headers;
    CppSessionOptions baseOptions = options;
    baseOptions.input = CppBufferInput{buffer->virtualPath.parent_path() / "nsc-base-pch.h", plan.baseSource};
    plan.baseKey = computeCppHeaderCacheKey(baseOptions, compilerBuildId, clangVersion);
    return plan;
}

std::filesystem::path cppBasePchPath(const std::filesystem::path& directory, const CppBasePchPlan& plan)
{
    return directory / ("base-" + plan.baseKey + ".pch");
}

bool ensureCppBasePch(const CppSessionOptions& options, const CppBasePchPlan& plan, const std::filesystem::path& path,
                      bool& built, std::string& error)
{
    built = false;
    error.clear();
    std::error_code ec;
    if (std::filesystem::is_regular_file(path, ec) && !ec)
    {
        basic::PhaseCounters::add("cpp.base-pch.reused");
        return true;
    }
    const auto* buffer = std::get_if<CppBufferInput>(&options.input);
    if (!buffer)
    {
        error = "a base precompiled header needs a buffer input";
        return false;
    }
    CppSessionOptions baseOptions = options;
    baseOptions.input = CppBufferInput{buffer->virtualPath.parent_path() / "nsc-base-pch.h", plan.baseSource};
    if (!emitClangPrecompiledHeader(baseOptions, path, error))
    {
        return false;
    }
    built = true;
    basic::PhaseCounters::add("cpp.base-pch.built");
    return true;
}

bool emitStackedCppGroupPch(const CppSessionOptions& options, const CppBasePchPlan& plan,
                            const std::filesystem::path& basePath, const std::filesystem::path& groupPath,
                            std::string& error)
{
    const auto* buffer = std::get_if<CppBufferInput>(&options.input);
    if (!buffer)
    {
        error = "a stacked precompiled header needs a buffer input";
        return false;
    }
    CppSessionOptions groupOptions = options;
    groupOptions.input = CppBufferInput{buffer->virtualPath, plan.restSource};
    groupOptions.precompiledHeaderPath = basePath;
    if (!emitClangPrecompiledHeader(groupOptions, groupPath, error))
    {
        return false;
    }
    basic::PhaseCounters::add("cpp.base-pch.stacked");
    return true;
}
} // namespace nativesharp::interop
