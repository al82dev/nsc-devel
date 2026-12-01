#include "nativesharp/Platform/Linux/Linker/ElfDynamicSymbols.h"

#include <cstdint>
#include <cstring>
#include <fstream>
#include <iterator>

namespace nativesharp::linker
{
namespace
{
constexpr std::uint16_t kSharedObjectType = 3;
constexpr std::uint16_t kX86_64Machine = 62;
constexpr std::uint32_t kDynamicSymbolSection = 11;
constexpr std::uint16_t kUndefinedSection = 0;
constexpr unsigned char kGlobalBinding = 1;
constexpr unsigned char kWeakBinding = 2;

bool readFile(const std::filesystem::path& path, std::vector<unsigned char>& bytes)
{
    std::ifstream stream(path, std::ios::binary);
    if (!stream)
    {
        return false;
    }
    bytes.assign(std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>());
    return true;
}

template <typename T>
bool readValue(const std::vector<unsigned char>& bytes, std::uint64_t offset, T& value)
{
    if (offset > bytes.size())
    {
        return false;
    }
    if (bytes.size() - offset < sizeof(T))
    {
        return false;
    }
    std::memcpy(&value, bytes.data() + offset, sizeof(T));
    return true;
}

bool isElf64LittleEndian(const std::vector<unsigned char>& bytes)
{
    if (bytes.size() < 64)
    {
        return false;
    }
    if (std::memcmp(bytes.data(), "\x7f" "ELF", 4) != 0)
    {
        return false;
    }
    if (bytes[4] != 2)
    {
        return false;
    }
    return bytes[5] == 1;
}
}

bool ElfDynamicSymbols::isSharedLibrary(const std::filesystem::path& path)
{
    std::ifstream stream(path, std::ios::binary);
    unsigned char header[18] = {};
    if (!stream.read(reinterpret_cast<char*>(header), sizeof header))
    {
        return false;
    }
    if (std::memcmp(header, "\x7f" "ELF", 4) != 0)
    {
        return false;
    }
    std::uint16_t type = 0;
    std::memcpy(&type, header + 16, sizeof type);
    return type == kSharedObjectType;
}

bool ElfDynamicSymbols::read(const std::filesystem::path& path)
{
    definedSymbols_.clear();
    error_.clear();
    std::vector<unsigned char> bytes;
    if (!readFile(path, bytes))
    {
        error_ = "cannot read '" + path.string() + "'";
        return false;
    }
    if (!isElf64LittleEndian(bytes))
    {
        error_ = "'" + path.string() + "' is not a 64-bit little-endian ELF file";
        return false;
    }
    std::uint16_t type = 0;
    std::uint16_t machine = 0;
    readValue(bytes, 16, type);
    readValue(bytes, 18, machine);
    if (type != kSharedObjectType)
    {
        error_ = "'" + path.string() + "' is not an ELF shared library";
        return false;
    }
    if (machine != kX86_64Machine)
    {
        error_ = "'" + path.string() + "' is not an x86-64 ELF file (machine " + std::to_string(machine) + ")";
        return false;
    }
    std::uint64_t sectionOffset = 0;
    std::uint16_t sectionSize = 0;
    std::uint16_t sectionCount = 0;
    bool header = readValue(bytes, 40, sectionOffset);
    header = header && readValue(bytes, 58, sectionSize);
    header = header && readValue(bytes, 60, sectionCount);
    if (!header)
    {
        error_ = "'" + path.string() + "' has a truncated ELF header";
        return false;
    }
    for (std::uint16_t index = 0; index < sectionCount; ++index)
    {
        const std::uint64_t entry = sectionOffset + static_cast<std::uint64_t>(index) * sectionSize;
        std::uint32_t type = 0;
        std::uint64_t offset = 0;
        std::uint64_t size = 0;
        std::uint32_t link = 0;
        std::uint64_t entrySize = 0;
        bool section = readValue(bytes, entry + 4, type);
        section = section && readValue(bytes, entry + 24, offset);
        section = section && readValue(bytes, entry + 32, size);
        section = section && readValue(bytes, entry + 40, link);
        section = section && readValue(bytes, entry + 56, entrySize);
        if (!section)
        {
            error_ = "'" + path.string() + "' has a truncated section table";
            return false;
        }
        if (type != kDynamicSymbolSection)
        {
            continue;
        }
        if (entrySize != 24)
        {
            error_ = "'" + path.string() + "' has an unexpected dynamic symbol size";
            return false;
        }
        const std::uint64_t stringEntry = sectionOffset + static_cast<std::uint64_t>(link) * sectionSize;
        std::uint64_t stringOffset = 0;
        std::uint64_t stringSize = 0;
        bool strings = readValue(bytes, stringEntry + 24, stringOffset);
        strings = strings && readValue(bytes, stringEntry + 32, stringSize);
        if (!strings)
        {
            error_ = "'" + path.string() + "' has a truncated dynamic string table";
            return false;
        }
        for (std::uint64_t symbol = offset + entrySize; symbol + entrySize <= offset + size; symbol += entrySize)
        {
            std::uint32_t name = 0;
            unsigned char info = 0;
            std::uint16_t sectionIndex = 0;
            bool fields = readValue(bytes, symbol, name);
            fields = fields && readValue(bytes, symbol + 4, info);
            fields = fields && readValue(bytes, symbol + 6, sectionIndex);
            if (!fields)
            {
                error_ = "'" + path.string() + "' has a truncated dynamic symbol";
                return false;
            }
            if (sectionIndex == kUndefinedSection)
            {
                continue;
            }
            const unsigned char binding = static_cast<unsigned char>(info >> 4);
            if (binding != kGlobalBinding)
            {
                if (binding != kWeakBinding)
                {
                    continue;
                }
            }
            if (name >= stringSize)
            {
                continue;
            }
            const char* text = reinterpret_cast<const char*>(bytes.data() + stringOffset + name);
            const std::size_t limit = static_cast<std::size_t>(stringSize - name);
            definedSymbols_.emplace_back(text, strnlen(text, limit));
        }
    }
    return true;
}

const std::vector<std::string>& ElfDynamicSymbols::definedSymbols() const noexcept
{
    return definedSymbols_;
}

const std::string& ElfDynamicSymbols::error() const noexcept
{
    return error_;
}
}
