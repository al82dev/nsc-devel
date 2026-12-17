#pragma once

#include "nativesharp/Interop/CppAbiPlanQueries.h"
#include "nativesharp/Interop/CppRecordDeclaration.h"
#include "nativesharp/Interop/CppRegCallAbiValidation.h"

#include <algorithm>
#include <span>

namespace nativesharp::interop::abi_plan
{
inline bool isSysVCppScalarPointer(const CppType& type, bool allowConstPointee = false) noexcept;

// Reconcile floating slots with observed C++ fields. Preserve the previous
// integer-only rules when neither side contains direct floating fields.
inline bool sysVFloatingRecordFieldsMatch(std::span<const CppRecordField> fields, const Type& pointee)
{
    const bool hasFloating = std::any_of(pointee.elements.begin(), pointee.elements.end(),
                                         [](const auto& element)
                                         {
                                             return element.kind == TypeKind::Float || element.kind == TypeKind::Double;
                                         }) ||
                             std::any_of(fields.begin(), fields.end(),
                                         [](const auto& field)
                                         {
                                             return field.type.kind == CppTypeKind::Floating;
                                         });
    if (!hasFloating)
    {
        return true;
    }
    if (fields.size() != pointee.elements.size() || fields.empty())
    {
        return false;
    }
    const auto bits = pointee.elements[0].kind == TypeKind::Float    ? 32U
                      : pointee.elements[0].kind == TypeKind::Double ? 64U
                                                                     : pointee.elements[0].widthOrCount;
    if (bits != 32 && bits != 64)
    {
        return false;
    }
    for (std::size_t i = 0; i < fields.size(); ++i)
    {
        const auto& field = fields[i];
        const auto& physical = pointee.elements[i];
        if (field.bitWidth || field.offsetBits != i * bits || field.type.sizeBits != bits ||
            field.type.alignmentBits != bits || field.type.isVolatile || field.type.isRestrict)
        {
            return false;
        }
        const bool integer =
            (field.type.kind == CppTypeKind::SignedInteger || field.type.kind == CppTypeKind::UnsignedInteger) &&
            physical.kind == TypeKind::Integer && physical.widthOrCount == bits;
        const bool floating =
            field.type.kind == CppTypeKind::Floating &&
            ((bits == 32 && field.type.canonicalSpelling == "float" && physical.kind == TypeKind::Float) ||
             (bits == 64 && field.type.canonicalSpelling == "double" && physical.kind == TypeKind::Double));
        if (!integer && !floating)
        {
            return false;
        }
    }
    return true;
}

inline bool sysVDirectFloatingFieldsMatch(std::span<const CppRecordField> fields, const Type& physical) noexcept
{
    const auto vector2 = [](const Type& type)
    {
        return type.kind == TypeKind::Vector && type.widthOrCount == 2 && type.elements.size() == 1 &&
               type.elements[0].kind == TypeKind::Float && type.elements[0].widthOrCount == 0;
    };
    unsigned bits = physical.kind == TypeKind::Double ? 64U : 32U;
    std::size_t count = vector2(physical) ? 2U : 1U;
    if (physical.kind == TypeKind::Structure && !physical.packed && physical.elements.size() == 2)
    {
        const auto& first = physical.elements[0];
        const auto& second = physical.elements[1];
        const bool doubleFirst =
            first.kind == TypeKind::Double && second.kind == TypeKind::Integer && second.widthOrCount == 32;
        const bool integerFirst =
            first.kind == TypeKind::Integer && first.widthOrCount == 32 && second.kind == TypeKind::Double;
        if (doubleFirst || integerFirst)
        {
            if (fields.size() != 2)
            {
                return false;
            }
            for (std::size_t i = 0; i < fields.size(); ++i)
            {
                const auto& field = fields[i];
                const bool floating = (i == 0) == doubleFirst;
                if (field.bitWidth || field.offsetBits != i * 64 || field.type.isVolatile || field.type.isRestrict ||
                    field.type.sizeBits != (floating ? 64U : 32U) || field.type.alignmentBits != (floating ? 64U : 32U))
                {
                    return false;
                }
                if (floating
                        ? (field.type.kind != CppTypeKind::Floating || field.type.canonicalSpelling != "double")
                        : !((field.type.kind == CppTypeKind::SignedInteger && field.type.canonicalSpelling == "int") ||
                            (field.type.kind == CppTypeKind::UnsignedInteger &&
                             field.type.canonicalSpelling == "unsigned int")))
                {
                    return false;
                }
            }
            return true;
        }
        const bool firstInteger = first.kind == TypeKind::Integer && first.widthOrCount == 64;
        const bool secondInteger =
            second.kind == TypeKind::Integer && (second.widthOrCount == 32 || second.widthOrCount == 64);
        if ((vector2(first) || firstInteger) && (vector2(second) || second.kind == TypeKind::Float || secondInteger))
        {
            const std::size_t lastCount = vector2(second) || (secondInteger && second.widthOrCount == 64) ? 2U : 1U;
            if (fields.size() != 2U + lastCount)
            {
                return false;
            }
            const auto floating = [&](std::size_t index)
            {
                return fields[index].type.kind == CppTypeKind::Floating &&
                       fields[index].type.canonicalSpelling == "float";
            };
            for (std::size_t i = 0; i < fields.size(); ++i)
            {
                const auto& field = fields[i];
                const bool integer =
                    (field.type.kind == CppTypeKind::SignedInteger && field.type.canonicalSpelling == "int") ||
                    (field.type.kind == CppTypeKind::UnsignedInteger && field.type.canonicalSpelling == "unsigned int");
                if (field.bitWidth || field.offsetBits != i * 32 || field.type.sizeBits != 32 ||
                    field.type.alignmentBits != 32 || field.type.isVolatile || field.type.isRestrict ||
                    (!integer && !floating(i)))
                {
                    return false;
                }
            }
            const bool firstAllFloat = floating(0) && floating(1);
            const bool lastAllFloat = floating(2) && (lastCount == 1 || floating(3));
            return (vector2(first) == firstAllFloat) &&
                   ((vector2(second) || second.kind == TypeKind::Float) == lastAllFloat);
        }
        if (vector2(first) && (second.kind == TypeKind::Float || vector2(second)))
        {
            count = vector2(second) ? 4U : 3U;
        }
        else if (first.kind == TypeKind::Double && second.kind == TypeKind::Double)
        {
            bits = 64U, count = 2U;
        }
        else
        {
            return false;
        }
    }
    else if (!vector2(physical) && physical.kind != TypeKind::Float && physical.kind != TypeKind::Double)
    {
        return false;
    }
    if (fields.size() != count)
    {
        return false;
    }
    for (std::size_t i = 0; i < fields.size(); ++i)
    {
        const auto& field = fields[i];
        if (field.bitWidth || field.offsetBits != i * bits || field.type.kind != CppTypeKind::Floating ||
            field.type.canonicalSpelling != (bits == 32 ? "float" : "double") || field.type.sizeBits != bits ||
            field.type.alignmentBits != bits || field.type.isVolatile || field.type.isRestrict)
        {
            return false;
        }
    }
    return true;
}

// Physical and declared identity only; callers must also establish provenance,
// observed layout and C++ trivial-value eligibility.
inline bool isSysVScalarRecordPointee(const Type& type, std::uint64_t sizeBits, std::uint64_t alignmentBits) noexcept
{
    if ((alignmentBits != 32 && alignmentBits != 64) || sizeBits <= 128 || sizeBits % alignmentBits ||
        type.kind != TypeKind::Structure || type.packed || type.widthOrCount ||
        type.elements.size() != sizeBits / alignmentBits)
    {
        return false;
    }
    for (const auto& field : type.elements)
    {
        const bool integer = field.kind == TypeKind::Integer && field.widthOrCount == alignmentBits;
        const bool floating = ((alignmentBits == 32 && field.kind == TypeKind::Float) ||
                               (alignmentBits == 64 && field.kind == TypeKind::Double)) &&
                              field.widthOrCount == 0;
        if ((!integer && !floating) || field.packed || !field.elements.empty())
        {
            return false;
        }
    }
    return true;
}

inline bool isSysVScalarIndirectRecordArgument(const Plan& plan, std::size_t index, std::uint64_t sizeBits,
                                               std::uint64_t alignmentBits) noexcept
{
    if (index >= plan.logicalParameters.size())
    {
        return false;
    }
    const auto& logical = plan.logicalParameters[index];
    if (logical.passing != Passing::Indirect || logical.offset != 0 || !logical.byValue || logical.physicalCount != 1 ||
        logical.alignment != 8 || logical.firstPhysical >= plan.physicalParameters.size())
    {
        return false;
    }
    const auto& physical = plan.physicalParameters[logical.firstPhysical];
    return physical.byValue && physical.alignment == 8 && physical.pointee &&
           isSysVScalarRecordPointee(*physical.pointee, sizeBits, alignmentBits);
}

// Reconstruct natural scalar field offsets from the Clang LLVM pointee and,
// when available, reconcile each observed C++ field with that layout.
inline bool sysVNaturalScalarRecordLayout(const Type& type, std::uint64_t& sizeBits, std::uint64_t& alignmentBits,
                                          std::span<const CppRecordField> fields = {}, bool allowCppEnum = false,
                                          bool allowCppRecord = false, bool allowSmall = false,
                                          bool allowNestedPhysical = true) noexcept
{
    if (type.kind != TypeKind::Structure || type.packed || type.widthOrCount || type.elements.empty() ||
        type.elements.size() > 1024 || (!fields.empty() && fields.size() != type.elements.size()))
    {
        return false;
    }
    std::uint64_t offset = 0, maximumAlignment = 0;
    for (std::size_t i = 0; i < type.elements.size(); ++i)
    {
        const auto& physical = type.elements[i];
        if (physical.kind == TypeKind::Structure)
        {
            if (!allowNestedPhysical)
            {
                return false;
            }
            std::uint64_t nestedSize = 0, nestedAlignment = 0;
            if (!sysVNaturalScalarRecordLayout(physical, nestedSize, nestedAlignment, {}, false, false, true, false))
            {
                return false;
            }
            offset = (offset + nestedAlignment - 1) / nestedAlignment * nestedAlignment;
            maximumAlignment = std::max(maximumAlignment, nestedAlignment);
            if (!fields.empty())
            {
                const auto& field = fields[i];
                const auto& observed = field.type;
                if (!allowCppRecord || field.bitWidth || field.offsetBits != offset ||
                    observed.kind != CppTypeKind::Record || observed.isConst || observed.isVolatile ||
                    observed.isRestrict || observed.sizeBits != nestedSize ||
                    observed.alignmentBits != nestedAlignment || !observed.recordIdentity ||
                    observed.recordIdentity->anonymousContext || observed.recordIdentity->specializationContext ||
                    !observed.recordIdentity->clangUsr || observed.recordIdentity->clangUsr->empty())
                {
                    return false;
                }
            }
            offset += nestedSize;
            continue;
        }
        const bool array = physical.kind == TypeKind::Array;
        if (physical.packed ||
            (array ? (physical.elements.size() != 1 || physical.widthOrCount == 0 || physical.widthOrCount > (1U << 24))
                   : !physical.elements.empty()))
        {
            return false;
        }
        const auto& atom = array ? physical.elements[0] : physical;
        if (atom.packed || !atom.elements.empty() || (array && atom.kind == TypeKind::Pointer))
        {
            return false;
        }
        const auto bits = atom.kind == TypeKind::Pointer && atom.widthOrCount == 0  ? 64U
                          : atom.kind == TypeKind::Float && atom.widthOrCount == 0  ? 32U
                          : atom.kind == TypeKind::Double && atom.widthOrCount == 0 ? 64U
                          : atom.kind == TypeKind::Integer                          ? atom.widthOrCount
                                                                                    : 0U;
        if (bits != 8 && bits != 16 && bits != 32 && bits != 64)
        {
            return false;
        }
        const auto fieldSize = bits * (array ? physical.widthOrCount : 1U);
        offset = (offset + bits - 1) / bits * bits;
        maximumAlignment = std::max(maximumAlignment, static_cast<std::uint64_t>(bits));
        if (!fields.empty())
        {
            const auto& field = fields[i];
            if (field.bitWidth || field.offsetBits != offset || field.type.sizeBits != fieldSize ||
                field.type.alignmentBits != bits || field.type.isVolatile || field.type.isRestrict ||
                (array &&
                 (field.type.kind != CppTypeKind::Array || field.type.isIncompleteArray || field.type.isConst ||
                  field.type.arrayCount != physical.widthOrCount || !field.type.element)))
            {
                return false;
            }
            const auto& observed = array ? *field.type.element : field.type;
            const bool integer = atom.kind == TypeKind::Integer && (observed.kind == CppTypeKind::SignedInteger ||
                                                                    observed.kind == CppTypeKind::UnsignedInteger);
            const bool real = observed.kind == CppTypeKind::Floating &&
                              ((atom.kind == TypeKind::Float && observed.canonicalSpelling == "float") ||
                               (atom.kind == TypeKind::Double && observed.canonicalSpelling == "double"));
            const bool pointer = atom.kind == TypeKind::Pointer && isSysVCppScalarPointer(observed, true);
            const bool boolean = atom.kind == TypeKind::Integer && bits == 8 && observed.kind == CppTypeKind::Boolean &&
                                 (observed.canonicalSpelling == "bool" || observed.canonicalSpelling == "_Bool");
            const bool enumeration = allowCppEnum && !array && atom.kind == TypeKind::Integer &&
                                     observed.kind == CppTypeKind::Enumeration && observed.enumIdentity &&
                                     !observed.enumIdentity->anonymousContext && !observed.enumIdentity->name.empty() &&
                                     !observed.enumIdentity->qualifiedName.empty() && observed.enumIdentity->clangUsr &&
                                     !observed.enumIdentity->clangUsr->empty() && observed.enumUnderlying &&
                                     ((bits == 32 && observed.enumUnderlying->kind == CppTypeKind::SignedInteger &&
                                       observed.enumUnderlying->canonicalSpelling == "int") ||
                                      (bits == 32 && observed.enumUnderlying->kind == CppTypeKind::UnsignedInteger &&
                                       observed.enumUnderlying->canonicalSpelling == "unsigned int") ||
                                      (bits == 16 && observed.enumUnderlying->kind == CppTypeKind::SignedInteger &&
                                       observed.enumUnderlying->canonicalSpelling == "short") ||
                                      (bits == 16 && observed.enumUnderlying->kind == CppTypeKind::UnsignedInteger &&
                                       observed.enumUnderlying->canonicalSpelling == "unsigned short") ||
                                      (bits == 64 && observed.enumUnderlying->kind == CppTypeKind::SignedInteger &&
                                       observed.enumUnderlying->canonicalSpelling == "long long") ||
                                      (bits == 64 && observed.enumUnderlying->kind == CppTypeKind::UnsignedInteger &&
                                       observed.enumUnderlying->canonicalSpelling == "unsigned long long") ||
                                      (bits == 8 && observed.enumUnderlying->kind == CppTypeKind::SignedInteger &&
                                       (observed.enumUnderlying->canonicalSpelling == "signed char" ||
                                        observed.enumUnderlying->canonicalSpelling == "char")) ||
                                      (bits == 8 && observed.enumUnderlying->kind == CppTypeKind::UnsignedInteger &&
                                       observed.enumUnderlying->canonicalSpelling == "unsigned char") ||
                                      (bits == 16 && observed.enumUnderlying->kind == CppTypeKind::UnsignedInteger &&
                                       observed.enumUnderlying->canonicalSpelling == "wchar_t") ||
                                      (bits == 32 && observed.enumUnderlying->kind == CppTypeKind::SignedInteger &&
                                       observed.enumUnderlying->canonicalSpelling == "long") ||
                                      (bits == 32 && observed.enumUnderlying->kind == CppTypeKind::UnsignedInteger &&
                                       observed.enumUnderlying->canonicalSpelling == "unsigned long") ||
                                      (bits == 8 && observed.enumUnderlying->kind == CppTypeKind::UnsignedInteger &&
                                       observed.enumUnderlying->canonicalSpelling == "char8_t") ||
                                      (bits == 16 && observed.enumUnderlying->kind == CppTypeKind::UnsignedInteger &&
                                       observed.enumUnderlying->canonicalSpelling == "char16_t") ||
                                      (bits == 32 && observed.enumUnderlying->kind == CppTypeKind::UnsignedInteger &&
                                       observed.enumUnderlying->canonicalSpelling == "char32_t")) &&
                                     observed.enumUnderlying->sizeBits == bits &&
                                     observed.enumUnderlying->alignmentBits == bits;
            if (observed.sizeBits != bits || observed.alignmentBits != bits || observed.isVolatile ||
                observed.isRestrict || (array && observed.isConst) ||
                (!integer && !real && !pointer && !boolean && !enumeration))
            {
                return false;
            }
        }
        offset += fieldSize;
    }
    sizeBits = (offset + maximumAlignment - 1) / maximumAlignment * maximumAlignment;
    alignmentBits = maximumAlignment;
    return sizeBits > 128 || (allowSmall && sizeBits != 0);
}

inline bool isSysVCppNaturalIndirectRecordArgument(const Plan& plan, std::size_t index, std::uint64_t sizeBits,
                                                   std::uint64_t alignmentBits) noexcept
{
    if (index >= plan.logicalParameters.size())
    {
        return false;
    }
    const auto& logical = plan.logicalParameters[index];
    if (logical.passing != Passing::Indirect || logical.offset != 0 || !logical.byValue || logical.physicalCount != 1 ||
        logical.alignment != 8 || logical.firstPhysical >= plan.physicalParameters.size())
    {
        return false;
    }
    const auto& physical = plan.physicalParameters[logical.firstPhysical];
    if (physical.type.kind != TypeKind::Pointer || physical.type.widthOrCount || physical.type.packed ||
        !physical.type.elements.empty() || !physical.byValue || physical.alignment != 8 || !physical.pointee ||
        physical.structureReturn || physical.signExtend || physical.zeroExtend || physical.inRegister ||
        physical.noAlias)
    {
        return false;
    }
    std::uint64_t observedSize = 0, observedAlignment = 0;
    return sysVNaturalScalarRecordLayout(*physical.pointee, observedSize, observedAlignment) &&
           observedSize == sizeBits && observedAlignment == alignmentBits;
}

inline bool isSysVCppDirectIntegerRecordArgument(const Plan& plan, std::size_t index, std::uint64_t sizeBits,
                                                 std::uint64_t alignmentBits) noexcept
{
    if (index >= plan.logicalParameters.size() || alignmentBits != 32 ||
        (sizeBits != 32 && sizeBits != 64 && sizeBits != 96 && sizeBits != 128))
    {
        return false;
    }
    const auto& logical = plan.logicalParameters[index];
    if (logical.passing != Passing::Direct || logical.offset != 0 || logical.byValue || !logical.coercion ||
        logical.firstPhysical >= plan.physicalParameters.size())
    {
        return false;
    }
    const auto integer = [](const Type& type, std::uint64_t bits)
    {
        return type.kind == TypeKind::Integer && type.widthOrCount == bits;
    };
    if (sizeBits <= 64)
    {
        return logical.physicalCount == 1 && integer(*logical.coercion, sizeBits) &&
               integer(plan.physicalParameters[logical.firstPhysical].type, sizeBits);
    }
    if (logical.physicalCount != 2 || !logical.coercion || logical.coercion->kind != TypeKind::Structure ||
        logical.coercion->elements.size() != 2 || logical.firstPhysical + 1 >= plan.physicalParameters.size())
    {
        return false;
    }
    return integer(logical.coercion->elements[0], 64) && integer(logical.coercion->elements[1], sizeBits - 64) &&
           integer(plan.physicalParameters[logical.firstPhysical].type, 64) &&
           integer(plan.physicalParameters[logical.firstPhysical + 1].type, sizeBits - 64);
}

inline bool isSysVCppDirectFloatingRecordArgument(const Plan& plan, std::size_t index, std::uint64_t sizeBits,
                                                  std::uint64_t alignmentBits) noexcept
{
    if (index >= plan.logicalParameters.size())
    {
        return false;
    }
    const auto& logical = plan.logicalParameters[index];
    if (logical.passing != Passing::Direct || logical.offset != 0 || logical.byValue || !logical.coercion ||
        logical.firstPhysical >= plan.physicalParameters.size())
    {
        return false;
    }
    const auto& physical = plan.physicalParameters[logical.firstPhysical].type;
    if (logical.physicalCount == 2)
    {
        if (logical.firstPhysical + 1 >= plan.physicalParameters.size() ||
            !isSysVDirectPairLayout(*logical.coercion, sizeBits, alignmentBits) ||
            logical.coercion->elements.size() != 2)
        {
            return false;
        }
        const auto& second = plan.physicalParameters[logical.firstPhysical + 1].type;
        const auto& a = logical.coercion->elements[0];
        const auto& b = logical.coercion->elements[1];
        const bool vectors =
            a.kind == TypeKind::Vector && (b.kind == TypeKind::Float || b.kind == TypeKind::Vector) &&
            alignmentBits == 32 &&
            ((sizeBits == 96 && b.kind == TypeKind::Float) || (sizeBits == 128 && b.kind == TypeKind::Vector));
        const bool doubles =
            a.kind == TypeKind::Double && b.kind == TypeKind::Double && sizeBits == 128 && alignmentBits == 64;
        const bool mixed = sizeBits == 128 && alignmentBits == 64 &&
                           ((a.kind == TypeKind::Double && b.kind == TypeKind::Integer && b.widthOrCount == 32) ||
                            (a.kind == TypeKind::Integer && a.widthOrCount == 32 && b.kind == TypeKind::Double));
        const bool mixed32 =
            alignmentBits == 32 &&
            (a.kind == TypeKind::Vector || (a.kind == TypeKind::Integer && a.widthOrCount == 64)) &&
            ((sizeBits == 96 && (b.kind == TypeKind::Float || (b.kind == TypeKind::Integer && b.widthOrCount == 32))) ||
             (sizeBits == 128 &&
              (b.kind == TypeKind::Vector || (b.kind == TypeKind::Integer && b.widthOrCount == 64)))) &&
            (a.kind == TypeKind::Vector || b.kind == TypeKind::Vector || b.kind == TypeKind::Float);
        return (vectors || doubles || mixed || mixed32) && physical.kind == a.kind &&
               physical.widthOrCount == a.widthOrCount && second.kind == b.kind &&
               second.widthOrCount == b.widthOrCount;
    }
    if (logical.physicalCount != 1)
    {
        return false;
    }
    return (physical.kind == TypeKind::Float || physical.kind == TypeKind::Double ||
            physical.kind == TypeKind::Vector) &&
           isSysVDirectSingleRecordLayout(physical, sizeBits, alignmentBits) &&
           isSysVDirectSingleRecordLayout(*logical.coercion, sizeBits, alignmentBits) &&
           physical.kind == logical.coercion->kind && physical.widthOrCount == logical.coercion->widthOrCount;
}

inline bool isSysVScalarIndirectRecordRoundTrip(const Plan& plan, std::uint64_t sizeBits,
                                                std::uint64_t alignmentBits) noexcept
{
    const bool unary = isSysVIndirectRecordRoundTrip(plan, "__nsc_pointer_abi_probe");
    if ((alignmentBits != 32 && alignmentBits != 64) || sizeBits <= 128 || sizeBits % alignmentBits != 0 ||
        plan.logicalReturn.alignment != alignmentBits / 8 ||
        (!unary && !isSysVIndirectRecordWithArguments(plan, "__nsc_pointer_abi_probe")) ||
        plan.logicalParameters.empty())
    {
        return false;
    }
    if (!isSysVScalarRecordPointee(*plan.physicalParameters[0].pointee, sizeBits, alignmentBits))
    {
        return false;
    }
    std::size_t recordCount = 0;
    for (std::size_t i = 0; i < plan.logicalParameters.size(); ++i)
    {
        const auto& logical = plan.logicalParameters[i];
        if (logical.passing == Passing::Indirect)
        {
            if (logical.offset != 0 || logical.firstPhysical >= plan.physicalParameters.size() ||
                !plan.physicalParameters[logical.firstPhysical].pointee)
            {
                return false;
            }
            const auto& pointee = *plan.physicalParameters[logical.firstPhysical].pointee;
            if (pointee.elements.empty())
            {
                return false;
            }
            const auto& first = pointee.elements[0];
            const auto fieldBits = first.kind == TypeKind::Float    ? 32U
                                   : first.kind == TypeKind::Double ? 64U
                                                                    : first.widthOrCount;
            if ((fieldBits != 32 && fieldBits != 64) || pointee.elements.size() > UINT64_MAX / fieldBits ||
                !isSysVScalarIndirectRecordArgument(plan, i, pointee.elements.size() * fieldBits, fieldBits))
            {
                return false;
            }
            ++recordCount;
            continue;
        }
        if ((logical.passing != Passing::Direct && logical.passing != Passing::Extend) || logical.physicalCount != 1 ||
            logical.firstPhysical >= plan.physicalParameters.size())
        {
            return false;
        }
        const auto& physical = plan.physicalParameters[logical.firstPhysical].type;
        if (logical.passing == Passing::Extend)
        {
            if (physical.kind != TypeKind::Integer ||
                (physical.widthOrCount != 1 && physical.widthOrCount != 8 && physical.widthOrCount != 16))
            {
                return false;
            }
            continue;
        }
        if (!((physical.kind == TypeKind::Integer && (physical.widthOrCount == 32 || physical.widthOrCount == 64)) ||
              ((physical.kind == TypeKind::Float || physical.kind == TypeKind::Double ||
                physical.kind == TypeKind::Pointer) &&
               physical.widthOrCount == 0)))
        {
            return false;
        }
    }
    return recordCount != 0;
}

inline bool isSysVCppScalarPointer(const CppType& type, bool allowConstPointee) noexcept
{
    if (type.kind != CppTypeKind::Pointer)
    {
        return false;
    }
    const CppType* element = &type;
    unsigned depth = 0;
    while (element->kind == CppTypeKind::Pointer)
    {
        if (++depth > 16 || element->isConst || element->isVolatile || element->isRestrict || !element->element)
        {
            return false;
        }
        element = element->element.get();
    }
    if ((element->isConst && (!allowConstPointee || depth != 1 || element->kind != CppTypeKind::SignedInteger ||
                              element->unqualifiedCanonicalSpelling != "int")) ||
        element->isVolatile || element->isRestrict ||
        (element->kind != CppTypeKind::SignedInteger && element->kind != CppTypeKind::UnsignedInteger &&
         element->kind != CppTypeKind::Boolean && element->kind != CppTypeKind::Floating &&
         element->kind != CppTypeKind::Void))
    {
        return false;
    }
    Type physical;
    physical.kind = TypeKind::Pointer;
    return regCallFloatRecordScalarMatches(physical, type);
}

// EN: T09-003. Clang passes an enum by value as its underlying integer. A named enum with a Clang identity
//     whose underlying integer has its size and alignment is checked as that integer; the caller still
//     reconciles the enum identity with the imported type.
// ES: T09-003. Clang pasa un enum por valor como su entero subyacente. Un enum con nombre e identidad de Clang
//     cuyo entero subyacente tiene su tamano y alineacion se comprueba como ese entero; quien llama sigue
//     conciliando la identidad del enum con el tipo importado.
inline const CppType& sysVCppEnumAsInteger(const CppType& type) noexcept
{
    if (type.kind != CppTypeKind::Enumeration || type.isConst || type.isVolatile || type.isRestrict ||
        !type.enumIdentity || !type.enumIdentity->clangUsr || type.enumIdentity->clangUsr->empty() ||
        type.enumIdentity->name.empty() || type.enumIdentity->anonymousContext || !type.enumUnderlying)
    {
        return type;
    }
    const auto& underlying = *type.enumUnderlying;
    if ((underlying.kind != CppTypeKind::SignedInteger && underlying.kind != CppTypeKind::UnsignedInteger) ||
        underlying.isConst || underlying.isVolatile || underlying.isRestrict || !type.sizeBits ||
        type.sizeBits != underlying.sizeBits || type.alignmentBits != underlying.alignmentBits)
    {
        return type;
    }
    return underlying;
}

inline bool isSysVCppRecordScalarArgument(const Plan& plan, std::size_t index, const CppType& source) noexcept
{
    const CppType& type = sysVCppEnumAsInteger(source);
    if (index >= plan.logicalParameters.size() || type.isConst || type.isVolatile || type.isRestrict)
    {
        return false;
    }
    const auto& logical = plan.logicalParameters[index];
    if ((logical.passing != Passing::Direct && logical.passing != Passing::Extend) || logical.physicalCount != 1 ||
        logical.firstPhysical >= plan.physicalParameters.size())
    {
        return false;
    }
    const auto& parameter = plan.physicalParameters[logical.firstPhysical];
    const auto& physical = parameter.type;
    const bool signedNarrow =
        type.kind == CppTypeKind::SignedInteger && ((type.canonicalSpelling == "signed char" && type.sizeBits == 8 &&
                                                     type.alignmentBits == 8 && physical.widthOrCount == 8) ||
                                                    (type.canonicalSpelling == "short" && type.sizeBits == 16 &&
                                                     type.alignmentBits == 16 && physical.widthOrCount == 16));
    const bool unsignedNarrow = type.kind == CppTypeKind::UnsignedInteger &&
                                ((type.canonicalSpelling == "unsigned char" && type.sizeBits == 8 &&
                                  type.alignmentBits == 8 && physical.widthOrCount == 8) ||
                                 (type.canonicalSpelling == "unsigned short" && type.sizeBits == 16 &&
                                  type.alignmentBits == 16 && physical.widthOrCount == 16));
    const bool boolean = type.kind == CppTypeKind::Boolean &&
                         (type.canonicalSpelling == "bool" || type.canonicalSpelling == "_Bool") &&
                         type.sizeBits == 8 && type.alignmentBits == 8 && physical.widthOrCount == 1;
    if (logical.passing == Passing::Extend)
    {
        return physical.kind == TypeKind::Integer &&
               ((signedNarrow && logical.signExtend && !logical.zeroExtend && parameter.signExtend &&
                 !parameter.zeroExtend) ||
                ((unsignedNarrow || boolean) && logical.zeroExtend && !logical.signExtend && parameter.zeroExtend &&
                 !parameter.signExtend));
    }
    const bool integer = ((type.kind == CppTypeKind::SignedInteger && type.canonicalSpelling == "int") ||
                          (type.kind == CppTypeKind::UnsignedInteger && type.canonicalSpelling == "unsigned int")) &&
                         type.sizeBits == 32 && type.alignmentBits == 32 && physical.kind == TypeKind::Integer &&
                         physical.widthOrCount == 32;
    const bool integer64 =
        ((type.kind == CppTypeKind::SignedInteger && type.canonicalSpelling == "long long") ||
         (type.kind == CppTypeKind::UnsignedInteger && type.canonicalSpelling == "unsigned long long")) &&
        type.sizeBits == 64 && type.alignmentBits == 64 && physical.kind == TypeKind::Integer &&
        physical.widthOrCount == 64;
    const bool pointer =
        isSysVCppScalarPointer(type) && physical.kind == TypeKind::Pointer && physical.widthOrCount == 0;
    const bool real = type.kind == CppTypeKind::Floating && type.canonicalSpelling == "float" && type.sizeBits == 32 &&
                      type.alignmentBits == 32 && physical.kind == TypeKind::Float && physical.widthOrCount == 0;
    const bool wide = type.kind == CppTypeKind::Floating && type.canonicalSpelling == "double" && type.sizeBits == 64 &&
                      type.alignmentBits == 64 && physical.kind == TypeKind::Double && physical.widthOrCount == 0;
    return integer || integer64 || pointer || real || wide;
}

// Physical and signature-level identity check; callers also reconcile every
// pointed-to declaration with the source session or precompiled catalog.
inline const CppType* sysVCppPointedRecord(const CppType& type) noexcept
{
    if (type.kind != CppTypeKind::Pointer)
    {
        return nullptr;
    }
    const CppType* leaf = &type;
    unsigned depth = 0;
    while (leaf->kind == CppTypeKind::Pointer)
    {
        if (++depth > 16 || !leaf->element)
        {
            return nullptr;
        }
        leaf = leaf->element.get();
    }
    return leaf->kind == CppTypeKind::Record ? leaf : nullptr;
}

inline bool isSysVCppKnownRecordPointer(const CppType& type, const CppFunctionType& signature) noexcept
{
    const auto* pointed = sysVCppPointedRecord(type);
    if (!pointed || !pointed->recordIdentity || !pointed->recordIdentity->clangUsr ||
        pointed->recordIdentity->clangUsr->empty())
    {
        return false;
    }
    for (const CppType* level = &type;; level = level->element.get())
    {
        if (level->isConst || level->isVolatile || level->isRestrict)
        {
            return false;
        }
        if (level->kind != CppTypeKind::Pointer)
        {
            break;
        }
    }
    Type physical;
    physical.kind = TypeKind::Pointer;
    if (!regCallFloatRecordScalarMatches(physical, type))
    {
        return false;
    }
    const auto sameRecord = [&](const CppType& candidate)
    {
        return candidate.kind == CppTypeKind::Record && candidate.recordIdentity &&
               candidate.recordIdentity->clangUsr &&
               candidate.recordIdentity->clangUsr == pointed->recordIdentity->clangUsr &&
               candidate.canonicalSpelling == pointed->canonicalSpelling && candidate.sizeBits &&
               candidate.alignmentBits && candidate.sizeBits == pointed->sizeBits &&
               candidate.alignmentBits == pointed->alignmentBits;
    };
    const auto consistent = [&](const CppType& candidate)
    {
        if (candidate.kind != CppTypeKind::Record || !candidate.recordIdentity || !candidate.recordIdentity->clangUsr)
        {
            return true;
        }
        if (candidate.canonicalSpelling != pointed->canonicalSpelling &&
            candidate.recordIdentity->clangUsr != pointed->recordIdentity->clangUsr)
        {
            return true;
        }
        return sameRecord(candidate);
    };
    return consistent(signature.returnType) &&
           std::all_of(signature.parameterTypes.begin(), signature.parameterTypes.end(), consistent);
}

inline bool isSysVCppPointerToKnownRecord(const Plan& plan, std::size_t index, const CppType& type,
                                          const CppFunctionType& signature) noexcept
{
    if (index >= plan.logicalParameters.size() || !isSysVCppKnownRecordPointer(type, signature))
    {
        return false;
    }
    const auto& logical = plan.logicalParameters[index];
    return logical.passing == Passing::Direct && logical.physicalCount == 1 &&
           logical.firstPhysical < plan.physicalParameters.size() &&
           regCallFloatRecordScalarMatches(plan.physicalParameters[logical.firstPhysical].type, type);
}

inline bool isSysVCppRecordPointerScalarReturn(const Plan& plan, const CppFunctionType& signature) noexcept
{
    const auto& result = sysVCppEnumAsInteger(signature.returnType);
    if (!signature.hasPrototype || signature.variadic || signature.callingConvention != "sysv_abi" || result.isConst ||
        result.isVolatile || result.isRestrict ||
        !isSysVScalarReturnWithRecordArguments(plan, "__nsc_pointer_abi_probe") ||
        plan.logicalParameters.size() != signature.parameterTypes.size())
    {
        return false;
    }
    const auto& physicalReturn = plan.physicalReturn;
    const bool noResult = result.kind == CppTypeKind::Void && result.canonicalSpelling == "void" &&
                          plan.logicalReturn.passing == Passing::Ignore && physicalReturn.kind == TypeKind::Void &&
                          physicalReturn.widthOrCount == 0;
    const bool pointerResult = (isSysVCppScalarPointer(result) || isSysVCppKnownRecordPointer(result, signature)) &&
                               plan.logicalReturn.passing == Passing::Direct &&
                               physicalReturn.kind == TypeKind::Pointer && physicalReturn.widthOrCount == 0;
    const bool integer32 =
        ((result.kind == CppTypeKind::SignedInteger && result.canonicalSpelling == "int") ||
         (result.kind == CppTypeKind::UnsignedInteger && result.canonicalSpelling == "unsigned int")) &&
        result.sizeBits == 32 && result.alignmentBits == 32 && physicalReturn.kind == TypeKind::Integer &&
        physicalReturn.widthOrCount == 32;
    const bool integer64 =
        ((result.kind == CppTypeKind::SignedInteger && result.canonicalSpelling == "long long") ||
         (result.kind == CppTypeKind::UnsignedInteger && result.canonicalSpelling == "unsigned long long")) &&
        result.sizeBits == 64 && result.alignmentBits == 64 && physicalReturn.kind == TypeKind::Integer &&
        physicalReturn.widthOrCount == 64;
    const bool real = result.kind == CppTypeKind::Floating && result.canonicalSpelling == "float" &&
                      result.sizeBits == 32 && result.alignmentBits == 32 && physicalReturn.kind == TypeKind::Float &&
                      physicalReturn.widthOrCount == 0;
    const bool wide = result.kind == CppTypeKind::Floating && result.canonicalSpelling == "double" &&
                      result.sizeBits == 64 && result.alignmentBits == 64 && physicalReturn.kind == TypeKind::Double &&
                      physicalReturn.widthOrCount == 0;
    const bool signedNarrow = result.kind == CppTypeKind::SignedInteger &&
                              ((result.canonicalSpelling == "signed char" && result.sizeBits == 8 &&
                                result.alignmentBits == 8 && physicalReturn.widthOrCount == 8) ||
                               (result.canonicalSpelling == "short" && result.sizeBits == 16 &&
                                result.alignmentBits == 16 && physicalReturn.widthOrCount == 16));
    const bool unsignedNarrow = result.kind == CppTypeKind::UnsignedInteger &&
                                ((result.canonicalSpelling == "unsigned char" && result.sizeBits == 8 &&
                                  result.alignmentBits == 8 && physicalReturn.widthOrCount == 8) ||
                                 (result.canonicalSpelling == "unsigned short" && result.sizeBits == 16 &&
                                  result.alignmentBits == 16 && physicalReturn.widthOrCount == 16));
    const bool boolean = result.kind == CppTypeKind::Boolean &&
                         (result.canonicalSpelling == "bool" || result.canonicalSpelling == "_Bool") &&
                         result.sizeBits == 8 && result.alignmentBits == 8 && physicalReturn.widthOrCount == 1;
    const bool extended = physicalReturn.kind == TypeKind::Integer && plan.logicalReturn.passing == Passing::Extend &&
                          ((signedNarrow && plan.returnSignExtend && !plan.returnZeroExtend) ||
                           ((unsignedNarrow || boolean) && plan.returnZeroExtend && !plan.returnSignExtend));
    if (!integer32 && !integer64 && !real && !wide && !extended && !noResult && !pointerResult)
    {
        return false;
    }
    std::size_t records = 0;
    for (std::size_t i = 0; i < signature.parameterTypes.size(); ++i)
    {
        const auto& type = signature.parameterTypes[i];
        if (type.kind == CppTypeKind::Record)
        {
            if (type.isConst || type.isVolatile || type.isRestrict || !type.recordIdentity ||
                !type.recordIdentity->clangUsr || type.recordIdentity->clangUsr->empty() ||
                type.canonicalSpelling.empty() || !type.sizeBits || !type.alignmentBits ||
                !(isSysVScalarIndirectRecordArgument(plan, i, *type.sizeBits, *type.alignmentBits) ||
                  isSysVCppDirectIntegerRecordArgument(plan, i, *type.sizeBits, *type.alignmentBits) ||
                  isSysVCppDirectFloatingRecordArgument(plan, i, *type.sizeBits, *type.alignmentBits)))
            {
                return false;
            }
            ++records;
            continue;
        }
        if (!isSysVCppRecordScalarArgument(plan, i, type) && !isSysVCppPointerToKnownRecord(plan, i, type, signature))
        {
            return false;
        }
    }
    return records != 0;
}

inline bool isSysVCppSpilledFloatFloatInt(const Plan& plan, std::size_t index, std::uint64_t sizeBits,
                                          std::uint64_t alignmentBits) noexcept
{
    if (sizeBits != 96 || alignmentBits != 32 || index >= plan.logicalParameters.size())
    {
        return false;
    }
    const auto& logical = plan.logicalParameters[index];
    if (logical.passing != Passing::Indirect || logical.offset != 0 || !logical.byValue || logical.physicalCount != 1 ||
        logical.alignment != 8 || logical.firstPhysical >= plan.physicalParameters.size())
    {
        return false;
    }
    const auto& physical = plan.physicalParameters[logical.firstPhysical];
    if (physical.type.kind != TypeKind::Pointer || physical.type.widthOrCount != 0 || physical.type.packed ||
        !physical.type.elements.empty() || !physical.byValue || physical.alignment != 8 || physical.structureReturn ||
        physical.signExtend || physical.zeroExtend || physical.inRegister || physical.noAlias || !physical.pointee ||
        physical.pointee->kind != TypeKind::Structure || physical.pointee->widthOrCount != 0 ||
        physical.pointee->packed || physical.pointee->elements.size() != 3)
    {
        return false;
    }
    const auto& fields = physical.pointee->elements;
    for (const auto& field : fields)
    {
        if (field.packed || !field.elements.empty())
        {
            return false;
        }
    }
    return fields[0].kind == TypeKind::Float && fields[0].widthOrCount == 0 && fields[1].kind == TypeKind::Float &&
           fields[1].widthOrCount == 0 && fields[2].kind == TypeKind::Integer && fields[2].widthOrCount == 32;
}

inline bool isSysVCppFloatingPairRoundTrip(const Plan& plan, std::uint64_t sizeBits,
                                           std::uint64_t alignmentBits) noexcept
{
    const auto same = [](const auto& self, const Type& left, const Type& right) -> bool
    {
        if (left.kind != right.kind || left.widthOrCount != right.widthOrCount || left.packed != right.packed ||
            left.elements.size() != right.elements.size())
        {
            return false;
        }
        for (std::size_t i = 0; i < left.elements.size(); ++i)
        {
            if (!self(self, left.elements[i], right.elements[i]))
            {
                return false;
            }
        }
        return true;
    };
    if (plan.symbol != "__nsc_pointer_abi_probe" || plan.callingConvention != 78 || plan.variadic ||
        !plan.targetTriple.starts_with("x86_64-pc-windows-msvc") || !plan.dataLayout.starts_with("e-") ||
        plan.returnSignExtend || plan.returnZeroExtend ||
        !isSysVDirectPairLayout(plan.physicalReturn, sizeBits, alignmentBits) ||
        (plan.physicalReturn.elements[0].kind == TypeKind::Integer &&
         plan.physicalReturn.elements[1].kind == TypeKind::Integer) ||
        plan.logicalReturn.passing != Passing::Direct || plan.logicalReturn.offset != 0 ||
        !plan.logicalReturn.coercion || !same(same, *plan.logicalReturn.coercion, plan.physicalReturn))
    {
        return false;
    }
    std::size_t next = 0;
    for (std::size_t i = 0; i < plan.logicalParameters.size(); ++i)
    {
        const auto& logical = plan.logicalParameters[i];
        if (logical.offset != 0 || logical.firstPhysical != next || logical.physicalCount == 0 ||
            next > plan.physicalParameters.size() || logical.physicalCount > plan.physicalParameters.size() - next)
        {
            return false;
        }
        if (logical.physicalCount == 2)
        {
            if (logical.passing != Passing::Direct || logical.byValue || !logical.coercion ||
                !isSysVDirectPairShape(*logical.coercion) ||
                !same(same, plan.physicalParameters[next].type, logical.coercion->elements[0]) ||
                !same(same, plan.physicalParameters[next + 1].type, logical.coercion->elements[1]))
            {
                return false;
            }
        }
        else if (isSysVCppSpilledFloatFloatInt(plan, i, sizeBits, alignmentBits))
        {
            const auto& pieces = plan.physicalReturn.elements;
            if (pieces[0].kind != TypeKind::Vector || pieces[0].widthOrCount != 2 || pieces[0].elements.size() != 1 ||
                pieces[0].elements[0].kind != TypeKind::Float || pieces[1].kind != TypeKind::Integer ||
                pieces[1].widthOrCount != 32)
            {
                return false;
            }
            next += logical.physicalCount;
            continue;
        }
        else if (logical.passing == Passing::Indirect)
        {
            const auto& physical = plan.physicalParameters[next];
            if (!physical.pointee || physical.pointee->elements.empty() || physical.type.kind != TypeKind::Pointer ||
                physical.type.widthOrCount != 0 || physical.type.packed || !physical.type.elements.empty() ||
                physical.structureReturn || physical.signExtend || physical.zeroExtend || physical.inRegister ||
                physical.noAlias)
            {
                return false;
            }
            std::uint64_t observedSize = 0, observedAlignment = 0;
            if (!sysVNaturalScalarRecordLayout(*physical.pointee, observedSize, observedAlignment) ||
                !isSysVCppNaturalIndirectRecordArgument(plan, i, observedSize, observedAlignment))
            {
                return false;
            }
            next += logical.physicalCount;
            continue;
        }
        else if (logical.physicalCount != 1 ||
                 (logical.passing != Passing::Direct && logical.passing != Passing::Extend))
        {
            return false;
        }
        for (std::size_t n = 0; n < logical.physicalCount; ++n)
        {
            const auto& physical = plan.physicalParameters[next + n];
            if (physical.structureReturn || physical.byValue || physical.inRegister || physical.noAlias ||
                (logical.physicalCount == 2 && (physical.signExtend || physical.zeroExtend)))
            {
                return false;
            }
        }
        next += logical.physicalCount;
    }
    return next == plan.physicalParameters.size();
}

inline bool isSysVCppRecordPointerRoundTrip(const Plan& plan, const CppFunctionType& signature) noexcept
{
    const auto& result = signature.returnType;
    if (!signature.hasPrototype || signature.variadic || signature.callingConvention != "sysv_abi" ||
        result.kind != CppTypeKind::Record || result.isConst || result.isVolatile || result.isRestrict ||
        !result.recordIdentity || !result.recordIdentity->clangUsr || result.recordIdentity->clangUsr->empty() ||
        result.canonicalSpelling.empty() || !result.sizeBits || !result.alignmentBits ||
        !((*result.alignmentBits == 32 &&
           (*result.sizeBits == 64 || *result.sizeBits == 96 || *result.sizeBits == 128 ||
            (*result.sizeBits >= 160 && *result.sizeBits % 32 == 0))) ||
          (*result.alignmentBits == 64 && *result.sizeBits >= 128 && *result.sizeBits % 64 == 0)))
    {
        return false;
    }
    if (plan.logicalParameters.size() != signature.parameterTypes.size())
    {
        return false;
    }
    const bool floatingPairReturn = isSysVCppFloatingPairRoundTrip(plan, *result.sizeBits, *result.alignmentBits);
    std::size_t recordCount = 0;
    for (std::size_t i = 0; i < signature.parameterTypes.size(); ++i)
    {
        const auto& type = signature.parameterTypes[i];
        if (type.kind == CppTypeKind::Record)
        {
            if (type.isConst || type.isVolatile || type.isRestrict || !type.recordIdentity ||
                !type.recordIdentity->clangUsr || type.recordIdentity->clangUsr->empty() ||
                type.canonicalSpelling.empty() || !type.sizeBits || !type.alignmentBits ||
                (*type.alignmentBits != 32 && *type.alignmentBits != 64) ||
                ((type.canonicalSpelling == result.canonicalSpelling) !=
                 (type.recordIdentity->clangUsr == result.recordIdentity->clangUsr)) ||
                (type.recordIdentity->clangUsr == result.recordIdentity->clangUsr &&
                 (type.sizeBits != result.sizeBits || type.alignmentBits != result.alignmentBits)) ||
                (*result.sizeBits >= 160 &&
                 !isSysVScalarIndirectRecordArgument(plan, i, *type.sizeBits, *type.alignmentBits)) ||
                (*result.sizeBits < 160 &&
                 (floatingPairReturn
                      ? !(isSysVCppDirectFloatingRecordArgument(plan, i, *type.sizeBits, *type.alignmentBits) ||
                          isSysVCppDirectIntegerRecordArgument(plan, i, *type.sizeBits, *type.alignmentBits) ||
                          isSysVScalarIndirectRecordArgument(plan, i, *type.sizeBits, *type.alignmentBits) ||
                          isSysVCppNaturalIndirectRecordArgument(plan, i, *type.sizeBits, *type.alignmentBits) ||
                          isSysVCppSpilledFloatFloatInt(plan, i, *type.sizeBits, *type.alignmentBits))
                      : (type.sizeBits != result.sizeBits || type.alignmentBits != result.alignmentBits ||
                         type.recordIdentity->clangUsr != result.recordIdentity->clangUsr ||
                         type.canonicalSpelling != result.canonicalSpelling))))
            {
                return false;
            }
            ++recordCount;
            continue;
        }
        if (!isSysVCppRecordScalarArgument(plan, i, type) && !isSysVCppPointerToKnownRecord(plan, i, type, signature))
        {
            return false;
        }
    }
    if (recordCount == 0 && !floatingPairReturn)
    {
        return false;
    }
    return ((signature.parameterTypes.size() == 1 && result.sizeBits == 64 && plan.physicalReturn.widthOrCount == 64 &&
             isSysVSmallRecordRoundTrip(plan, "__nsc_pointer_abi_probe")) ||
            (signature.parameterTypes.size() == 1 && (result.sizeBits == 96 || result.sizeBits == 128) &&
             isSysVTwoIntegerRecordRoundTrip(plan, "__nsc_pointer_abi_probe") &&
             plan.physicalReturn.elements[1].widthOrCount == (result.sizeBits == 96 ? 32 : 64)) ||
            floatingPairReturn || isSysVScalarIndirectRecordRoundTrip(plan, *result.sizeBits, *result.alignmentBits));
}
} // namespace nativesharp::interop::abi_plan
