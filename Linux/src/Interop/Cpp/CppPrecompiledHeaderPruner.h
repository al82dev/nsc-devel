#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string_view>

namespace nativesharp::interop::detail
{
// Keeps the folder of precompiled headers (cppPrecompiledHeaderDirectory) under a size limit. Every file of the folder
// belongs to the entry of a key (the first 64 characters of its name): the preamble header `<key>.h`, the list
// `<key>.inputs`, the precompiled headers `<key>.<suffix>.pch`, the marker `<key>.none` and temporary files. The last
// use of an entry is the newest modification time among its files other than the preamble header (written once): a
// session that reuses an entry marks its list (touch), which is never read for its own time. Pruning removes the
// precompiled headers the list no longer names and then whole entries, least recently used first, until the folder
// fits. Another nsc process may be using an entry, so neither an entry nor a file used or written within the grace
// period is removed; an entry is removed list first, so a process that reads it afterwards builds it again instead of
// opening a missing file.
class CppPrecompiledHeaderPruner final
{
public:
    CppPrecompiledHeaderPruner(std::filesystem::path directory, std::uintmax_t maximumBytes,
                               std::chrono::seconds grace);

    // Marks the entry of `key` in `directory` as used now.
    static void touch(const std::filesystem::path& directory, std::string_view key);
    // Removes what the limit asks for; returns the number of entries removed. Errors leave files in place.
    std::size_t prune() const;

private:
    std::filesystem::path directory_;
    std::uintmax_t maximumBytes_ = 0;
    std::chrono::seconds grace_;
};
}
