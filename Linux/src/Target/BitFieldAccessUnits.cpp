#include "nativesharp/Target/BitFieldAccessUnits.h"

namespace nativesharp::target
{
namespace
{
constexpr std::uint64_t kRegisterBytes = 8U;

std::uint64_t ceilBytes(std::uint64_t bits)
{
    return (bits + 7U) / 8U;
}

// The first member with storage at or after index (a zero-width bit-field has none), as a byte offset; limitBytes
// when there is none.
std::uint64_t storageLimit(std::span<const BitFieldAccessMember> members, std::size_t index, std::uint64_t limitBytes)
{
    for (std::size_t probe = index; probe < members.size(); ++probe)
    {
        const BitFieldAccessMember& member = members[probe];
        if (member.bitWidth.has_value() && *member.bitWidth == 0U)
        {
            continue;
        }
        return member.offsetBits / 8U;
    }
    return limitBytes;
}

// The access units of the bit-field run [runBegin, runEnd), following Clang's accumulation: a span of bit-fields
// that share bytes, then later spans while the merged unit fits in a register; the best unit seen is installed and
// the walk restarts after it.
bool accumulateRun(std::span<const BitFieldAccessMember> members, std::size_t runBegin, std::size_t runEnd,
                   std::uint64_t limitBytes, std::vector<std::optional<BitFieldAccessUnit>>& units)
{
    std::size_t field = runBegin;
    bool spanOpen = false;
    std::size_t begin = runBegin;
    std::uint64_t beginOffset = 0;
    std::uint64_t bitSizeSinceBegin = 0;
    std::size_t bestEnd = runBegin;
    std::uint64_t bestEndOffset = 0;
    for (;;)
    {
        bool atAlignedBoundary = false;
        bool barrier = false;
        if (field < runEnd)
        {
            const std::uint64_t bitOffset = members[field].offsetBits;
            if (!spanOpen)
            {
                if (bitOffset % 8U != 0U)
                {
                    return false;
                }
                spanOpen = true;
                begin = field;
                bestEnd = field;
                beginOffset = bitOffset / 8U;
                bitSizeSinceBegin = 0;
            }
            else if (bitOffset % 8U == 0U)
            {
                barrier = *members[field].bitWidth == 0U;
                atAlignedBoundary = true;
            }
        }
        else
        {
            if (!spanOpen)
            {
                return true;
            }
            barrier = true;
            atAlignedBoundary = true;
        }
        bool installBest = false;
        if (atAlignedBoundary)
        {
            const std::uint64_t accessSize = ceilBytes(bitSizeSinceBegin);
            if (bestEnd == begin)
            {
                bestEnd = field;
                bestEndOffset = beginOffset + accessSize;
                installBest = bitSizeSinceBegin == 0U;
            }
            else if (accessSize > kRegisterBytes)
            {
                installBest = true;
            }
            if (!installBest)
            {
                const std::uint64_t limit = storageLimit(members, field, limitBytes);
                if (limit < beginOffset)
                {
                    return false;
                }
                if (beginOffset + integerAllocationBytes(accessSize) <= limit)
                {
                    bestEndOffset = beginOffset + integerAllocationBytes(accessSize);
                    bestEnd = field;
                }
                if (barrier)
                {
                    installBest = true;
                }
                else
                {
                    bitSizeSinceBegin = (limit - beginOffset) * 8U;
                }
            }
        }
        if (installBest)
        {
            const std::uint64_t bytes = bestEndOffset - beginOffset;
            for (std::size_t index = begin; bytes != 0U && index < bestEnd; ++index)
            {
                if (*members[index].bitWidth != 0U)
                {
                    units[index] = BitFieldAccessUnit{beginOffset, bytes};
                }
            }
            field = bestEnd;
            spanOpen = false;
            continue;
        }
        if (field >= runEnd)
        {
            return false;
        }
        bitSizeSinceBegin += *members[field].bitWidth;
        ++field;
    }
}
}

std::uint64_t integerAllocationBytes(std::uint64_t bytes)
{
    if (bytes <= 1U)
    {
        return 1U;
    }
    if (bytes <= 2U)
    {
        return 2U;
    }
    if (bytes <= 4U)
    {
        return 4U;
    }
    if (bytes <= 8U)
    {
        return 8U;
    }
    return (bytes + 15U) / 16U * 16U;
}

std::vector<std::optional<BitFieldAccessUnit>> structBitFieldAccessUnits(
    std::span<const BitFieldAccessMember> members, std::uint64_t limitBytes)
{
    std::vector<std::optional<BitFieldAccessUnit>> units(members.size());
    std::size_t index = 0;
    while (index < members.size())
    {
        if (!members[index].bitWidth.has_value())
        {
            ++index;
            continue;
        }
        std::size_t runEnd = index;
        while (runEnd < members.size() && members[runEnd].bitWidth.has_value())
        {
            ++runEnd;
        }
        if (!accumulateRun(members, index, runEnd, limitBytes, units))
        {
            for (std::size_t cleared = index; cleared < runEnd; ++cleared)
            {
                units[cleared].reset();
            }
        }
        index = runEnd;
    }
    return units;
}

BitFieldAccessUnit unionBitFieldAccessUnit(
    std::uint64_t bitWidth, std::uint64_t declaredTypeBytes, std::uint64_t unionBytes)
{
    std::uint64_t storageBits = bitWidth;
    if (declaredTypeBytes != 0U && storageBits > declaredTypeBytes * 8U)
    {
        storageBits = declaredTypeBytes * 8U;
    }
    std::uint64_t bytes = integerAllocationBytes(ceilBytes(storageBits));
    if (bytes > unionBytes)
    {
        bytes = ceilBytes(storageBits);
    }
    return BitFieldAccessUnit{0U, bytes};
}
}
