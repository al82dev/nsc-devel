#include "nativesharp/Target/TargetDataLayout.h"
#include "nativesharp/Target/BitFieldAccessUnits.h"

#include <algorithm>
#include <limits>

namespace nativesharp::target
{
TargetDataLayout TargetDataLayout::LinuxX64()
{
    // NativeSharp builtin types have fixed sizes and alignments; this class gives them for x86-64 Linux.
    return TargetDataLayout();
}

TypeLayout TargetDataLayout::layoutOf(BuiltinLayoutKind kind) const noexcept
{
    switch (kind)
    {
        case BuiltinLayoutKind::Bool:
        case BuiltinLayoutKind::SByte:
        case BuiltinLayoutKind::Byte:
        case BuiltinLayoutKind::Char:
            return {1, 1};

        case BuiltinLayoutKind::Short:
        case BuiltinLayoutKind::UShort:
            return {2, 2};

        case BuiltinLayoutKind::Int:
        case BuiltinLayoutKind::UInt:
        case BuiltinLayoutKind::Float:
        case BuiltinLayoutKind::Enum:
            return {4, 4};

        case BuiltinLayoutKind::Long:
        case BuiltinLayoutKind::ULong:
        case BuiltinLayoutKind::NInt:
        case BuiltinLayoutKind::NUInt:
        case BuiltinLayoutKind::Double:
        case BuiltinLayoutKind::Pointer:
            return {8, 8};

        case BuiltinLayoutKind::Int128:
        case BuiltinLayoutKind::UInt128:
            return {16, 16};

        case BuiltinLayoutKind::Decimal:
            return {16, 8};
    }

    return {0, 1};
}

std::optional<std::uint64_t> TargetDataLayout::strideOf(TypeLayout element) const noexcept
{
    if (element.size == 0 || element.alignment == 0)
    {
        return std::nullopt;
    }

    return alignUp(element.size, element.alignment);
}

std::optional<ArrayLayout> TargetDataLayout::layoutArray(
    TypeLayout element,
    std::uint64_t count) const noexcept
{
    if (count == 0)
    {
        return std::nullopt;
    }

    const std::optional<std::uint64_t> stride = strideOf(element);
    if (!stride.has_value())
    {
        return std::nullopt;
    }

    const std::optional<std::uint64_t> size = checkedMultiply(*stride, count);
    if (!size.has_value())
    {
        return std::nullopt;
    }

    return ArrayLayout{*size, element.alignment, *stride, count};
}

// System V x86-64 bit-field placement, as the system C compiler does it. A bit-field starts at the next free bit; it
// moves to the next boundary of its declared type's alignment only when it would otherwise straddle a unit of its
// declared type (never under `pack`, as `#pragma pack` packs bit-fields tightly). A zero-width bit-field moves the
// next member to that boundary. A named bit-field raises the alignment of the aggregate to its type's (capped by
// `pack`); an unnamed one does not. In a union every bit-field starts at bit 0 and occupies its width.
// Each field is recorded here at the byte holding its first bit, with `bitOffset` within that byte and size 0;
// assignBitFieldAccessUnits then gives it its access unit.
bool TargetDataLayout::layoutBitField(
    const StructFieldRequest& request,
    const StructLayoutOptions& options,
    std::uint64_t effectiveAlignment,
    std::uint64_t& currentOffset,
    std::uint64_t& extent,
    std::uint64_t& structAlignment,
    std::uint64_t& unfilledBits,
    std::vector<StructFieldLayout>& fieldLayouts) noexcept
{
    const TypeLayout field = request.layout;
    const std::uint64_t width = *request.bitWidth;
    // The contract accepts every allocation unit whose size in bits fits in 64 bits (TF-TGT-157).
    if (field.size > std::numeric_limits<std::uint64_t>::max() / 8U ||
        width > field.size * 8U || (width == 0 && !request.isUnnamedBitField))
        return false;
    const std::uint64_t alignmentBits = effectiveAlignment * 8U;
    const std::uint64_t typeBits = field.size * 8U;
    if (options.isUnion)
    {
        fieldLayouts.push_back(StructFieldLayout{0, 0, effectiveAlignment, std::uint64_t{0}, width});
        extent = (std::max)(extent, (width + 7U) / 8U);
        if (!request.isUnnamedBitField) structAlignment = (std::max)(structAlignment, effectiveAlignment);
        return true;
    }
    // The bit cursor is the byte offset times eight; the additions after it are checked.
    if (currentOffset > std::numeric_limits<std::uint64_t>::max() / 8U) return false;
    const std::uint64_t cursor = currentOffset * 8U - unfilledBits;
    std::uint64_t offsetBits = cursor;
    const bool straddles = cursor % alignmentBits + width > typeBits;
    if (width == 0 || (options.pack == 0 && straddles))
    {
        // A zero-width bit-field moves the cursor to the alignment of its declared type even under #pragma pack,
        // as Clang and GCC lay it out for x86-64 System V; pack caps only the alignment recorded for the field.
        std::uint64_t boundaryBits = alignmentBits;
        if (width == 0)
        {
            if (field.alignment > std::numeric_limits<std::uint64_t>::max() / 8U) return false;
            boundaryBits = (std::max)(alignmentBits, field.alignment * 8U);
        }
        const std::optional<std::uint64_t> aligned = alignUp(cursor, boundaryBits);
        if (!aligned.has_value()) return false;
        offsetBits = *aligned;
    }
    const std::optional<std::uint64_t> end = checkedAdd(offsetBits, width);
    if (!end.has_value()) return false;
    currentOffset = (*end + 7U) / 8U;
    unfilledBits = currentOffset * 8U - *end;
    extent = (std::max)(extent, currentOffset);
    if (!request.isUnnamedBitField) structAlignment = (std::max)(structAlignment, effectiveAlignment);
    fieldLayouts.push_back(StructFieldLayout{offsetBits / 8U, 0, effectiveAlignment, offsetBits % 8U, width});
    return true;
}

// Gives each bit-field of non-zero width its System V access unit (structBitFieldAccessUnits, or
// unionBitFieldAccessUnit in a union): `offset` and `size` become the unit, `bitOffset` the field's first bit within
// it and `alignment` the alignment the aggregate guarantees at the unit.
bool TargetDataLayout::assignBitFieldAccessUnits(
    const StructLayoutOptions& options,
    std::uint64_t size,
    std::uint64_t alignment,
    std::vector<StructFieldLayout>& fieldLayouts)
{
    std::vector<BitFieldAccessMember> members;
    members.reserve(fieldLayouts.size());
    bool anyBitField = false;
    for (const StructFieldLayout& field : fieldLayouts)
    {
        if (!field.bitWidth.has_value())
        {
            members.push_back(BitFieldAccessMember{field.offset * 8U, std::nullopt});
            continue;
        }
        anyBitField = true;
        members.push_back(BitFieldAccessMember{field.offset * 8U + field.bitOffset.value_or(0U), field.bitWidth});
    }
    if (!anyBitField) return true;
    std::vector<std::optional<BitFieldAccessUnit>> units;
    if (!options.isUnion) units = structBitFieldAccessUnits(members, size);
    for (std::size_t index = 0; index < fieldLayouts.size(); ++index)
    {
        StructFieldLayout& field = fieldLayouts[index];
        if (!field.bitWidth.has_value() || *field.bitWidth == 0U) continue;
        std::optional<BitFieldAccessUnit> unit;
        if (options.isUnion)
            unit = unionBitFieldAccessUnit(*field.bitWidth, 0U, size);
        else
            unit = units[index];
        if (!unit.has_value() || unit->bytes == 0U || unit->bytes > 16U) return false;
        const std::uint64_t firstBit = members[index].offsetBits;
        if (unit->byteOffset * 8U > firstBit) return false;
        std::uint64_t unitAlignment = 1U;
        while (unitAlignment * 2U <= unit->bytes && unitAlignment * 2U <= alignment &&
               unit->byteOffset % (unitAlignment * 2U) == 0U)
            unitAlignment *= 2U;
        field.offset = unit->byteOffset;
        field.size = unit->bytes;
        field.alignment = unitAlignment;
        field.bitOffset = firstBit - unit->byteOffset * 8U;
    }
    return true;
}

bool TargetDataLayout::layoutRegularField(
    const StructFieldRequest& request,
    const StructLayoutOptions& options,
    std::uint64_t effectiveAlignment,
    std::uint64_t& currentOffset,
    std::uint64_t& extent,
    std::uint64_t& structAlignment,
    std::vector<StructFieldLayout>& fieldLayouts) noexcept
{
    const TypeLayout field = request.layout;
    std::uint64_t offset = 0;
    if (request.explicitOffset.has_value())
    {
        offset = *request.explicitOffset;
        if (request.minimumAlignment.has_value() && offset % effectiveAlignment != 0)
            return false;
    }
    else if (!options.isUnion)
    {
        const std::optional<std::uint64_t> aligned = alignUp(currentOffset, effectiveAlignment);
        if (!aligned.has_value()) return false;
        offset = *aligned;
    }
    fieldLayouts.push_back(StructFieldLayout{
        offset, field.size, effectiveAlignment, std::nullopt, std::nullopt});
    const std::optional<std::uint64_t> end = checkedAdd(offset, field.size);
    if (!end.has_value()) return false;
    extent = (std::max)(extent, *end);
    if (!options.isUnion) currentOffset = *end;
    structAlignment = (std::max)(structAlignment, effectiveAlignment);
    return true;
}

std::optional<StructLayout> TargetDataLayout::layoutStruct(
    std::span<const StructFieldRequest> fields, const StructLayoutOptions& options) const
{
    // C2.2 "union and explicit layout". One walk covers all four shapes, because they differ only
    // in how a field's offset is chosen and how the running size advances:
    //
    //   plain struct  -- next naturally aligned offset, size grows past each field
    //   union         -- offset 0 for everyone, size is the LARGEST field
    //   packed        -- the field's alignment is capped, so the aligned offset is tighter
    //   explicit      -- the field names its offset outright; overlap is allowed, deliberately
    //
    // The aggregate's own alignment is the largest EFFECTIVE field alignment (post-pack), raised
    // to `minimumAlignment` if one was asked for, and the final size is rounded up to it -- the
    // same trailing-padding rule C applies, which is what makes sizeof() agree with a C compiler.
    if (options.pack != 0 && (options.pack & (options.pack - 1)) != 0) return std::nullopt;
    if (options.minimumAlignment != 0 &&
        (options.minimumAlignment & (options.minimumAlignment - 1)) != 0)
    {
        return std::nullopt;
    }
    if (fields.empty())
    {
        const std::uint64_t alignment = options.minimumAlignment == 0 ? 1 : options.minimumAlignment;
        const std::optional<std::uint64_t> size = alignUp(1, alignment);
        if (!size.has_value()) return std::nullopt;
        return StructLayout{*size, alignment, {}};
    }

    std::uint64_t currentOffset = 0;
    std::uint64_t extent = 0;
    std::uint64_t structAlignment = 1;
    std::uint64_t unfilledBits = 0;
    std::vector<StructFieldLayout> fieldLayouts;
    fieldLayouts.reserve(fields.size());

    for (const StructFieldRequest& request : fields)
    {
        const TypeLayout field = request.layout;
        if ((!request.isFlexibleArray && field.size == 0) || field.alignment == 0 ||
            (request.bitWidth.has_value() &&
             (request.explicitOffset.has_value() || request.minimumAlignment.has_value() ||
              request.isFlexibleArray)))
            return std::nullopt;
        std::uint64_t effectiveAlignment =
            options.pack == 0 ? field.alignment : (std::min)(field.alignment, options.pack);
        if (request.minimumAlignment.has_value())
        {
            const std::uint64_t requested = *request.minimumAlignment;
            if (requested == 0 || (requested & (requested - 1)) != 0) return std::nullopt;
            effectiveAlignment = (std::max)(effectiveAlignment, requested);
        }

        if (request.bitWidth.has_value())
        {
            if (!layoutBitField(
                    request,
                    options,
                    effectiveAlignment,
                    currentOffset,
                    extent,
                    structAlignment,
                    unfilledBits,
                    fieldLayouts))
            {
                return std::nullopt;
            }
            continue;
        }

        unfilledBits = 0;

        if (!layoutRegularField(
                request,
                options,
                effectiveAlignment,
                currentOffset,
                extent,
                structAlignment,
                fieldLayouts))
        {
            return std::nullopt;
        }
    }

    structAlignment = (std::max)(structAlignment, options.minimumAlignment);
    const std::optional<std::uint64_t> finalSize = alignUp(extent, structAlignment);
    if (!finalSize.has_value()) return std::nullopt;
    if (!assignBitFieldAccessUnits(options, *finalSize, structAlignment, fieldLayouts)) return std::nullopt;
    return StructLayout{*finalSize, structAlignment, std::move(fieldLayouts)};
}

std::optional<StructLayout> TargetDataLayout::layoutStruct(
    std::span<const TypeLayout> fields) const
{
    if (fields.empty())
    {
        return StructLayout{1, 1, {}};
    }

    std::uint64_t currentOffset = 0;
    std::uint64_t structAlignment = 1;
    std::vector<StructFieldLayout> fieldLayouts;
    fieldLayouts.reserve(fields.size());

    for (const TypeLayout field : fields)
    {
        if (field.size == 0 || field.alignment == 0)
        {
            return std::nullopt;
        }

        const std::optional<std::uint64_t> alignedOffset = alignUp(currentOffset, field.alignment);
        if (!alignedOffset.has_value())
        {
            return std::nullopt;
        }

        fieldLayouts.push_back(StructFieldLayout{
            *alignedOffset, field.size, field.alignment, std::nullopt, std::nullopt});

        const std::optional<std::uint64_t> nextOffset = checkedAdd(*alignedOffset, field.size);
        if (!nextOffset.has_value())
        {
            return std::nullopt;
        }

        currentOffset = *nextOffset;
        structAlignment = std::max(structAlignment, field.alignment);
    }

    const std::optional<std::uint64_t> finalSize = alignUp(currentOffset, structAlignment);
    if (!finalSize.has_value())
    {
        return std::nullopt;
    }

    return StructLayout{*finalSize, structAlignment, std::move(fieldLayouts)};
}

std::uint64_t TargetDataLayout::maximumNaturalAlignment() const noexcept
{
    return 8;
}

bool TargetDataLayout::isLittleEndian() const noexcept
{
    return true;
}

std::optional<std::uint64_t> TargetDataLayout::checkedAdd(
    std::uint64_t left,
    std::uint64_t right) noexcept
{
    if (right > std::numeric_limits<std::uint64_t>::max() - left)
    {
        return std::nullopt;
    }

    return left + right;
}

std::optional<std::uint64_t> TargetDataLayout::checkedMultiply(
    std::uint64_t left,
    std::uint64_t right) noexcept
{
    if (left != 0 && right > std::numeric_limits<std::uint64_t>::max() / left)
    {
        return std::nullopt;
    }

    return left * right;
}

std::optional<std::uint64_t> TargetDataLayout::alignUp(
    std::uint64_t value,
    std::uint64_t alignment) noexcept
{
    if (alignment == 0 || (alignment & (alignment - 1)) != 0)
    {
        return std::nullopt;
    }

    const std::uint64_t mask = alignment - 1;
    // EN: LKF-505: an already aligned value near UINT64_MAX overflowed `value + mask` and was
    //     rejected although it needs no rounding.
    // ES: LKF-505: un valor ya alineado cerca de UINT64_MAX desbordaba `value + mask` y se rechazaba
    //     aunque no necesita redondeo.
    if ((value & mask) == 0) return value;
    const std::optional<std::uint64_t> withMask = checkedAdd(value, mask);
    if (!withMask.has_value())
    {
        return std::nullopt;
    }

    return *withMask & ~mask;
}
}
