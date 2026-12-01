#pragma once

#include "nativesharp/Frontend/ProjectOopMirNode.h"
#include "nativesharp/Frontend/ProjectMemberModel.h"
#include "nativesharp/Language/CallableSemantics.h"

#include <cstdint>
#include <numeric>
#include <optional>

namespace nativesharp::llvm_backend
{
inline std::optional<std::uint64_t> fieldOrArrayAddressAlignment(
    const frontend::ProjectOopMirNode* node, unsigned depth = 0) noexcept
{
    if (!node) return std::nullopt;
    if (depth > 128) return 1;
    if (node->kind == frontend::ProjectOopMirNodeKind::FieldAddress ||
        node->kind == frontend::ProjectOopMirNodeKind::FieldLoad)
    {
        if (node->alignment == 0 || node->children.size() != 1 || !node->children.front()) return std::nullopt;
        const auto* receiver = node->children.front().get();
        // A FieldLoad receiver is a loaded value, potentially a pointer; it is not its slot address.
        if (receiver->kind != frontend::ProjectOopMirNodeKind::FieldAddress &&
            receiver->kind != frontend::ProjectOopMirNodeKind::RawElementAddress) return node->alignment;
        const auto parent = fieldOrArrayAddressAlignment(receiver, depth + 1);
        return parent ? std::gcd(node->alignment, std::gcd(*parent, node->immediate)) : 1;
    }
    if (node->kind != frontend::ProjectOopMirNodeKind::RawElementAddress || node->children.size() != 2 ||
        !node->children.front() || node->immediate == 0) return std::nullopt;
    const auto parent = fieldOrArrayAddressAlignment(node->children.front().get(), depth + 1);
    if (parent) return std::optional<std::uint64_t>{std::gcd(*parent, node->immediate)};
    // EN: T08-D15: `p[i]` through a pointer to a C record: the element alignment is guaranteed, as in Clang.
    // ES: T08-D15: `p[i]` mediante un puntero a record C: la alineacion del elemento esta garantizada, como en Clang.
    if (node->cppRecordElementAlignmentGuaranteed && node->alignment != 0)
        return std::optional<std::uint64_t>{node->alignment};
    return std::nullopt;
}

// Pointer-based indexing without a field-address root has no field alignment proof.
inline std::optional<std::uint64_t> fieldArrayElementAlignment(
    const frontend::ProjectOopMirNode* node) noexcept
{
    if (!node || node->kind != frontend::ProjectOopMirNodeKind::RawElementAddress) return std::nullopt;
    return fieldOrArrayAddressAlignment(node);
}

inline std::optional<std::uint64_t> clangVolatileDirectCPointeeAlignment(const frontend::ProjectOopMirNode* node) noexcept
{
    if (!node || !(node->kind == frontend::ProjectOopMirNodeKind::AddressValue ||
                    node->kind == frontend::ProjectOopMirNodeKind::PointerLoad ||
                    node->kind == frontend::ProjectOopMirNodeKind::RawElementAddress) || !node->volatileAccess ||
        !node->cppMicrosoftVolatileSemantics.has_value()) return std::nullopt;
    const auto width = (node->typeKey == "builtin:bool" || node->typeKey == "builtin:sbyte" || node->typeKey == "builtin:byte") ? 1U :
        (node->typeKey == "builtin:short" || node->typeKey == "builtin:ushort") ? 2U :
        (node->typeKey == "builtin:int" || node->typeKey == "builtin:uint" || node->typeKey == "builtin:float") ? 4U :
        (node->typeKey == "builtin:long" || node->typeKey == "builtin:ulong" || node->typeKey == "builtin:double") ? 8U : 0U;
    if (!width || node->cppAtomicAlignmentBytes != std::optional<std::uint64_t>{width}) return std::nullopt;
    return width;
}

// A C _Bool occupies one byte even though the NS expression value is i1.
inline bool cBoolGlobalArrayElement(const frontend::ProjectOopMirNode* node) noexcept
{
    if (!node || node->kind != frontend::ProjectOopMirNodeKind::RawElementAddress ||
        node->typeKey != "builtin:bool") return false;
    unsigned depth = 0;
    while (node && node->kind == frontend::ProjectOopMirNodeKind::RawElementAddress)
    {
        if (++depth > 128 || node->children.size() != 2 || !node->children.front() ||
            node->immediate == 0) return false;
        node = node->children.front().get();
    }
    return node && node->kind == frontend::ProjectOopMirNodeKind::NamespaceStateAddress &&
        node->cppCBoolStorage && node->typeKey.starts_with("builtin:bool[");
}
}
