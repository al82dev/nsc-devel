#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

namespace nativesharp::llvm_backend::genei
{
inline constexpr char kSectionName[] = ".genei";
inline constexpr std::array<char, 8> kChunkMagic = {'G', 'E', 'N', 'E', 'I', '0', '1', '\0'};
inline constexpr std::uint16_t kFormatVersion = 1;
inline constexpr std::size_t kChunkHeaderSize = 32;
inline constexpr std::size_t kChunkAlignment = 8;

enum class ChunkKind : std::uint16_t
{
    ModuleInfo = 1,
    TypeLayout = 2,
    MemoryProbe = 3,
    MemoryContract = 4
};

enum class ProbeKind : std::uint16_t
{
    Alloc = 1,
    Free = 2,
    CustomAlloc = 3,
    FfiCall = 4
};

enum class ContractKind : std::uint16_t
{
    NoAlloc = 1,
    ZeroLeak = 2,
    Budget = 3
};

inline constexpr std::uint64_t fnv1a64(std::string_view text, std::uint64_t seed = 14695981039346656037ULL) noexcept
{
    std::uint64_t hash = seed;
    for (const char character : text)
    {
        hash ^= static_cast<std::uint64_t>(static_cast<unsigned char>(character));
        hash *= 1099511628211ULL;
    }
    return hash;
}

inline void appendLe16(std::vector<std::uint8_t>& out, std::uint16_t value)
{
    out.push_back(static_cast<std::uint8_t>(value & 0xFFU));
    out.push_back(static_cast<std::uint8_t>((value >> 8U) & 0xFFU));
}

inline void appendLe32(std::vector<std::uint8_t>& out, std::uint32_t value)
{
    out.push_back(static_cast<std::uint8_t>(value & 0xFFU));
    out.push_back(static_cast<std::uint8_t>((value >> 8U) & 0xFFU));
    out.push_back(static_cast<std::uint8_t>((value >> 16U) & 0xFFU));
    out.push_back(static_cast<std::uint8_t>((value >> 24U) & 0xFFU));
}

inline void appendLe64(std::vector<std::uint8_t>& out, std::uint64_t value)
{
    for (unsigned shift = 0; shift < 64U; shift += 8U)
    {
        out.push_back(static_cast<std::uint8_t>((value >> shift) & 0xFFU));
    }
}

inline void appendBytes(std::vector<std::uint8_t>& out, std::string_view text)
{
    out.insert(out.end(), reinterpret_cast<const std::uint8_t*>(text.data()),
               reinterpret_cast<const std::uint8_t*>(text.data() + text.size()));
}

inline void appendPaddingToAlignment(std::vector<std::uint8_t>& out, std::size_t alignment = kChunkAlignment)
{
    const std::size_t remainder = out.size() % alignment;
    if (remainder != 0)
    {
        out.insert(out.end(), alignment - remainder, 0U);
    }
}

inline std::vector<std::uint8_t> buildChunkHeader(ChunkKind kind, std::uint32_t payloadSize, std::uint64_t buildId,
                                                  std::uint32_t flags = 0)
{
    std::vector<std::uint8_t> header;
    header.reserve(kChunkHeaderSize);
    for (const char ch : kChunkMagic)
    {
        header.push_back(static_cast<std::uint8_t>(ch));
    }
    appendLe16(header, kFormatVersion);
    appendLe16(header, static_cast<std::uint16_t>(kind));
    appendLe32(header, flags);
    appendLe32(header, payloadSize);
    appendLe32(header, 0U);
    appendLe64(header, buildId);
    return header;
}
} // namespace nativesharp::llvm_backend::genei
