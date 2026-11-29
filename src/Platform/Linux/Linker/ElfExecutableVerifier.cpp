#include "nativesharp/Platform/Linux/Linker/ElfExecutableVerifier.h"

#include <cstddef>
#include <fstream>
#include <iterator>
#include <system_error>
#include <vector>

namespace nativesharp::linker
{
namespace
{
constexpr std::size_t kElfHeaderSize = 64;
constexpr std::uint16_t kExecutableType = 2;
constexpr std::uint16_t kX86_64Machine = 62;
constexpr std::uint16_t kProgramHeaderSize = 56;
constexpr std::uint32_t kDynamicSegment = 2;
constexpr std::uint32_t kInterpreterSegment = 3;

std::uint16_t readU16(const std::vector<unsigned char>& bytes, std::size_t offset)
{
    return static_cast<std::uint16_t>(bytes[offset] | (bytes[offset + 1] << 8));
}

std::uint32_t readU32(const std::vector<unsigned char>& bytes, std::size_t offset)
{
    std::uint32_t value = 0;
    for (std::size_t index = 0; index < 4; ++index)
    {
        value |= static_cast<std::uint32_t>(bytes[offset + index]) << (8 * index);
    }
    return value;
}

bool hasElfSignature(const std::vector<unsigned char>& bytes)
{
    if (bytes[0] != 0x7f)
    {
        return false;
    }
    if (bytes[1] != 'E')
    {
        return false;
    }
    if (bytes[2] != 'L')
    {
        return false;
    }
    return bytes[3] == 'F';
}

// True when [offset, offset + size) lies inside a file of `fileSize` bytes.
bool insideFile(std::uint64_t offset, std::uint64_t size, std::uint64_t fileSize)
{
    if (offset > fileSize)
    {
        return false;
    }
    return size <= fileSize - offset;
}

std::uint64_t readU64(const std::vector<unsigned char>& bytes, std::size_t offset)
{
    std::uint64_t value = 0;
    for (std::size_t index = 0; index < 8; ++index)
    {
        value |= static_cast<std::uint64_t>(bytes[offset + index]) << (8 * index);
    }
    return value;
}
}

bool ElfExecutableVerifier::verify(const std::filesystem::path& path)
{
    info_ = {};
    error_.clear();
    std::ifstream input(path, std::ios::binary);
    if (!input)
    {
        error_ = "cannot open ELF executable '" + path.string() + "'";
        return false;
    }
    const std::vector<unsigned char> bytes{std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
    if (bytes.size() < kElfHeaderSize)
    {
        error_ = "ELF executable is smaller than its header";
        return false;
    }
    if (!hasElfSignature(bytes))
    {
        error_ = "ELF executable signature is missing";
        return false;
    }
    if (bytes[4] != 2)
    {
        error_ = "ELF executable is not 64-bit";
        return false;
    }
    if (bytes[5] != 1)
    {
        error_ = "ELF executable is not little-endian";
        return false;
    }
    if (readU16(bytes, 16) != kExecutableType)
    {
        error_ = "ELF file is not a non-position-independent executable (ET_EXEC)";
        return false;
    }
    if (readU16(bytes, 18) != kX86_64Machine)
    {
        error_ = "ELF executable machine is not x86-64 (62)";
        return false;
    }
    info_.entryPoint = readU64(bytes, 24);
    const std::uint64_t programHeaderOffset = readU64(bytes, 32);
    const std::uint16_t programHeaderSize = readU16(bytes, 54);
    info_.programHeaderCount = readU16(bytes, 56);
    info_.sectionCount = readU16(bytes, 60);
    if (programHeaderSize != kProgramHeaderSize)
    {
        error_ = "ELF executable program header table is malformed";
        return false;
    }
    const std::uint64_t tableSize = static_cast<std::uint64_t>(info_.programHeaderCount) * programHeaderSize;
    if (!insideFile(programHeaderOffset, tableSize, bytes.size()))
    {
        error_ = "ELF executable program header table lies outside the file";
        return false;
    }
    for (std::uint16_t index = 0; index < info_.programHeaderCount; ++index)
    {
        const std::size_t entry = static_cast<std::size_t>(programHeaderOffset) + index * programHeaderSize;
        const std::uint32_t type = readU32(bytes, entry);
        if (type == kInterpreterSegment)
        {
            error_ = "ELF executable requests a program interpreter; it is not statically linked";
            return false;
        }
        if (type == kDynamicSegment)
        {
            error_ = "ELF executable has a dynamic section; it is not statically linked";
            return false;
        }
    }
    return true;
}

const ElfExecutableInfo& ElfExecutableVerifier::info() const noexcept
{
    return info_;
}

const std::string& ElfExecutableVerifier::error() const noexcept
{
    return error_;
}
}
