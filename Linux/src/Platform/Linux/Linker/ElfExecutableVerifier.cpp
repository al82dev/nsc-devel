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
constexpr std::uint16_t kSharedObjectType = 3;
constexpr std::uint32_t kLoadSegment = 1;
constexpr std::int64_t kDynamicNull = 0;
constexpr std::int64_t kDynamicNeeded = 1;
constexpr std::int64_t kDynamicStringTable = 5;
constexpr std::int64_t kDynamicStringTableSize = 10;
constexpr std::int64_t kDynamicSoname = 14;
constexpr std::int64_t kDynamicRunpath = 29;
constexpr const char* kSystemCLibrary = "libc.so.6";
constexpr const char* kProgramInterpreter = "/lib64/ld-linux-x86-64.so.2";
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

struct Segment final
{
    std::uint32_t type = 0;
    std::uint64_t offset = 0;
    std::uint64_t address = 0;
    std::uint64_t fileSize = 0;
};

// The file offset of a virtual address inside a loaded segment, or false.
bool fileOffsetOf(const std::vector<Segment>& segments, std::uint64_t address, std::uint64_t& offset)
{
    for (const Segment& segment : segments)
    {
        if (segment.type != kLoadSegment)
        {
            continue;
        }
        if (address < segment.address)
        {
            continue;
        }
        if (address - segment.address >= segment.fileSize)
        {
            continue;
        }
        offset = segment.offset + (address - segment.address);
        return true;
    }
    return false;
}

// A NUL-terminated string at offset, or false when it runs past the end of the file.
bool readString(const std::vector<unsigned char>& bytes, std::uint64_t offset, std::string& text)
{
    text.clear();
    while (offset < bytes.size())
    {
        if (bytes[static_cast<std::size_t>(offset)] == 0)
        {
            return true;
        }
        text.push_back(static_cast<char>(bytes[static_cast<std::size_t>(offset)]));
        ++offset;
    }
    return false;
}

// Reads DT_NEEDED, DT_SONAME and DT_RUNPATH of the dynamic segment.
bool readDynamic(
    const std::vector<unsigned char>& bytes,
    const std::vector<Segment>& segments,
    const Segment& dynamic,
    ElfExecutableInfo& info,
    std::string& error)
{
    if (!insideFile(dynamic.offset, dynamic.fileSize, bytes.size()))
    {
        error = "ELF dynamic segment lies outside the file";
        return false;
    }
    std::uint64_t stringAddress = 0;
    std::uint64_t stringSize = 0;
    std::vector<std::uint64_t> neededOffsets;
    bool hasSoname = false;
    std::uint64_t sonameOffset = 0;
    bool hasRunpath = false;
    std::uint64_t runpathOffset = 0;
    for (std::uint64_t entry = 0; entry + 16 <= dynamic.fileSize; entry += 16)
    {
        const std::size_t at = static_cast<std::size_t>(dynamic.offset + entry);
        const std::int64_t tag = static_cast<std::int64_t>(readU64(bytes, at));
        const std::uint64_t value = readU64(bytes, at + 8);
        if (tag == kDynamicNull)
        {
            break;
        }
        if (tag == kDynamicNeeded)
        {
            neededOffsets.push_back(value);
        }
        if (tag == kDynamicStringTable)
        {
            stringAddress = value;
        }
        if (tag == kDynamicStringTableSize)
        {
            stringSize = value;
        }
        if (tag == kDynamicSoname)
        {
            hasSoname = true;
            sonameOffset = value;
        }
        if (tag == kDynamicRunpath)
        {
            hasRunpath = true;
            runpathOffset = value;
        }
    }
    std::uint64_t table = 0;
    if (!fileOffsetOf(segments, stringAddress, table))
    {
        error = "ELF dynamic string table is not inside a loaded segment";
        return false;
    }
    if (!insideFile(table, stringSize, bytes.size()))
    {
        error = "ELF dynamic string table lies outside the file";
        return false;
    }
    for (const std::uint64_t neededOffset : neededOffsets)
    {
        std::string name;
        if (!readString(bytes, table + neededOffset, name))
        {
            error = "ELF DT_NEEDED name is malformed";
            return false;
        }
        info.needed.push_back(name);
    }
    if (hasSoname)
    {
        if (!readString(bytes, table + sonameOffset, info.soname))
        {
            error = "ELF DT_SONAME is malformed";
            return false;
        }
    }
    if (hasRunpath)
    {
        if (!readString(bytes, table + runpathOffset, info.runpath))
        {
            error = "ELF DT_RUNPATH is malformed";
            return false;
        }
    }
    return true;
}

bool needsSystemCLibrary(const ElfExecutableInfo& info)
{
    for (const std::string& name : info.needed)
    {
        if (name == kSystemCLibrary)
        {
            return true;
        }
    }
    return false;
}
}

bool ElfExecutableVerifier::verify(const std::filesystem::path& path, ElfImageKind kind)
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
    const std::uint16_t fileType = readU16(bytes, 16);
    if (kind == ElfImageKind::StaticExecutable)
    {
        if (fileType != kExecutableType)
        {
            error_ = "ELF file is not a static executable (ET_EXEC)";
            return false;
        }
    }
    else if (fileType != kSharedObjectType)
    {
        error_ = "ELF file is not position independent (ET_DYN)";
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
    std::vector<Segment> segments;
    for (std::uint16_t index = 0; index < info_.programHeaderCount; ++index)
    {
        const std::size_t entry = static_cast<std::size_t>(programHeaderOffset) + index * programHeaderSize;
        Segment segment;
        segment.type = readU32(bytes, entry);
        segment.offset = readU64(bytes, entry + 8);
        segment.address = readU64(bytes, entry + 16);
        segment.fileSize = readU64(bytes, entry + 32);
        segments.push_back(segment);
    }
    bool hasInterpreter = false;
    bool hasDynamic = false;
    Segment dynamic;
    for (const Segment& segment : segments)
    {
        if (segment.type == kInterpreterSegment)
        {
            hasInterpreter = true;
            if (!insideFile(segment.offset, segment.fileSize, bytes.size()))
            {
                error_ = "ELF interpreter segment lies outside the file";
                return false;
            }
            if (!readString(bytes, segment.offset, info_.interpreter))
            {
                error_ = "ELF interpreter name is malformed";
                return false;
            }
        }
        if (segment.type == kDynamicSegment)
        {
            hasDynamic = true;
            dynamic = segment;
        }
    }
    if (kind == ElfImageKind::StaticExecutable)
    {
        if (hasInterpreter)
        {
            error_ = "ELF executable requests a program interpreter; it is not statically linked";
            return false;
        }
        if (hasDynamic)
        {
            error_ = "ELF executable has a dynamic section; it is not statically linked";
            return false;
        }
        return true;
    }
    if (!hasDynamic)
    {
        error_ = "ELF file has no dynamic section";
        return false;
    }
    if (!readDynamic(bytes, segments, dynamic, info_, error_))
    {
        return false;
    }
    if (kind == ElfImageKind::SharedLibrary)
    {
        if (hasInterpreter)
        {
            error_ = "ELF shared library requests a program interpreter";
            return false;
        }
        if (info_.soname.empty())
        {
            error_ = "ELF shared library has no DT_SONAME";
            return false;
        }
        return true;
    }
    if (!hasInterpreter)
    {
        error_ = "ELF dynamic executable has no program interpreter";
        return false;
    }
    if (info_.interpreter != kProgramInterpreter)
    {
        error_ = "ELF dynamic executable names the program interpreter '" + info_.interpreter + "'";
        return false;
    }
    if (!needsSystemCLibrary(info_))
    {
        error_ = "ELF dynamic executable does not need the C library of the system";
        return false;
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
