#pragma once

#include <cstdint>

namespace nativesharp::frontend
{
enum class MemoryContractKind : std::uint16_t
{
    NoAlloc = 1,
    ZeroLeak = 2,
    Budget = 3
};

struct MemoryContractInfo final
{
    MemoryContractKind kind = MemoryContractKind::NoAlloc;
    std::uint16_t flags = 0;
    std::uint32_t maxAllocCount = 0;
    std::uint64_t maxBytes = 0;

    bool operator==(const MemoryContractInfo&) const noexcept = default;
};
} // namespace nativesharp::frontend
