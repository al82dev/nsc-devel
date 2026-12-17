#include "nativesharp/Interop/CppHeaderCacheKey.h"
#include "nativesharp/Interop/CppHeaderIndexFormat.h"
#include "CppPathTokens.h"

#include <clang/Basic/Version.h>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <string>
#include <unordered_set>
#include <vector>

namespace nativesharp::interop
{
namespace
{
void appendUint64(std::vector<std::uint8_t>& out, std::uint64_t value)
{
    for (unsigned i = 0; i < 8; ++i)
    {
        out.push_back(static_cast<std::uint8_t>((value >> (i * 8)) & 0xFFU));
    }
}

void appendString(std::vector<std::uint8_t>& out, std::string_view value)
{
    appendUint64(out, value.size());
    out.insert(out.end(), value.begin(), value.end());
}
} // namespace

std::string_view cppHeaderIndexClangVersion() noexcept
{
    return CLANG_VERSION_STRING;
}

std::string normalizePathForCppCacheKey(const std::filesystem::path& path)
{
    if (path.empty())
    {
        return {};
    }
    const auto normalized = path.lexically_normal();
    const auto encoded = normalized.generic_u8string();
    std::string text(reinterpret_cast<const char*>(encoded.data()), encoded.size());
    // Collapse redundant slashes (preserving UNC prefix `//` if present).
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
    // Strip trailing slash unless it is root `/` or drive root `c:/`.
    while (collapsed.size() > 1 && collapsed.back() == '/')
    {
        if (collapsed.size() == 3 && collapsed[1] == ':')
        {
            break;
        }
        collapsed.pop_back();
    }
#ifdef _WIN32
    for (char& ch : collapsed)
    {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
#endif
    return collapsed;
}

CppSessionOptions normalizeCppSessionOptionsForCacheKey(const CppSessionOptions& options)
{
    CppSessionOptions normalized = options;
    // EN: AB0 I3 (T148). Every path of the key in symbolic form (CppPathTokens): the resource directory, the include
    //     directories and the input path are hashed as `<clang>/...`, `<vc>/...`, `<winsdk>/...` when they are under
    //     those prefixes, so moving the SDK or Clang's headers keeps the key. A path under no prefix is the
    //     normalized absolute path, as before.
    // ES: AB0 I3 (T148). Las rutas de la clave en forma simbolica.
    const CppPathTokens tokens = CppPathTokens::fromSessionOptions(options);
    const auto toPath = [&tokens](const std::filesystem::path& value) -> std::filesystem::path
    {
        if (value.empty())
        {
            return {};
        }
        const std::string symbolic = tokens.toSymbolic(value);
        return symbolic.empty() ? std::filesystem::path{}
                                : std::filesystem::path(std::u8string(symbolic.begin(), symbolic.end()));
    };
    // AB0 I3 (T143): not part of the key (see cppSessionConfigurationIdentity).
    normalized.driverReferencePath.clear();
    normalized.resourceDirectory = toPath(options.resourceDirectory);
    // EN: AB0 I3 (T147). The working directory is the process's current directory (CompilerSession), so building
    //     the same project from another directory used to miss. It only changes what a session reads when some
    //     path is relative (it is what that path resolves against), so it stays in the key, symbolic, only then;
    //     with every path absolute it is left out. The same rule cppDepsOptionsIdentity applies to `.cppdeps`.
    // ES: AB0 I3 (T147). El directorio de trabajo solo entra en la clave si alguna ruta es relativa.
    bool anyRelativePath = false;
    for (const auto& include : options.includePaths)
    {
        anyRelativePath = anyRelativePath || include.path.is_relative();
    }
    if (const auto* file = std::get_if<CppFileInput>(&options.input))
    {
        anyRelativePath = anyRelativePath || file->path.is_relative();
    }
    else
    {
        anyRelativePath = anyRelativePath || std::get<CppBufferInput>(options.input).virtualPath.is_relative();
    }
    normalized.workingDirectory = anyRelativePath ? toPath(options.workingDirectory) : std::filesystem::path{};

    // Deduplicate identical (kind, normalizedPath) entries while strictly preserving include search order.
    std::vector<CppIncludePath> dedupIncludes;
    dedupIncludes.reserve(options.includePaths.size());
    std::unordered_set<std::string> seenIncludes;
    seenIncludes.reserve(options.includePaths.size() * 2 + 1);
    for (const auto& include : options.includePaths)
    {
        const auto norm = normalizePathForCppCacheKey(include.path);
        std::string key;
        key.reserve(norm.size() + 2);
        key.push_back(include.kind == CppIncludeKind::System ? 'S' : 'U');
        key.push_back(':');
        key.append(norm);
        if (seenIncludes.insert(key).second)
        {
            dedupIncludes.push_back(CppIncludePath{toPath(include.path), include.kind});
        }
    }
    normalized.includePaths = std::move(dedupIncludes);

    if (const auto* file = std::get_if<CppFileInput>(&options.input))
    {
        normalized.input = CppFileInput{toPath(file->path)};
    }
    else if (const auto* buffer = std::get_if<CppBufferInput>(&options.input))
    {
        normalized.input = CppBufferInput{toPath(buffer->virtualPath), buffer->contents};
    }
    // capturePreprocessingFingerprint and macroExpansionOnly do not change the semantic header declarations
    // except macroExpansionOnly which produces a macro-only session; preserve macroExpansionOnly!
    normalized.capturePreprocessingFingerprint = false;
    return normalized;
}

basic::Sha256Digest cppHeaderIndexHashString(std::string_view text)
{
    return basic::sha256(
        std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(text.data()), text.size()));
}

basic::Sha256Digest computeCppHeaderConfigHash(const CppSessionOptions& options)
{
    const auto normalized = normalizeCppSessionOptionsForCacheKey(options);
    const auto configIdentity = cppSessionConfigurationIdentity(normalized);
    std::vector<std::uint8_t> bytes;
    bytes.reserve(configIdentity.size() + 64);
    // AB0 I3 (T149): v2, symbolic paths and no driver reference or absolute working directory.
    appendString(bytes, "NativeSharp.CppHeaderConfigHash.v2");
    appendString(bytes, configIdentity);
    appendUint64(bytes, normalized.macroExpansionOnly ? 1ULL : 0ULL);
    if (const auto* file = std::get_if<CppFileInput>(&normalized.input))
    {
        appendUint64(bytes, 0ULL);
        appendString(bytes, normalizePathForCppCacheKey(file->path));
    }
    else
    {
        const auto& buffer = std::get<CppBufferInput>(normalized.input);
        appendUint64(bytes, 1ULL);
        appendString(bytes, normalizePathForCppCacheKey(buffer.virtualPath));
        appendString(bytes, buffer.contents);
    }
    // AB0 T184: where the prefixes are on disk. The paths above are symbolic (T148) so that a moved SDK could keep
    //     its entries, but an entry is not relocatable yet: the dependencies are symbolic (T151), the declarations'
    //     source locations and the .pch keep the absolute paths of the SDK they were built from. Reused next to a
    //     moved SDK, the session mixed both copies (T181: "record alias cannot yet be resolved safely: 'FILE'").
    //     Until the canonical sysroot (T15x, CppCanonicalSysroot) is wired, a moved SDK is a different key; a moved
    //     cache directory still hits, since the cache's own path is not part of the key.
    const CppPathTokens tokens = CppPathTokens::fromSessionOptions(options);
    for (const auto& [name, root] : tokens.prefixes())
    {
        appendString(bytes, name);
        appendString(bytes, root);
    }
    return basic::sha256(bytes);
}

std::string computeCppHeaderCacheKey(const CppSessionOptions& options, std::string_view nscBuildHash,
                                     std::string_view clangVersion)
{
    const auto configDigest = computeCppHeaderConfigHash(options);
    const auto configHex = basic::sha256Hex(configDigest);
    std::vector<std::uint8_t> bytes;
    bytes.reserve(160 + nscBuildHash.size() + clangVersion.size());
    // AB0 I3 (T149): v2 (see computeCppHeaderConfigHash).
    appendString(bytes, "NativeSharp.CppHeaderCacheKey.v5");
    appendUint64(bytes, kCppHeaderIndexVersion);
    appendString(bytes, nscBuildHash);
    appendString(bytes, clangVersion);
    appendString(bytes, configHex);
    return basic::sha256Hex(basic::sha256(bytes));
}
} // namespace nativesharp::interop
