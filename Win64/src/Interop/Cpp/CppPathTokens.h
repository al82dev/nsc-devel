#pragma once

// EN: AB0 I3 (T145). Real path <-> symbolic path, for what the C/C++ caches store or hash: a path under a named
//     prefix is written `<name>/rest` (format in docs\interop-cpp\afterburner\reuse-identity.md, "Rutas
//     simbolicas"), so the same cache entry is valid on a machine where the SDK, Clang's resource headers, nsc or
//     the project live somewhere else. The longest prefix wins; a path under none stays absolute and normalized
//     (normalizePathForCppCacheKey). Reading resolves `<name>` against the local table only: a name the table does
//     not have is a failure, never a match.
// ES: AB0 I3 (T145). Ruta real <-> ruta simbolica (`<nombre>/resto`) para lo que las caches C/C++ guardan o hashean.

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace nativesharp::interop
{
struct CppSessionOptions;

class CppPathTokens
{
public:
    // Adds the prefix `name` (without angle brackets) for `root`. An empty root is ignored; a name already present
    // keeps its first root.
    void add(std::string name, const std::filesystem::path& root);

    // The prefixes a session's own options identify: <vc> (the parent of the system include directory that holds
    // vcruntime.h), <winsdk> (two levels above the system include directory `ucrt` that holds corecrt.h) and
    // <clang> (the resource directory). <nsc> and <project> are added by whoever knows them.
    static CppPathTokens fromSessionOptions(const CppSessionOptions& options);

    // `path` normalized; `<name>` or `<name>/rest` when it is under a prefix (the longest one). With
    // `preserveCase`, the rest (or the whole path, under no prefix) keeps its spelling instead of the key's lower
    // case: for stored paths that are read back and shown.
    std::string toSymbolic(const std::filesystem::path& path, bool preserveCase = false) const;

    // The real path of `symbolic`; nullopt when it starts with a `<name>` this table does not have. A text without
    // a leading `<name>` is returned as a path, unchanged.
    std::optional<std::filesystem::path> toReal(std::string_view symbolic) const;

    bool empty() const noexcept
    {
        return prefixes_.empty();
    }

    // (name, normalized root) in the order they were added.
    std::vector<std::pair<std::string, std::string>> prefixes() const;

    // AB0 T226: (name, root as it was added, not normalized) in the order they were added.
    std::vector<std::pair<std::string, std::filesystem::path>> roots() const;

private:
    struct Prefix
    {
        std::string name;
        std::string normalizedRoot;
        std::filesystem::path root;
    };

    std::vector<Prefix> prefixes_;
};
} // namespace nativesharp::interop
