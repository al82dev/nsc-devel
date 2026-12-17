#include "nativesharp/Frontend/ProjectConstructionModel.h"

#include "nativesharp/Diagnostics/DiagnosticEngine.h"
#include "nativesharp/Diagnostics/DiagnosticId.h"
#include "nativesharp/Diagnostics/DiagnosticSeverity.h"
#include "nativesharp/Frontend/CppOverloadRanking.h"
#include "nativesharp/Frontend/ProjectConversionClassifier.h"
#include "nativesharp/Frontend/ProjectGenericConstraintModel.h"

#include <algorithm>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace nativesharp::frontend
{
namespace
{
// EN: T19-006 (T17-003). The alternatives of a C++ constructor call: one note per listed candidate, or all.
// ES: T19-006 (T17-003). Las alternativas de una llamada a un constructor C++: una nota por candidato listado.
std::vector<std::string> cppConstructorCandidateNotes(const ProjectMemberModel* members,
                                                      const std::vector<ConstructorCandidateBinding>& evaluated,
                                                      std::optional<std::span<const std::size_t>> listed,
                                                      bool explainRejection)
{
    if (members == nullptr)
    {
        return {};
    }
    std::vector<std::size_t> all(evaluated.size());
    for (std::size_t index = 0; index < all.size(); ++index)
    {
        all[index] = index;
    }
    return cppMemberCandidateNotes<ConstructorCandidateBinding>(
        members->members(), std::span<const ConstructorCandidateBinding>(evaluated),
        listed ? *listed : std::span<const std::size_t>(all), explainRejection,
        [](const ConstructorCandidateBinding& candidate)
        {
            return candidate.memberOrdinal;
        });
}
} // namespace

void ProjectConstructionModel::initializeConstructionAllocator(const ProjectConstructionSite& site,
                                                               ObjectConstructionBinding& binding) const
{
    binding.allocatorSelection = site.kind == ProjectConstructionSiteKind::Allocator;
    binding.allocatorTypeKey = site.allocatorTypeKey;
    binding.allocatorAllocateMemberOrdinal = site.allocatorAllocateMemberOrdinal;
    binding.allocatorDeallocateMemberOrdinal = site.allocatorDeallocateMemberOrdinal;
    binding.allocatorFailureProfile = site.allocatorFailureProfile;
    binding.allocatorResultOkFactoryMemberOrdinal = site.allocatorResultOkFactoryMemberOrdinal;
    binding.allocatorResultErrorFactoryMemberOrdinal = site.allocatorResultErrorFactoryMemberOrdinal;
    binding.allocatorResultCarrierTypeKey = site.allocatorResultCarrierTypeKey;
    binding.cppHeap = site.cppHeap; // HN1
}

bool ProjectConstructionModel::initializeConstructionBinding(const ProjectConstructionSite& site,
                                                             ObjectConstructionBinding& binding,
                                                             std::optional<std::size_t>& targetOrdinal,
                                                             bool& targetIsStruct,
                                                             diagnostics::DiagnosticEngine& diagnostics) const
{
    const ast::AstNode* expression = site.syntax;

    // NS304-T09-F07: `new()` target-typed llega sin TypeSyntax; el tipo ya está resuelto en
    // site.targetTypeOrdinal. Se permite avanzar solo en ese caso.
    const bool targetTyped =
        expression != nullptr && expression->typeSyntax() == nullptr && expression->auxiliaryText() == "target-typed";
    if (nameLookup_ == nullptr || memberModel_ == nullptr || inheritanceModel_ == nullptr ||
        methodBodyModel_ == nullptr || expression == nullptr || (expression->typeSyntax() == nullptr && !targetTyped))
    {
        return false;
    }

    if (!targetTyped && !expression->typeSyntax()->modifiers().empty())
    {
        diagnostics.report(
            diagnostics::DiagnosticId::InvalidAllocationType, diagnostics::DiagnosticSeverity::Error,
            expression->typeSyntax()->range(),
            "object construction requires an unmodified class type; pointer construction is not object creation");
        return false;
    }

    // C6 "struct members": `new T(args)` now also accepts a STRUCT. On a class it means
    // "allocate on the heap and run the constructor on it"; on a struct it means "initialize
    // storage in place and run the constructor on it" -- no allocation, no descriptor, nothing
    // to free. The two share this entire routine because everything here is about WHICH
    // constructor runs (candidates, overload resolution, argument conversions), and none of that
    // depends on where the object lives.
    targetOrdinal = site.targetTypeOrdinal;
    const bool targetIsClass = targetOrdinal.has_value() && *targetOrdinal < nameLookup_->namedTypes().size() &&
                               nameLookup_->namedTypes()[*targetOrdinal].kind == NamedTypeDeclarationKind::Class;
    targetIsStruct = targetOrdinal.has_value() && *targetOrdinal < nameLookup_->namedTypes().size() &&
                     nameLookup_->namedTypes()[*targetOrdinal].kind == NamedTypeDeclarationKind::Struct;
    if (!targetIsClass && !targetIsStruct)
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidAllocationType, diagnostics::DiagnosticSeverity::Error,
                           expression->range(), "new T(args) requires T to resolve to a class or struct type");
        return false;
    }

    binding.targetIsStruct = targetIsStruct;
    initializeConstructionAllocator(site, binding);
    binding.targetTypeOrdinal = *targetOrdinal;
    binding.targetTypeKey = site.targetTypeKey;
    if (nameLookup_->namedTypes()[*targetOrdinal].isAbstract)
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidAllocationType, diagnostics::DiagnosticSeverity::Error,
                           expression->range(),
                           "cannot instantiate abstract class '" +
                               nameLookup_->namedTypes()[*targetOrdinal].identity.key() + "'");
        binding.resolution = ConstructionResolutionKind::InvalidTarget;
        return false;
    }
    if (nameLookup_->namedTypes()[*targetOrdinal].isStatic)
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidAllocationType, diagnostics::DiagnosticSeverity::Error,
                           expression->range(),
                           "cannot instantiate static class '" +
                               nameLookup_->namedTypes()[*targetOrdinal].identity.key() + "'");
        binding.resolution = ConstructionResolutionKind::InvalidTarget;
        return false;
    }
    return true;
}

void ProjectConstructionModel::attachDemandResolver(
    const ProjectNameLookup& nameLookup, const ProjectMemberModel& memberModel,
    const ProjectInheritanceModel& inheritanceModel, const ProjectInterfaceModel& interfaceModel,
    const ProjectMethodBodyModel& methodBodyModel, const ProjectNamespaceFunctionModel& namespaceFunctionModel) noexcept
{
    nameLookup_ = &nameLookup;
    memberModel_ = &memberModel;
    inheritanceModel_ = &inheritanceModel;
    interfaceModel_ = &interfaceModel;
    methodBodyModel_ = &methodBodyModel;
    namespaceFunctionModel_ = &namespaceFunctionModel;
}

// EN: Freeze (item 130a). The same candidate evaluation and selection as bindConstruction, into a
//     scratch binding and a scratch diagnostic engine.
// ES: Congelamiento (elemento 130a). La misma evaluacion y seleccion de candidatos que
//     bindConstruction, sobre un binding y un motor de diagnosticos de descarte.
std::optional<std::size_t>
ProjectConstructionModel::previewConstructionConstructor(const ProjectConstructionSite& site) const
{
    diagnostics::DiagnosticEngine scratch(std::numeric_limits<std::size_t>::max());
    ObjectConstructionBinding binding;
    binding.syntax = site.syntax;
    binding.callerMemberOrdinal = site.callableOrdinal;
    std::optional<std::size_t> targetOrdinal;
    bool targetIsStruct = false;
    if (!initializeConstructionBinding(site, binding, targetOrdinal, targetIsStruct, scratch))
    {
        return std::nullopt;
    }
    const std::span<const std::size_t> constructors = memberModel_->constructorsOfType(*targetOrdinal);
    if (constructors.empty())
    {
        return previewImplicitChainConstructor(*targetOrdinal);
    }
    binding.explicitConstructorMemberOrdinals.assign(constructors.begin(), constructors.end());
    const bool trailingConstruction = site.syntax->auxiliaryText() == "trailing";
    const std::size_t constructorArgumentCount = site.syntax->children().size() - (trailingConstruction ? 1U : 0U);
    if (!site.argumentsTyped || site.argumentTypes.size() != constructorArgumentCount)
    {
        return std::nullopt;
    }
    bool anyAccessible = false;
    bool anyMatchingArity = false;
    bool accessibleMatchingArity = false;
    evaluateConstructionCandidates(binding, site.callableOrdinal, site.argumentTypes, constructorArgumentCount,
                                   anyAccessible, anyMatchingArity, accessibleMatchingArity);
    return previewSelectedCandidate(binding.evaluatedCandidates);
}

std::optional<std::size_t>
ProjectConstructionModel::previewSelectedCandidate(const std::vector<ConstructorCandidateBinding>& candidates) const
{
    const std::vector<std::size_t> viable = viableConstructorCandidates(candidates);
    if (viable.empty())
    {
        return std::nullopt;
    }
    const std::vector<std::size_t> nonDominated = nonDominatedConstructorCandidates(candidates, viable);
    if (nonDominated.size() != 1 || !candidates[nonDominated.front()].accessible)
    {
        return std::nullopt;
    }
    return candidates[nonDominated.front()].memberOrdinal;
}

// EN: Freeze (item 130a). A type without explicit constructors chains to the nearest base that has
//     them; the implicit default there runs its only constructor callable without arguments.
// ES: Congelamiento (elemento 130a). Un tipo sin constructores explicitos encadena hacia la base mas
//     cercana que los tiene; el default implicito corre alli su unico constructor invocable sin
//     argumentos.
std::optional<std::size_t> ProjectConstructionModel::previewImplicitChainConstructor(std::size_t typeOrdinal) const
{
    if (memberModel_ == nullptr || inheritanceModel_ == nullptr || nameLookup_ == nullptr)
    {
        return std::nullopt;
    }
    std::optional<std::size_t> current = typeOrdinal;
    std::size_t steps = 0;
    while (current.has_value() && memberModel_->constructorsOfType(*current).empty() &&
           steps < nameLookup_->namedTypes().size())
    {
        current = inheritanceModel_->baseTypeOrdinal(*current);
        ++steps;
    }
    if (!current.has_value())
    {
        return std::nullopt;
    }
    std::optional<std::size_t> selected;
    for (const std::size_t constructorOrdinal : memberModel_->constructorsOfType(*current))
    {
        const ClassMemberSymbol& constructor = memberModel_->members()[constructorOrdinal];
        // EN: LKF-346: the implicit default binds only a parameterless base constructor
        //     (bindExplicitBaseDefaultConstructor); the preview predicted a constructor whose
        //     parameters all have defaults, which the binding then rejects.
        // ES: LKF-346: el default implícito solo enlaza un constructor base sin parámetros
        //     (bindExplicitBaseDefaultConstructor); la previsión elegía un constructor cuyos
        //     parámetros tienen todos valor predeterminado, que el enlace luego rechaza.
        const bool callableWithoutArguments = constructor.parameters.empty();
        if (!callableWithoutArguments)
        {
            continue;
        }
        if (selected.has_value())
        {
            return std::nullopt;
        }
        selected = constructorOrdinal;
    }
    return selected;
}

void ProjectConstructionModel::bindImplicitConstruction(ObjectConstructionBinding& binding, std::size_t targetOrdinal,
                                                        std::size_t callerMemberOrdinal,
                                                        std::span<const MethodExpressionTypeBinding> argumentTypes,
                                                        bool targetIsStruct, const ast::AstNode* expression,
                                                        diagnostics::DiagnosticEngine& diagnostics) const
{
    ConstructorCandidateBinding candidate;
    candidate.implicitDefault = true;
    candidate.accessible = implicitDefaultAccessible(targetOrdinal, callerMemberOrdinal, false);
    if (!candidate.accessible && argumentTypes.empty() && expression != nullptr &&
        (expression->kind() == ast::AstNodeKind::PlacementConstructionExpression ||
         expression->kind() == ast::AstNodeKind::ObjectCreationExpression) &&
        expression->typeSyntax() != nullptr && memberModel_ != nullptr && nameLookup_ != nullptr &&
        methodBodyModel_ != nullptr)
    {
        const ProjectGenericConstraintModel* constraints = methodBodyModel_->genericConstraintModel();
        if (constraints != nullptr)
        {
            const std::string typeKey = memberModel_->canonicalTypeKey(expression->typeSyntax(), *nameLookup_);
            candidate.accessible = constraints->certifiesDefaultConstruction(expression, typeKey);
        }
    }
    candidate.viable = candidate.accessible && argumentTypes.empty();
    binding.evaluatedCandidates.push_back(candidate);

    if (!candidate.accessible)
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidCall, diagnostics::DiagnosticSeverity::Error,
                           expression->range(),
                           "implicit parameterless constructor is not accessible from this module");
        binding.resolution = ConstructionResolutionKind::Inaccessible;
    }
    else if (!candidate.viable)
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidArgumentCount, diagnostics::DiagnosticSeverity::Error,
                           expression->range(),
                           std::string(targetIsStruct ? "struct" : "class") +
                               " has only an implicit parameterless constructor");
        binding.resolution = ConstructionResolutionKind::NoViableCandidate;
    }
    else if (targetIsStruct)
    {
        // C6 "struct members": `new Vec2()` on a struct with no declared constructor. The
        // class path below has to walk the implicit base-constructor CHAIN to decide whether a
        // parameterless construction is even possible; a struct has no base, so there is no
        // chain and nothing that could make it impossible. Its default is the one C guarantees
        // for a zeroed aggregate: every field at its zero value, which the backend produces
        // with a memset before any field initializer runs.
        binding.resolution = ConstructionResolutionKind::ResolvedImplicitDefault;
        binding.selectedImplicitDefault = true;
    }
    else
    {
        const ImplicitDefaultConstructorBinding* implicit = implicitDefaultConstructorBindingForType(targetOrdinal);
        const bool implicitChainValid =
            implicit != nullptr &&
            implicit->resolution != ImplicitDefaultConstructorResolutionKind::NoViableBaseConstructor &&
            implicit->resolution != ImplicitDefaultConstructorResolutionKind::InaccessibleBaseConstructor &&
            implicit->resolution != ImplicitDefaultConstructorResolutionKind::Invalid;
        if (!implicitChainValid)
        {
            binding.resolution = ConstructionResolutionKind::NoViableCandidate;
        }
        else
        {
            binding.resolution = ConstructionResolutionKind::ResolvedImplicitDefault;
            binding.selectedImplicitDefault = true;
            binding.implicitDefaultBaseConstructorMemberOrdinal = implicit->entryConstructorMemberOrdinal;
        }
    }
}

void ProjectConstructionModel::evaluateConstructionCandidates(
    ObjectConstructionBinding& binding, std::size_t callerMemberOrdinal,
    std::span<const MethodExpressionTypeBinding> argumentTypes, std::size_t constructorArgumentCount,
    bool& anyAccessible, bool& anyMatchingArity, bool& accessibleMatchingArity) const
{
    const ProjectConversionClassifier conversions(*inheritanceModel_, interfaceModel_, memberModel_);
    // EN: One evaluated candidate is appended per explicit constructor; reserving avoids moving
    //     the already evaluated candidates on every growth. Contents and order are unchanged.
    // ES: Se agrega un candidato evaluado por constructor explícito; reservar evita mover los
    //     candidatos ya evaluados en cada crecimiento. Contenido y orden no cambian.
    binding.evaluatedCandidates.reserve(binding.evaluatedCandidates.size() +
                                        binding.explicitConstructorMemberOrdinals.size());
    for (const std::size_t constructorOrdinal : binding.explicitConstructorMemberOrdinals)
    {
        const ClassMemberSymbol& constructor = memberModel_->members()[constructorOrdinal];
        const bool accessible = constructorAccessible(constructor, callerMemberOrdinal, false);
        bool matchingArity = false;
        // NSC-LIMIT-010. PRIMERO LA FISICA, DESPUES EL CONTRATO, y en ese orden.
        //
        // Un candidato fisicamente imposible no llega a tener opinion sobre propiedad: si la
        // conversion no existe, el argumento ni siquiera cabe en ese parametro, y dejar que
        // hable el calificador produciria un diagnostico sobre `move` cuando el problema es el
        // tipo. El veredicto se calcula igualmente para que `ownershipFits` tenga exactamente
        // un elemento por argumento --el diagnostico indexa por posicion-- pero solo tumba al
        // candidato cuando la fisica ya lo habia aceptado.
        ConstructorCandidateBinding candidate = evaluateConstructorCandidate(
            constructor, constructorOrdinal, accessible,
            std::span<ast::AstNode* const>(binding.syntax->children().data(), constructorArgumentCount), argumentTypes,
            conversions, matchingArity);
        rejectConstraintFailedCandidate(constructor, candidate);
        anyAccessible = anyAccessible || candidate.accessible;
        anyMatchingArity = anyMatchingArity || matchingArity;
        accessibleMatchingArity = accessibleMatchingArity || (candidate.accessible && matchingArity);
        binding.evaluatedCandidates.push_back(std::move(candidate));
    }
}

// EN: T7. C++ resolves the overloads over every constructor and checks access on the one it selects, so an
//     inaccessible C++ constructor takes part in the ranking (evaluateConstructorCandidate) and selecting it is an
//     error, not a fallback to the best accessible one. A NativeSharp constructor never reaches this: inaccessible
//     ones are not evaluated.
// Complexity: O(1). Effects: reports one diagnostic when the selection is inaccessible.
bool ProjectConstructionModel::rejectInaccessibleSelection(const ConstructorCandidateBinding& selected,
                                                           SourceRange range,
                                                           diagnostics::DiagnosticEngine& diagnostics) const
{
    if (selected.accessible)
    {
        return false;
    }
    diagnostics.report(
        diagnostics::DiagnosticId::InvalidCall, diagnostics::DiagnosticSeverity::Error, range,
        "the C++ constructor selected for these arguments is not accessible from this construction site");
    return true;
}

void ProjectConstructionModel::rejectConstraintFailedCandidate(const ClassMemberSymbol& constructor,
                                                               ConstructorCandidateBinding& candidate) const
{
    const ProjectGenericConstraintModel* constraints =
        methodBodyModel_ != nullptr ? methodBodyModel_->genericConstraintModel() : nullptr;
    if (!candidate.viable || constraints == nullptr ||
        constraints->specializationSatisfiesConstraints(constructor.syntax))
    {
        return;
    }
    candidate.viable = false;
    candidate.constraintRejected = true;
}

bool ProjectConstructionModel::reportConstraintRejectedCandidates(
    const std::vector<ConstructorCandidateBinding>& candidates, const ast::AstNode* site,
    diagnostics::DiagnosticEngine& diagnostics) const
{
    const ProjectGenericConstraintModel* constraints =
        methodBodyModel_ != nullptr ? methodBodyModel_->genericConstraintModel() : nullptr;
    if (constraints == nullptr)
    {
        return false;
    }
    bool reported = false;
    for (const ConstructorCandidateBinding& candidate : candidates)
    {
        if (!candidate.constraintRejected || !candidate.memberOrdinal.has_value())
        {
            continue;
        }
        constraints->reportSpecializationConstraintViolations(memberModel_->members()[*candidate.memberOrdinal].syntax,
                                                              site->range(), diagnostics);
        reported = true;
    }
    return reported;
}

bool ProjectConstructionModel::resolveConstructionAccessibility(
    ObjectConstructionBinding& binding, std::span<const MethodExpressionTypeBinding> argumentTypes, bool anyAccessible,
    bool anyMatchingArity, bool accessibleMatchingArity, diagnostics::DiagnosticEngine& diagnostics) const
{
    // C6 "struct members": a struct ALWAYS has a parameterless construction available, whether or
    // not it declares constructors of its own. This is where a struct and a class genuinely
    // differ, and the reason is not convenience: `Vector3 v;` already produces the zeroed value,
    // so refusing `new Vector3()` protects no invariant -- it only forces the same value to be
    // written a different way. C# settles it the same way and for the same reason. On a class,
    // declaring a constructor still removes the implicit default, because a class reference has
    // no meaningful "just zeroed" state to fall back on.
    if (!accessibleMatchingArity && binding.targetIsStruct && argumentTypes.empty())
    {
        binding.resolution = ConstructionResolutionKind::ResolvedImplicitDefault;
        binding.selectedImplicitDefault = true;
        return false;
    }
    if (!anyAccessible)
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidCall, diagnostics::DiagnosticSeverity::Error,
                           binding.syntax->range(),
                           std::string(binding.targetIsStruct ? "struct" : "class") +
                               " has constructors, but none are accessible from this construction site");
        binding.resolution = ConstructionResolutionKind::Inaccessible;
        return false;
    }
    if (accessibleMatchingArity)
    {
        return true;
    }
    if (anyMatchingArity)
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidCall, diagnostics::DiagnosticSeverity::Error,
                           binding.syntax->range(),
                           "matching constructor exists but is not accessible from this construction site");
        binding.resolution = ConstructionResolutionKind::Inaccessible;
    }
    else
    {
        diagnostics.reportStructured(
            diagnostics::DiagnosticId::InvalidArgumentCount, diagnostics::DiagnosticSeverity::Error,
            binding.syntax->range(),
            "no accessible constructor accepts " + std::to_string(argumentTypes.size()) + " argument(s)", {},
            cppConstructorCandidateNotes(memberModel_, binding.evaluatedCandidates, std::nullopt, true));
        binding.resolution = ConstructionResolutionKind::NoViableCandidate;
    }
    return false;
}

void ProjectConstructionModel::selectConstructionCandidate(ObjectConstructionBinding& binding,
                                                           std::size_t selectedIndex) const
{
    const ConstructorCandidateBinding& selected = binding.evaluatedCandidates[selectedIndex];
    binding.resolution = ConstructionResolutionKind::ResolvedExplicit;
    binding.selectedConstructorMemberOrdinal = selected.memberOrdinal;
    binding.selectedConversions = selected.conversions;
    binding.selectedArgumentParameterOrdinals = selected.argumentParameterOrdinals;
    binding.selectedParameterPackElements = selected.parameterPackElements;
    binding.selectedParameterPackOrdinal = selected.parameterPackOrdinal;
    binding.selectedUsesExpandedParameterPack = selected.usesExpandedParameterPack;
    binding.selectedSynthesizesEmptyParameterPack = selected.synthesizesEmptyParameterPack;
    const ClassMemberSymbol& selectedSymbol = memberModel_->members()[*selected.memberOrdinal];
    for (const std::size_t parameterOrdinal : selected.defaultedParameterOrdinals)
    {
        binding.selectedDefaultArguments.push_back(selectedSymbol.parameters[parameterOrdinal].defaultValueSyntax);
        binding.selectedDefaultArgumentParameterOrdinals.push_back(parameterOrdinal);
    }
    // NSC-LIMIT-010: las transferencias del candidato elegido viajan al binding final.
    binding.selectedOwnershipTransfers = selected.ownershipTransfers;
    binding.selectedFullExpressionBorrowArgumentOrdinals = selected.fullExpressionBorrowArgumentOrdinals;
    binding.selectedPlaceReferenceArgumentOrdinals = selected.placeReferenceArgumentOrdinals;
}

void ProjectConstructionModel::resolveConstructionCandidates(ObjectConstructionBinding& binding,
                                                             std::span<const MethodExpressionTypeBinding> argumentTypes,
                                                             diagnostics::DiagnosticEngine& diagnostics)
{
    const std::vector<std::size_t> viable = viableConstructorCandidates(binding.evaluatedCandidates);
    if (viable.empty() && reportConstraintRejectedCandidates(binding.evaluatedCandidates, binding.syntax, diagnostics))
    {
        binding.resolution = ConstructionResolutionKind::NoViableCandidate;
        constructions_.push_back(std::move(binding));
        return;
    }
    if (viable.empty())
    {
        // NSC-LIMIT-010. Si el unico estorbo fue el contrato de propiedad, se dice cual y
        // donde en vez del generico. La explicacion la da explainOwnershipRejection, que la
        // comparten este camino y el de `this(...)`/`base(...)`.
        if (explainOwnershipRejection(binding.evaluatedCandidates, argumentTypes.size(), binding.syntax, binding.syntax,
                                      diagnostics))
        {
            binding.resolution = ConstructionResolutionKind::NoViableCandidate;
            constructions_.push_back(std::move(binding));
            return;
        }
        diagnostics.reportStructured(
            diagnostics::DiagnosticId::InvalidConversion, diagnostics::DiagnosticSeverity::Error,
            binding.syntax->range(), "no viable constructor accepts the argument types", {},
            cppConstructorCandidateNotes(memberModel_, binding.evaluatedCandidates, std::nullopt, true));
        binding.resolution = ConstructionResolutionKind::NoViableCandidate;
        constructions_.push_back(std::move(binding));
        return;
    }

    const std::vector<std::size_t> nonDominated =
        nonDominatedConstructorCandidates(binding.evaluatedCandidates, viable);
    if (nonDominated.size() != 1)
    {
        diagnostics.reportStructured(diagnostics::DiagnosticId::InvalidCall, diagnostics::DiagnosticSeverity::Error,
                                     binding.syntax->range(), "ambiguous constructor invocation", {},
                                     cppConstructorCandidateNotes(memberModel_, binding.evaluatedCandidates,
                                                                  std::span<const std::size_t>(nonDominated), false));
        binding.resolution = ConstructionResolutionKind::Ambiguous;
        constructions_.push_back(std::move(binding));
        return;
    }

    if (rejectInaccessibleSelection(binding.evaluatedCandidates[nonDominated.front()], binding.syntax->range(),
                                    diagnostics))
    {
        binding.resolution = ConstructionResolutionKind::Inaccessible;
        constructions_.push_back(std::move(binding));
        return;
    }
    selectConstructionCandidate(binding, nonDominated.front());
    rejectNewToOrdinaryConstructorParameters(binding.evaluatedCandidates[nonDominated.front()], argumentTypes,
                                             diagnostics);
    constructions_.push_back(std::move(binding));
}

// EN: Freeze C-01 (plan item 115): a constructor that keeps an argument takes it through an `owned`
//     parameter; `new C(new T())` into a parameter without `owned` gives the inner object no owner.
// ES: Congelamiento C-01 (elemento 115 del plan): un constructor que conserva un argumento lo recibe por
//     un parámetro `owned`; `new C(new T())` hacia un parámetro sin `owned` deja al objeto interior sin dueño.
void ProjectConstructionModel::rejectNewToOrdinaryConstructorParameters(
    const ConstructorCandidateBinding& selected, std::span<const MethodExpressionTypeBinding> argumentTypes,
    diagnostics::DiagnosticEngine& diagnostics) const
{
    if (methodBodyModel_ == nullptr || !selected.memberOrdinal.has_value() ||
        *selected.memberOrdinal >= memberModel_->members().size())
    {
        return;
    }
    const ClassMemberSymbol& constructor = memberModel_->members()[*selected.memberOrdinal];
    for (std::size_t argumentOrdinal = 0;
         argumentOrdinal < argumentTypes.size() && argumentOrdinal < selected.argumentParameterOrdinals.size();
         ++argumentOrdinal)
    {
        const std::size_t parameterOrdinal = selected.argumentParameterOrdinals[argumentOrdinal];
        if (parameterOrdinal >= constructor.parameters.size())
        {
            continue;
        }
        const MethodExpressionTypeBinding& argument = argumentTypes[argumentOrdinal];
        if (methodBodyModel_->newReachesOrdinaryParameter(constructor.parameters[parameterOrdinal], argument.syntax,
                                                          argument.ownershipFreshOwner, argument.ownershipTransfer,
                                                          argument.typeKey))
        {
            methodBodyModel_->reportNewToOrdinaryParameter(argument.syntax, constructor.parameters[parameterOrdinal],
                                                           constructor.name, diagnostics);
        }
    }
}

void ProjectConstructionModel::bindConstruction(const ProjectConstructionSite& site,
                                                diagnostics::DiagnosticEngine& diagnostics)
{
    const ast::AstNode* expression = site.syntax;
    const std::size_t callerMemberOrdinal = site.callableOrdinal;
    ObjectConstructionBinding binding;
    binding.syntax = expression;
    binding.callerMemberOrdinal = callerMemberOrdinal;

    std::optional<std::size_t> targetOrdinal;
    bool targetIsStruct = false;
    // EN: X2-05. A call to a C++ factory function is the construction of its result with its factory constructor
    //     only; the call already resolved which function it is.
    // ES: X2-05. Una llamada a una funcion fabrica C++ es la construccion de su resultado solo con su constructor de
    //     fabrica; la llamada ya resolvio que funcion es.
    if (site.factoryConstructorMemberOrdinal && site.targetTypeOrdinal && nameLookup_ != nullptr &&
        *site.targetTypeOrdinal < nameLookup_->namedTypes().size())
    {
        targetOrdinal = site.targetTypeOrdinal;
        targetIsStruct = nameLookup_->namedTypes()[*targetOrdinal].kind == NamedTypeDeclarationKind::Struct;
        binding.targetIsStruct = targetIsStruct;
        binding.targetTypeOrdinal = *targetOrdinal;
        binding.targetTypeKey = site.targetTypeKey;
        binding.explicitConstructorMemberOrdinals = {*site.factoryConstructorMemberOrdinal};
        bool anyAccessible = false;
        bool anyMatchingArity = false;
        bool accessibleMatchingArity = false;
        evaluateConstructionCandidates(binding, callerMemberOrdinal, site.argumentTypes, site.argumentTypes.size(),
                                       anyAccessible, anyMatchingArity, accessibleMatchingArity);
        resolveConstructionCandidates(binding, site.argumentTypes, diagnostics);
        return;
    }
    if (!initializeConstructionBinding(site, binding, targetOrdinal, targetIsStruct, diagnostics))
    {
        constructions_.push_back(std::move(binding));
        return;
    }
    const std::span<const std::size_t> constructors = memberModel_->constructorsOfType(*targetOrdinal);
    binding.explicitConstructorMemberOrdinals.assign(constructors.begin(), constructors.end());

    const std::vector<MethodExpressionTypeBinding>& argumentTypes = site.argumentTypes;
    // NS304-T13-F06: the trailing `trailing: capacity` child is not a constructor argument.
    const bool trailingConstruction = expression->auxiliaryText() == "trailing";
    const std::size_t constructorArgumentCount = expression->children().size() - (trailingConstruction ? 1U : 0U);
    if (!site.argumentsTyped || argumentTypes.size() != constructorArgumentCount)
    {
        binding.resolution = ConstructionResolutionKind::NoViableCandidate;
        constructions_.push_back(std::move(binding));
        return;
    }

    if (binding.explicitConstructorMemberOrdinals.empty())
    {
        bindImplicitConstruction(binding, *targetOrdinal, callerMemberOrdinal, argumentTypes, targetIsStruct,
                                 expression, diagnostics);
        constructions_.push_back(std::move(binding));
        return;
    }
    bool anyAccessible = false;
    bool anyMatchingArity = false;
    bool accessibleMatchingArity = false;
    evaluateConstructionCandidates(binding, callerMemberOrdinal, argumentTypes, constructorArgumentCount, anyAccessible,
                                   anyMatchingArity, accessibleMatchingArity);
    if (!resolveConstructionAccessibility(binding, argumentTypes, anyAccessible, anyMatchingArity,
                                          accessibleMatchingArity, diagnostics))
    {
        constructions_.push_back(std::move(binding));
        return;
    }
    resolveConstructionCandidates(binding, argumentTypes, diagnostics);
    requireConstructorErrorHandled(constructions_.back().selectedConstructorMemberOrdinal, expression,
                                   site.activeErrorHandlers, site.enclosingErrorTypeKey, diagnostics);
}

void ProjectConstructionModel::requireConstructorErrorHandled(std::optional<std::size_t> constructorMemberOrdinal,
                                                              const ast::AstNode* site,
                                                              std::span<const std::string> handlers,
                                                              std::string_view enclosingErrorTypeKey,
                                                              diagnostics::DiagnosticEngine& diagnostics) const
{
    if (!constructorMemberOrdinal.has_value() || site == nullptr || memberModel_ == nullptr ||
        methodBodyModel_ == nullptr || *constructorMemberOrdinal >= memberModel_->members().size())
    {
        return;
    }
    const std::string& errorTypeKey = memberModel_->members()[*constructorMemberOrdinal].declaredErrorTypeKey;
    if (methodBodyModel_->declaredErrorIsCovered(errorTypeKey, handlers, enclosingErrorTypeKey))
    {
        return;
    }
    diagnostics.report(diagnostics::DiagnosticId::UnhandledDeclaredError, diagnostics::DiagnosticSeverity::Error,
                       site->range(),
                       "constructor throws '" + errorTypeKey +
                           "', which is neither caught here nor declared by "
                           "the enclosing callable; catch it or declare a compatible 'throws'");
}

} // namespace nativesharp::frontend
