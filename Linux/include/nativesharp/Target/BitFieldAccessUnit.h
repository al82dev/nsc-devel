#pragma once

#include <cstdint>

namespace nativesharp::target
{
// The bytes a load or store of a bit-field reads or writes as one integer (Clang's bit-field storage).
struct BitFieldAccessUnit
{
    std::uint64_t byteOffset = 0;
    std::uint64_t bytes = 0;
};
}
