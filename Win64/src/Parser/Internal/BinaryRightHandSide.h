#pragma once

#include <cstdint>

namespace nativesharp::parser
{
enum class BinaryRightHandSide : std::uint8_t
{
    Expression,
    Type
};
} // namespace nativesharp::parser
