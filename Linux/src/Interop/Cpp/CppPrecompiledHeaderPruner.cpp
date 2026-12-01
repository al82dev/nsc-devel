#include "CppPrecompiledHeaderPruner.h"

#include <algorithm>
#include <fstream>
#include <map>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace nativesharp::interop::detail
{
namespace
{
constexpr std::size_t kKeyLength = 64;

struct EntryFile
{
    std::filesystem::path path;
    std::string name;
    std::uintmax_t size = 0;
    std::filesystem::file_time_type time;
};

struct Entry
{
    std::string key;
    std::vector<EntryFile> files;
    std::filesystem::file_time_type lastUse;
};

bool isHexDigit(char character)
{
    if (character >= '0' &&
        character <= '9')
    {
        return true;
    }
    return character >= 'a' && character <= 'f';
}

// The key of a file of the folder, or empty when the file is not part of an entry.
std::string keyOfFile(const std::string& name)
{
    if (name.size() <= kKeyLength)
    {
        return {};
    }
    if (name[kKeyLength] != '.')
    {
        return {};
    }
    for (std::size_t index = 0; index < kKeyLength; ++index)
    {
        if (!isHexDigit(name[index]))
        {
            return {};
        }
    }
    return name.substr(0, kKeyLength);
}

// The precompiled header that the list of `key` names, or empty.
std::string listedPrecompiledHeader(const std::filesystem::path& directory, const std::string& key)
{
    std::ifstream list(directory / (key + ".inputs"));
    std::string line;
    while (std::getline(list, line))
    {
        if (line.starts_with("pch "))
        {
            return line.substr(4);
        }
    }
    return {};
}

bool lessRecentlyUsed(const Entry& left, const Entry& right)
{
    if (left.lastUse != right.lastUse)
    {
        return left.lastUse < right.lastUse;
    }
    return left.key < right.key;
}

// The order in which the files of an entry are removed: the list and the marker first, so that no process finds an
// entry whose precompiled header is gone.
int removalRank(const EntryFile& file)
{
    if (file.name.ends_with(".inputs"))
    {
        return 0;
    }
    if (file.name.ends_with(".none"))
    {
        return 1;
    }
    return 2;
}

bool removedEarlier(const EntryFile& left, const EntryFile& right)
{
    return removalRank(left) < removalRank(right);
}
}

CppPrecompiledHeaderPruner::CppPrecompiledHeaderPruner(std::filesystem::path directory, std::uintmax_t maximumBytes,
                                                       std::chrono::seconds grace)
    : directory_(std::move(directory)), maximumBytes_(maximumBytes), grace_(grace)
{
}

void CppPrecompiledHeaderPruner::touch(const std::filesystem::path& directory, std::string_view key)
{
    std::error_code error;
    const std::filesystem::path list = directory / (std::string(key) + ".inputs");
    std::filesystem::last_write_time(list, std::filesystem::file_time_type::clock::now(), error);
}

std::size_t CppPrecompiledHeaderPruner::prune() const
{
    std::error_code error;
    std::map<std::string, Entry> entries;
    std::uintmax_t total = 0;
    std::filesystem::directory_iterator iterator(directory_, error);
    const std::filesystem::directory_iterator end;
    while (!error && iterator != end)
    {
        const std::filesystem::directory_entry item = *iterator;
        iterator.increment(error);
        std::error_code fileError;
        if (!item.is_regular_file(fileError))
        {
            continue;
        }
        EntryFile file;
        file.path = item.path();
        file.name = file.path.filename().string();
        const std::string key = keyOfFile(file.name);
        if (key.empty())
        {
            continue;
        }
        file.size = item.file_size(fileError);
        if (fileError)
        {
            continue;
        }
        file.time = item.last_write_time(fileError);
        if (fileError)
        {
            continue;
        }
        total += file.size;
        Entry& entry = entries[key];
        entry.key = key;
        entry.files.push_back(std::move(file));
    }
    if (error)
    {
        return 0;
    }
    const std::filesystem::file_time_type cutoff = std::filesystem::file_time_type::clock::now() - grace_;
    // The precompiled headers of earlier builds of an entry, which its list no longer names.
    std::vector<Entry> ordered;
    for (auto& [key, entry] : entries)
    {
        const std::string listed = listedPrecompiledHeader(directory_, key);
        std::vector<EntryFile> kept;
        for (EntryFile& file : entry.files)
        {
            const bool stale = !listed.empty() && file.name.ends_with(".pch") && file.name != listed;
            if (stale &&
                file.time < cutoff)
            {
                std::error_code removeError;
                if (std::filesystem::remove(file.path, removeError))
                {
                    total = file.size > total ? 0 : total - file.size;
                    continue;
                }
            }
            kept.push_back(std::move(file));
        }
        entry.files = std::move(kept);
        // The preamble header is written once, before its precompiled header; its time is an input of that header
        // and never changes, so it tells the last use only of an entry that has nothing else.
        entry.lastUse = std::filesystem::file_time_type::min();
        for (const EntryFile& file : entry.files)
        {
            if (file.name.ends_with(".h"))
            {
                continue;
            }
            entry.lastUse = std::max(entry.lastUse, file.time);
        }
        if (entry.lastUse == std::filesystem::file_time_type::min())
        {
            for (const EntryFile& file : entry.files)
            {
                entry.lastUse = std::max(entry.lastUse, file.time);
            }
        }
        ordered.push_back(std::move(entry));
    }
    std::sort(ordered.begin(), ordered.end(), lessRecentlyUsed);
    std::size_t removedEntries = 0;
    for (Entry& entry : ordered)
    {
        if (total <= maximumBytes_)
        {
            break;
        }
        if (entry.lastUse >= cutoff)
        {
            break;
        }
        std::stable_sort(entry.files.begin(), entry.files.end(), removedEarlier);
        for (const EntryFile& file : entry.files)
        {
            std::error_code removeError;
            if (std::filesystem::remove(file.path, removeError))
            {
                total = file.size > total ? 0 : total - file.size;
            }
        }
        ++removedEntries;
    }
    return removedEntries;
}
}
