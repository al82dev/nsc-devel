#pragma once

#include <cstdint>
#include <optional>

namespace nativesharp::target
{
// A member of a struct in declaration order, as bitFieldAccessUnits reads it.
struct BitFieldAccessMember
{
    // Offset of the member (of its first bit for a bit-field) from the start of the struct.
    std::uint64_t offsetBits = 0;
    // Present for a bit-field; zero for a zero-width one.
    std::optional<std::uint64_t> bitWidth{};
};
}
