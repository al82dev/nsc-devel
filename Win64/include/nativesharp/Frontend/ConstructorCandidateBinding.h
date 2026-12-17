#pragma once

#include "nativesharp/Frontend/ConstructorOwnershipTransfer.h"
#include "nativesharp/Frontend/ProjectMethodBodyModel.h"
#include "nativesharp/Frontend/ProjectTypeConversion.h"

#include <cstddef>
#include <optional>
#include <vector>

namespace nativesharp::frontend
{
struct ConstructorCandidateBinding final
{
    std::optional<std::size_t> memberOrdinal;
    bool implicitDefault = false;
    bool accessible = false;
    // EN: T7. An inaccessible C++ constructor is evaluated too, because C++ ranks every constructor and checks
    //     access on the one it selects: `viable` may then be true while `accessible` is false, and selecting it
    //     is an access error (ProjectConstructionModel::rejectInaccessibleSelection).
    bool viable = false;
    // EN: Freeze P1: the candidate fit the arguments but its member clause fails for this
    //     closed type (`where T : copy` with a move-only T); the clause is reported if no other
    //     candidate is viable.
    // ES: Congelamiento P1: el candidato aceptaba los argumentos pero su clausula de miembro
    //     falla en este tipo cerrado (`where T : copy` con un T move-only); la clausula se informa
    //     si ningun otro candidato es viable.
    bool constraintRejected = false;
    std::vector<ProjectImplicitConversion> conversions;
    std::vector<std::size_t> argumentParameterOrdinals;
    std::vector<std::size_t> defaultedParameterOrdinals;
    std::vector<bool> parameterPackElements;
    std::optional<std::size_t> parameterPackOrdinal;
    bool usesExpandedParameterPack = false;
    bool synthesizesEmptyParameterPack = false;
    std::size_t defaultedParameterCount = 0;
    // NSC-LIMIT-010. Viabilidad de PROPIEDAD por argumento, en paralelo a `conversions`, que solo
    // lleva la fisica. Un candidato puede ser fisicamente valido y aun asi incumplir el contrato:
    // `new Caja(duenio)` sin `move` convierte perfectamente y sigue siendo ilegal.
    //
    // Se guarda el veredicto de CADA argumento y no un booleano por candidato porque el
    // diagnostico tiene que nombrar el argumento concreto y decir cual de los tres
    // incumplimientos fue.
    std::vector<OwnershipArgumentFit> ownershipFits;
    // Parallel to conversions/ownershipFits. True means the physical conversion exists but a
    // named move-only place would be copied into a by-value constructor parameter.
    std::vector<bool> moveOnlyCopyRejects;
    // Las transferencias que este candidato exigiria si saliera elegido.
    std::vector<ConstructorOwnershipTransfer> ownershipTransfers;
    // Argumentos que producen un string owned temporal prestado solo durante la construccion.
    // No son transferencias: HIR les crea un owner oculto y lo destruye al terminar la expresion.
    std::vector<std::size_t> fullExpressionBorrowArgumentOrdinals;
    std::vector<std::size_t> placeReferenceArgumentOrdinals;
};
} // namespace nativesharp::frontend
