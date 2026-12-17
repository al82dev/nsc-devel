#include "CppPathTokens.h"

#include "nativesharp/Interop/CppHeaderCacheKey.h"
#include "nativesharp/Interop/CppSessionOptions.h"

#include <system_error>

namespace nativesharp::interop
{
namespace
{
std::filesystem::path pathFromUtf8(std::string_view text)
{
    return std::filesystem::path(std::u8string(text.begin(), text.end()));
}

bool isRegularFile(const std::filesystem::path& path)
{
    std::error_code error;
    return std::filesystem::is_regular_file(path, error) && !error;
}

// normalizePathForCppCacheKey without its final lower-casing: the same length and separators, the original case.
std::string normalizePreservingCase(const std::filesystem::path& path)
{
    if (path.empty())
    {
        return {};
    }
    const auto encoded = path.lexically_normal().generic_u8string();
    const std::string text(reinterpret_cast<const char*>(encoded.data()), encoded.size());
    std::string collapsed;
    collapsed.reserve(text.size());
    for (std::size_t i = 0; i < text.size(); ++i)
    {
        if (text[i] == '/' && i > 0 && text[i - 1] == '/' && !(i == 1 && text[0] == '/'))
        {
            continue;
        }
        collapsed.push_back(text[i]);
    }
    while (collapsed.size() > 1 && collapsed.back() == '/')
    {
        if (collapsed.size() == 3 && collapsed[1] == ':')
        {
            break;
        }
        collapsed.pop_back();
    }
    return collapsed;
}
} // namespace

void CppPathTokens::add(std::string name, const std::filesystem::path& root)
{
    if (name.empty() || root.empty())
    {
        return;
    }
    for (const Prefix& prefix : prefixes_)
    {
        if (prefix.name == name)
        {
            return;
        }
    }
    std::string normalized = normalizePathForCppCacheKey(root);
    if (normalized.empty())
    {
        return;
    }
    prefixes_.push_back(Prefix{std::move(name), std::move(normalized), root});
}

CppPathTokens CppPathTokens::fromSessionOptions(const CppSessionOptions& options)
{
    CppPathTokens tokens;
    for (const CppIncludePath& include : options.includePaths)
    {
        if (include.kind != CppIncludeKind::System || !include.path.is_absolute())
        {
            continue;
        }
        if (isRegularFile(include.path / "vcruntime.h"))
        {
            tokens.add("vc", include.path.parent_path());
        }
        if (include.path.filename() == "ucrt" && isRegularFile(include.path / "corecrt.h"))
        {
            tokens.add("winsdk", include.path.parent_path().parent_path());
        }
    }
    if (options.resourceDirectory.is_absolute())
    {
        tokens.add("clang", options.resourceDirectory);
    }
    return tokens;
}

std::string CppPathTokens::toSymbolic(const std::filesystem::path& path, bool preserveCase) const
{
    const std::string normalized = normalizePathForCppCacheKey(path);
    // Same length as `normalized` (only ASCII letters change case), so offsets carry over.
    const std::string cased = preserveCase ? normalizePreservingCase(path) : normalized;
    const std::string& spelled = cased.size() == normalized.size() ? cased : normalized;
    const Prefix* best = nullptr;
    for (const Prefix& prefix : prefixes_)
    {
        const std::string& root = prefix.normalizedRoot;
        const bool rootEndsWithSlash = !root.empty() && root.back() == '/';
        const bool under =
            normalized == root || (normalized.size() > root.size() && normalized.compare(0, root.size(), root) == 0 &&
                                   (rootEndsWithSlash || normalized[root.size()] == '/'));
        if (under && (best == nullptr || root.size() > best->normalizedRoot.size()))
        {
            best = &prefix;
        }
    }
    if (best == nullptr)
    {
        return spelled;
    }
    std::string symbolic = "<" + best->name + ">";
    if (normalized.size() > best->normalizedRoot.size())
    {
        std::size_t restStart = best->normalizedRoot.size();
        if (normalized[restStart] == '/')
        {
            ++restStart;
        }
        symbolic += "/";
        symbolic += spelled.substr(restStart);
    }
    return symbolic;
}

std::optional<std::filesystem::path> CppPathTokens::toReal(std::string_view symbolic) const
{
    if (symbolic.empty() || symbolic.front() != '<')
    {
        return pathFromUtf8(symbolic);
    }
    const std::size_t close = symbolic.find('>');
    if (close == std::string_view::npos)
    {
        return pathFromUtf8(symbolic);
    }
    const std::string_view name = symbolic.substr(1, close - 1);
    for (const Prefix& prefix : prefixes_)
    {
        if (prefix.name != name)
        {
            continue;
        }
        std::string_view rest = symbolic.substr(close + 1);
        if (!rest.empty() && rest.front() == '/')
        {
            rest.remove_prefix(1);
        }
        return rest.empty() ? prefix.root : (prefix.root / pathFromUtf8(rest)).lexically_normal();
    }
    return std::nullopt;
}

std::vector<std::pair<std::string, std::string>> CppPathTokens::prefixes() const
{
    std::vector<std::pair<std::string, std::string>> result;
    result.reserve(prefixes_.size());
    for (const Prefix& prefix : prefixes_)
    {
        result.emplace_back(prefix.name, prefix.normalizedRoot);
    }
    return result;
}

std::vector<std::pair<std::string, std::filesystem::path>> CppPathTokens::roots() const
{
    std::vector<std::pair<std::string, std::filesystem::path>> result;
    result.reserve(prefixes_.size());
    for (const Prefix& prefix : prefixes_)
    {
        result.emplace_back(prefix.name, prefix.root);
    }
    return result;
}
} // namespace nativesharp::interop
