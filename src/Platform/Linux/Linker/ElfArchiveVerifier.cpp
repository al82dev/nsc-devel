#include "nativesharp/Platform/Linux/Linker/ElfArchiveVerifier.h"

#include <cstddef>
#include <cstdint>
#include <fstream>
#include <iterator>
#include <string_view>
#include <vector>

namespace nativesharp::linker
{
namespace
{
constexpr std::string_view kArchiveMagic = "!<arch>\n";
constexpr std::size_t kMemberHeaderSize = 60;
constexpr std::size_t kNameWidth = 16;
constexpr std::size_t kSizeOffset = 48;
constexpr std::size_t kSizeWidth = 10;
constexpr std::size_t kTerminatorOffset = 58;
constexpr std::size_t kElfHeaderSize = 64;
constexpr std::uint16_t kRelocatableType = 1;
constexpr std::uint16_t kX86_64Machine = 62;

std::uint16_t readU16(const std::vector<unsigned char>& bytes, std::size_t offset)
{
    return static_cast<std::uint16_t>(bytes[offset] | (bytes[offset + 1] << 8));
}

std::uint64_t readBigEndian(const std::vector<unsigned char>& bytes, std::size_t offset, std::size_t width)
{
    std::uint64_t value = 0;
    for (std::size_t index = 0; index < width; ++index)
    {
        value = (value << 8) | bytes[offset + index];
    }
    return value;
}

// A field of a member header without its padding spaces.
std::string_view headerField(const std::vector<unsigned char>& bytes, std::size_t offset, std::size_t width)
{
    const std::string_view field(reinterpret_cast<const char*>(bytes.data() + offset), width);
    const std::size_t last = field.find_last_not_of(' ');
    if (last == std::string_view::npos)
    {
        return std::string_view();
    }
    return field.substr(0, last + 1);
}

bool parseDecimal(std::string_view text, std::uint64_t& value)
{
    value = 0;
    if (text.empty())
    {
        return false;
    }
    for (const char character : text)
    {
        if (character < '0')
        {
            return false;
        }
        if (character > '9')
        {
            return false;
        }
        value = value * 10 + static_cast<std::uint64_t>(character - '0');
    }
    return true;
}

bool hasElfSignature(const std::vector<unsigned char>& bytes, std::size_t offset)
{
    if (bytes[offset] != 0x7f)
    {
        return false;
    }
    if (bytes[offset + 1] != 'E')
    {
        return false;
    }
    if (bytes[offset + 2] != 'L')
    {
        return false;
    }
    return bytes[offset + 3] == 'F';
}

bool isRelocatableX86_64(const std::vector<unsigned char>& bytes, std::size_t offset, std::uint64_t size)
{
    if (size < kElfHeaderSize)
    {
        return false;
    }
    if (!hasElfSignature(bytes, offset))
    {
        return false;
    }
    // ELFCLASS64 and ELFDATA2LSB.
    if (bytes[offset + 4] != 2)
    {
        return false;
    }
    if (bytes[offset + 5] != 1)
    {
        return false;
    }
    if (readU16(bytes, offset + 16) != kRelocatableType)
    {
        return false;
    }
    return readU16(bytes, offset + 18) == kX86_64Machine;
}

// Reads a GNU symbol table: a big-endian count, that many member offsets and that many NUL-terminated
// names. `width` is 4 for the "/" member and 8 for the "/SYM64/" member.
bool readSymbolTable(
    const std::vector<unsigned char>& bytes,
    std::size_t offset,
    std::uint64_t size,
    std::size_t width,
    std::vector<std::string>& names)
{
    if (size < width)
    {
        return false;
    }
    const std::uint64_t count = readBigEndian(bytes, offset, width);
    if (count > (size - width) / width)
    {
        return false;
    }
    const std::size_t end = offset + static_cast<std::size_t>(size);
    std::size_t position = offset + width + static_cast<std::size_t>(count) * width;
    for (std::uint64_t index = 0; index < count; ++index)
    {
        std::size_t terminator = position;
        for (; terminator < end; ++terminator)
        {
            if (bytes[terminator] == 0)
            {
                break;
            }
        }
        if (terminator >= end)
        {
            return false;
        }
        names.emplace_back(reinterpret_cast<const char*>(bytes.data() + position), terminator - position);
        position = terminator + 1;
    }
    return true;
}
}

bool ElfArchiveVerifier::verify(const std::filesystem::path& path)
{
    info_ = {};
    error_.clear();
    std::ifstream input(path, std::ios::binary);
    if (!input)
    {
        error_ = "cannot open archive '" + path.string() + "'";
        return false;
    }
    const std::vector<unsigned char> bytes(
        (std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
    if (bytes.size() < kArchiveMagic.size())
    {
        error_ = "'" + path.string() + "' is too small to be an archive";
        return false;
    }
    if (std::string_view(reinterpret_cast<const char*>(bytes.data()), kArchiveMagic.size()) != kArchiveMagic)
    {
        error_ = "'" + path.string() + "' is not a GNU archive";
        return false;
    }
    bool symbolTableFound = false;
    std::size_t offset = kArchiveMagic.size();
    while (offset < bytes.size())
    {
        if (bytes.size() - offset < kMemberHeaderSize)
        {
            error_ = "truncated member header at offset " + std::to_string(offset);
            return false;
        }
        if (bytes[offset + kTerminatorOffset] != '`')
        {
            error_ = "invalid member header at offset " + std::to_string(offset);
            return false;
        }
        if (bytes[offset + kTerminatorOffset + 1] != '\n')
        {
            error_ = "invalid member header at offset " + std::to_string(offset);
            return false;
        }
        std::uint64_t size = 0;
        if (!parseDecimal(headerField(bytes, offset + kSizeOffset, kSizeWidth), size))
        {
            error_ = "invalid member size at offset " + std::to_string(offset);
            return false;
        }
        const std::size_t data = offset + kMemberHeaderSize;
        if (size > bytes.size() - data)
        {
            error_ = "truncated member at offset " + std::to_string(offset);
            return false;
        }
        const std::string_view name = headerField(bytes, offset, kNameWidth);
        if (name == "/")
        {
            if (!readSymbolTable(bytes, data, size, 4, info_.symbolNames))
            {
                error_ = "invalid symbol table";
                return false;
            }
            symbolTableFound = true;
        }
        else if (name == "/SYM64/")
        {
            if (!readSymbolTable(bytes, data, size, 8, info_.symbolNames))
            {
                error_ = "invalid 64-bit symbol table";
                return false;
            }
            symbolTableFound = true;
        }
        else if (name != "//")
        {
            if (!isRelocatableX86_64(bytes, data, size))
            {
                error_ = "member '" + std::string(name) + "' is not an x86-64 ELF relocatable object";
                return false;
            }
            info_.memberCount = info_.memberCount + 1;
        }
        // Members start at even offsets.
        offset = data + static_cast<std::size_t>(size) + static_cast<std::size_t>(size % 2);
    }
    if (!symbolTableFound)
    {
        error_ = "'" + path.string() + "' has no symbol table";
        return false;
    }
    if (info_.memberCount == 0)
    {
        error_ = "'" + path.string() + "' has no object members";
        return false;
    }
    return true;
}

const ElfArchiveInfo& ElfArchiveVerifier::info() const noexcept
{
    return info_;
}

const std::string& ElfArchiveVerifier::error() const noexcept
{
    return error_;
}
}
