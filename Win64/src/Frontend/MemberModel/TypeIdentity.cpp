#include "nativesharp/Frontend/ProjectMemberModel.h"
#include "nativesharp/Frontend/ProjectNameLookup.h"
#include "../Internal/EnumInitializerResolver.h"
#include "../Internal/AnonymousMemberPromotionVisitState.h"
#include "../Internal/EnumValue.h"
#include "../Internal/EnumSuccessor.h"

#include "nativesharp/Language/AggregateSemantics.h"
#include "nativesharp/Language/CallableSemantics.h"
#include "nativesharp/Language/AbiSemantics.h"
#include "nativesharp/Language/TraitSemantics.h"
#include "nativesharp/Language/GenericSemantics.h"
#include "nativesharp/Language/CoroutineSemantics.h"
#include "nativesharp/Frontend/ProjectGenericModel.h"
#include "nativesharp/Compilation/ProjectGraph.h"

#include "nativesharp/Frontend/EnumUnderlyingType.h"
#include "nativesharp/Frontend/ProjectIntegerEvaluator.h"
#include "nativesharp/Frontend/PrecompiledMemberIdentityIndex.h"
#include "nativesharp/Frontend/ProjectTypeConversion.h"

#include "nativesharp/Diagnostics/DiagnosticEngine.h"
#include "nativesharp/Diagnostics/DiagnosticId.h"
#include "nativesharp/Diagnostics/DiagnosticSeverity.h"
#include "nativesharp/Lexer/TokenKind.h"

#include <algorithm>
#include <atomic>
#include <map>
#include <set>
#include <cctype>
#include <charconv>
#include <deque>
#include <filesystem>
#include <functional>
#include <limits>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <vector>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace nativesharp::frontend
{
std::optional<std::string> ProjectMemberModel::conditionalUnsafeThreadArgument(
    const NamedTypeDeclaration& declaration, std::string_view markerTypeKey, const ProjectNameLookup& nameLookup) const
{
    if (genericModel_ == nullptr || declaration.syntax == nullptr)
    {
        return std::nullopt;
    }
    const GenericSpecializationRecord* specialization = genericModel_->specializationForSyntax(declaration.syntax);
    if (specialization == nullptr || specialization->specializedSyntax != declaration.syntax ||
        specialization->typeArguments.size() != 1U ||
        specialization->templateOrdinal >= genericModel_->templates().size())
    {
        return std::nullopt;
    }
    const GenericTemplateRecord& original = genericModel_->templates()[specialization->templateOrdinal];
    if (specialization->templateSyntax != original.syntax || specialization->templateKey != original.canonicalKey)
    {
        return std::nullopt;
    }

    const auto identityFor = [&](const ast::TypeSyntax* syntax) -> std::optional<std::string_view>
    {
        if (syntax == nullptr || !syntax->range().isValid())
        {
            return std::nullopt;
        }
        std::optional<std::string_view> found;
        for (const GenericTemplateExternalTypeReference& reference : original.externalTypeReferences)
        {
            if (reference.range.begin() != syntax->range().begin() || reference.range.end() != syntax->range().end())
            {
                continue;
            }
            if (found.has_value() && *found != reference.typeKey)
            {
                return std::nullopt;
            }
            found = reference.typeKey;
        }
        return found;
    };
    if (!markerTypeKey.starts_with("type:"))
    {
        return std::nullopt;
    }
    const bool send = markerTypeKey.ends_with("::Send") || markerTypeKey.ends_with(".Send");
    const bool sync = markerTypeKey.ends_with("::Sync") || markerTypeKey.ends_with(".Sync");
    if (!send && !sync)
    {
        return std::nullopt;
    }
    const std::string prefix(markerTypeKey.substr(0, markerTypeKey.size() - 4U));
    const std::string sendKey = prefix + "Send";
    const std::string syncKey = prefix + "Sync";
    for (const ast::AstNode* extension : original.extensionSyntaxes)
    {
        if (extension == nullptr || !extension->isUnsafe() || !extension->children().empty() ||
            extension->genericConstraints().size() != 1U || original.parameters.size() != 1U)
        {
            continue;
        }
        const auto implemented = identityFor(extension->typeSyntax());
        if (!implemented.has_value() || *implemented != markerTypeKey)
        {
            continue;
        }
        const ast::GenericConstraintClause& clause = extension->genericConstraints().front();
        if (clause.parameterName != original.parameters.front() || clause.typeConstraints.size() != 2U ||
            clause.requiresClass || clause.requiresValueType || clause.requiresDefaultConstructor ||
            clause.requiresCopy || clause.requiresMove || clause.requiresTrackedLifetime || clause.requiresUnmanaged ||
            clause.requiresNotNull || clause.requiresRefLike || clause.equalityConstraint != nullptr ||
            clause.associatedProjection != nullptr)
        {
            continue;
        }
        const auto first = identityFor(clause.typeConstraints[0]);
        const auto second = identityFor(clause.typeConstraints[1]);
        if (!first.has_value() || !second.has_value() ||
            !((*first == sendKey && *second == syncKey) || (*first == syncKey && *second == sendKey)))
        {
            continue;
        }
        const std::string& argument = specialization->typeArguments.front();
        if (argument.starts_with("type:") || argument.starts_with("builtin:"))
        {
            return argument;
        }

        // A nested generic argument can be stored as its original spelling.
        // Resolve it only through a binding to this exact specialization and
        // the original TypeSyntax preserved by rewriteSpecializedSyntax.
        std::optional<std::string> resolved;
        for (const TypeNameBinding& binding : nameLookup.bindings())
        {
            if (!binding.targetTypeOrdinal.has_value() || binding.syntax == nullptr ||
                nameLookup.typeForOrdinal(*binding.targetTypeOrdinal) != &declaration ||
                !specialization->instantiationRange.isValid() ||
                binding.syntax->range().begin() != specialization->instantiationRange.begin() ||
                binding.syntax->range().end() != specialization->instantiationRange.end())
            {
                continue;
            }
            const auto arguments = genericModel_->rewrittenTypeArguments(binding.syntax);
            if (arguments.size() != 1U || arguments.front() == nullptr)
            {
                continue;
            }
            const ast::TypeSyntax* argumentSyntax = arguments.front();
            std::string key;
            if (const NamedTypeDeclaration* bound = nameLookup.resolvedDeclaration(argumentSyntax); bound != nullptr)
            {
                key = "type:" + bound->identity.key();
            }
            else if (lexer::isBuiltinTypeKeyword(argumentSyntax->baseTokenKind()) &&
                     argumentSyntax->modifiers().empty())
            {
                key = "builtin:" + argumentSyntax->baseName();
            }
            else if (const std::string* identity = genericModel_->resolvedTypeIdentity(argumentSyntax);
                     identity != nullptr && identity->starts_with("generic:") && argumentSyntax->modifiers().empty())
            {
                const std::string_view specializationKey = std::string_view(*identity).substr(8U);
                const auto inner = std::ranges::find_if(genericModel_->specializations(),
                                                        [&](const GenericSpecializationRecord& record)
                                                        {
                                                            return record.specializationKey == specializationKey;
                                                        });
                if (inner == genericModel_->specializations().end() || inner->specializedSyntax == nullptr)
                {
                    continue;
                }
                const auto named = std::ranges::find_if(nameLookup.namedTypes(),
                                                        [&](const NamedTypeDeclaration& candidate)
                                                        {
                                                            return candidate.syntax == inner->specializedSyntax;
                                                        });
                if (named == nameLookup.namedTypes().end())
                {
                    continue;
                }
                key = "type:" + named->identity.key();
            }
            else
            {
                continue;
            }
            if (resolved.has_value() && *resolved != key)
            {
                return std::nullopt;
            }
            resolved = std::move(key);
        }
        return resolved;
    }
    return std::nullopt;
}

const std::string* ProjectMemberModel::resolvedGenericTypeIdentity(const ast::TypeSyntax* syntax) const
{
    // NS304-T08-F06: an OPEN generic reference (`Box<T>` with a still-present type argument) carries
    // its recorded identity from the generic model; use it instead of failing name resolution.
    if (genericModel_ == nullptr || syntax->typeArguments().empty())
    {
        return nullptr;
    }
    const std::string* identity = genericModel_->resolvedTypeIdentity(syntax);
    return identity != nullptr && !identity->empty() ? identity : nullptr;
}

std::string ProjectMemberModel::canonicalFunctionTypeKey(const ast::TypeSyntax* syntax,
                                                         const ProjectNameLookup& nameLookup) const
{
    language::FunctionType function;
    function.carrier = syntax->functionCarrier() == ast::FunctionTypeCarrierSyntaxKind::Pointer
                           ? language::FunctionCarrier::Pointer
                           : language::FunctionCarrier::Reference;
    switch (syntax->functionCallingConvention())
    {
    case ast::FunctionCallingConventionSyntaxKind::NativeSharp:
        function.callingConvention = language::CallingConvention::NativeSharp;
        break;
    case ast::FunctionCallingConventionSyntaxKind::C:
        function.callingConvention = language::CallingConvention::C;
        break;
    case ast::FunctionCallingConventionSyntaxKind::StdCall:
        function.callingConvention = language::CallingConvention::StdCall;
        break;
    case ast::FunctionCallingConventionSyntaxKind::FastCall:
        function.callingConvention = language::CallingConvention::FastCall;
        break;
    case ast::FunctionCallingConventionSyntaxKind::VectorCall:
        function.callingConvention = language::CallingConvention::VectorCall;
        break;
    case ast::FunctionCallingConventionSyntaxKind::Win64:
        function.callingConvention = language::CallingConvention::Win64;
        break;
    case ast::FunctionCallingConventionSyntaxKind::SysV:
        function.callingConvention = language::CallingConvention::SysV;
        break;
    case ast::FunctionCallingConventionSyntaxKind::RegCall:
        function.callingConvention = language::CallingConvention::RegCall;
        break;
    case ast::FunctionCallingConventionSyntaxKind::PreserveMost:
        function.callingConvention = language::CallingConvention::PreserveMost;
        break;
    case ast::FunctionCallingConventionSyntaxKind::PreserveAll:
        function.callingConvention = language::CallingConvention::PreserveAll;
        break;
    case ast::FunctionCallingConventionSyntaxKind::PreserveNone:
        function.callingConvention = language::CallingConvention::PreserveNone;
        break;
    // T19-028. / T19-028.
    case ast::FunctionCallingConventionSyntaxKind::Swift:
        function.callingConvention = language::CallingConvention::Swift;
        break;
    case ast::FunctionCallingConventionSyntaxKind::SwiftAsync:
        function.callingConvention = language::CallingConvention::SwiftAsync;
        break;
    case ast::FunctionCallingConventionSyntaxKind::IntelOclBicc:
        function.callingConvention = language::CallingConvention::IntelOclBicc;
        break;
    }
    function.parameters.reserve(syntax->typeArguments().size());
    for (const ast::TypeSyntax* parameter : syntax->typeArguments())
    {
        function.parameters.push_back(canonicalTypeKey(parameter, nameLookup));
    }
    // EN: T08-002: a C callback typedef marks `volatile T*` parameters and results on the syntax.
    //     The structural identity keeps that qualification so that conversions and indirect calls
    //     can check it instead of discarding it.
    // ES: T08-002: un typedef de callback C marca en la sintaxis los parámetros y resultados
    //     `volatile T*`. La identidad estructural conserva esa calificación para que las conversiones
    //     y las llamadas indirectas puedan comprobarla en lugar de descartarla.
    for (const ast::TypeSyntax* parameter : syntax->typeArguments())
    {
        function.parameterPointeeVolatile.push_back(parameter != nullptr && parameter->isPointeeVolatile());
    }
    function.resultPointeeVolatile =
        syntax->functionReturnType() != nullptr && syntax->functionReturnType()->isPointeeVolatile();
    // EN: `const` pointees are kept the same way (T08-002). ES: Los datos apuntados `const` se conservan igual.
    for (const ast::TypeSyntax* parameter : syntax->typeArguments())
    {
        function.parameterPointeeReadonly.push_back(parameter != nullptr && parameter->isPointeeConst());
    }
    function.resultPointeeReadonly =
        syntax->functionReturnType() != nullptr && syntax->functionReturnType()->isPointeeConst();
    // C1-02: intermediate pointer level qualifiers, kept only when some level has one. / Calificadores de niveles
    //     intermedios, guardados solo si algun nivel tiene uno.
    for (const ast::TypeSyntax* parameter : syntax->typeArguments())
    {
        function.parameterPointerLevelQualifiers.push_back(parameter != nullptr ? parameter->pointerLevelQualifiers()
                                                                                : 0U);
    }
    if (std::all_of(function.parameterPointerLevelQualifiers.begin(), function.parameterPointerLevelQualifiers.end(),
                    [](std::uint8_t mask)
                    {
                        return mask == 0U;
                    }))
    {
        function.parameterPointerLevelQualifiers.clear();
    }
    function.resultPointerLevelQualifiers =
        syntax->functionReturnType() != nullptr ? syntax->functionReturnType()->pointerLevelQualifiers() : 0U;
    // C3-02: the N of narrow C `_BitInt(N)` positions, kept only when some position has one. / El N de las
    //     posiciones `_BitInt(N)` C estrechas, guardado solo si alguna lo tiene.
    for (const ast::TypeSyntax* parameter : syntax->typeArguments())
    {
        function.parameterBitIntWidths.push_back(parameter != nullptr ? parameter->cppBitIntWidth() : 0U);
    }
    if (std::all_of(function.parameterBitIntWidths.begin(), function.parameterBitIntWidths.end(),
                    [](std::uint8_t width)
                    {
                        return width == 0U;
                    }))
    {
        function.parameterBitIntWidths.clear();
    }
    function.resultBitIntWidth =
        syntax->functionReturnType() != nullptr ? syntax->functionReturnType()->cppBitIntWidth() : 0U;
    function.result = canonicalTypeKey(syntax->functionReturnType(), nameLookup);
    function.errorType = syntax->functionErrorType() == nullptr
                             ? std::string{}
                             : canonicalTypeKey(syntax->functionErrorType(), nameLookup);
    function.lifetime = syntax->functionLifetimeName();
    function.variadic = syntax->functionIsVariadic();
    function.isUnsafe = syntax->functionIsUnsafe();
    function.isNoHeap = syntax->functionIsNoHeap();
    function.isAsync = syntax->functionIsAsync();
    function.nullable = syntax->functionIsNullable();
    return language::functionTypeIdentity(function);
}

std::string ProjectMemberModel::canonicalTupleTypeKey(const ast::TypeSyntax* syntax,
                                                      const ProjectNameLookup& nameLookup) const
{
    std::vector<language::TupleElement> elements;
    elements.reserve(syntax->typeArguments().size());
    for (std::size_t index = 0; index < syntax->typeArguments().size(); ++index)
    {
        elements.push_back(language::TupleElement{
            canonicalTypeKey(syntax->typeArguments()[index], nameLookup),
            index < syntax->tupleElementNames().size() ? syntax->tupleElementNames()[index] : std::string{}});
    }
    return language::tupleIdentity(elements);
}

std::string ProjectMemberModel::canonicalPortableSimdTypeKey(const ast::TypeSyntax* syntax,
                                                             const ProjectNameLookup& nameLookup) const
{
    std::string markerType;
    std::string markerValue;
    std::size_t laneCount = 0;
    const bool marker =
        language::parseConstGenericArgumentMarker(syntax->typeArguments()[1]->baseName(), markerType, markerValue);
    if (marker)
    {
        const auto parsed = std::from_chars(markerValue.data(), markerValue.data() + markerValue.size(), laneCount);
        if (parsed.ec == std::errc{} && parsed.ptr == markerValue.data() + markerValue.size())
        {
            std::string error;
            const auto type = language::portableSimdType(canonicalTypeKey(syntax->typeArguments()[0], nameLookup),
                                                         laneCount, syntax->baseName() == "mask", error);
            if (type.has_value())
            {
                return language::portableSimdTypeIdentity(*type);
            }
        }
    }
    return "invalid-simd:" + syntax->baseName();
}

std::string ProjectMemberModel::canonicalNamedTypeKey(const ast::TypeSyntax* syntax,
                                                      const ProjectNameLookup& nameLookup) const
{
    if (syntax->baseName() == "Future" && syntax->typeArguments().size() == 1)
    {
        // NS304-T05-F09: `Future<T>` is the opaque, nameable future surface. It maps to the
        // internal `future:<T>` type key (the non-throwing future).
        return language::futureTypeKey(canonicalTypeKey(syntax->typeArguments()[0], nameLookup));
    }
    if (syntax->baseName() == "Future" && syntax->typeArguments().size() == 2)
    {
        return language::futureTypeKey(canonicalTypeKey(syntax->typeArguments()[0], nameLookup),
                                       canonicalTypeKey(syntax->typeArguments()[1], nameLookup));
    }
    if (syntax->baseName() == "Iterator" && syntax->typeArguments().size() == 1)
    {
        // NS304-T06-F02: `Iterator<T>` is the opaque, nameable generator iterator surface. It maps
        // to the internal `iterator:<T>` type key; T is the item type of every yield.
        return language::iteratorTypeKey(canonicalTypeKey(syntax->typeArguments()[0], nameLookup));
    }
    if (syntax->baseName() == "Iterator" && syntax->typeArguments().size() == 2)
    {
        // NS304-T06-F07: `Iterator<T,E>` carries the generator's error type (iterator:<T>|<E>).
        return language::iteratorTypeKey(canonicalTypeKey(syntax->typeArguments()[0], nameLookup),
                                         canonicalTypeKey(syntax->typeArguments()[1], nameLookup));
    }
    if (syntax->baseName() == "AsyncIterator" && syntax->typeArguments().size() == 2)
    {
        // NS304-T07-F01: `AsyncIterator<T,E>` is the opaque, nameable async-stream iterator. It maps
        // to `async-iterator:<T>|<E>`; T is the item, E the error.
        return language::asyncIteratorTypeKey(canonicalTypeKey(syntax->typeArguments()[0], nameLookup),
                                              canonicalTypeKey(syntax->typeArguments()[1], nameLookup));
    }
    if (lexer::isBuiltinTypeKeyword(syntax->baseTokenKind()) ||
        (syntax->baseName() == "decimal" && syntax->typeArguments().empty()))
    {
        return "builtin:" + syntax->baseName();
    }
    if (const NamedTypeDeclaration* declaration = nameLookup.resolvedDeclaration(syntax); declaration != nullptr)
    {
        return "type:" + declaration->identity.key();
    }

    // NS304-T08-F06: a specialized clone's receiver (`Box__g1__I__...`) materialized late may
    // not carry a name-lookup binding; resolve it by its mangled terminal name.
    for (const NamedTypeDeclaration& declaration : nameLookup.namedTypes())
    {
        if (declaration.identity.key().ends_with(syntax->baseName()))
        {
            return "type:" + declaration.identity.key();
        }
    }
    return "unresolved:" + syntax->baseName();
}

void ProjectMemberModel::appendCanonicalTypeModifier(std::string& result, const ast::TypeModifierSyntax& modifier) const
{
    if (modifier.kind == ast::TypeModifierSyntaxKind::Pointer)
    {
        result += "*";
    }
    else if (modifier.kind == ast::TypeModifierSyntaxKind::DynamicArray)
    {
        result += "[]";
    }
    else if (modifier.kind == ast::TypeModifierSyntaxKind::RangeArray)
    {
        result.push_back('[');
        if (modifier.arrayRank >= 2)
        {
            result.append(modifier.arrayRank - 1, ',');
        }
        result.push_back(']');
    }
    else if (modifier.kind == ast::TypeModifierSyntaxKind::FlexibleArray)
    {
        result += "[*]";
    }
    else if (modifier.kind == ast::TypeModifierSyntaxKind::IncompleteArray)
    {
        result += "[?]";
    }
    else
    {
        // C2.1 "fixed arrays": the canonical key carries the COUNT ITSELF -- "builtin:float[4]"
        // -- so every later stage can read the element type and the element count straight off
        // the key. Before this it carried an opaque fingerprint of the count's SYNTAX
        // ("builtin:float[38:4:3:4]"), which nothing downstream could interpret; that is why
        // the type parsed and laid out correctly but indexing such a field never lowered.
        // The fingerprint stays as the fallback for a NON-constant count, which is an error
        // the layout model reports with its own diagnostic -- keeping two declarations with
        // different bad counts distinguishable while that error is being reported.
        if (const std::optional<std::uint64_t> count = evaluateConstantArrayCount(modifier.arrayCount);
            count.has_value())
        {
            result += "[" + std::to_string(*count) + "]";
        }
        else
        {
            result += "[" + syntaxFingerprint(modifier.arrayCount) + "]";
        }
    }
}

void ProjectMemberModel::appendCanonicalTypeModifiers(std::string& result, const ast::TypeSyntax* syntax) const
{
    for (const ast::TypeModifierSyntax& modifier : syntax->modifiers())
    {
        appendCanonicalTypeModifier(result, modifier);
    }
}

void ProjectMemberModel::applyCanonicalReferenceQualifier(std::string& result, const ast::TypeSyntax* syntax)
{
    // NS304-T06-F05: `ref T` / `ref mut T` — the item-by-reference qualifier prefixes the key.
    if (syntax->referenceQualifier() == ast::ReferenceQualifierSyntaxKind::Ref)
    {
        result = "ref:" + result;
    }
    else if (syntax->referenceQualifier() == ast::ReferenceQualifierSyntaxKind::RefMut)
    {
        result = "refmut:" + result;
    }
}

std::string ProjectMemberModel::canonicalTypeKey(const ast::TypeSyntax* syntax,
                                                 const ProjectNameLookup& nameLookup) const
{
    if (syntax == nullptr)
    {
        return "<missing-type>";
    }
    if (const std::string* identity = resolvedGenericTypeIdentity(syntax))
    {
        return *identity;
    }
    std::string result;
    if (syntax->isFunction())
    {
        result = canonicalFunctionTypeKey(syntax, nameLookup);
    }
    else if (syntax->isTuple())
    {
        result = canonicalTupleTypeKey(syntax, nameLookup);
    }
    else if ((syntax->baseName() == "simd" || syntax->baseName() == "mask") && syntax->typeArguments().size() == 2)
    {
        result = canonicalPortableSimdTypeKey(syntax, nameLookup);
    }
    else
    {
        result = canonicalNamedTypeKey(syntax, nameLookup);
    }
    appendCanonicalTypeModifiers(result, syntax);
    applyCanonicalReferenceQualifier(result, syntax);
    return result;
}

std::string ProjectMemberModel::canonicalGenericArgumentKey(std::string_view spelling,
                                                            const ProjectNameLookup& nameLookup)
{
    if (spelling.starts_with("builtin:") || spelling.starts_with("type:"))
    {
        return std::string(spelling);
    }

    constexpr std::pair<std::string_view, std::string_view> builtins[] = {
        {"void", "builtin:void"},     {"bool", "builtin:bool"},   {"sbyte", "builtin:sbyte"},
        {"byte", "builtin:byte"},     {"char", "builtin:char"},   {"short", "builtin:short"},
        {"ushort", "builtin:ushort"}, {"int", "builtin:int"},     {"uint", "builtin:uint"},
        {"long", "builtin:long"},     {"ulong", "builtin:ulong"}, {"nint", "builtin:nint"},
        {"nuint", "builtin:nuint"},   {"half", "builtin:half"},   {"i128", "builtin:i128"},
        {"u128", "builtin:u128"},     {"float", "builtin:float"}, {"double", "builtin:double"},
        {"string", "builtin:string"}};
    for (const auto& [name, key] : builtins)
    {
        if (spelling == name)
        {
            return std::string(key);
        }
    }

    for (const std::string_view suffix : {std::string_view("[]"), std::string_view("*")})
    {
        if (!spelling.ends_with(suffix))
        {
            continue;
        }
        const std::string base =
            canonicalGenericArgumentKey(spelling.substr(0, spelling.size() - suffix.size()), nameLookup);
        return base.starts_with("unresolved:") ? base : base + std::string(suffix);
    }

    const NamedTypeDeclaration* shortMatch = nullptr;
    bool ambiguousShortMatch = false;
    for (const NamedTypeDeclaration& type : nameLookup.namedTypes())
    {
        if (type.identity.key() == spelling || type.identity.fullyQualifiedName() == spelling)
        {
            return "type:" + type.identity.key();
        }
        if (type.identity.name() == spelling)
        {
            if (shortMatch != nullptr)
            {
                ambiguousShortMatch = true;
            }
            else
            {
                shortMatch = &type;
            }
        }
    }
    return shortMatch != nullptr && !ambiguousShortMatch ? "type:" + shortMatch->identity.key()
                                                         : "unresolved:" + std::string(spelling);
}

// C2.1 "fixed arrays". Moved here from ProjectObjectLayoutModel (which now delegates) so the
// compiler has ONE definition of what counts as a constant array count -- the canonical type key
// and the object layout must agree about it, or a field's key and its size would describe
// different arrays.
namespace
{
// EN: L-027. The named integer constants an array count may use (`int[MAX_BONE_INFLUENCE]`,
//     `int[Defines.MAX_BONE_INFLUENCE]`), already evaluated to their values so no syntax pointer outlives its
//     compilation. Installed by ProjectMemberModel::build; a name declared with different values in several places
//     stays unresolved unqualified (`ambiguous`).
// ES: L-027. Las constantes enteras con nombre que puede usar el tamano de un arreglo, ya evaluadas a sus valores
//     para que ningun puntero de sintaxis sobreviva a su compilacion. Las instala ProjectMemberModel::build; un
//     nombre declarado con valores distintos en varios lugares queda sin resolver sin calificar (`ambiguous`).
struct ArrayCountNames
{
    std::map<std::string, std::uint64_t, std::less<>> simple;
    std::set<std::string, std::less<>> ambiguous;
    std::map<std::string, std::uint64_t, std::less<>> qualified;
    // L-021: the literal initializer of each named constant, for default arguments (`float yaw = YAW`); valid
    //     while the compilation that installed it owns the syntax. / El inicializador literal de cada constante.
    std::map<std::string, const ast::AstNode*, std::less<>> literalSimple;
    std::set<std::string, std::less<>> literalAmbiguous;
    std::map<std::string, const ast::AstNode*, std::less<>> literalQualified;
    // EN: SD1. `-PI` / `+PI` over a named numeric constant: the signed literal node built for it, once per literal and
    //     sign. / ES: SD1. El nodo de literal con signo que se construye para `-PI` / `+PI`, uno por literal y signo.
    mutable std::mutex signedLiteralsMutex;
    mutable std::map<std::pair<const ast::AstNode*, int>, std::unique_ptr<ast::AstNode>> signedLiterals;
    // AC1: an array dimension inside a type that names one of that type's own constants, with its value. Several
    //     types may declare a constant of the same name with different values, which leaves the simple name
    //     ambiguous project-wide; inside the type the name is its own constant.
    std::unordered_map<const ast::AstNode*, std::uint64_t> scopedDimensions;
};

// AC1: records each array dimension of `type` (and of the type arguments, element types and function return
//     types it contains) that names one of `constants`.
void recordScopedDimensions(const ast::TypeSyntax* type, const std::map<std::string, std::uint64_t>& constants,
                            std::unordered_map<const ast::AstNode*, std::uint64_t>& dimensions)
{
    if (type == nullptr)
    {
        return;
    }
    for (const ast::TypeModifierSyntax& modifier : type->modifiers())
    {
        const ast::AstNode* count = modifier.arrayCount;
        if (count == nullptr || count->kind() != ast::AstNodeKind::IdentifierExpression)
        {
            continue;
        }
        const auto constant = constants.find(std::string(count->text()));
        if (constant != constants.end())
        {
            dimensions.emplace(count, constant->second);
        }
    }
    for (const ast::TypeSyntax* argument : type->typeArguments())
    {
        recordScopedDimensions(argument, constants, dimensions);
    }
    recordScopedDimensions(type->functionReturnType(), constants, dimensions);
}

bool literalDefaultSyntax(const ast::AstNode* node)
{
    if (node == nullptr)
    {
        return false;
    }
    const auto kind = node->kind();
    if (kind == ast::AstNodeKind::IntegerLiteralExpression || kind == ast::AstNodeKind::FloatingLiteralExpression ||
        kind == ast::AstNodeKind::CharacterLiteralExpression || kind == ast::AstNodeKind::StringLiteralExpression ||
        kind == ast::AstNodeKind::BooleanLiteralExpression || kind == ast::AstNodeKind::NullLiteralExpression)
    {
        return true;
    }
    return kind == ast::AstNodeKind::UnaryExpression &&
           (node->tokenKind() == lexer::TokenKind::Plus || node->tokenKind() == lexer::TokenKind::Minus) &&
           node->first() != nullptr &&
           (node->first()->kind() == ast::AstNodeKind::IntegerLiteralExpression ||
            node->first()->kind() == ast::AstNodeKind::FloatingLiteralExpression);
}

std::atomic<const ArrayCountNames*> installedArrayCountNames{nullptr};
std::mutex installedArrayCountNamesMutex;
std::unique_ptr<ArrayCountNames> ownedArrayCountNames;

std::string arrayCountQualifier(const ast::AstNode* expression)
{
    if (expression == nullptr)
    {
        return {};
    }
    if (expression->kind() == ast::AstNodeKind::IdentifierExpression)
    {
        return expression->text();
    }
    if (expression->kind() != ast::AstNodeKind::MemberExpression)
    {
        return {};
    }
    const std::string left = arrayCountQualifier(expression->first());
    return left.empty() ? std::string{} : left + "." + expression->text();
}

std::optional<std::uint64_t> namedArrayCount(const ast::AstNode* expression)
{
    const ArrayCountNames* names = installedArrayCountNames.load(std::memory_order_acquire);
    if (names == nullptr)
    {
        return std::nullopt;
    }
    if (const auto scoped = names->scopedDimensions.find(expression); scoped != names->scopedDimensions.end())
    {
        return scoped->second;
    }
    if (expression->kind() == ast::AstNodeKind::IdentifierExpression)
    {
        if (names->ambiguous.contains(expression->text()))
        {
            return std::nullopt;
        }
        const auto found = names->simple.find(expression->text());
        return found == names->simple.end() ? std::nullopt : std::optional<std::uint64_t>(found->second);
    }
    const std::string qualified = arrayCountQualifier(expression);
    if (qualified.empty())
    {
        return std::nullopt;
    }
    const auto found = names->qualified.find(qualified);
    return found == names->qualified.end() ? std::nullopt : std::optional<std::uint64_t>(found->second);
}
} // namespace

void ProjectMemberModel::installConstantArrayCountNames(const ProjectNameLookup& nameLookup)
{
    struct Entry
    {
        std::vector<std::string> keys;
        std::string simpleName;
        const ast::AstNode* initializer = nullptr;
        std::optional<std::uint64_t> value;
    };

    std::vector<Entry> entries;
    for (const auto& state : nameLookup.namespaceStates())
    {
        if (!state.isConst || state.syntax == nullptr || state.syntax->first() == nullptr)
        {
            continue;
        }
        Entry entry;
        entry.simpleName = state.name;
        entry.initializer = state.syntax->first();
        if (!state.namespaceName.empty())
        {
            entry.keys.push_back(state.namespaceName + "." + state.name);
            const auto dot = state.namespaceName.rfind('.');
            if (dot != std::string::npos)
            {
                entry.keys.push_back(state.namespaceName.substr(dot + 1) + "." + state.name);
            }
        }
        entries.push_back(std::move(entry));
    }
    for (const auto& type : nameLookup.namedTypes())
    {
        if (type.syntax == nullptr)
        {
            continue;
        }
        for (const ast::AstNode* member : type.syntax->children())
        {
            if (member == nullptr || member->kind() != ast::AstNodeKind::FieldDeclaration ||
                !member->hasModifier(lexer::TokenKind::KwConst) || member->first() == nullptr)
            {
                continue;
            }
            Entry entry;
            entry.simpleName = member->text();
            entry.initializer = member->first();
            entry.keys.push_back(type.identity.name() + "." + member->text());
            entry.keys.push_back(type.identity.fullyQualifiedName() + "." + member->text());
            entries.push_back(std::move(entry));
        }
    }
    // A constant may use another (`const int B = A + 1;`): evaluate in passes until nothing new resolves.
    // Una constante puede usar otra: se evalua por pasadas hasta que nada nuevo se resuelve.
    std::lock_guard<std::mutex> installLock(installedArrayCountNamesMutex);
    auto names = std::make_unique<ArrayCountNames>();
    for (bool progress = true; progress;)
    {
        progress = false;
        installedArrayCountNames.store(names.get(), std::memory_order_release);
        auto next = std::make_unique<ArrayCountNames>();
        for (auto& entry : entries)
        {
            if (!entry.value)
            {
                entry.value = evaluateConstantArrayCount(entry.initializer);
            }
            if (!entry.value)
            {
                continue;
            }
            for (const auto& key : entry.keys)
            {
                next->qualified.emplace(key, *entry.value);
            }
            if (next->ambiguous.contains(entry.simpleName))
            {
                continue;
            }
            const auto [where, inserted] = next->simple.emplace(entry.simpleName, *entry.value);
            if (!inserted && where->second != *entry.value)
            {
                next->simple.erase(where);
                next->ambiguous.insert(entry.simpleName);
            }
        }
        for (const auto& entry : entries)
        {
            if (!literalDefaultSyntax(entry.initializer))
            {
                continue;
            }
            for (const auto& key : entry.keys)
            {
                next->literalQualified.emplace(key, entry.initializer);
            }
            if (next->literalAmbiguous.contains(entry.simpleName))
            {
                continue;
            }
            const auto [where, inserted] = next->literalSimple.emplace(entry.simpleName, entry.initializer);
            if (!inserted && where->second != entry.initializer)
            {
                next->literalSimple.erase(where);
                next->literalAmbiguous.insert(entry.simpleName);
            }
        }
        progress = next->simple.size() + next->qualified.size() > names->simple.size() + names->qualified.size();
        installedArrayCountNames.store(next.get(), std::memory_order_release);
        names = std::move(next);
    }
    // AC1: inside a type, an array dimension that names one of the type's own constants takes that constant's
    //     value, whatever other types declare under the same name. Nested types are walked as their own scope.
    std::unordered_set<const ast::AstNode*> typeSyntaxes;
    for (const auto& type : nameLookup.namedTypes())
    {
        if (type.syntax != nullptr)
        {
            typeSyntaxes.insert(type.syntax);
        }
    }
    for (const auto& type : nameLookup.namedTypes())
    {
        if (type.syntax == nullptr)
        {
            continue;
        }
        std::map<std::string, std::uint64_t> constants;
        for (const ast::AstNode* member : type.syntax->children())
        {
            if (member == nullptr || member->kind() != ast::AstNodeKind::FieldDeclaration ||
                !member->hasModifier(lexer::TokenKind::KwConst) || member->first() == nullptr)
            {
                continue;
            }
            if (const auto value = evaluateConstantArrayCount(member->first()))
            {
                constants.emplace(std::string(member->text()), *value);
            }
        }
        if (constants.empty())
        {
            continue;
        }
        std::vector<const ast::AstNode*> pending{type.syntax};
        while (!pending.empty())
        {
            const ast::AstNode* node = pending.back();
            pending.pop_back();
            if (node == nullptr || (node != type.syntax && typeSyntaxes.contains(node)))
            {
                continue;
            }
            recordScopedDimensions(node->typeSyntax(), constants, names->scopedDimensions);
            for (const ast::AstNode* child : {node->first(), node->second(), node->third()})
            {
                pending.push_back(child);
            }
            for (const ast::AstNode* child : node->children())
            {
                pending.push_back(child);
            }
        }
    }
    installedArrayCountNames.store(names.get(), std::memory_order_release);
    ownedArrayCountNames = std::move(names);
}

const ast::AstNode* ProjectMemberModel::resolveNamedDefaultValue(const ast::AstNode* syntax)
{
    // EN: L-021. A default argument that names a constant whose initializer is a literal (`float yaw = YAW` with
    //     `const float YAW = -90.0f;`) is that literal, so validation, lowering and NSMETA keep handling literals.
    // ES: L-021. Un argumento predeterminado que nombra una constante cuyo inicializador es un literal es ese
    //     literal, asi la validacion, la bajada y NSMETA siguen manejando literales.
    const ArrayCountNames* names = installedArrayCountNames.load(std::memory_order_acquire);
    if (syntax == nullptr || names == nullptr)
    {
        return syntax;
    }
    // EN: SD1. A sign over a named numeric constant (`double minTheta = -PI` of BussIK's Node, PI a `const double`) is
    //     the signed literal, as a written `-3.14...` would be.
    // ES: SD1. Un signo sobre una constante numerica con nombre es el literal con signo, como un `-3.14...` escrito.
    if (syntax->kind() == ast::AstNodeKind::UnaryExpression &&
        (syntax->tokenKind() == lexer::TokenKind::Minus || syntax->tokenKind() == lexer::TokenKind::Plus) &&
        syntax->first() != nullptr)
    {
        const ast::AstNode* operand = resolveNamedDefaultValue(syntax->first());
        if (operand == syntax->first() || operand == nullptr ||
            (operand->kind() != ast::AstNodeKind::IntegerLiteralExpression &&
             operand->kind() != ast::AstNodeKind::FloatingLiteralExpression))
        {
            return syntax;
        }
        const std::lock_guard lock(names->signedLiteralsMutex);
        auto& slot = names->signedLiterals[{operand, syntax->tokenKind() == lexer::TokenKind::Minus ? -1 : 1}];
        if (!slot)
        {
            slot = std::make_unique<ast::AstNode>(ast::AstNodeKind::UnaryExpression, syntax->range());
            slot->setTokenKind(syntax->tokenKind());
            slot->setFirst(const_cast<ast::AstNode*>(operand));
        }
        return slot.get();
    }
    if (syntax->kind() == ast::AstNodeKind::IdentifierExpression)
    {
        if (names->literalAmbiguous.contains(syntax->text()))
        {
            return syntax;
        }
        const auto found = names->literalSimple.find(syntax->text());
        return found == names->literalSimple.end() ? syntax : found->second;
    }
    if (syntax->kind() != ast::AstNodeKind::MemberExpression)
    {
        return syntax;
    }
    const auto found = names->literalQualified.find(arrayCountQualifier(syntax));
    return found == names->literalQualified.end() ? syntax : found->second;
}

std::optional<std::uint64_t> ProjectMemberModel::evaluateConstantArrayCount(const ast::AstNode* expression) noexcept
{
    if (expression == nullptr)
    {
        return std::nullopt;
    }
    if (expression->kind() == ast::AstNodeKind::IdentifierExpression ||
        expression->kind() == ast::AstNodeKind::MemberExpression)
    {
        return namedArrayCount(expression);
    }
    if (expression->kind() == ast::AstNodeKind::IntegerLiteralExpression ||
        expression->kind() == ast::AstNodeKind::CharacterLiteralExpression)
    {
        return expression->integerValue();
    }
    if (expression->kind() == ast::AstNodeKind::UnaryExpression)
    {
        const std::optional<std::uint64_t> operand = evaluateConstantArrayCount(expression->first());
        if (!operand.has_value())
        {
            return std::nullopt;
        }
        switch (expression->tokenKind())
        {
        case lexer::TokenKind::Plus:
            return operand;
        case lexer::TokenKind::Tilde:
            return ~*operand;
        case lexer::TokenKind::Minus:
            return *operand == 0 ? std::optional<std::uint64_t>(0) : std::nullopt;
        default:
            return std::nullopt;
        }
    }
    if (expression->kind() != ast::AstNodeKind::BinaryExpression)
    {
        return std::nullopt;
    }
    const std::optional<std::uint64_t> left = evaluateConstantArrayCount(expression->first());
    const std::optional<std::uint64_t> right = evaluateConstantArrayCount(expression->second());
    if (!left.has_value() || !right.has_value())
    {
        return std::nullopt;
    }
    switch (expression->tokenKind())
    {
    case lexer::TokenKind::Plus:
        return (*left > (std::numeric_limits<std::uint64_t>::max)() - *right)
                   ? std::nullopt
                   : std::optional<std::uint64_t>(*left + *right);
    case lexer::TokenKind::Minus:
        return *left >= *right ? std::optional<std::uint64_t>(*left - *right) : std::nullopt;
    case lexer::TokenKind::Star:
        if (*left != 0 && *right > (std::numeric_limits<std::uint64_t>::max)() / *left)
        {
            return std::nullopt;
        }
        return *left * *right;
    case lexer::TokenKind::Slash:
        return *right == 0 ? std::nullopt : std::optional<std::uint64_t>(*left / *right);
    case lexer::TokenKind::Percent:
        return *right == 0 ? std::nullopt : std::optional<std::uint64_t>(*left % *right);
    case lexer::TokenKind::LessLess:
        return *right >= 64 ? std::nullopt : std::optional<std::uint64_t>(*left << *right);
    case lexer::TokenKind::GreaterGreater:
        return *right >= 64 ? std::nullopt : std::optional<std::uint64_t>(*left >> *right);
    case lexer::TokenKind::Amp:
        return *left & *right;
    case lexer::TokenKind::Pipe:
        return *left | *right;
    case lexer::TokenKind::Caret:
        return *left ^ *right;
    default:
        return std::nullopt;
    }
}

namespace
{
// "builtin:float[4]" -> the position of the '[' that opens the trailing fixed-array suffix, or
// npos when the key does not end in one. A DYNAMIC array key ends in "[]" and is deliberately not
// a fixed array: it is a heap object with a length header, not inline storage.
std::size_t fixedArraySuffixStart(std::string_view typeKey) noexcept
{
    if (typeKey.size() < 3 || typeKey.back() != ']')
    {
        return std::string_view::npos;
    }
    const std::size_t open = typeKey.rfind('[');
    if (open == std::string_view::npos || open + 1 >= typeKey.size() - 1)
    {
        return std::string_view::npos;
    }
    for (std::size_t index = open + 1; index + 1 < typeKey.size(); ++index)
    {
        if (std::isdigit(static_cast<unsigned char>(typeKey[index])) == 0)
        {
            return std::string_view::npos;
        }
    }
    return open;
}
} // namespace

std::optional<std::string> ProjectMemberModel::fixedArrayElementTypeKey(std::string_view typeKey)
{
    const std::size_t open = fixedArraySuffixStart(typeKey);
    if (open == std::string_view::npos)
    {
        return std::nullopt;
    }
    return std::string(typeKey.substr(0, open));
}

std::optional<std::uint64_t> ProjectMemberModel::fixedArrayCount(std::string_view typeKey)
{
    const std::size_t open = fixedArraySuffixStart(typeKey);
    if (open == std::string_view::npos)
    {
        return std::nullopt;
    }
    std::uint64_t value = 0;
    for (std::size_t index = open + 1; index + 1 < typeKey.size(); ++index)
    {
        const std::uint64_t digit = static_cast<std::uint64_t>(typeKey[index] - '0');
        if (value > ((std::numeric_limits<std::uint64_t>::max)() - digit) / 10U)
        {
            return std::nullopt;
        }
        value = value * 10U + digit;
    }
    return value;
}

std::optional<std::string> ProjectMemberModel::flexibleArrayElementTypeKey(std::string_view typeKey)
{
    if (!typeKey.ends_with("[*]") || typeKey.size() <= 3)
    {
        return std::nullopt;
    }
    return std::string(typeKey.substr(0, typeKey.size() - 3));
}

const char* parameterPassKindName(ParameterPassKind kind) noexcept
{
    switch (kind)
    {
    case ParameterPassKind::Value:
        return "value";
    case ParameterPassKind::Ref:
        return "ref";
    case ParameterPassKind::Out:
        return "out";
    case ParameterPassKind::In:
        return "in";
    }
    return "value";
}

const char* parameterPassKindKeyword(ParameterPassKind kind) noexcept
{
    switch (kind)
    {
    case ParameterPassKind::Value:
        return "";
    case ParameterPassKind::Ref:
        return "ref";
    case ParameterPassKind::Out:
        return "out";
    case ParameterPassKind::In:
        return "in";
    }
    return "";
}

std::string ProjectMemberModel::syntaxFingerprint(const ast::AstNode* node) const
{
    if (node == nullptr)
    {
        return "";
    }

    std::ostringstream output;
    output << static_cast<int>(node->kind()) << ':' << node->text() << ':' << static_cast<int>(node->tokenKind()) << ':'
           << node->integerValue();
    if (node->first() != nullptr)
    {
        output << "{f:" << syntaxFingerprint(node->first()) << '}';
    }
    if (node->second() != nullptr)
    {
        output << "{s:" << syntaxFingerprint(node->second()) << '}';
    }
    if (node->third() != nullptr)
    {
        output << "{t:" << syntaxFingerprint(node->third()) << '}';
    }
    for (const ast::AstNode* child : node->children())
    {
        output << "{c:" << syntaxFingerprint(child) << '}';
    }
    return output.str();
}

} // namespace nativesharp::frontend
