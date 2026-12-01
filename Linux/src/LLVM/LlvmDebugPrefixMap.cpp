#include "nativesharp/LLVM/LlvmDebugPrefixMap.h"

namespace nativesharp::llvm_backend
{
std::string portablePath(const std::filesystem::path& path)
{
    const std::u8string encoded = path.lexically_normal().generic_u8string();
    // A Linux path: '/' separates its components, a backslash is part of a name and case matters.
    std::string result(reinterpret_cast<const char*>(encoded.data()), encoded.size());
    while (result.size() > 1 && result.back() == '/')
    {
        result.pop_back();
    }
    return result;
}

bool pathHasPrefix(std::string_view path, std::string_view prefix)
{
    if (!path.starts_with(prefix)) return false;
    if (path.size() == prefix.size() || prefix.ends_with('/')) return true;
    return path[prefix.size()] == '/';
}

std::string remapDebugSourcePath(
    const std::filesystem::path& sourcePath,
    std::span<const DebugPrefixMap> mappings)
{
    std::error_code filesystemError;
    std::filesystem::path absolute = std::filesystem::absolute(sourcePath, filesystemError);
    if (filesystemError) absolute = sourcePath;
    const std::string source = portablePath(absolute);

    std::size_t selectedLength = 0;
    std::string selectedReplacement;
    for (const DebugPrefixMap& mapping : mappings)
    {
        const std::string prefix = portablePath(mapping.sourcePrefix);
        if (!pathHasPrefix(source, prefix) || prefix.size() < selectedLength) continue;
        selectedLength = prefix.size();
        selectedReplacement = portablePath(mapping.replacementPrefix);
    }
    if (selectedLength == 0) return source;

    const std::string_view suffix(source.data() + selectedLength, source.size() - selectedLength);
    if (selectedReplacement.empty())
        return !suffix.empty() && suffix.front() == '/' ? std::string(suffix.substr(1))
                                                        : std::string(suffix);
    if (!suffix.empty() && selectedReplacement.back() == '/' && suffix.front() == '/')
        selectedReplacement.pop_back();
    else if (!suffix.empty() && selectedReplacement.back() != '/' && suffix.front() != '/')
        selectedReplacement.push_back('/');
    selectedReplacement.append(suffix);
    return selectedReplacement;
}
} // namespace nativesharp::llvm_backend
