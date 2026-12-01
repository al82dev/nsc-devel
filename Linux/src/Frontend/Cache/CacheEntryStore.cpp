#include "CacheEntryStore.h"

#include <charconv>
#include <fstream>
#include <system_error>

#include <unistd.h>

namespace nativesharp::frontend::internal
{
CacheEntryStore::CacheEntryStore(
    std::atomic<unsigned long long>& temporaryOrdinal,
    std::string_view metadataHeader,
    std::string_view metadataLabel,
    std::string_view publicationLabel) noexcept
    : temporaryOrdinal_(temporaryOrdinal),
      metadataHeader_(metadataHeader),
      metadataLabel_(metadataLabel),
      publicationLabel_(publicationLabel)
{
}

bool CacheEntryStore::validKey(std::string_view key) noexcept
{
    if (key.size() != 64U) return false;
    for (const char character : key)
    {
        if ((character < '0' || character > '9') &&
            (character < 'a' || character > 'f'))
            return false;
    }
    return true;
}

std::filesystem::path CacheEntryStore::temporarySibling(
    const std::filesystem::path& destination) const
{
    // The process id keeps the temporaries of concurrent nsc processes that publish into one cache apart.
    const unsigned long process = static_cast<unsigned long>(::getpid());
    return destination.string() + ".tmp." + std::to_string(process) + "." +
        std::to_string(temporaryOrdinal_.fetch_add(1, std::memory_order_relaxed));
}

bool CacheEntryStore::replaceFileAtomically(
    const std::filesystem::path& temporary,
    const std::filesystem::path& destination,
    std::string& error) const
{
    std::error_code filesystemError;
    std::filesystem::rename(temporary, destination, filesystemError);
    if (!filesystemError) return true;
    std::filesystem::remove(temporary, filesystemError);
    error = "cannot atomically publish " + std::string(publicationLabel_) + " file '" +
        destination.string() + "'";
    return false;
}

bool CacheEntryStore::readMetadata(
    const std::filesystem::path& path,
    CacheMetadata& metadata) const
{
    std::ifstream stream(path, std::ios::binary);
    std::string header;
    std::string keyLine;
    std::string digestLine;
    std::string sizeLine;
    std::string trailing;
    if (!stream || !std::getline(stream, header) || !std::getline(stream, keyLine) ||
        !std::getline(stream, digestLine) || !std::getline(stream, sizeLine) ||
        std::getline(stream, trailing) || header != metadataHeader_ ||
        !keyLine.starts_with("key ") || !digestLine.starts_with("sha256 ") ||
        !sizeLine.starts_with("size "))
        return false;
    metadata.key = keyLine.substr(4U);
    metadata.digest = digestLine.substr(7U);
    if (!validKey(metadata.key) || !validKey(metadata.digest)) return false;
    const std::string_view sizeText(sizeLine.data() + 5U, sizeLine.size() - 5U);
    const auto [end, parseError] = std::from_chars(
        sizeText.data(), sizeText.data() + sizeText.size(), metadata.size);
    return parseError == std::errc{} && end == sizeText.data() + sizeText.size();
}

bool CacheEntryStore::writeMetadataAtomically(
    const std::filesystem::path& destination,
    std::string_view key,
    std::string_view digest,
    std::uintmax_t size,
    std::string& error) const
{
    const std::filesystem::path temporary = temporarySibling(destination);
    {
        std::ofstream stream(temporary, std::ios::binary | std::ios::trunc);
        if (!stream)
        {
            error = "cannot open " + std::string(metadataLabel_) +
                " metadata temporary '" + temporary.string() + "'";
            return false;
        }
        stream << metadataHeader_ << "\nkey " << key << "\nsha256 " << digest <<
            "\nsize " << size << '\n';
        if (!stream)
        {
            std::error_code ignored;
            std::filesystem::remove(temporary, ignored);
            error = "cannot write " + std::string(metadataLabel_) + " metadata '" +
                temporary.string() + "'";
            return false;
        }
    }
    return replaceFileAtomically(temporary, destination, error);
}
}
