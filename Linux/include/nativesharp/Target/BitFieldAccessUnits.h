#pragma once

#include "nativesharp/Target/BitFieldAccessMember.h"
#include "nativesharp/Target/BitFieldAccessUnit.h"

#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace nativesharp::target
{
// System V x86-64 / Itanium bit-field access units of a struct, drawn as Clang's code generation draws them
// (CGRecordLowering::accumulateBitFields): bit-fields that share a byte share a unit; adjacent units merge while the
// merged unit, rounded up to a power of two, stays within one 64-bit register and before the next member with
// storage (or limitBytes after the last one); a zero-width bit-field ends a unit. A unit is never wider than the
// bytes it may touch, so it can be 3, 5, 6 or 7 bytes when it cannot be widened. Every access of a bit-field,
// volatile or not, uses its unit. The result has one entry per member: the unit of each bit-field of non-zero
// width, nullopt for the others. limitBytes is the struct size for C and the non-virtual size for C++.
std::vector<std::optional<BitFieldAccessUnit>> structBitFieldAccessUnits(
    std::span<const BitFieldAccessMember> members, std::uint64_t limitBytes);

// The access unit of a bit-field of a union, at offset 0: the allocation size of an integer of its width (at most
// its declared type), as Clang stores it, clipped to the union.
BitFieldAccessUnit unionBitFieldAccessUnit(
    std::uint64_t bitWidth, std::uint64_t declaredTypeBytes, std::uint64_t unionBytes);

// The allocation size on x86-64 of an integer of `bytes` bytes (i24 takes 4, i40 to i64 take 8, wider ones 16).
std::uint64_t integerAllocationBytes(std::uint64_t bytes);
}
