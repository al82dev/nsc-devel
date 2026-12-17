#include "nativesharp/Frontend/ProjectConversionClassifier.h"
#include "nativesharp/Interop/CppInteropSession.h"

#include <algorithm>
#include <string>
#include <unordered_set>

namespace nativesharp::frontend
{
namespace
{
ProjectImplicitConversion noConversion(std::string_view source, std::string_view target)
{
    return ProjectImplicitConversion{ProjectConversionKind::None, 1000, std::string(source), std::string(target),
                                     std::nullopt};
}
} // namespace

ProjectConversionClassifier::ProjectConversionClassifier(const ProjectInheritanceModel& inheritanceModel,
                                                         const ProjectInterfaceModel* interfaceModel,
                                                         const ProjectMemberModel* memberModel) noexcept
    : inheritanceModel_(inheritanceModel), interfaceModel_(interfaceModel), memberModel_(memberModel)
{
}

std::optional<ProjectImplicitConversion>
ProjectConversionClassifier::classifyTupleConversion(std::string_view sourceTypeKey,
                                                     std::string_view targetTypeKey) const
{
    const std::optional<std::vector<std::string>> sourceTuple =
        ProjectTypeConversion::tupleElementTypeKeys(sourceTypeKey);
    const std::optional<std::vector<std::string>> targetTuple =
        ProjectTypeConversion::tupleElementTypeKeys(targetTypeKey);
    if (!sourceTuple.has_value() && !targetTuple.has_value())
    {
        return std::nullopt;
    }
    if (!sourceTuple.has_value() || !targetTuple.has_value() || sourceTuple->size() != targetTuple->size())
    {
        return noConversion(sourceTypeKey, targetTypeKey);
    }
    if (sourceTypeKey == targetTypeKey)
    {
        return ProjectTypeConversion::classifyImplicit(sourceTypeKey, targetTypeKey);
    }
    int rank = 0;
    for (std::size_t index = 0; index < sourceTuple->size(); ++index)
    {
        const ProjectImplicitConversion element = classifyImplicit((*sourceTuple)[index], (*targetTuple)[index]);
        // User-defined conversions require a call per element, which the structural LLVM
        // converter intentionally does not synthesize. Keep tuple conversion structural:
        // builtins, pointer/reference identity/upcasts, and nested tuples only.
        if (!element.exists() || element.kind == ProjectConversionKind::UserDefinedImplicit ||
            element.kind == ProjectConversionKind::UserDefinedExplicit)
        {
            return noConversion(sourceTypeKey, targetTypeKey);
        }
        rank = std::max(rank, element.rank);
    }
    return ProjectImplicitConversion{ProjectConversionKind::Tuple, rank + 1, std::string(sourceTypeKey),
                                     std::string(targetTypeKey), std::nullopt};
}

std::optional<ProjectImplicitConversion>
ProjectConversionClassifier::classifyReferenceConversion(std::string_view sourceTypeKey, std::string_view targetTypeKey,
                                                         const std::optional<std::size_t>& sourceType,
                                                         const std::optional<std::size_t>& targetType) const
{
    if (sourceType.has_value() && targetType.has_value() && inheritanceModel_.isClass(*sourceType) &&
        inheritanceModel_.isClass(*targetType) && inheritanceModel_.isDerivedFrom(*sourceType, *targetType))
    {
        const std::optional<std::size_t> distance = inheritanceModel_.inheritanceDistance(*sourceType, *targetType);
        return ProjectImplicitConversion{ProjectConversionKind::ReferenceUpcast,
                                         4 + static_cast<int>(distance.value_or(1)), std::string(sourceTypeKey),
                                         std::string(targetTypeKey), std::nullopt};
    }
    if (interfaceModel_ == nullptr || !sourceType.has_value() || !targetType.has_value())
    {
        return std::nullopt;
    }
    if (inheritanceModel_.isClass(*sourceType) && interfaceModel_->isInterface(*targetType) &&
        interfaceModel_->classImplementsInterface(*sourceType, *targetType))
    {
        return ProjectImplicitConversion{ProjectConversionKind::ReferenceInterface, 5, std::string(sourceTypeKey),
                                         std::string(targetTypeKey), std::nullopt};
    }
    if (interfaceModel_->isInterface(*sourceType) && interfaceModel_->isInterface(*targetType) &&
        interfaceModel_->interfaceDerivesFrom(*sourceType, *targetType))
    {
        return ProjectImplicitConversion{ProjectConversionKind::ReferenceInterface, 5, std::string(sourceTypeKey),
                                         std::string(targetTypeKey), std::nullopt};
    }
    return std::nullopt;
}

std::string_view ProjectConversionClassifier::terminalTypeKey(std::string_view key)
{
    const std::size_t separator = key.find_last_of(".:+");
    return separator == std::string_view::npos ? key : key.substr(separator + 1U);
}

std::string_view ProjectConversionClassifier::specializationElementSpelling(std::string_view terminal,
                                                                            std::string_view prefix)
{
    const std::string_view rest = terminal.substr(prefix.size());
    const std::size_t hash = rest.rfind("__h");
    return hash == std::string_view::npos ? std::string_view{} : rest.substr(0, hash);
}

bool ProjectConversionClassifier::specializedViewElementMatches(std::string_view targetTerminal,
                                                                std::string_view prefix,
                                                                std::string_view sourceSpelling)
{
    if (!targetTerminal.starts_with(prefix))
    {
        return false;
    }
    const std::string_view rest = targetTerminal.substr(prefix.size());
    const std::size_t hash = rest.rfind("__h");
    return hash != std::string_view::npos && rest.substr(0, hash) == sourceSpelling;
}

std::optional<ProjectImplicitConversion>
ProjectConversionClassifier::classifySpanViewConversion(std::string_view sourceTypeKey, std::string_view targetTypeKey)
{
    // NS304-T11-F01: Span<T> -> ReadOnlySpan<T> is a one-way structural view conversion. Mutable
    // storage becomes an immutable view over the same element type; the reverse is rejected because
    // it would invent mutability. It ranks after reference conversions but before user-defined.
    const std::string_view sourceTerminal = terminalTypeKey(sourceTypeKey);
    const std::string_view targetTerminal = terminalTypeKey(targetTypeKey);
    constexpr std::string_view spanPrefix = "Span__g1__";
    constexpr std::string_view readOnlySpanPrefix = "ReadOnlySpan__g1__";
    if (!sourceTerminal.starts_with(spanPrefix) || !targetTerminal.starts_with(readOnlySpanPrefix))
    {
        // Fall through to user-defined conversion.
        return std::nullopt;
    }
    if (specializationElementSpelling(sourceTerminal, spanPrefix) !=
        specializationElementSpelling(targetTerminal, readOnlySpanPrefix))
    {
        return std::nullopt;
    }
    return ProjectImplicitConversion{ProjectConversionKind::View, 6, std::string(sourceTypeKey),
                                     std::string(targetTypeKey), std::nullopt};
}

std::optional<ProjectImplicitConversion>
ProjectConversionClassifier::classifyNativeArrayViewConversion(std::string_view sourceTypeKey,
                                                               std::string_view targetTypeKey)
{
    // NS304-T11-F02: a native array becomes a span/readonly-span view without copying. The element
    // matches by sanitized spelling (`builtin:int` -> `int`, `type:F06::T` -> `T`).
    const std::optional<std::string> sourceElement = ProjectTypeConversion::nativeArrayElementType(sourceTypeKey);
    if (!sourceElement.has_value())
    {
        return std::nullopt;
    }
    std::string sourceSpelling;
    if (sourceElement->starts_with("builtin:"))
    {
        sourceSpelling = sourceElement->substr(8);
    }
    else
    {
        sourceSpelling = std::string(terminalTypeKey(*sourceElement));
    }
    if (sourceSpelling.empty())
    {
        return std::nullopt;
    }
    const std::string targetTerminal(terminalTypeKey(targetTypeKey));
    if (!specializedViewElementMatches(targetTerminal, "Span__g1__", sourceSpelling) &&
        !specializedViewElementMatches(targetTerminal, "ReadOnlySpan__g1__", sourceSpelling))
    {
        return std::nullopt;
    }
    return ProjectImplicitConversion{ProjectConversionKind::View, 7, std::string(sourceTypeKey),
                                     std::string(targetTypeKey), std::nullopt};
}

std::optional<ProjectImplicitConversion>
ProjectConversionClassifier::classifyStringViewConversion(std::string_view sourceTypeKey,
                                                          std::string_view targetTypeKey)
{
    // NS304-T11-F02: a native string becomes a StringView view without copying (UTF-8 base+length).
    if (sourceTypeKey != "builtin:string" || terminalTypeKey(targetTypeKey) != "StringView")
    {
        return std::nullopt;
    }
    return ProjectImplicitConversion{ProjectConversionKind::View, 7, std::string(sourceTypeKey),
                                     std::string(targetTypeKey), std::nullopt};
}

ProjectImplicitConversion
ProjectConversionClassifier::classifyImplicit(std::string_view sourceTypeKey, std::string_view targetTypeKey,
                                              std::optional<ProjectIntegerConstant> integerConstant) const
{
    if (const auto tuple = classifyTupleConversion(sourceTypeKey, targetTypeKey); tuple.has_value())
    {
        return *tuple;
    }
    ProjectImplicitConversion primitive = ProjectTypeConversion::classifyImplicit(
        sourceTypeKey, targetTypeKey, integerConstant, isReferenceType(targetTypeKey));
    if (primitive.exists())
    {
        return primitive;
    }
    const std::optional<std::size_t> sourceType = inheritanceModel_.typeOrdinalForTypeKey(sourceTypeKey);
    const std::optional<std::size_t> targetType = inheritanceModel_.typeOrdinalForTypeKey(targetTypeKey);
    const ProjectNameLookup* lookup = inheritanceModel_.nameLookup();
    const auto* sourceImported = lookup && sourceType ? lookup->cppImportedType(*sourceType) : nullptr;
    const auto* targetImported = lookup && targetType ? lookup->cppImportedType(*targetType) : nullptr;
    // EN: T12-003. A pointer to a C++ record converts to a pointer to a base that Clang reports as reached
    //     through public non-virtual derivation by one path, identified by its Clang USR, never by name.
    // ES: T12-003. Un puntero a un record C++ se convierte a puntero a una base que Clang informa alcanzada por
    //     derivacion publica no virtual por un camino, identificada por su USR de Clang, nunca por nombre.
    if (lookup && sourceTypeKey.size() > 1 && targetTypeKey.size() > 1 && sourceTypeKey.back() == '*' &&
        targetTypeKey.back() == '*')
    {
        const auto derivedOrdinal =
            inheritanceModel_.typeOrdinalForTypeKey(sourceTypeKey.substr(0, sourceTypeKey.size() - 1));
        const auto baseOrdinal =
            inheritanceModel_.typeOrdinalForTypeKey(targetTypeKey.substr(0, targetTypeKey.size() - 1));
        const auto* derived = derivedOrdinal ? lookup->cppImportedType(*derivedOrdinal) : nullptr;
        const auto* base = baseOrdinal ? lookup->cppImportedType(*baseOrdinal) : nullptr;
        // EN: MU1. The base may be a NativeSharp struct whose C++ mirror the record derives from
        //     (`b3PoolBodyHandle<SimpleGL2Instance>` derives from SimpleGL2Instance): the mirror is the record
        //     `__nsc::<module>::<namespaces>::<Name>`, so its Clang USR is built from the struct's identity key.
        // ES: MU1. La base puede ser un struct NativeSharp de cuyo espejo C++ deriva el record: el espejo es el record
        //     `__nsc::<modulo>::<namespaces>::<Nombre>`, asi que su USR de Clang se arma con la clave de identidad.
        const std::string_view baseKey = targetTypeKey.substr(0, targetTypeKey.size() - 1);
        if (derived && !base && baseOrdinal && derived->origin == CppImportedTypeOrigin::CppRecord &&
            derived->deferredImportError.empty() && baseKey.starts_with("type:") &&
            lookup->isCppNativeMirrorType(baseKey.substr(5)))
        {
            const std::string_view identity = baseKey.substr(5);
            const std::size_t moduleEnd = identity.find("::");
            if (moduleEnd != std::string_view::npos && identity.find_first_of("<>`") == std::string_view::npos)
            {
                std::string usr = "c:@N@" + std::string(interop::cppNativeStructNamespace) + "@N@" +
                                  std::string(identity.substr(0, moduleEnd));
                std::string_view path = identity.substr(moduleEnd + 2);
                // NT1: a nested struct (`Outer+Inner`) is mirrored in a namespace named after its container.
                for (std::size_t dot = path.find_first_of(".+"); dot != std::string_view::npos;
                     dot = path.find_first_of(".+"))
                {
                    // L-104: a containing type (`Outer+`) is the namespace `Outer__nsc_t`. / Un tipo contenedor.
                    usr += "@N@" + (path[dot] == '+' ? interop::cppNativeContainingTypeNamespace(path.substr(0, dot))
                                                     : std::string(path.substr(0, dot)));
                    path.remove_prefix(dot + 1);
                }
                usr += "@S@" + std::string(path);
                for (const auto& upcast : derived->cppPointerUpcasts)
                {
                    if (upcast.baseClangUsr == usr)
                    {
                        ProjectImplicitConversion conversion{ProjectConversionKind::CppPointerUpcast, 5,
                                                             std::string(sourceTypeKey), std::string(targetTypeKey),
                                                             std::nullopt};
                        conversion.cppPointerOffset = upcast.offsetBytes;
                        return conversion;
                    }
                }
            }
        }
        if (derivedOrdinal && baseOrdinal && inheritanceModel_.isStructDerivedFrom(*derivedOrdinal, *baseOrdinal))
        {
            ProjectImplicitConversion conversion{ProjectConversionKind::CppPointerUpcast, 5, std::string(sourceTypeKey),
                                                 std::string(targetTypeKey), std::nullopt};
            conversion.cppPointerOffset = 0;
            return conversion;
        }
        if (derived && base && derived->origin == CppImportedTypeOrigin::CppRecord &&
            base->origin == CppImportedTypeOrigin::CppRecord && base->clangUsr &&
            derived->projectOrdinal == base->projectOrdinal && derived->deferredImportError.empty() &&
            base->deferredImportError.empty())
        {
            for (const auto& upcast : derived->cppPointerUpcasts)
            {
                if (upcast.baseClangUsr == *base->clangUsr)
                {
                    ProjectImplicitConversion conversion{ProjectConversionKind::CppPointerUpcast, 5,
                                                         std::string(sourceTypeKey), std::string(targetTypeKey),
                                                         std::nullopt};
                    conversion.cppPointerOffset = upcast.offsetBytes;
                    return conversion;
                }
            }
        }
    }
    // EN: X3c. A NativeSharp class deriving from a C++ class converts implicitly to a pointer to that C++ class
    //     or any public non-virtual base of it (`setDebugDrawer(m_debugDraw)`, `setOverlapFilterCallback(cb)`).
    // ES: X3c. Una clase NativeSharp que deriva de una clase C++ se convierte implicitamente a puntero a esa clase
    //     C++ o a cualquiera de sus bases publicas no virtuales.
    if (lookup && memberModel_ != nullptr && sourceType.has_value() && !sourceImported &&
        inheritanceModel_.isClass(*sourceType) && targetTypeKey.size() > 1 && targetTypeKey.back() == '*' &&
        !targetTypeKey.ends_with("**"))
    {
        const auto baseOrdinal =
            inheritanceModel_.typeOrdinalForTypeKey(targetTypeKey.substr(0, targetTypeKey.size() - 1));
        const auto* base = baseOrdinal ? lookup->cppImportedType(*baseOrdinal) : nullptr;
        if (base && base->origin == CppImportedTypeOrigin::CppRecord && base->deferredImportError.empty())
        {
            for (std::optional<std::size_t> cursor = *sourceType; cursor.has_value();
                 cursor = inheritanceModel_.baseTypeOrdinal(*cursor))
            {
                for (const std::size_t memberOrdinal : memberModel_->membersOfType(*cursor))
                {
                    if (memberOrdinal >= memberModel_->members().size())
                    {
                        continue;
                    }
                    const ClassMemberSymbol& field = memberModel_->members()[memberOrdinal];
                    if (!field.cppInterfaceTypeOrdinal || field.name != "__nsc_cpp_interface_vptr")
                    {
                        continue;
                    }
                    if (*field.cppInterfaceTypeOrdinal == *baseOrdinal)
                    {
                        ProjectImplicitConversion conversion{ProjectConversionKind::CppPointerUpcast, 5,
                                                             std::string(sourceTypeKey), std::string(targetTypeKey),
                                                             std::nullopt};
                        conversion.cppPointerOffset = 0;
                        return conversion;
                    }
                    const auto* iface = lookup->cppImportedType(*field.cppInterfaceTypeOrdinal);
                    if (iface && iface->origin == CppImportedTypeOrigin::CppRecord && base->clangUsr &&
                        iface->projectOrdinal == base->projectOrdinal && iface->deferredImportError.empty())
                    {
                        for (const auto& upcast : iface->cppPointerUpcasts)
                        {
                            if (upcast.baseClangUsr == *base->clangUsr)
                            {
                                ProjectImplicitConversion conversion{ProjectConversionKind::CppPointerUpcast, 5,
                                                                     std::string(sourceTypeKey),
                                                                     std::string(targetTypeKey), std::nullopt};
                                conversion.cppPointerOffset = upcast.offsetBytes;
                                return conversion;
                            }
                        }
                    }
                }
            }
        }
    }
    const auto isCEnum = [](const auto* type)
    {
        return type && type->origin == CppImportedTypeOrigin::CEnum && type->enumBase &&
               type->deferredImportError.empty();
    };
    // EN: Item 9.9. An unscoped C++ enum converts implicitly to an integer, as in C++; never the other way.
    // ES: Item 9.9. Un enum C++ sin ambito se convierte implicitamente a entero, como en C++; nunca al reves.
    if (sourceImported && sourceImported->origin == CppImportedTypeOrigin::CppEnum && sourceImported->enumBase &&
        sourceImported->deferredImportError.empty() && sourceImported->cppEnumScoped.has_value() &&
        !*sourceImported->cppEnumScoped && ProjectTypeConversion::isIntegral(targetTypeKey))
    {
        return ProjectImplicitConversion{ProjectConversionKind::Numeric, 3, std::string(sourceTypeKey),
                                         std::string(targetTypeKey), std::nullopt};
    }
    if (isCEnum(sourceImported) && (ProjectTypeConversion::isIntegral(targetTypeKey) || isCEnum(targetImported)))
    {
        return ProjectImplicitConversion{ProjectConversionKind::Numeric, 3, std::string(sourceTypeKey),
                                         std::string(targetTypeKey), std::nullopt};
    }
    if (targetType && ProjectTypeConversion::isIntegral(sourceTypeKey))
    {
        if (isCEnum(targetImported))
        {
            return ProjectImplicitConversion{ProjectConversionKind::Numeric, 3, std::string(sourceTypeKey),
                                             std::string(targetTypeKey), std::nullopt};
        }
    }
    if (const auto reference = classifyReferenceConversion(sourceTypeKey, targetTypeKey, sourceType, targetType);
        reference.has_value())
    {
        return *reference;
    }
    if (const auto span = classifySpanViewConversion(sourceTypeKey, targetTypeKey); span.has_value())
    {
        return *span;
    }
    if (const auto array = classifyNativeArrayViewConversion(sourceTypeKey, targetTypeKey); array.has_value())
    {
        return *array;
    }
    if (const auto string = classifyStringViewConversion(sourceTypeKey, targetTypeKey); string.has_value())
    {
        return *string;
    }
    if (sourceType.has_value() && targetType.has_value() &&
        inheritanceModel_.isStructDerivedFrom(*sourceType, *targetType) &&
        (memberModel_ == nullptr || !memberModel_->typeRequiresValueDrop(targetTypeKey)))
    {
        ProjectImplicitConversion conversion{ProjectConversionKind::CppPointerUpcast, 5, std::string(sourceTypeKey),
                                             std::string(targetTypeKey), std::nullopt};
        conversion.cppPointerOffset = 0;
        return conversion;
    }
    // N-7: derived-to-base value slicing for trivially copyable C++ records (e.g. vector::iterator -> const_iterator).
    if (lookup != nullptr && sourceImported != nullptr && targetImported != nullptr &&
        sourceImported->origin == CppImportedTypeOrigin::CppRecord &&
        targetImported->origin == CppImportedTypeOrigin::CppRecord && targetImported->clangUsr &&
        sourceImported->projectOrdinal == targetImported->projectOrdinal &&
        sourceImported->deferredImportError.empty() && targetImported->deferredImportError.empty() &&
        lookup->cppTrivialValueEligible(*targetType))
    {
        for (const auto& upcast : sourceImported->cppPointerUpcasts)
        {
            if (upcast.baseClangUsr == *targetImported->clangUsr)
            {
                ProjectImplicitConversion conversion{ProjectConversionKind::CppPointerUpcast, 5,
                                                     std::string(sourceTypeKey), std::string(targetTypeKey),
                                                     std::nullopt};
                conversion.cppPointerOffset = upcast.offsetBytes;
                return conversion;
            }
        }
    }
    const ProjectImplicitConversion userDefined = findUserDefined(sourceTypeKey, targetTypeKey, true);
    if (userDefined.exists())
    {
        return userDefined;
    }
    return primitive;
}

ProjectImplicitConversion ProjectConversionClassifier::classifyExplicitUserDefined(std::string_view sourceTypeKey,
                                                                                   std::string_view targetTypeKey) const
{
    const ProjectImplicitConversion implicit = classifyImplicit(sourceTypeKey, targetTypeKey);
    if (implicit.kind == ProjectConversionKind::UserDefinedImplicit)
    {
        return implicit;
    }
    return findUserDefined(sourceTypeKey, targetTypeKey, false);
}

ProjectImplicitConversion ProjectConversionClassifier::findUserDefined(std::string_view sourceTypeKey,
                                                                       std::string_view targetTypeKey,
                                                                       bool implicitOnly) const
{
    if (memberModel_ == nullptr)
    {
        return noConversion(sourceTypeKey, targetTypeKey);
    }

    // EN: At most two distinct declaring types. The visit order cannot change the result: a
    //     single match is selected wherever it is found and a second match yields no conversion.
    //     After build() only the user conversions of each type are visited; the members the index
    //     skips fail the isUserConversion test below anyway.
    // ES: A lo sumo dos tipos declarantes distintos. El orden de visita no cambia el resultado:
    //     una sola coincidencia se elige donde se encuentre y una segunda no da conversión.
    //     Tras build() solo se visitan las conversiones de usuario de cada tipo; los miembros que
    //     el índice omite fallan de todos modos la prueba isUserConversion de abajo.
    std::size_t declaringTypes[2] = {};
    std::size_t declaringTypeCount = 0;
    const std::optional<std::size_t> sourceType = inheritanceModel_.typeOrdinalForTypeKey(sourceTypeKey);
    const std::optional<std::size_t> targetType = inheritanceModel_.typeOrdinalForTypeKey(targetTypeKey);
    if (sourceType.has_value())
    {
        declaringTypes[declaringTypeCount++] = *sourceType;
    }
    if (targetType.has_value() && (declaringTypeCount == 0 || declaringTypes[0] != *targetType))
    {
        declaringTypes[declaringTypeCount++] = *targetType;
    }
    const bool indexed = memberModel_->hasUserConversionIndex();

    std::optional<std::size_t> selected;
    ProjectConversionKind selectedKind = ProjectConversionKind::None;
    for (std::size_t declaringType = 0; declaringType < declaringTypeCount; ++declaringType)
    {
        const std::size_t typeOrdinal = declaringTypes[declaringType];
        const std::span<const std::size_t> candidates =
            indexed ? memberModel_->userConversionsOfType(typeOrdinal) : memberModel_->membersOfType(typeOrdinal);
        for (const std::size_t memberOrdinal : candidates)
        {
            if (memberOrdinal >= memberModel_->members().size())
            {
                continue;
            }
            const ClassMemberSymbol& member = memberModel_->members()[memberOrdinal];
            if (!member.isUserConversion || !member.isStatic || member.parameters.size() != 1)
            {
                continue;
            }
            if (implicitOnly && !member.isImplicitUserConversion)
            {
                continue;
            }
            // X2: a C++ conversion operator takes its operand by `in` (const Self&). / Toma su operando por `in`.
            const bool cppOperand = member.isCppExternal && member.parameters[0].passKind == ParameterPassKind::In &&
                                    member.parameters[0].pointeeTypeKey == sourceTypeKey;
            if ((member.parameters[0].typeKey != sourceTypeKey && !cppOperand) ||
                member.declaredTypeKey != targetTypeKey)
            {
                continue;
            }
            if (selected.has_value())
            {
                // Ambiguous user conversion: report as absent here. Sema will reject the context.
                return noConversion(sourceTypeKey, targetTypeKey);
            }
            selected = memberOrdinal;
            selectedKind = member.isImplicitUserConversion ? ProjectConversionKind::UserDefinedImplicit
                                                           : ProjectConversionKind::UserDefinedExplicit;
        }
    }

    if (!selected.has_value() && targetType.has_value() && sourceTypeKey != "builtin:null")
    {
        // L11: C++ converting constructors (`half(float)` for `Rgba(half, ...)` called with `float`).
        const ProjectNameLookup* lookup = inheritanceModel_.nameLookup();
        const auto* targetImported = lookup ? lookup->cppImportedType(*targetType) : nullptr;
        if (targetImported != nullptr && targetImported->origin == CppImportedTypeOrigin::CppRecord &&
            targetImported->deferredImportError.empty())
        {
            std::optional<std::size_t> bestCtor;
            int bestPriority = 100;
            bool ambiguous = false;
            const auto isArithmeticScalar = [](std::string_view key) noexcept
            {
                return ProjectTypeConversion::isNumeric(key) && key != "builtin:decimal";
            };
            for (const std::size_t ctorOrdinal : memberModel_->constructorsOfType(*targetType))
            {
                if (ctorOrdinal >= memberModel_->members().size())
                {
                    continue;
                }
                const ClassMemberSymbol& ctor = memberModel_->members()[ctorOrdinal];
                if (ctor.kind != ClassMemberKind::Constructor || !ctor.isCppExternal || ctor.isStatic ||
                    ctor.cppDeleted || ctor.cppFactoryConstructor ||
                    ctor.accessibility != ClassMemberAccessibility::Public || ctor.parameters.size() != 1)
                {
                    continue;
                }
                if (implicitOnly && ctor.cppExplicitConstructor)
                {
                    continue;
                }
                const MethodParameterSymbol& param = ctor.parameters[0];
                if (param.passKind != ParameterPassKind::Value && param.passKind != ParameterPassKind::In)
                {
                    continue;
                }
                const std::string_view paramType = param.passKind == ParameterPassKind::Value
                                                       ? std::string_view(param.typeKey)
                                                       : std::string_view(param.pointeeTypeKey);
                if (paramType.empty() || paramType == targetTypeKey)
                {
                    continue;
                }
                int priority = -1;
                if (paramType == sourceTypeKey)
                {
                    priority = 0;
                }
                else
                {
                    const ProjectImplicitConversion stdConv =
                        ProjectTypeConversion::classifyImplicit(sourceTypeKey, paramType);
                    if (stdConv.exists() && stdConv.kind != ProjectConversionKind::UserDefinedImplicit &&
                        stdConv.kind != ProjectConversionKind::UserDefinedExplicit &&
                        (stdConv.kind != ProjectConversionKind::StringLiteralToCharPointer ||
                         param.pointerPointeeReadonly))
                    {
                        priority = 1;
                    }
                    else if (sourceTypeKey == "string-literal" && param.passKind == ParameterPassKind::Value &&
                             param.pointerPointeeReadonly &&
                             (paramType == "builtin:sbyte*" || paramType == "builtin:byte*" ||
                              paramType == "builtin:char*"))
                    {
                        priority = 1;
                    }
                    else if (isArithmeticScalar(sourceTypeKey) && isArithmeticScalar(paramType))
                    {
                        priority = 2;
                    }
                }
                if (priority < 0)
                {
                    continue;
                }
                if (priority < bestPriority)
                {
                    bestPriority = priority;
                    bestCtor = ctorOrdinal;
                    ambiguous = false;
                }
                else if (priority == bestPriority)
                {
                    ambiguous = true;
                }
            }
            if (bestCtor.has_value() && !ambiguous)
            {
                return ProjectImplicitConversion{implicitOnly ? ProjectConversionKind::UserDefinedImplicit
                                                              : ProjectConversionKind::UserDefinedExplicit,
                                                 20 + bestPriority, std::string(sourceTypeKey),
                                                 std::string(targetTypeKey), bestCtor};
            }
        }
    }

    if (!selected.has_value())
    {
        return noConversion(sourceTypeKey, targetTypeKey);
    }
    return ProjectImplicitConversion{selectedKind, 20, std::string(sourceTypeKey), std::string(targetTypeKey),
                                     selected};
}

bool ProjectConversionClassifier::isReferenceType(std::string_view typeKey) const noexcept
{
    if (ProjectTypeConversion::isNativeCoreReference(typeKey))
    {
        return true;
    }
    const std::optional<std::size_t> type = inheritanceModel_.typeOrdinalForTypeKey(typeKey);
    return type.has_value() &&
           (inheritanceModel_.isClass(*type) || (interfaceModel_ != nullptr && interfaceModel_->isInterface(*type)));
}

bool ProjectConversionClassifier::isClassReferenceType(std::string_view typeKey) const noexcept
{
    const std::optional<std::size_t> type = inheritanceModel_.typeOrdinalForTypeKey(typeKey);
    return type.has_value() && inheritanceModel_.isClass(*type);
}
} // namespace nativesharp::frontend
