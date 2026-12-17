#pragma once

#include "nativesharp/Frontend/ParameterPassKind.h"

#include "nativesharp/AST/AstNode.h"
#include "nativesharp/Frontend/ProjectTypeConversion.h"
#include "nativesharp/Sema/ExpressionInfo.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

namespace nativesharp::frontend
{
// Immutable semantic facts for one expression occurrence in one callable. The callable identity
// is part of the key because a generic syntax node can be analyzed under more than one closed
// callable. Downstream models consume this record instead of reconstructing types or ownership.
struct MethodExpressionTypeBinding final
{
    const ast::AstNode* syntax = nullptr;
    std::size_t methodMemberOrdinal = 0;
    std::size_t scopeOrdinal = 0;
    std::string typeKey;
    // NativeSharp T00-F03. This is the canonical value-category view consumed by
    // lowering/tooling. Ownership remains orthogonal: it explains who destroys a value, while
    // this field explains whether the expression denotes storage, a value, or a temporary.
    sema::ValueCategory valueCategory = sema::ValueCategory::Value;
    std::optional<ProjectIntegerConstant> integerConstant;
    bool pointerPointeeReadonly = false;
    bool volatileStorage = false;
    bool cppAtomicStorage = false;
    // NSC-LIMIT-010. Constructor overload resolution consumes the same ownership decision as an
    // ordinary call. Keeping it here distinguishes move(owner) from owner without re-analysis.
    sema::OwnershipKind ownership = sema::OwnershipKind::None;
    bool ownershipTransfer = false;
    bool ownershipFreshOwner = false;
    std::optional<std::size_t> ownershipSourceLocalOrdinal;
    std::optional<std::size_t> ownershipSourceParameterOrdinal;
    // The assignment expression targets storage that owns and must replace its current value.
    bool ownsStorageDestination = false;
    // Item 320. Logical object lifetime and backing-storage lifetime are distinct contracts.
    sema::OwnershipKind objectLifetimeOwnership = sema::OwnershipKind::None;
    sema::OwnershipKind storageOwnership = sema::OwnershipKind::None;
    // ES: Array cuyo inicializador guardó literales de cadena: esos slots no le pertenecen (los
    // literales duran todo el proceso), así que `delete[]` libera sólo el bloque.
    // EN: Array whose initializer stored string literals: it does not own those slots (literals
    // last for the whole process), so `delete[]` releases the block only.
    bool borrowedElementSlots = false;
    // NativeSharp T03-F05. Flow facts belong to this exact expression occurrence.
    bool flowProvenNonNull = false;
    bool flowIntegerExcludesZero = false;
    std::optional<std::int64_t> flowIntegerMinimum;
    std::optional<std::int64_t> flowIntegerMaximum;
    std::optional<std::size_t> flowActiveVariantCase;
    bool flowRuntimeCheckElided = false;
    // Immediate pointee qualification, separate from the pointer storage.
    bool pointerPointeeVolatile = false;
    // T19-002: the pointee is C `_Atomic` storage (see ExpressionResult). / El apuntado es almacenamiento C atomico.
    bool cppPointerPointeeAtomic = false;
    bool cppVolatilePointeeContract = false;
    // EN: T08-D13. Volatile mode of the C origin and the alignment of the C contract (see ExpressionResult).
    // ES: T08-D13. Modo volatile del origen C y alineacion del contrato C (ver ExpressionResult).
    std::optional<bool> cppVolatilePointeeMicrosoft;
    std::size_t cppVolatilePointeeAlignment = 0;
    // Analysis-time alignment fact; consumers must account for reassignment and flow joins.
    std::size_t pointerKnownAlignment = 1;
    // Preserve the origin needed to distinguish imported flexible members from native storage.
    bool cppForeignCallResult = false; // Preserved for HIR conversion.
    bool cppCOrigin = false;           // Source provenance of imported pointer values.
    bool cppFlexibleArrayMember = false;
    bool cppFlexibleArrayDecaySafe = false;
    // C1-02: the expression's intermediate pointer level qualifiers. / Los calificadores de niveles intermedios.
    std::uint8_t pointerLevelQualifiers = 0;
    // X2-04: the keyword an argument was written with (`ref`, `in`, `out`), for constructor selection. / La palabra
    //     clave con que se escribio un argumento, para la seleccion de constructores.
    ParameterPassKind argumentPassKind = ParameterPassKind::Value;
};
} // namespace nativesharp::frontend
