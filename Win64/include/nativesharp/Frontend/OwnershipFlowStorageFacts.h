#pragma once

#include "nativesharp/Frontend/OwnershipFlowIntegerRange.h"

#include <cstddef>
#include <optional>

namespace nativesharp::frontend
{
// Flow facts for one dense named-storage slot. Empty optionals represent absence, so a snapshot
// copies one contiguous vector instead of three hash maps and one hash set.
struct OwnershipFlowStorageFacts final
{
    std::optional<std::size_t> activeUnionMember;
    bool nonNull = false;
    // EN: PC1. The value this storage currently holds MAY point at storage the program only borrows: an object
    //     placement-constructed in storage somebody else owns. Joined with OR, because one path is enough for
    //     `delete` to be able to release storage the object does not own; cleared by an assignment that gives
    //     the storage any other provenance.
    // ES: PC1. El valor que guarda este almacenamiento PUEDE apuntar a almacenamiento que el programa solo
    //     tiene prestado: un objeto construido en sitio sobre almacenamiento de otro. Se une con OR, porque un
    //     camino basta para que `delete` pueda liberar lo que no es del objeto; lo limpia una asignacion que le
    //     da cualquier otra procedencia.
    bool borrowedStorage = false;
    std::optional<OwnershipFlowIntegerRange> integerRange;
    std::optional<std::size_t> activeVariantCase;
};
} // namespace nativesharp::frontend
