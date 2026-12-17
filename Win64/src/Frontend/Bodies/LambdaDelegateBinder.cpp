#include "nativesharp/Frontend/ProjectMethodBodyModel.h"
#include "Support/OwnershipArgumentClassification.h"
#include "Support/OperatorClassification.h"
#include "Support/IntegralConstantArithmetic.h"
#include "Support/OwnershipFlowSnapshotQueries.h"

#include "MethodBodyInternals.h"
#include "../Internal/Stage37ConstantValue.h"

#include "nativesharp/Frontend/ProjectGenericConstraintModel.h"
#include "nativesharp/Frontend/ProjectGenericModel.h"

#include "nativesharp/Frontend/EnumUnderlyingType.h"

#include "nativesharp/Diagnostics/DiagnosticEngine.h"
#include "nativesharp/Diagnostics/DiagnosticId.h"
#include "nativesharp/Diagnostics/DiagnosticSeverity.h"
#include "nativesharp/Frontend/IntegerLiteralTyping.h"
#include "nativesharp/Frontend/ProjectIntegerEvaluator.h"
#include "nativesharp/Frontend/ProjectConversionClassifier.h"
#include "nativesharp/Frontend/ProjectMemberAccessibility.h"
#include "nativesharp/Frontend/ProjectCallableResultMerger.h"
#include "nativesharp/Frontend/ProjectCallableWaveReducer.h"
#include "nativesharp/Frontend/ProjectCallableWaveScheduler.h"
#include "nativesharp/Frontend/ProjectReferenceEscapeEvaluator.h"
#include "nativesharp/Language/CallableSemantics.h"
#include "nativesharp/Language/AbiSemantics.h"
#include "nativesharp/Language/CoroutineSemantics.h"
#include "nativesharp/Language/ExpressionErgonomics.h"
#include "nativesharp/Language/GenericSemantics.h"
#include "nativesharp/Language/MemoryModel.h"
#include "nativesharp/Language/SumTypeSemantics.h"
#include "nativesharp/Language/TraitSemantics.h"
#include "nativesharp/Lexer/TokenKind.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <functional>
#include <limits>
#include <ranges>
#include <string>
#include <unordered_set>
#include <utility>

namespace nativesharp::frontend
{
using lexer::TokenKind;

using method_body_detail::pointerContract;
using method_body_detail::Stage37ConstantKind;
using method_body_detail::Stage37ConstantValue;
using method_body_detail::writeMethodBodyTrace;

namespace
{
// EN: T08-002: true when `method` has exactly the volatile and `const` pointees recorded by a structural callback
//     type: each parameter and the result must match, because C treats `T*` and `volatile T*` as
//     different callback signatures. A non-structural target (named delegate or lambda identity)
//     records no such flags and is not filtered here. Complexity: O(parameter count).
// ES: T08-002: verdadero cuando `method` tiene exactamente los datos apuntados volatile registrados
//     por un tipo de callback estructural: cada parámetro y el resultado deben coincidir, porque C
//     considera firmas distintas a `T*` y `volatile T*`. Un destino no estructural (delegate con
//     nombre o identidad de lambda) no registra esas marcas y no se filtra aquí.
//     Complejidad: O(número de parámetros).
bool methodPointeeVolatileMatches(const ClassMemberSymbol& method,
                                  const std::optional<language::FunctionType>& target) noexcept
{
    if (!target.has_value())
    {
        return true;
    }
    // T19-038: a NativeSharp method never has an `_Atomic T*` slot. / Un metodo NativeSharp nunca tiene una
    //     posicion `_Atomic T*`.
    if (language::functionHasPointeeAtomic(*target))
    {
        return false;
    }
    if (method.declaredPointerPointeeVolatile != target->resultPointeeVolatile ||
        method.declaredPointerPointeeReadonly != target->resultPointeeReadonly)
    {
        return false;
    }
    // EN: A natural `fn*` of an instance method starts with the unqualified `abi:this` slot.
    // ES: El `fn*` natural de un método de instancia empieza con la ranura `abi:this` sin calificar.
    const std::size_t offset =
        method.hasImplicitThis && !target->parameters.empty() && target->parameters.front() == "abi:this" ? 1U : 0U;
    for (std::size_t index = 0; index < method.parameters.size(); ++index)
    {
        if (method.parameters[index].pointerPointeeVolatile !=
                language::functionParameterPointeeVolatile(*target, index + offset) ||
            method.parameters[index].pointerPointeeReadonly !=
                language::functionParameterPointeeReadonly(*target, index + offset))
        {
            return false;
        }
    }
    return true;
}
} // namespace

std::optional<std::size_t>
ProjectMethodBodyModel::delegateTypeOrdinalForTypeKey(std::string_view typeKey) const noexcept
{
    if (nameLookup_ == nullptr || !typeKey.starts_with("type:"))
    {
        return std::nullopt;
    }
    const std::string_view key = typeKey.substr(5);
    const std::optional<std::size_t> ordinal = nameLookup_->typeOrdinalForIdentity(key);
    const NamedTypeDeclaration* type = ordinal.has_value() ? nameLookup_->typeForOrdinal(*ordinal) : nullptr;
    return type != nullptr && type->kind == NamedTypeDeclarationKind::Delegate ? ordinal : std::nullopt;
}

bool ProjectMethodBodyModel::isDelegateTypeKey(std::string_view typeKey) const noexcept
{
    return language::isFunctionTypeIdentity(typeKey) || language::isAnonymousLambdaTypeIdentity(typeKey) ||
           delegateTypeOrdinalForTypeKey(typeKey).has_value();
}

namespace
{
// LKF-003: `ref`, `out` and `in` parameters are all represented as a pointer to the referent, so the
// delegate's parameter type keys alone cannot tell them apart. The written keyword is the
// parser's `pass:` marker on the parameter declaration.
ParameterPassKind declaredDelegateParameterPassKind(const ast::AstNode& parameter)
{
    const std::string_view marker = parameter.auxiliaryText();
    if (!marker.starts_with("pass:"))
    {
        return ParameterPassKind::Value;
    }
    std::string_view spelling = marker.substr(std::string_view("pass:").size());
    const std::size_t end = spelling.find('|');
    if (end != std::string_view::npos)
    {
        spelling = spelling.substr(0, end);
    }
    if (spelling == "ref")
    {
        return ParameterPassKind::Ref;
    }
    if (spelling == "out")
    {
        return ParameterPassKind::Out;
    }
    return ParameterPassKind::In;
}

std::vector<ParameterPassKind> declaredDelegatePassKinds(const NamedTypeDeclaration& type)
{
    std::vector<ParameterPassKind> passKinds;
    if (type.syntax == nullptr)
    {
        return passKinds;
    }
    for (const ast::AstNode* parameter : type.syntax->children())
    {
        if (parameter != nullptr && parameter->kind() == ast::AstNodeKind::ParameterDeclaration)
        {
            passKinds.push_back(declaredDelegateParameterPassKind(*parameter));
        }
    }
    return passKinds;
}

bool passKindsMatch(const ClassMemberSymbol& candidate, const std::vector<ParameterPassKind>& passKinds)
{
    if (passKinds.size() != candidate.parameters.size())
    {
        return passKinds.empty();
    }
    for (std::size_t index = 0; index < passKinds.size(); ++index)
    {
        if (candidate.parameters[index].passKind != passKinds[index])
        {
            return false;
        }
    }
    return true;
}
} // namespace

bool ProjectMethodBodyModel::delegateSignature(std::string_view delegateTypeKey, std::string& returnTypeKey,
                                               std::vector<std::string>& parameterTypeKeys,
                                               std::size_t& delegateTypeOrdinal) const
{
    returnTypeKey.clear();
    parameterTypeKeys.clear();
    if (const std::optional<language::AnonymousLambdaType> lambdaType =
            language::parseAnonymousLambdaTypeIdentity(delegateTypeKey))
    {
        returnTypeKey = lambdaType->signature.result;
        parameterTypeKeys = lambdaType->signature.parameters;
        delegateTypeOrdinal = std::numeric_limits<std::size_t>::max();
        return true;
    }
    if (const std::optional<language::FunctionType> functionType = language::parseFunctionTypeIdentity(delegateTypeKey))
    {
        returnTypeKey = functionType->result;
        parameterTypeKeys = functionType->parameters;
        delegateTypeOrdinal = std::numeric_limits<std::size_t>::max();
        return true;
    }
    const std::optional<std::size_t> ordinal = delegateTypeOrdinalForTypeKey(delegateTypeKey);
    if (!ordinal.has_value() || nameLookup_ == nullptr || memberModel_ == nullptr ||
        *ordinal >= nameLookup_->namedTypes().size())
    {
        return false;
    }
    const NamedTypeDeclaration& type = nameLookup_->namedTypes()[*ordinal];
    if (type.syntax == nullptr || type.syntax->kind() != ast::AstNodeKind::DelegateDeclaration)
    {
        return false;
    }
    returnTypeKey = memberModel_->canonicalTypeKey(type.syntax->typeSyntax(), *nameLookup_);
    for (const ast::AstNode* parameter : type.syntax->children())
    {
        if (parameter != nullptr && parameter->kind() == ast::AstNodeKind::ParameterDeclaration)
        {
            parameterTypeKeys.push_back(memberModel_->canonicalTypeKey(parameter->typeSyntax(), *nameLookup_));
        }
    }
    delegateTypeOrdinal = *ordinal;
    return !returnTypeKey.empty() && !isErrorType(returnTypeKey);
}

std::optional<language::FunctionType>
ProjectMethodBodyModel::delegatePointeeQualifiers(std::string_view delegateTypeKey) const
{
    if (std::optional<language::FunctionType> structural = language::parseFunctionTypeIdentity(delegateTypeKey))
    {
        return structural;
    }
    std::string returnType;
    std::vector<std::string> parameterTypes;
    std::size_t delegateOrdinal = 0;
    if (!delegateTypeOrdinalForTypeKey(delegateTypeKey).has_value() ||
        !delegateSignature(delegateTypeKey, returnType, parameterTypes, delegateOrdinal) ||
        delegateOrdinal >= nameLookup_->namedTypes().size())
    {
        return std::nullopt;
    }
    // EN: delegateSignature resolved every type syntax, which marks C alias pointees on the syntax. A delegate
    //     materialized from metadata carries the same marks: NSMETA keeps the pointee qualifiers and the
    //     metadata source spells them (T08-D02).
    // ES: delegateSignature resolvió cada sintaxis de tipo, lo que marca en ella los datos apuntados de alias C.
    //     Un delegate materializado desde metadata lleva las mismas marcas: NSMETA conserva los calificadores y
    //     la fuente de metadata los escribe (T08-D02).
    const ast::AstNode* declaration = nameLookup_->namedTypes()[delegateOrdinal].syntax;
    language::FunctionType qualifiers;
    qualifiers.parameters = std::move(parameterTypes);
    qualifiers.result = std::move(returnType);
    for (const ast::AstNode* parameter : declaration->children())
    {
        if (parameter == nullptr || parameter->kind() != ast::AstNodeKind::ParameterDeclaration)
        {
            continue;
        }
        const ast::TypeSyntax* syntax = parameter->typeSyntax();
        qualifiers.parameterPointeeReadonly.push_back(syntax != nullptr && syntax->isPointeeConst());
        qualifiers.parameterPointeeVolatile.push_back(syntax != nullptr && syntax->isPointeeVolatile());
        qualifiers.parameterPointerLevelQualifiers.push_back(syntax != nullptr ? syntax->pointerLevelQualifiers() : 0U);
    }
    // C1-02: no mask when every level is unqualified. / Sin mascara si ningun nivel esta calificado.
    if (std::all_of(qualifiers.parameterPointerLevelQualifiers.begin(),
                    qualifiers.parameterPointerLevelQualifiers.end(),
                    [](std::uint8_t mask)
                    {
                        return mask == 0U;
                    }))
    {
        qualifiers.parameterPointerLevelQualifiers.clear();
    }
    const ast::TypeSyntax* result = declaration->typeSyntax();
    qualifiers.resultPointeeReadonly = result != nullptr && result->isPointeeConst();
    qualifiers.resultPointeeVolatile = result != nullptr && result->isPointeeVolatile();
    qualifiers.resultPointerLevelQualifiers = result != nullptr ? result->pointerLevelQualifiers() : 0U;
    return qualifiers;
}

bool ProjectMethodBodyModel::methodGroupExactlyMatchesDelegate(const ExpressionResult& methodGroup,
                                                               std::string_view delegateTypeKey) const
{
    if (!methodGroup.methodGroup)
    {
        return false;
    }
    std::string returnType;
    std::vector<std::string> parameterTypes;
    std::size_t delegateOrdinal = 0;
    if (!delegateSignature(delegateTypeKey, returnType, parameterTypes, delegateOrdinal))
    {
        return false;
    }
    const std::string expectedErrorType = delegateErrorTypeKey(delegateTypeKey);
    const std::optional<language::FunctionType> structuralTarget = language::parseFunctionTypeIdentity(delegateTypeKey);
    std::vector<ParameterPassKind> passKinds;
    if (nameLookup_ != nullptr && delegateOrdinal < nameLookup_->namedTypes().size())
    {
        passKinds = declaredDelegatePassKinds(nameLookup_->namedTypes()[delegateOrdinal]);
    }
    std::size_t matches = 0;
    for (const std::size_t candidateOrdinal : methodGroup.methodCandidates)
    {
        const ClassMemberSymbol* candidate = methodSymbol(candidateOrdinal);
        if (candidate == nullptr || candidate->kind != ClassMemberKind::Method ||
            candidate->parameters.size() != parameterTypes.size() || candidate->declaredTypeKey != returnType ||
            (candidate->declaredErrorTypeKey != expectedErrorType && !isExternCDelegateTypeKey(delegateTypeKey)) ||
            (candidate->isUnsafe && (!structuralTarget.has_value() || !structuralTarget->isUnsafe)) ||
            !methodPointeeVolatileMatches(*candidate, delegatePointeeQualifiers(delegateTypeKey)))
        {
            continue;
        }
        bool exact = true;
        for (std::size_t index = 0; index < parameterTypes.size(); ++index)
        {
            if (candidate->parameters[index].typeKey != parameterTypes[index])
            {
                exact = false;
                break;
            }
        }
        if (exact && !passKindsMatch(*candidate, passKinds))
        {
            exact = false;
        }
        if (exact && ++matches > 1)
        {
            return false;
        }
    }
    return matches == 1;
}

std::optional<std::size_t>
ProjectMethodBodyModel::lambdaCaptureOrdinal(const MethodLambdaBinding& binding, MethodLambdaCaptureKind kind,
                                             std::optional<std::size_t> localOrdinal,
                                             std::optional<std::size_t> parameterOrdinal) const noexcept
{
    for (std::size_t index = 0; index < binding.captures.size(); ++index)
    {
        const MethodLambdaCapture& capture = binding.captures[index];
        if (capture.kind == kind && capture.localOrdinal == localOrdinal &&
            capture.parameterOrdinal == parameterOrdinal)
        {
            return index;
        }
    }
    return std::nullopt;
}

std::unordered_map<std::string, language::CaptureMode>
ProjectMethodBodyModel::explicitLambdaCaptureModes(MethodLambdaBinding& binding) const
{
    std::unordered_map<std::string, language::CaptureMode> explicitModes;
    const std::string_view captureContract =
        binding.syntax != nullptr ? std::string_view(binding.syntax->auxiliaryText()) : std::string_view{};
    binding.explicitCaptureList = captureContract.starts_with("captures:");
    if (!binding.explicitCaptureList)
    {
        return explicitModes;
    }
    std::string_view remaining = captureContract.substr(std::string_view("captures:").size());
    while (!remaining.empty())
    {
        const std::size_t separator = remaining.find(';');
        const std::string_view entry = remaining.substr(0, separator);
        const std::size_t equals = entry.find('=');
        if (equals != std::string_view::npos && equals + 1U < entry.size())
        {
            const std::string_view spelling = entry.substr(0, equals);
            language::CaptureMode mode = language::CaptureMode::Reference;
            if (spelling == "copy")
            {
                mode = language::CaptureMode::Copy;
            }
            else if (spelling == "move")
            {
                mode = language::CaptureMode::Move;
            }
            else if (spelling == "mutref")
            {
                mode = language::CaptureMode::MutableReference;
            }
            explicitModes.emplace(std::string(entry.substr(equals + 1U)), mode);
        }
        if (separator == std::string_view::npos)
        {
            break;
        }
        remaining.remove_prefix(separator + 1U);
    }
    return explicitModes;
}

std::optional<language::CaptureMode> ProjectMethodBodyModel::requestedLambdaCaptureMode(
    const MethodLambdaBinding& binding, const std::unordered_map<std::string, language::CaptureMode>& explicitModes,
    std::unordered_set<std::string>& reportedImplicitCaptures, std::string_view name, SourceRange range, bool& safe,
    diagnostics::DiagnosticEngine& diagnostics) const
{
    if (!binding.explicitCaptureList)
    {
        return language::CaptureMode::Reference;
    }
    const auto found = explicitModes.find(std::string(name));
    if (found != explicitModes.end())
    {
        return found->second;
    }
    if (reportedImplicitCaptures.insert(std::string(name)).second)
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error, range,
                           "lambda capture '" + std::string(name) + "' is not present in the explicit capture list");
    }
    safe = false;
    return std::nullopt;
}

std::size_t ProjectMethodBodyModel::addLambdaCapture(MethodLambdaBinding& target, MethodLambdaCapture capture) const
{
    const std::optional<std::size_t> existing =
        lambdaCaptureOrdinal(target, capture.kind, capture.localOrdinal, capture.parameterOrdinal);
    if (existing.has_value())
    {
        MethodLambdaCapture& prior = target.captures[*existing];
        // A transitive nested capture may require a stronger carrier than another child.
        // Move dominates because it owns the value; mutable reference dominates immutable
        // reference; copy remains independent only when no stronger requirement exists.
        if (prior.mode != capture.mode)
        {
            if (prior.mode == language::CaptureMode::Move || capture.mode == language::CaptureMode::Move)
            {
                prior.mode = language::CaptureMode::Move;
            }
            else if (prior.mode == language::CaptureMode::MutableReference ||
                     capture.mode == language::CaptureMode::MutableReference)
            {
                prior.mode = language::CaptureMode::MutableReference;
            }
            else if (prior.mode == language::CaptureMode::Reference || capture.mode == language::CaptureMode::Reference)
            {
                prior.mode = language::CaptureMode::Reference;
            }
        }
        prior.ownsCapturedValue = prior.ownsCapturedValue || capture.ownsCapturedValue;
        prior.clearMovedSource = prior.clearMovedSource || capture.clearMovedSource;
        return *existing;
    }
    const std::size_t ordinal = target.captures.size();
    target.captures.push_back(std::move(capture));
    return ordinal;
}

MethodLambdaCapture ProjectMethodBodyModel::routeLambdaCaptureThroughParents(MethodLambdaCapture capture)
{
    switch (capture.kind)
    {
    case MethodLambdaCaptureKind::Local:
        capture.sourceKind = MethodLambdaCaptureSourceKind::OriginalLocal;
        capture.sourceOrdinal = capture.localOrdinal;
        break;
    case MethodLambdaCaptureKind::Parameter:
        capture.sourceKind = MethodLambdaCaptureSourceKind::OriginalParameter;
        capture.sourceOrdinal = capture.parameterOrdinal;
        break;
    case MethodLambdaCaptureKind::ThisReference:
        capture.sourceKind = MethodLambdaCaptureSourceKind::OriginalThis;
        capture.sourceOrdinal.reset();
        break;
    }
    // activeLambdaBindings_ contains the lexical ancestors after the current lambda has been
    // popped.  Walk from the outermost to the immediate parent.  Every intermediate lambda
    // either owns the local/parameter itself or receives a transitive capture slot, producing
    // a real closure chain for arbitrary nesting depth.
    for (MethodLambdaBinding* ancestor : activeLambdaBindings_)
    {
        if (ancestor == nullptr)
        {
            continue;
        }
        bool ownedByAncestor = false;
        if (capture.kind == MethodLambdaCaptureKind::Local && capture.localOrdinal.has_value() &&
            *capture.localOrdinal < locals_.size())
        {
            const MethodLocalSymbol& local = locals_[*capture.localOrdinal];
            ownedByAncestor = local.lambdaOrdinal == ancestor->lambdaOrdinal;
            if (ownedByAncestor && local.lambdaParameterOrdinal.has_value())
            {
                capture.sourceKind = MethodLambdaCaptureSourceKind::ParentParameter;
                capture.sourceOrdinal = local.lambdaParameterOrdinal;
            }
            else if (ownedByAncestor)
            {
                capture.sourceKind = MethodLambdaCaptureSourceKind::ParentLocal;
                capture.sourceOrdinal = capture.localOrdinal;
            }
        }
        if (ownedByAncestor)
        {
            continue;
        }
        const std::size_t parentCapture = addLambdaCapture(*ancestor, capture);
        capture.sourceKind = MethodLambdaCaptureSourceKind::ParentCapture;
        capture.sourceOrdinal = parentCapture;
    }
    return capture;
}

// EN: Freeze P10. An exception that belongs to the current call or handler cannot be captured: a
//     closure may outlive it. These checks are the only ones about exceptions in capture validation.
// ES: Congelamiento P10. Una excepcion que pertenece a la llamada o al handler actual no se puede
//     capturar: un closure puede sobrevivirla. Son las unicas comprobaciones de excepciones al
//     validar capturas.
bool ProjectMethodBodyModel::validateExceptionLocalCapture(const MethodNameBinding& name,
                                                           const MethodLocalSymbol& local,
                                                           diagnostics::DiagnosticEngine& diagnostics) const
{
    bool safe = true;
    // EN: Freeze (plan item 136): the classifier answers both questions.
    // ES: Congelamiento (elemento 136 del plan): el clasificador responde las dos preguntas.
    const KnownLifeSources captured = knownLifeSourcesOfLocal(local);
    // EN: Freeze P10: a local that copies an exception parameter loan.
    // ES: Congelamiento P10: un local que copia un prestamo de parametro de excepcion.
    if (captured.exceptionLoanParameter.has_value())
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                           name.syntax->range(),
                           "the exception in '" + local.name +
                               "' is a loan from the caller (it may be a caught "
                               "exception) and cannot be captured by a lambda");
        safe = false;
    }
    // EN: Freeze P10: the catch variable is the parameter that receives the caught exception, and
    //     a closure may outlive the handler. Taking it out first (`raii T keep = move(e);`) is the
    //     explicit transfer.
    // ES: Congelamiento P10: la variable del catch es el parametro que recibe la excepcion
    //     atrapada, y un closure puede sobrevivir al handler. Sacarla antes (`raii T keep =
    //     move(e);`) es la transferencia explicita.
    if (captured.caughtExceptionScope.has_value())
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                           name.syntax->range(),
                           "the caught exception in '" + local.name +
                               "' belongs to its catch until the handler ends "
                               "and cannot be captured by a lambda; move it into an owner first");
        safe = false;
    }
    return safe;
}

bool ProjectMethodBodyModel::validateExceptionParameterCapture(const MethodNameBinding& name,
                                                               const MethodParameterSymbol& parameter,
                                                               diagnostics::DiagnosticEngine& diagnostics) const
{
    bool safe = true;
    // EN: Freeze P10: an exception parameter is a loan from the caller; a closure may outlive it.
    // ES: Congelamiento P10: un parametro de excepcion es un prestamo del llamador; un closure
    //     puede sobrevivirlo.
    // EN: Freeze (plan item 136): the classifier answers; the ordinal does not matter here.
    // ES: Congelamiento (elemento 136 del plan): responde el clasificador; el ordinal no importa aqui.
    if (knownLifeSourcesOfParameter(parameter, 0).exceptionLoanParameter.has_value())
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                           name.syntax->range(),
                           "the exception in '" + parameter.name +
                               "' is a loan from the caller (it may be a caught "
                               "exception) and cannot be captured by a lambda");
        safe = false;
    }
    return safe;
}

bool ProjectMethodBodyModel::validateLambdaLocalCaptureLifetime(const MethodNameBinding& name,
                                                                const MethodLocalSymbol& local,
                                                                language::CaptureMode mode,
                                                                diagnostics::DiagnosticEngine& diagnostics)
{
    bool safe = true;
    // SHR-013: una VISTA capturada por un lambda es el mismo defecto que las dos de
    // abajo llegando por el tipo en vez de por el calificativo. El delegate se puede
    // guardar en un campo, devolver, o llamar horas despues; lo prestado no lo sabe.
    if (typeKeyIsViewLike(local.typeKey) || tupleTypeKeyContainsView(local.typeKey))
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                           name.syntax->range(),
                           "view local '" + local.name + "' of type '" + local.typeKey +
                               "' cannot be captured by a lambda because the delegate may outlive what "
                               "the view borrows from");
        safe = false;
    }
    if (local.variableLengthArrayRootLocalOrdinal.has_value())
    {
        const std::size_t root = *local.variableLengthArrayRootLocalOrdinal;
        const std::string rootName = root < locals_.size() ? locals_[root].name : local.name;
        // CS1: the NUL-terminated string copy owned by a pointer local is frame storage too.
        const bool cStringCopy = root < locals_.size() && locals_[root].ownsCStringCopy;
        diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                           name.syntax->range(),
                           (cStringCopy ? "pointer to the NUL-terminated string copy owned by local '" + rootName + "'"
                                        : "pointer into variable-length array '" + rootName + "'") +
                               " cannot be captured by a lambda because the delegate may outlive its stack frame");
        safe = false;
    }
    // EN: Freeze (plan item 136): the classifier names the scope object and the owner.
    // ES: Congelamiento (elemento 136 del plan): el clasificador nombra el objeto scope y el owner.
    const KnownLifeSources captured = knownLifeSourcesOfLocal(local);
    if (captured.scopeObject)
    {
        diagnostics.report(
            diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error, name.syntax->range(),
            "scope object '" + local.name + "' cannot be captured by a lambda because it lives in the current frame");
        safe = false;
    }
    if (local.ownership == sema::OwnershipKind::Borrowed ||
        ((mode == language::CaptureMode::Copy || mode == language::CaptureMode::Reference ||
          mode == language::CaptureMode::MutableReference) &&
         (captured.raiiOwner || captured.moveOnlyOwner || local.requiresValueDrop)))
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                           name.syntax->range(),
                           local.ownership == sema::OwnershipKind::Borrowed
                               ? "borrowed local '" + local.name +
                                     "' cannot be captured by a lambda because its source owner may not "
                                     "outlive the closure"
                           : local.isRaii ? "RAII owner '" + local.name +
                                                "' cannot be captured by a lambda without an explicit move capture"
                                          : "move-only owner '" + local.name +
                                                "' cannot be captured by a lambda without an explicit move capture");
        safe = false;
    }
    if (local.isReference)
    {
        diagnostics.report(
            diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error, name.syntax->range(),
            "reference local '" + local.name +
                "' cannot be captured by a lambda because the delegate may outlive the referenced storage");
        safe = false;
    }
    safe = validateExceptionLocalCapture(name, local, diagnostics) && safe;
    return safe;
}

bool ProjectMethodBodyModel::validateLambdaLocalCapture(const MethodNameBinding& name, const MethodLocalSymbol& local,
                                                        language::CaptureMode mode, const MethodLambdaBinding& binding,
                                                        diagnostics::DiagnosticEngine& diagnostics)
{
    bool safe = validateLambdaLocalCaptureLifetime(name, local, mode, diagnostics);
    if (mode != language::CaptureMode::Move)
    {
        return safe;
    }
    if (local.isPinned)
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                           name.syntax->range(), "cannot move-capture pinned owner '" + local.name + "'");
        safe = false;
    }
    if (movedRaiiLocals_.contains(*name.localOrdinal) || maybeMovedRaiiLocals_.contains(*name.localOrdinal))
    {
        diagnostics.report(diagnostics::DiagnosticId::NS3020InvalidValueCategory,
                           diagnostics::DiagnosticSeverity::Error, name.syntax->range(),
                           "cannot move-capture already moved or possibly moved local '" + local.name + "'");
        safe = false;
    }
    if (hasActiveBorrowOfOwnerLocal(*name.localOrdinal, binding.scopeOrdinal))
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                           name.syntax->range(),
                           "cannot move-capture owner '" + local.name + "' while a borrow is alive");
        safe = false;
    }
    if (local.isRaii || local.isMoveOnly || local.requiresValueDrop)
    {
        maybeMovedRaiiLocals_.erase(*name.localOrdinal);
        movedRaiiLocals_.insert(*name.localOrdinal);
        invalidateHistoricalBorrowsOfOwnerLocal(*name.localOrdinal);
    }
    return safe;
}

bool ProjectMethodBodyModel::captureLambdaLocal(const MethodNameBinding& name, const MethodLocalSymbol& local,
                                                language::CaptureMode mode, MethodLambdaBinding& binding,
                                                diagnostics::DiagnosticEngine& diagnostics)
{
    const bool safe = validateLambdaLocalCapture(name, local, mode, binding, diagnostics);
    const bool ownsCapturedValue =
        mode == language::CaptureMode::Move &&
        (local.isRaii || local.requiresValueDrop || local.ownership == sema::OwnershipKind::Owned);
    const bool clearMovedSource = mode == language::CaptureMode::Move && (ownsCapturedValue || local.isMoveOnly);
    MethodLambdaCapture captureDescription{MethodLambdaCaptureKind::Local,
                                           local.name,
                                           local.typeKey,
                                           *name.localOrdinal,
                                           std::nullopt,
                                           MethodLambdaCaptureSourceKind::OriginalLocal,
                                           *name.localOrdinal,
                                           mode,
                                           ownsCapturedValue,
                                           clearMovedSource};
    captureDescription = routeLambdaCaptureThroughParents(std::move(captureDescription));
    const std::size_t capture = addLambdaCapture(binding, std::move(captureDescription));
    lambdaValueBindings_.push_back(
        MethodLambdaValueBinding{name.syntax, binding.lambdaOrdinal, false, false, capture, local.typeKey});
    return safe;
}

bool ProjectMethodBodyModel::validateLambdaParameterCaptureLifetime(const MethodNameBinding& name,
                                                                    const MethodParameterSymbol& parameter,
                                                                    language::CaptureMode mode,
                                                                    diagnostics::DiagnosticEngine& diagnostics) const
{
    bool safe = true;
    // SHR-013: y lo mismo para un PARAMETRO de tipo vista. Un parametro sobrevive a la
    // llamada, pero no al delegate que lo captura.
    if (typeKeyIsViewLike(parameter.typeKey) || tupleTypeKeyContainsView(parameter.typeKey))
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                           name.syntax->range(),
                           "view parameter '" + parameter.name + "' of type '" + parameter.typeKey +
                               "' cannot be captured by a lambda because the delegate may outlive what "
                               "the view borrows from");
        safe = false;
    }
    if (parameter.ownership == sema::OwnershipKind::Borrowed ||
        (parameter.ownership == sema::OwnershipKind::Owned && mode != language::CaptureMode::Move) ||
        (mode == language::CaptureMode::Copy && memberModel_ != nullptr &&
         (memberModel_->typeIsMoveOnly(parameter.typeKey) || memberModel_->typeRequiresValueDrop(parameter.typeKey))))
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                           name.syntax->range(),
                           parameter.ownership == sema::OwnershipKind::Borrowed
                               ? "borrowed parameter '" + parameter.name +
                                     "' cannot be captured by a lambda because its source owner may not "
                                     "outlive the closure"
                               : "owned parameter '" + parameter.name +
                                     "' cannot be captured by a lambda without an explicit move capture");
        safe = false;
    }
    if (parameter.passKind != ParameterPassKind::Value)
    {
        diagnostics.report(
            diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error, name.syntax->range(),
            "reference parameter '" + parameter.name +
                "' cannot be captured by a lambda because the delegate may outlive the referenced storage");
        safe = false;
    }
    safe = validateExceptionParameterCapture(name, parameter, diagnostics) && safe;
    return safe;
}

bool ProjectMethodBodyModel::validateLambdaParameterCapture(const MethodNameBinding& name,
                                                            const MethodParameterSymbol& parameter,
                                                            language::CaptureMode mode,
                                                            const MethodLambdaBinding& binding, bool& moveTracked,
                                                            diagnostics::DiagnosticEngine& diagnostics)
{
    bool safe = validateLambdaParameterCaptureLifetime(name, parameter, mode, diagnostics);
    moveTracked =
        parameter.ownership == sema::OwnershipKind::Owned ||
        (parameter.passKind == ParameterPassKind::Value && memberModel_ != nullptr &&
         (memberModel_->typeIsMoveOnly(parameter.typeKey) || memberModel_->typeRequiresValueDrop(parameter.typeKey)));
    if (mode != language::CaptureMode::Move || !moveTracked)
    {
        return safe;
    }
    if (movedOwnedParameters_.contains(*name.parameterOrdinal) ||
        maybeMovedOwnedParameters_.contains(*name.parameterOrdinal))
    {
        diagnostics.report(diagnostics::DiagnosticId::NS3020InvalidValueCategory,
                           diagnostics::DiagnosticSeverity::Error, name.syntax->range(),
                           "cannot move-capture already moved or possibly moved parameter '" + parameter.name + "'");
        safe = false;
    }
    if (hasActiveBorrowOfOwnedParameter(*name.parameterOrdinal, binding.scopeOrdinal))
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                           name.syntax->range(),
                           "cannot move-capture parameter '" + parameter.name + "' while a borrow is alive");
        safe = false;
    }
    maybeMovedOwnedParameters_.erase(*name.parameterOrdinal);
    movedOwnedParameters_.insert(*name.parameterOrdinal);
    invalidateHistoricalBorrowsOfOwnedParameter(*name.parameterOrdinal);
    return safe;
}

bool ProjectMethodBodyModel::captureLambdaParameter(const MethodNameBinding& name,
                                                    const MethodParameterSymbol& parameter, language::CaptureMode mode,
                                                    MethodLambdaBinding& binding,
                                                    diagnostics::DiagnosticEngine& diagnostics)
{
    bool moveTracked = false;
    const bool safe = validateLambdaParameterCapture(name, parameter, mode, binding, moveTracked, diagnostics);
    const bool ownsCapturedValue =
        mode == language::CaptureMode::Move &&
        (parameter.ownership == sema::OwnershipKind::Owned ||
         (memberModel_ != nullptr && memberModel_->typeRequiresValueDrop(parameter.typeKey)));
    const bool clearMovedSource = mode == language::CaptureMode::Move && (ownsCapturedValue || moveTracked);
    MethodLambdaCapture captureDescription{MethodLambdaCaptureKind::Parameter,
                                           parameter.name,
                                           parameter.typeKey,
                                           std::nullopt,
                                           *name.parameterOrdinal,
                                           MethodLambdaCaptureSourceKind::OriginalParameter,
                                           *name.parameterOrdinal,
                                           mode,
                                           ownsCapturedValue,
                                           clearMovedSource};
    captureDescription = routeLambdaCaptureThroughParents(std::move(captureDescription));
    const std::size_t capture = addLambdaCapture(binding, std::move(captureDescription));
    lambdaValueBindings_.push_back(
        MethodLambdaValueBinding{name.syntax, binding.lambdaOrdinal, false, false, capture, parameter.typeKey});
    return safe;
}

bool ProjectMethodBodyModel::methodNameBindingNeedsThis(const MethodNameBinding& name) const noexcept
{
    return name.kind == MethodNameBindingKind::ThisReference || name.kind == MethodNameBindingKind::BaseReference ||
           name.kind == MethodNameBindingKind::ImplicitField ||
           name.kind == MethodNameBindingKind::ImplicitMethodGroup ||
           name.kind == MethodNameBindingKind::ExplicitThisField ||
           name.kind == MethodNameBindingKind::ExplicitThisMethodGroup ||
           name.kind == MethodNameBindingKind::ExplicitBaseField ||
           name.kind == MethodNameBindingKind::ExplicitBaseMethodGroup ||
           name.kind == MethodNameBindingKind::ImplicitEvent || name.kind == MethodNameBindingKind::ExplicitThisEvent;
}

bool ProjectMethodBodyModel::captureLambdaThis(const MethodNameBinding& name, language::CaptureMode mode,
                                               std::size_t methodMemberOrdinal, MethodLambdaBinding& binding,
                                               diagnostics::DiagnosticEngine& diagnostics)
{
    if (binding.explicitCaptureList && (mode == language::CaptureMode::Copy || mode == language::CaptureMode::Move))
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                           name.syntax->range(),
                           "'this' is a borrowed receiver and must be captured explicitly as 'ref this' "
                           "or 'ref mut this'; copy/move would invent receiver ownership");
        return false;
    }
    const ClassMemberSymbol* owner = methodSymbol(methodMemberOrdinal);
    if (mode == language::CaptureMode::MutableReference && owner != nullptr && owner->isReadonly)
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                           name.syntax->range(), "readonly method cannot capture 'this' as 'ref mut this'");
        return false;
    }
    const std::string typeKey = implicitThisTypeKey(methodMemberOrdinal);
    MethodLambdaCapture captureDescription{
        MethodLambdaCaptureKind::ThisReference,      "this",       typeKey, std::nullopt, std::nullopt,
        MethodLambdaCaptureSourceKind::OriginalThis, std::nullopt, mode,    false,        false};
    captureDescription = routeLambdaCaptureThroughParents(std::move(captureDescription));
    const std::size_t capture = addLambdaCapture(binding, std::move(captureDescription));
    if (name.kind == MethodNameBindingKind::ThisReference || name.kind == MethodNameBindingKind::BaseReference)
    {
        lambdaValueBindings_.push_back(
            MethodLambdaValueBinding{name.syntax, binding.lambdaOrdinal, false, false, capture, typeKey});
    }
    return true;
}

void ProjectMethodBodyModel::collectLambdaNameCapture(
    const MethodNameBinding& name, const std::unordered_map<std::string, language::CaptureMode>& explicitModes,
    std::unordered_set<std::string>& reportedImplicitCaptures, std::size_t methodMemberOrdinal,
    MethodLambdaBinding& binding, bool& safe, diagnostics::DiagnosticEngine& diagnostics)
{
    if (name.kind == MethodNameBindingKind::Local && name.localOrdinal.has_value() &&
        *name.localOrdinal < locals_.size())
    {
        const MethodLocalSymbol& local = locals_[*name.localOrdinal];
        if (local.isStatic)
        {
            diagnostics.report(
                diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error, name.syntax->range(),
                "static local '" + local.name + "' cannot be captured; its module storage is not closure-owned");
            safe = false;
            return;
        }
        if (local.lambdaOrdinal == binding.lambdaOrdinal)
        {
            if (local.lambdaParameterOrdinal.has_value())
            {
                lambdaValueBindings_.push_back(
                    MethodLambdaValueBinding{name.syntax, binding.lambdaOrdinal, true,
                                             *local.lambdaParameterOrdinal < binding.parameterByReference.size() &&
                                                 binding.parameterByReference[*local.lambdaParameterOrdinal],
                                             *local.lambdaParameterOrdinal, local.typeKey});
            }
            return;
        }
        const std::optional<language::CaptureMode> mode = requestedLambdaCaptureMode(
            binding, explicitModes, reportedImplicitCaptures, local.name, name.syntax->range(), safe, diagnostics);
        if (!mode.has_value())
        {
            return;
        }
        const bool captureSafe = captureLambdaLocal(name, local, *mode, binding, diagnostics);
        safe = captureSafe && safe;
        return;
    }
    if (name.kind == MethodNameBindingKind::Parameter && name.parameterOrdinal.has_value())
    {
        const ClassMemberSymbol* owner = methodSymbol(methodMemberOrdinal);
        if (owner == nullptr || *name.parameterOrdinal >= owner->parameters.size())
        {
            return;
        }
        const MethodParameterSymbol& parameter = owner->parameters[*name.parameterOrdinal];
        const std::optional<language::CaptureMode> mode = requestedLambdaCaptureMode(
            binding, explicitModes, reportedImplicitCaptures, parameter.name, name.syntax->range(), safe, diagnostics);
        if (!mode.has_value())
        {
            return;
        }
        const bool captureSafe = captureLambdaParameter(name, parameter, *mode, binding, diagnostics);
        safe = captureSafe && safe;
        return;
    }
    if (!methodNameBindingNeedsThis(name))
    {
        return;
    }
    const std::optional<language::CaptureMode> mode = requestedLambdaCaptureMode(
        binding, explicitModes, reportedImplicitCaptures, "this", name.syntax->range(), safe, diagnostics);
    if (!mode.has_value())
    {
        return;
    }
    const bool captureSafe = captureLambdaThis(name, *mode, methodMemberOrdinal, binding, diagnostics);
    safe = captureSafe && safe;
}

bool ProjectMethodBodyModel::collectLambdaCaptures(MethodLambdaBinding& binding, std::size_t nameBindingBegin,
                                                   std::size_t methodMemberOrdinal,
                                                   diagnostics::DiagnosticEngine& diagnostics)
{
    bool safe = true;
    const std::unordered_map<std::string, language::CaptureMode> explicitModes = explicitLambdaCaptureModes(binding);
    std::unordered_set<std::string> reportedImplicitCaptures;
    // A direct move capture is validated once, even when its name appears repeatedly.
    // A capture inserted only by a nested lambda still needs its first direct validation.
    std::unordered_set<std::size_t> validatedMoveCaptures;
    for (std::size_t index = nameBindingBegin; index < nameBindings_.size(); ++index)
    {
        const auto owner = lambdaByNameBindingOrdinal_.find(index);
        if (owner == lambdaByNameBindingOrdinal_.end() || owner->second != binding.lambdaOrdinal)
        {
            continue;
        }
        const MethodNameBinding& name = nameBindings_[index];
        if (name.methodMemberOrdinal != methodMemberOrdinal || name.syntax == nullptr)
        {
            continue;
        }
        const auto directCaptureOrdinal = [&]() -> std::optional<std::size_t>
        {
            if (name.kind == MethodNameBindingKind::Local && name.localOrdinal.has_value())
            {
                return lambdaCaptureOrdinal(binding, MethodLambdaCaptureKind::Local, name.localOrdinal, std::nullopt);
            }
            if (name.kind == MethodNameBindingKind::Parameter && name.parameterOrdinal.has_value())
            {
                return lambdaCaptureOrdinal(binding, MethodLambdaCaptureKind::Parameter, std::nullopt,
                                            name.parameterOrdinal);
            }
            return std::nullopt;
        };
        const std::optional<std::size_t> existing = directCaptureOrdinal();
        if (existing.has_value() && validatedMoveCaptures.contains(*existing))
        {
            const MethodLambdaCapture& capture = binding.captures[*existing];
            lambdaValueBindings_.push_back(
                MethodLambdaValueBinding{name.syntax, binding.lambdaOrdinal, false, false, *existing, capture.typeKey});
            continue;
        }
        collectLambdaNameCapture(name, explicitModes, reportedImplicitCaptures, methodMemberOrdinal, binding, safe,
                                 diagnostics);
        const std::optional<std::size_t> captured = directCaptureOrdinal();
        if (captured.has_value() && binding.captures[*captured].mode == language::CaptureMode::Move)
        {
            validatedMoveCaptures.insert(*captured);
        }
    }
    return safe;
}

bool ProjectMethodBodyModel::resolveLambdaDelegateSignature(const ast::AstNode* syntax,
                                                            std::string_view delegateTypeKey, bool inferAnonymous,
                                                            std::string& returnType,
                                                            std::vector<std::string>& parameterTypes,
                                                            std::size_t& delegateOrdinal,
                                                            diagnostics::DiagnosticEngine& diagnostics) const
{
    if (inferAnonymous)
    {
        for (const ast::AstNode* parameter : syntax->children())
        {
            if (parameter == nullptr || parameter->typeSyntax() == nullptr)
            {
                diagnostics.report(diagnostics::DiagnosticId::InvalidType, diagnostics::DiagnosticSeverity::Error,
                                   parameter != nullptr ? parameter->range() : syntax->range(),
                                   "an unconverted lambda requires an explicit type for every parameter");
                return false;
            }
            if (!parameter->auxiliaryText().empty())
            {
                diagnostics.report(diagnostics::DiagnosticId::InvalidType, diagnostics::DiagnosticSeverity::Error,
                                   parameter->range(),
                                   "an unconverted lambda parameter must be passed by value; "
                                   "ref/out/in require a target function type");
                return false;
            }
            parameterTypes.push_back(memberModel_->canonicalTypeKey(parameter->typeSyntax(), *nameLookup_));
        }
        if (syntax->typeSyntax() != nullptr)
        {
            returnType = memberModel_->canonicalTypeKey(syntax->typeSyntax(), *nameLookup_);
        }
    }
    else if (!delegateSignature(delegateTypeKey, returnType, parameterTypes, delegateOrdinal))
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidConversion, diagnostics::DiagnosticSeverity::Error,
                           syntax->range(), "Stage 43 lambda target must be a delegate type");
        return false;
    }
    if (syntax->children().size() == parameterTypes.size())
    {
        return true;
    }
    diagnostics.report(diagnostics::DiagnosticId::InvalidArgumentCount, diagnostics::DiagnosticSeverity::Error,
                       syntax->range(), "lambda parameter count does not match target delegate signature");
    return false;
}

MethodLambdaBinding ProjectMethodBodyModel::createLambdaBinding(
    const ast::AstNode* syntax, std::string_view delegateTypeKey, std::size_t methodMemberOrdinal,
    std::size_t scopeOrdinal, std::size_t lambdaOrdinal, std::size_t delegateOrdinal, bool inferAnonymous,
    std::string_view returnType, const std::vector<std::string>& parameterTypes) const
{
    MethodLambdaBinding binding;
    binding.syntax = syntax;
    binding.lambdaOrdinal = lambdaOrdinal;
    binding.parentLambdaOrdinal = currentLambdaOrdinal_;
    binding.ownerMemberOrdinal = methodMemberOrdinal;
    binding.scopeOrdinal = scopeOrdinal;
    binding.delegateTypeKey = std::string(delegateTypeKey);
    binding.delegateTypeOrdinal = delegateOrdinal;
    binding.returnTypeKey = std::string(returnType);
    binding.errorTypeKey = delegateErrorTypeKey(delegateTypeKey);
    binding.parameterTypeKeys = parameterTypes;
    binding.blockBody = syntax->flag();
    binding.anonymousNominal = inferAnonymous;
    language::AnonymousLambdaType anonymousIdentity;
    anonymousIdentity.ownerOrdinal = methodMemberOrdinal;
    anonymousIdentity.lambdaOrdinal = lambdaOrdinal;
    binding.generatedName = language::anonymousLambdaGeneratedName(anonymousIdentity);
    return binding;
}

std::vector<const ast::AstNode*> ProjectMethodBodyModel::delegateLambdaParameters(std::size_t delegateOrdinal) const
{
    std::vector<const ast::AstNode*> delegateParameters;
    if (nameLookup_ == nullptr || delegateOrdinal >= nameLookup_->namedTypes().size())
    {
        return delegateParameters;
    }
    const ast::AstNode* delegateSyntax = nameLookup_->namedTypes()[delegateOrdinal].syntax;
    if (delegateSyntax == nullptr)
    {
        return delegateParameters;
    }
    for (const ast::AstNode* child : delegateSyntax->children())
    {
        if (child != nullptr && child->kind() == ast::AstNodeKind::ParameterDeclaration)
        {
            delegateParameters.push_back(child);
        }
    }
    return delegateParameters;
}

std::string ProjectMethodBodyModel::lambdaParameterValueType(std::string_view parameterType, bool byReference) const
{
    return byReference && !parameterType.empty() && parameterType.back() == '*'
               ? std::string(parameterType.substr(0, parameterType.size() - 1))
               : std::string(parameterType);
}

bool ProjectMethodBodyModel::bindLambdaParameter(const ast::AstNode* syntax, const ast::AstNode* parameterSyntax,
                                                 const ast::AstNode* delegateParameter, std::string_view parameterType,
                                                 std::size_t parameterOrdinal, std::size_t methodMemberOrdinal,
                                                 std::size_t lambdaScope, bool inferAnonymous,
                                                 std::unordered_set<std::string>& parameterNames,
                                                 MethodLambdaBinding& binding,
                                                 diagnostics::DiagnosticEngine& diagnostics)
{
    const std::string name = parameterSyntax != nullptr ? parameterSyntax->text() : std::string{};
    if (name.empty() || !parameterNames.insert(name).second)
    {
        diagnostics.report(diagnostics::DiagnosticId::DuplicateSymbol, diagnostics::DiagnosticSeverity::Error,
                           parameterSyntax != nullptr ? parameterSyntax->range() : syntax->range(),
                           "duplicate lambda parameter '" + name + "'");
        return false;
    }
    // E11 typed lambdas.  An omitted type is contextual; a written type is a contract and
    // must match the target delegate exactly.  ref/out/in are represented as pointer types
    // by the parser, but their spelling still matters: accepting `ref` for an `out` target
    // would make definite-assignment and caller guarantees disagree even though both have
    // the same machine representation.
    const std::string lambdaPass = parameterSyntax != nullptr ? parameterSyntax->auxiliaryText() : std::string{};
    const std::string delegatePass = delegateParameter != nullptr ? delegateParameter->auxiliaryText() : std::string{};
    if ((!lambdaPass.empty() || !delegatePass.empty()) && lambdaPass != delegatePass)
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidConversion, diagnostics::DiagnosticSeverity::Error,
                           parameterSyntax != nullptr ? parameterSyntax->range() : syntax->range(),
                           inferAnonymous ? "an unconverted lambda parameter must be passed by value"
                                          : "lambda parameter '" + name + "' pass mode does not match target delegate");
        return false;
    }
    if (parameterSyntax != nullptr && parameterSyntax->typeSyntax() != nullptr)
    {
        const std::string explicitType = memberModel_->canonicalTypeKey(parameterSyntax->typeSyntax(), *nameLookup_);
        if (explicitType != parameterType)
        {
            diagnostics.report(diagnostics::DiagnosticId::InvalidConversion, diagnostics::DiagnosticSeverity::Error,
                               parameterSyntax->range(),
                               "lambda parameter '" + name + "' has type '" + explicitType +
                                   "' but target delegate requires '" + std::string(parameterType) + "'");
            return false;
        }
    }
    const bool byReference = !delegatePass.empty();
    const std::string valueType = lambdaParameterValueType(parameterType, byReference);
    binding.parameterNames.push_back(name);
    binding.parameterValueTypeKeys.push_back(valueType);
    binding.parameterByReference.push_back(byReference);
    MethodLocalSymbol local;
    local.methodMemberOrdinal = methodMemberOrdinal;
    local.scopeOrdinal = lambdaScope;
    local.declarationOrdinal = scopes_[lambdaScope].localOrdinals.size();
    const ClassMemberSymbol* owner = methodSymbol(methodMemberOrdinal);
    if (owner != nullptr)
    {
        local.fileId = owner->fileId;
    }
    local.range = parameterSyntax != nullptr ? parameterSyntax->range() : syntax->range();
    local.syntax = parameterSyntax;
    local.name = name;
    local.typeKey = valueType;
    local.lambdaOrdinal = binding.lambdaOrdinal;
    local.lambdaParameterOrdinal = parameterOrdinal;
    const std::size_t localOrdinal = locals_.size();
    locals_.push_back(std::move(local));
    scopes_[lambdaScope].localOrdinals.push_back(localOrdinal);
    scopeNames_[lambdaScope].push_back(
        ScopeName{ScopeNameKind::Local, name, localOrdinal,
                  parameterSyntax != nullptr ? parameterSyntax->range() : syntax->range()});
    // C7: a lambda parameter is bound by the caller, exactly like a method parameter.
    assignedLocals_.insert(localOrdinal);
    return true;
}

bool ProjectMethodBodyModel::bindLambdaParameters(const ast::AstNode* syntax,
                                                  std::span<const ast::AstNode* const> delegateParameters,
                                                  const std::vector<std::string>& parameterTypes,
                                                  std::size_t methodMemberOrdinal, std::size_t lambdaScope,
                                                  bool inferAnonymous, MethodLambdaBinding& binding,
                                                  diagnostics::DiagnosticEngine& diagnostics)
{
    std::unordered_set<std::string> parameterNames;
    for (std::size_t index = 0; index < syntax->children().size(); ++index)
    {
        const ast::AstNode* delegateParameter = index < delegateParameters.size() ? delegateParameters[index] : nullptr;
        if (!bindLambdaParameter(syntax, syntax->children()[index], delegateParameter, parameterTypes[index], index,
                                 methodMemberOrdinal, lambdaScope, inferAnonymous, parameterNames, binding,
                                 diagnostics))
        {
            return false;
        }
    }
    return true;
}

void ProjectMethodBodyModel::bindLocalFunctionSelf(const ast::AstNode* syntax,
                                                   std::span<const std::string> parameterTypes,
                                                   std::string_view returnType, std::size_t methodMemberOrdinal,
                                                   std::size_t lambdaScope, const MethodLambdaBinding& binding)
{
    // NS304-T04-F06: recursion de funcion local. El lambda lleva "local-function:<name>"; registra
    // <name> en el scope DEL LAMBDA (no en el enclosing) con su fn* para que el cuerpo se
    // auto-referencie sin que el lambda lo trate como captura del entorno.
    if (!syntax->auxiliaryText().starts_with("local-function:"))
    {
        return;
    }
    const std::string selfName = syntax->auxiliaryText().substr(std::string_view("local-function:").size());
    if (selfName.empty() || returnType.empty())
    {
        return;
    }
    language::AnonymousLambdaType selfType;
    selfType.ownerOrdinal = methodMemberOrdinal;
    selfType.lambdaOrdinal = binding.lambdaOrdinal;
    selfType.signature.parameters.assign(parameterTypes.begin(), parameterTypes.end());
    selfType.signature.result = returnType;
    selfType.signature.carrier = language::FunctionCarrier::Pointer;
    const std::string selfTypeKey = language::anonymousLambdaTypeIdentity(selfType);
    MethodLocalSymbol selfLocal;
    selfLocal.methodMemberOrdinal = methodMemberOrdinal;
    selfLocal.scopeOrdinal = lambdaScope;
    selfLocal.name = selfName;
    selfLocal.typeKey = selfTypeKey;
    selfLocal.range = syntax->range();
    selfLocal.syntax = syntax;
    selfLocal.lambdaOrdinal = binding.lambdaOrdinal;
    const std::size_t selfOrdinal = locals_.size();
    locals_.push_back(std::move(selfLocal));
    scopes_[lambdaScope].localOrdinals.push_back(selfOrdinal);
    scopeNames_[lambdaScope].push_back(ScopeName{ScopeNameKind::Local, selfName, selfOrdinal, syntax->range()});
    assignedLocals_.insert(selfOrdinal);
}

namespace
{
// EN: Whether evaluating `expression` always writes `name` (an assignment to it or an `out name`
//     argument). The right side of `&&`, `||`, `??`, a conditional branch and nested lambdas may not
//     run, so they do not count (LKF-316).
// ES: Si evaluar `expression` escribe siempre `name` (una asignación o un argumento `out name`). El
//     lado derecho de `&&`, `||`, `??`, una rama condicional y las lambdas anidadas pueden no
//     ejecutarse, así que no cuentan (LKF-316).
bool lambdaExpressionAssigns(const ast::AstNode* expression, std::string_view name)
{
    std::vector<const ast::AstNode*> pending{expression};
    while (!pending.empty())
    {
        const ast::AstNode* node = pending.back();
        pending.pop_back();
        if (node == nullptr || node->kind() == ast::AstNodeKind::LambdaExpression)
        {
            continue;
        }
        if (node->kind() == ast::AstNodeKind::AssignmentExpression && node->first() != nullptr &&
            node->first()->kind() == ast::AstNodeKind::IdentifierExpression && node->first()->text() == name)
        {
            return true;
        }
        if (node->kind() == ast::AstNodeKind::UnaryExpression && node->auxiliaryText() == "pass:out" &&
            node->first() != nullptr && node->first()->kind() == ast::AstNodeKind::IdentifierExpression &&
            node->first()->text() == name)
        {
            return true;
        }
        if (node->kind() == ast::AstNodeKind::ConditionalExpression ||
            node->kind() == ast::AstNodeKind::NullCoalescingExpression ||
            node->kind() == ast::AstNodeKind::NullConditionalMemberExpression ||
            (node->kind() == ast::AstNodeKind::BinaryExpression &&
             (node->tokenKind() == lexer::TokenKind::AmpAmp || node->tokenKind() == lexer::TokenKind::PipePipe)))
        {
            pending.push_back(node->first());
            continue;
        }
        pending.push_back(node->first());
        pending.push_back(node->second());
        pending.push_back(node->third());
        for (const ast::AstNode* child : node->children())
        {
            pending.push_back(child);
        }
    }
    return false;
}

// EN: Whether every normal completion of `statement` has written `name`. Statements that cannot
//     complete normally (`throw`) count as assigning; a `return` that has not written it does not.
//     Loops, switch and try are taken as possibly skipping the write.
// ES: Si toda terminación normal de `statement` escribió `name`. Lo que no termina normalmente
//     (`throw`) cuenta como asignación; un `return` que no la escribió no. Bucles, switch y try se
//     toman como capaces de omitir la escritura.
bool lambdaStatementAssigns(const ast::AstNode* statement, std::string_view name, bool& returnsUnassigned)
{
    if (statement == nullptr)
    {
        return false;
    }
    switch (statement->kind())
    {
    case ast::AstNodeKind::BlockStatement:
        for (const ast::AstNode* child : statement->children())
        {
            if (lambdaStatementAssigns(child, name, returnsUnassigned))
            {
                return true;
            }
            if (returnsUnassigned)
            {
                return false;
            }
        }
        return false;
    case ast::AstNodeKind::IfStatement:
    {
        if (lambdaExpressionAssigns(statement->first(), name))
        {
            return true;
        }
        bool thenReturns = false;
        bool elseReturns = false;
        const bool thenAssigns = lambdaStatementAssigns(statement->second(), name, thenReturns);
        const bool elseAssigns =
            statement->third() != nullptr && lambdaStatementAssigns(statement->third(), name, elseReturns);
        if (thenReturns || elseReturns)
        {
            returnsUnassigned = true;
        }
        return thenAssigns && elseAssigns;
    }
    case ast::AstNodeKind::ThrowStatement:
        return true;
    case ast::AstNodeKind::ReturnStatement:
        if (lambdaExpressionAssigns(statement->first(), name))
        {
            return true;
        }
        returnsUnassigned = true;
        return false;
    case ast::AstNodeKind::ExpressionStatement:
    case ast::AstNodeKind::VariableDeclarationStatement:
        return lambdaExpressionAssigns(statement->first(), name) ||
               std::ranges::any_of(statement->children(),
                                   [&](const ast::AstNode* child)
                                   {
                                       return child != nullptr && child->first() != nullptr &&
                                              lambdaExpressionAssigns(child->first(), name);
                                   });
    default:
        return false;
    }
}
} // namespace

bool ProjectMethodBodyModel::analyzeLambdaSyntaxBody(const ast::AstNode* syntax, std::size_t methodMemberOrdinal,
                                                     std::size_t lambdaScope, bool inferAnonymous,
                                                     std::string& returnType, MethodLambdaBinding& binding,
                                                     diagnostics::DiagnosticEngine& diagnostics)
{
    if (syntax->first() == nullptr)
    {
        diagnostics.report(diagnostics::DiagnosticId::ExpectedExpression, diagnostics::DiagnosticSeverity::Error,
                           syntax->range(), "lambda requires a body");
        return false;
    }
    if (binding.blockBody && inferAnonymous)
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidConversion, diagnostics::DiagnosticSeverity::Error,
                           syntax->range(),
                           "an unconverted lambda with an inferred return type requires an expression body; "
                           "convert a block-bodied lambda to an explicit fn* target");
        return false;
    }
    if (binding.blockBody)
    {
        analyzeBlock(syntax->first(), methodMemberOrdinal, lambdaScope, false, diagnostics);
        return !diagnostics.hasErrors();
    }
    ExpressionResult body = analyzeExpression(syntax->first(), methodMemberOrdinal, lambdaScope, diagnostics,
                                              isDelegateTypeKey(returnType));
    if (body.methodGroup && isDelegateTypeKey(returnType))
    {
        body =
            bindMethodGroupToDelegate(syntax->first(), body, returnType, methodMemberOrdinal, lambdaScope, diagnostics);
    }
    bool bodyValid = body.valid;
    if (body.valid && inferAnonymous && returnType.empty())
    {
        returnType = body.typeKey;
        binding.returnTypeKey = returnType;
    }
    else if (body.valid && inferAnonymous && !classifyImportedFlexibleConversion(body, returnType).exists())
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidConversion, diagnostics::DiagnosticSeverity::Error,
                           syntax->first()->range(),
                           "recursive generic-lambda body type '" + body.typeKey +
                               "' is not implicitly convertible to inferred return type '" + returnType + "'");
        bodyValid = false;
    }
    else if (body.valid && returnType == "builtin:void" && body.typeKey != "builtin:void")
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidConversion, diagnostics::DiagnosticSeverity::Error,
                           syntax->first()->range(), "void delegate lambda expression body must have type void");
        bodyValid = false;
    }
    if (body.valid && !inferAnonymous && returnType != "builtin:void" &&
        !classifyImportedFlexibleConversion(body, returnType).exists())
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidConversion, diagnostics::DiagnosticSeverity::Error,
                           syntax->first()->range(),
                           "lambda expression body type '" + body.typeKey +
                               "' is not implicitly convertible to delegate return type '" + returnType + "'");
        bodyValid = false;
    }
    return bodyValid;
}

bool ProjectMethodBodyModel::analyzeLambdaBodyAndCaptures(const ast::AstNode* syntax, std::size_t methodMemberOrdinal,
                                                          std::size_t lambdaScope, bool inferAnonymous,
                                                          std::string& returnType, MethodLambdaBinding& binding,
                                                          diagnostics::DiagnosticEngine& diagnostics)
{
    const std::size_t nameBindingBegin = nameBindings_.size();
    const OwnershipFlowSnapshot previousOwnershipFlow = captureOwnershipFlow();
    const std::optional<std::size_t> previousLambda = currentLambdaOrdinal_;
    const std::string previousReturn = currentLambdaReturnTypeKey_;
    const std::string previousError = currentLambdaErrorTypeKey_;
    currentLambdaOrdinal_ = binding.lambdaOrdinal;
    currentLambdaReturnTypeKey_ = returnType;
    currentLambdaErrorTypeKey_ = binding.errorTypeKey;
    activeLambdaBindings_.push_back(&binding);
    const std::size_t previousCatchDepth = currentCatchDepth_;
    currentCatchDepth_ = 0;
    // EN: Freeze C-13: a lambda body runs later, outside the try blocks around its creation.
    // ES: Congelamiento C-13: el cuerpo de una lambda corre despues, fuera de los try que la rodean.
    std::vector<std::vector<std::string>> previousErrorHandlers = std::move(activeErrorHandlers_);
    activeErrorHandlers_.clear();
    bool bodyValid = analyzeLambdaSyntaxBody(syntax, methodMemberOrdinal, lambdaScope, inferAnonymous, returnType,
                                             binding, diagnostics);
    activeErrorHandlers_ = std::move(previousErrorHandlers);
    currentLambdaOrdinal_ = previousLambda;
    currentLambdaReturnTypeKey_ = previousReturn;
    currentLambdaErrorTypeKey_ = previousError;
    currentCatchDepth_ = previousCatchDepth;
    activeLambdaBindings_.pop_back();
    restoreOwnershipFlow(previousOwnershipFlow);
    // Nested lambda bodies are analyzed while their parent body is being walked.  Claim only the
    // bindings not already claimed by a child, so the parent's capture scan cannot accidentally
    // treat names used solely inside a nested lambda as direct parent uses.
    for (std::size_t index = nameBindingBegin; index < nameBindings_.size(); ++index)
    {
        if (!lambdaByNameBindingOrdinal_.contains(index))
        {
            lambdaByNameBindingOrdinal_[index] = binding.lambdaOrdinal;
        }
    }
    if (!collectLambdaCaptures(binding, nameBindingBegin, methodMemberOrdinal, diagnostics))
    {
        bodyValid = false;
    }
    return bodyValid;
}

bool ProjectMethodBodyModel::validateStaticLambdaCaptures(const ast::AstNode* syntax,
                                                          const MethodLambdaBinding& binding, bool bodyValid,
                                                          diagnostics::DiagnosticEngine& diagnostics) const
{
    // NS304-T04-F05: static is an AST modifier, never a substring of unrelated textual metadata.
    // Local functions are represented as lambdas, so use their structural modifier and retain a
    // precise diagnostic that identifies the source construct.
    if (!bodyValid || binding.captures.empty() || !syntax->hasModifier(TokenKind::KwStatic))
    {
        return bodyValid;
    }
    const bool localFunction = syntax->auxiliaryText().starts_with("local-function:");
    diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                       syntax->range(),
                       localFunction ? "a static local function cannot capture variables from the enclosing scope"
                                     : "a static lambda cannot capture variables from the enclosing scope");
    return false;
}

bool ProjectMethodBodyModel::computeLambdaClosureLayout(const ast::AstNode* syntax, MethodLambdaBinding& binding,
                                                        diagnostics::DiagnosticEngine& diagnostics) const
{
    std::vector<language::Capture> closureCaptures;
    closureCaptures.reserve(binding.captures.size());
    for (const MethodLambdaCapture& capture : binding.captures)
    {
        // The current native environment stores one cell pointer per capture. Copy/move own an
        // independent cell; ref/ref-mut share the source cell, but the environment slot layout
        // is deliberately identical and therefore stable at the MIR boundary.
        closureCaptures.push_back(language::Capture{capture.name, sizeof(void*), alignof(void*), capture.mode, true});
    }
    std::string closureLayoutError;
    if (!language::computeClosureLayout(closureCaptures, binding.closureLayout, closureLayoutError))
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                           syntax->range(), closureLayoutError);
        binding.callableTrait = language::callableTrait(closureCaptures);
        return false;
    }
    binding.callableTrait = language::callableTrait(closureCaptures);
    return true;
}

bool ProjectMethodBodyModel::validateLambdaEnvironmentRestrictions(const ast::AstNode* syntax,
                                                                   std::string_view delegateTypeKey,
                                                                   std::size_t methodMemberOrdinal, bool inferAnonymous,
                                                                   const MethodLambdaBinding& binding,
                                                                   diagnostics::DiagnosticEngine& diagnostics) const
{
    bool valid = true;
    const ClassMemberSymbol* lambdaOwner = methodSymbol(methodMemberOrdinal);
    if (lambdaOwner != nullptr && lambdaOwner->isNoHeap && !binding.captures.empty())
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                           syntax->range(),
                           "capturing closure allocates an environment and is not allowed in a noheap callable");
        valid = false;
    }
    if (isExternCDelegateTypeKey(delegateTypeKey) && !binding.captures.empty())
    {
        diagnostics.report(
            diagnostics::DiagnosticId::InvalidConversion, diagnostics::DiagnosticSeverity::Error, syntax->range(),
            // C4-01: the text names both forms of the rule and the explicit channel. / El texto nombra ambas formas
            //     de la regla y el canal explicito.
            "extern C lambda must not capture state; a C function pointer has no environment channel, so a lambda "
            "converted to one cannot capture state: pass the state through the API's user data pointer");
        valid = false;
    }
    if (inferAnonymous && !binding.captures.empty())
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidConversion, diagnostics::DiagnosticSeverity::Error,
                           syntax->range(),
                           "an unconverted lambda is a zero-size non-capturing value and cannot capture state; "
                           "use an explicit closure target");
        valid = false;
    }
    return valid;
}

std::string ProjectMethodBodyModel::lambdaResultTypeKey(const ast::AstNode* syntax,
                                                        std::span<const std::string> parameterTypes,
                                                        std::string_view returnType, std::size_t methodMemberOrdinal,
                                                        bool inferAnonymous, bool bodyValid,
                                                        MethodLambdaBinding& binding) const
{
    std::string resultTypeKey = binding.delegateTypeKey;
    if (!inferAnonymous || !bodyValid)
    {
        return resultTypeKey;
    }
    language::AnonymousLambdaType anonymousIdentity;
    anonymousIdentity.ownerOrdinal = methodMemberOrdinal;
    anonymousIdentity.lambdaOrdinal = binding.lambdaOrdinal;
    anonymousIdentity.signature.parameters.assign(parameterTypes.begin(), parameterTypes.end());
    anonymousIdentity.signature.result = returnType;
    anonymousIdentity.signature.carrier = language::FunctionCarrier::Pointer;
    anonymousIdentity.signature.callingConvention = language::CallingConvention::NativeSharp;
    // NS304-T04-F02: efectos noheap/unsafe del lambda, guardados por el parser como
    // sufijo "effects:<efecto>" del auxiliaryText (tras la lista de capturas).
    if (const std::string_view auxiliary = syntax->auxiliaryText(); !auxiliary.empty())
    {
        const std::size_t effectsPos = auxiliary.rfind("effects:");
        if (effectsPos != std::string_view::npos)
        {
            const std::string_view effect = auxiliary.substr(effectsPos + 8U);
            if (effect.find("noheap") != std::string_view::npos)
            {
                anonymousIdentity.signature.isNoHeap = true;
            }
            if (effect.find("unsafe") != std::string_view::npos)
            {
                anonymousIdentity.signature.isUnsafe = true;
            }
        }
        const std::size_t conventionPos = auxiliary.rfind("calling-convention:");
        if (conventionPos != std::string_view::npos)
        {
            const std::string_view convention = auxiliary.substr(conventionPos + 19U);
            if (convention.find('C') != std::string_view::npos)
            {
                anonymousIdentity.signature.callingConvention = language::CallingConvention::C;
            }
        }
    }
    resultTypeKey = language::anonymousLambdaTypeIdentity(anonymousIdentity);
    binding.delegateTypeKey = resultTypeKey;
    return resultTypeKey;
}

namespace
{
// EN: C5-07. A sysv_abi callback whose values are 32/64-bit integers, floating values, bool or pointers: LLVM's
//     x86_64_sysvcc classifies them as Clang does, so a NativeSharp thunk of that convention is exact. Records,
//     narrow integers (extension rules) and 128-bit values need Clang's plan and stay out.
// ES: C5-07. Un callback sysv_abi cuyos valores son enteros de 32/64 bits, flotantes, bool o punteros: x86_64_sysvcc
//     de LLVM los clasifica como Clang, asi un thunk NativeSharp de esa convencion es exacto. Records, enteros
//     estrechos y valores de 128 bits necesitan el plan de Clang y quedan fuera.
bool sysvScalarCallback(const language::FunctionType& function)
{
    const auto scalar = [](std::string_view key)
    {
        return key == "builtin:int" || key == "builtin:uint" || key == "builtin:long" || key == "builtin:ulong" ||
               key == "builtin:nint" || key == "builtin:nuint" || key == "builtin:float" || key == "builtin:double" ||
               key == "builtin:bool" || key.ends_with('*') ||
               // A 128-bit integer is LLVM's direct `i128` under both (two integer registers, RAX:RDX). / Un entero
               //     de 128 bits es el `i128` directo de LLVM en ambos.
               key == "builtin:i128" || key == "builtin:u128";
    };
    if (function.variadic)
    {
        return false;
    }
    for (const auto& parameter : function.parameters)
    {
        if (!scalar(parameter))
        {
            return false;
        }
    }
    return function.result == "builtin:void" || scalar(function.result);
}

// EN: C5-07. Records by value and narrow integers follow the Clang plan of the C typedef that names the pointer
//     type (the compilation attaches it; without one the callback is rejected there). 128-bit values, half and
//     other carriers stay out.
// ES: C5-07. Records por valor y enteros estrechos siguen el plan de Clang del typedef C que nombra el tipo de
//     puntero (la compilacion lo adjunta; sin el, el callback se rechaza alli). 128 bits, half y otros quedan fuera.
bool sysvCallback(const language::FunctionType& function)
{
    if (sysvScalarCallback(function))
    {
        return true;
    }
    const auto planned = [](std::string_view key)
    {
        return key == "builtin:int" || key == "builtin:uint" || key == "builtin:long" || key == "builtin:ulong" ||
               key == "builtin:nint" || key == "builtin:nuint" || key == "builtin:float" || key == "builtin:double" ||
               key == "builtin:bool" || key == "builtin:sbyte" || key == "builtin:byte" || key == "builtin:short" ||
               key == "builtin:ushort" || key.ends_with('*') || key.starts_with("type:");
    };
    if (function.variadic)
    {
        return false;
    }
    for (const auto& parameter : function.parameters)
    {
        if (!planned(parameter))
        {
            return false;
        }
    }
    return function.result == "builtin:void" || planned(function.result);
}

constexpr std::string_view kSysVCallbackLimit =
    " (sysv_abi callbacks take and return integers, floating values, bool, pointers and C records; other values "
    "need a plan Clang does not give)";
} // namespace

ProjectMethodBodyModel::ExpressionResult
ProjectMethodBodyModel::bindLambdaToDelegate(const ast::AstNode* syntax, std::string_view delegateTypeKey,
                                             std::size_t methodMemberOrdinal, std::size_t scopeOrdinal,
                                             diagnostics::DiagnosticEngine& diagnostics)
{
    ExpressionResult result;
    if (syntax == nullptr || syntax->kind() != ast::AstNodeKind::LambdaExpression)
    {
        return result;
    }
    if (const auto target = language::parseFunctionTypeIdentity(delegateTypeKey);
        target && target->callingConvention == language::CallingConvention::SysV && !sysvCallback(*target))
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidConversion, diagnostics::DiagnosticSeverity::Error,
                           syntax->range(),
                           "conversion of a lambda to this sysv_abi function pointer is not yet supported" +
                               std::string(kSysVCallbackLimit));
        return result;
    }
    if (const auto target = language::parseFunctionTypeIdentity(delegateTypeKey);
        target && target->callingConvention == language::CallingConvention::RegCall)
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidConversion, diagnostics::DiagnosticSeverity::Error,
                           syntax->range(),
                           "conversion of a lambda to a regcall function pointer is not yet supported");
        return result;
    }
    if (const auto target = language::parseFunctionTypeIdentity(delegateTypeKey);
        target && (target->callingConvention == language::CallingConvention::PreserveMost ||
                   target->callingConvention == language::CallingConvention::PreserveAll ||
                   target->callingConvention == language::CallingConvention::PreserveNone ||
                   // T19-028. / T19-028.
                   target->callingConvention == language::CallingConvention::Swift ||
                   target->callingConvention == language::CallingConvention::SwiftAsync ||
                   target->callingConvention == language::CallingConvention::IntelOclBicc))
    {
        diagnostics.report(
            diagnostics::DiagnosticId::InvalidConversion, diagnostics::DiagnosticSeverity::Error, syntax->range(),
            "conversion of a lambda to a " + std::string(language::callingConventionName(target->callingConvention)) +
                " function pointer is not yet supported");
        return result;
    }
    if (genericConstraintModel_ != nullptr && !genericConstraintModel_->specializationSatisfiesConstraints(syntax))
    {
        genericConstraintModel_->reportSpecializationConstraintViolations(syntax, syntax->range(), diagnostics);
        return result;
    }
    const bool inferAnonymous = delegateTypeKey.empty();
    std::string returnType;
    std::vector<std::string> parameterTypes;
    std::size_t delegateOrdinal = std::numeric_limits<std::size_t>::max();
    if (!resolveLambdaDelegateSignature(syntax, delegateTypeKey, inferAnonymous, returnType, parameterTypes,
                                        delegateOrdinal, diagnostics))
    {
        return result;
    }
    const std::size_t lambdaOrdinal = nextLambdaOrdinal_++;
    MethodLambdaBinding binding =
        createLambdaBinding(syntax, delegateTypeKey, methodMemberOrdinal, scopeOrdinal, lambdaOrdinal, delegateOrdinal,
                            inferAnonymous, returnType, parameterTypes);
    const std::vector<const ast::AstNode*> delegateParameters = delegateLambdaParameters(delegateOrdinal);
    const std::size_t lambdaScope = createScope(MethodScopeKind::Block, methodMemberOrdinal, scopeOrdinal);
    if (!bindLambdaParameters(syntax, delegateParameters, parameterTypes, methodMemberOrdinal, lambdaScope,
                              inferAnonymous, binding, diagnostics))
    {
        return result;
    }
    // EN: T08-002: a lambda converted to a structural C callback receives the `const` and `volatile`
    //     pointees of the callback's parameters, like the parameters of a C function: the body may not
    //     write through a `const T*` and reads a `volatile T*` with volatile accesses.
    // ES: T08-002: una lambda convertida a un callback C estructural recibe los datos apuntados `const` y
    //     `volatile` de los parámetros del callback, igual que los parámetros de una función C: el cuerpo
    //     no puede escribir mediante un `const T*` y lee un `volatile T*` con accesos volatile.
    if (const std::optional<language::FunctionType> structural = delegatePointeeQualifiers(delegateTypeKey))
    {
        const std::vector<std::size_t>& parameterLocals = scopes_[lambdaScope].localOrdinals;
        for (std::size_t index = 0; index < parameterLocals.size() && index < parameterTypes.size(); ++index)
        {
            MethodLocalSymbol& parameter = locals_[parameterLocals[index]];
            if ((index < binding.parameterByReference.size() && binding.parameterByReference[index]) ||
                parameter.typeKey.empty() || parameter.typeKey.back() != '*')
            {
                continue;
            }
            parameter.pointerPointeeReadonly =
                parameter.pointerPointeeReadonly || language::functionParameterPointeeReadonly(*structural, index);
            parameter.pointerPointeeVolatile =
                parameter.pointerPointeeVolatile || language::functionParameterPointeeVolatile(*structural, index);
            // T19-038: a lambda for a C function type with `_Atomic T*` parameters. / Una lambda para un tipo de
            //     funcion C con parametros `_Atomic T*`.
            parameter.cppPointerPointeeAtomic =
                parameter.cppPointerPointeeAtomic || language::functionParameterPointeeAtomic(*structural, index);
        }
    }
    bindLocalFunctionSelf(syntax, parameterTypes, returnType, methodMemberOrdinal, lambdaScope, binding);
    bool bodyValid = analyzeLambdaBodyAndCaptures(syntax, methodMemberOrdinal, lambdaScope, inferAnonymous, returnType,
                                                  binding, diagnostics);
    bodyValid = validateStaticLambdaCaptures(syntax, binding, bodyValid, diagnostics);
    if (!computeLambdaClosureLayout(syntax, binding, diagnostics))
    {
        bodyValid = false;
    }
    if (!validateLambdaEnvironmentRestrictions(syntax, delegateTypeKey, methodMemberOrdinal, inferAnonymous, binding,
                                               diagnostics))
    {
        bodyValid = false;
    }
    // EN: An out parameter of a lambda is an obligation, as in a method (LKF-316): the binder marked
    //     it assigned on entry, so a body that never wrote it, or wrote it on one branch only, handed
    //     the caller an uninitialized value.
    // ES: Un parámetro out de una lambda es una obligación, como en un método (LKF-316): el binder lo
    //     marcaba asignado al entrar, y un cuerpo que no lo escribía, o solo en una rama, entregaba
    //     al llamador un valor sin inicializar.
    for (const ast::AstNode* parameter : syntax->children())
    {
        if (!bodyValid || parameter == nullptr)
        {
            continue;
        }
        const std::string_view pass = parameter->auxiliaryText();
        if (pass != "pass:out" && !pass.starts_with("pass:out|"))
        {
            continue;
        }
        const ast::AstNode* body = syntax->first();
        bool returnsUnassigned = false;
        const bool assigned = binding.blockBody ? lambdaStatementAssigns(body, parameter->text(), returnsUnassigned)
                                                : lambdaExpressionAssigns(body, parameter->text());
        if (assigned)
        {
            continue;
        }
        diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                           parameter->range(),
                           "out parameter '" + std::string(parameter->text()) +
                               "' of the lambda is not assigned on every path that completes normally");
        bodyValid = false;
    }
    std::string resultTypeKey = lambdaResultTypeKey(syntax, parameterTypes, returnType, methodMemberOrdinal,
                                                    inferAnonymous, bodyValid, binding);
    const language::CallableTrait callableTrait = binding.callableTrait;
    lambdaBindings_.push_back(std::move(binding));

    if (!bodyValid)
    {
        return result;
    }
    result.typeKey = std::move(resultTypeKey);
    result.callableTrait = callableTrait;
    result.valid = true;
    result.assignable = false;
    result.ownershipFreshOwner = !inferAnonymous && !isExternCDelegateTypeKey(delegateTypeKey);
    recordExpressionType(syntax, methodMemberOrdinal, scopeOrdinal, result);
    return result;
}

std::vector<std::size_t>
ProjectMethodBodyModel::compatibleDelegateMethods(const ExpressionResult& methodGroup,
                                                  const std::vector<std::string>& parameterTypes,
                                                  std::string_view returnType, std::string_view expectedErrorType) const
{
    std::vector<std::size_t> compatible;
    for (const std::size_t candidateOrdinal : methodGroup.methodCandidates)
    {
        const ClassMemberSymbol* candidatePointer = methodSymbol(candidateOrdinal);
        if (candidatePointer == nullptr)
        {
            continue;
        }
        const ClassMemberSymbol& candidate = *candidatePointer;
        if (candidate.kind != ClassMemberKind::Method || candidate.parameters.size() != parameterTypes.size())
        {
            continue;
        }
        // EN: An extern C delegate cannot carry a NativeSharp exception: its thunk traps one that
        //     escapes (CallbackExceptionEscape), so a throwing method still binds. Exact error-type
        //     matching (73b03a394 made the fixture throw) rejected the binding the trap exists for.
        // ES: Un delegado extern C no transporta excepciones NativeSharp: su thunk atrapa la que
        //     escapa (CallbackExceptionEscape), así que un método que lanza se sigue enlazando. La
        //     igualdad exacta del tipo de error rechazaba el enlace para el que existe la trampa.
        if (candidate.declaredTypeKey != returnType ||
            (candidate.declaredErrorTypeKey != expectedErrorType && expectedErrorType != "extern-c-trap"))
        {
            continue;
        }
        bool exact = true;
        for (std::size_t index = 0; index < parameterTypes.size(); ++index)
        {
            if (candidate.parameters[index].typeKey == parameterTypes[index])
            {
                continue;
            }
            exact = false;
            break;
        }
        if (exact)
        {
            compatible.push_back(candidateOrdinal);
        }
    }
    return compatible;
}

bool ProjectMethodBodyModel::validateDelegateMethodTarget(const ast::AstNode* syntax,
                                                          const ExpressionResult& methodGroup,
                                                          std::string_view delegateTypeKey, std::size_t selected,
                                                          const ClassMemberSymbol& target, bool& interfaceDispatch,
                                                          bool& virtualDispatch,
                                                          diagnostics::DiagnosticEngine& diagnostics) const
{
    const auto structuralTarget = language::parseFunctionTypeIdentity(delegateTypeKey);
    const bool targetSysV =
        structuralTarget && structuralTarget->callingConvention == language::CallingConvention::SysV;
    const bool targetRegCall =
        structuralTarget && structuralTarget->callingConvention == language::CallingConvention::RegCall;
    const bool targetPreserveMost =
        structuralTarget && structuralTarget->callingConvention == language::CallingConvention::PreserveMost;
    const bool targetPreserveAll =
        structuralTarget && structuralTarget->callingConvention == language::CallingConvention::PreserveAll;
    const bool targetPreserveNone =
        structuralTarget && structuralTarget->callingConvention == language::CallingConvention::PreserveNone;
    // EN: T19-028. A swiftcall, swiftasynccall or intel_ocl_bicc pointer takes only a C/C++ function with that same
    //     convention. / ES: Un puntero swiftcall, swiftasynccall o intel_ocl_bicc solo toma una funcion C/C++ con esa
    //     misma convencion.
    const std::string plannedTarget =
        structuralTarget && (structuralTarget->callingConvention == language::CallingConvention::Swift ||
                             structuralTarget->callingConvention == language::CallingConvention::SwiftAsync ||
                             structuralTarget->callingConvention == language::CallingConvention::IntelOclBicc)
            ? std::string(language::callingConventionName(structuralTarget->callingConvention))
            : std::string();
    if (std::any_of(target.cppObjectSizeModes.begin(), target.cppObjectSizeModes.end(),
                    [](const auto mode)
                    {
                        return mode != 0;
                    }))
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidConversion, diagnostics::DiagnosticSeverity::Error,
                           syntax != nullptr ? syntax->range() : SourceRange{},
                           "a function with pass_object_size cannot be converted to a function pointer");
        return false;
    }
    if (selected >= namespaceCallableBase_ && namespaceFunctionModel_ != nullptr)
    {
        const std::size_t functionOrdinal = selected - namespaceCallableBase_;
        if (functionOrdinal >= namespaceFunctionModel_->functions().size())
        {
            return false;
        }
        const NamespaceFunctionSymbol& function = namespaceFunctionModel_->functions()[functionOrdinal];
        if (std::any_of(function.cppObjectSizeModes.begin(), function.cppObjectSizeModes.end(),
                        [](const auto mode)
                        {
                            return mode != 0;
                        }))
        {
            diagnostics.report(diagnostics::DiagnosticId::InvalidConversion, diagnostics::DiagnosticSeverity::Error,
                               syntax != nullptr ? syntax->range() : SourceRange{},
                               "a function with pass_object_size cannot be converted to a function pointer");
            return false;
        }
        if ((function.cppCallingConvention == "preserve_most") != targetPreserveMost ||
            (function.cppCallingConvention == "preserve_all") != targetPreserveAll ||
            (function.cppCallingConvention == "preserve_none") != targetPreserveNone)
        {
            diagnostics.report(diagnostics::DiagnosticId::InvalidConversion, diagnostics::DiagnosticSeverity::Error,
                               syntax != nullptr ? syntax->range() : SourceRange{},
                               "conversion of a preserve convention function to a pointer is not yet supported");
            return false;
        }
        const bool plannedSource = function.cppCallingConvention == "swiftcall" ||
                                   function.cppCallingConvention == "swiftasynccall" ||
                                   function.cppCallingConvention == "intel_ocl_bicc";
        if ((plannedSource || !plannedTarget.empty()) && function.cppCallingConvention != plannedTarget)
        {
            diagnostics.report(diagnostics::DiagnosticId::InvalidConversion, diagnostics::DiagnosticSeverity::Error,
                               syntax != nullptr ? syntax->range() : SourceRange{},
                               "C function '" + function.name + "' uses the '" + function.cppCallingConvention +
                                   "' calling convention, which the function pointer type does not use");
            return false;
        }
        if ((function.cppCallingConvention == "regcall") != targetRegCall)
        {
            diagnostics.report(diagnostics::DiagnosticId::InvalidConversion, diagnostics::DiagnosticSeverity::Error,
                               syntax != nullptr ? syntax->range() : SourceRange{},
                               "conversion between regcall and another function pointer convention is not supported");
            return false;
        }
        if (function.definitionSyntax == nullptr && !function.isExternC && !function.isPrecompiled &&
            function.cppCanonicalIdentity.empty())
        {
            diagnostics.report(diagnostics::DiagnosticId::MissingFunctionDefinition,
                               diagnostics::DiagnosticSeverity::Error,
                               syntax != nullptr ? syntax->range() : SourceRange{},
                               "namespace function '" + function.signatureKey +
                                   "' is used as a delegate target but has no definition");
            return false;
        }
        if (function.cppCallingConvention == "sysv_abi" && !targetSysV)
        {
            diagnostics.report(diagnostics::DiagnosticId::InvalidConversion, diagnostics::DiagnosticSeverity::Error,
                               syntax != nullptr ? syntax->range() : SourceRange{},
                               "conversion of a sysv_abi function to a delegate is not yet supported");
            return false;
        }
        // C5-07: a NativeSharp function reaches a scalar sysv_abi pointer through its thunk. / Una funcion
        //     NativeSharp llega a un puntero sysv_abi escalar por su thunk.
        const auto sysvTarget = language::parseFunctionTypeIdentity(delegateTypeKey);
        if (targetSysV && (function.cppCanonicalIdentity.empty() ? !(sysvTarget && sysvCallback(*sysvTarget))
                                                                 : function.cppCallingConvention != "sysv_abi"))
        {
            diagnostics.report(
                diagnostics::DiagnosticId::InvalidConversion, diagnostics::DiagnosticSeverity::Error,
                syntax != nullptr ? syntax->range() : SourceRange{},
                "conversion of a method to this sysv_abi function pointer is not yet supported" +
                    std::string(function.cppCanonicalIdentity.empty() ? kSysVCallbackLimit : std::string_view{}));
            return false;
        }
        // EN: T08-D22: a C function keeps its own address (T08-D18), so a C callback type must use the same
        //     calling convention: cdecl and `__vectorcall` never stand in for each other.
        // ES: T08-D22: una funcion C conserva su direccion (T08-D18), asi que el tipo de callback C debe usar
        //     la misma convencion: cdecl y `__vectorcall` nunca se sustituyen.
        if (!function.cppCanonicalIdentity.empty() && isExternCDelegateTypeKey(delegateTypeKey))
        {
            std::optional<language::CallingConvention> convention;
            if (const auto structural = language::parseFunctionTypeIdentity(delegateTypeKey))
            {
                convention = structural->callingConvention;
            }
            else if (nameLookup_ != nullptr && delegateTypeKey.starts_with("type:"))
            {
                const std::optional<std::size_t> ordinal =
                    nameLookup_->typeOrdinalForIdentity(delegateTypeKey.substr(5));
                const NamedTypeDeclaration* type = ordinal ? nameLookup_->typeForOrdinal(*ordinal) : nullptr;
                if (type != nullptr && type->syntax != nullptr)
                {
                    convention = type->syntax->hasModifier(lexer::TokenKind::KwVectorCall)
                                     ? language::CallingConvention::VectorCall
                                     : language::CallingConvention::C;
                }
            }
            const bool sourceVectorCall = function.cppCallingConvention == "vectorcall";
            if (convention &&
                (*convention == language::CallingConvention::C ||
                 *convention == language::CallingConvention::VectorCall) &&
                sourceVectorCall != (*convention == language::CallingConvention::VectorCall))
            {
                diagnostics.report(diagnostics::DiagnosticId::InvalidConversion, diagnostics::DiagnosticSeverity::Error,
                                   syntax != nullptr ? syntax->range() : SourceRange{},
                                   "C function '" + function.name + "' uses the '" + function.cppCallingConvention +
                                       "' calling convention, which the callback type '" +
                                       std::string(delegateTypeKey) + "' does not use");
                return false;
            }
        }
    }
    else if (targetPreserveMost || targetPreserveAll || targetPreserveNone || !plannedTarget.empty())
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidConversion, diagnostics::DiagnosticSeverity::Error,
                           syntax != nullptr ? syntax->range() : SourceRange{},
                           "conversion of a method to a preserve convention function pointer is not yet supported");
        return false;
    }
    else if (targetRegCall)
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidConversion, diagnostics::DiagnosticSeverity::Error,
                           syntax != nullptr ? syntax->range() : SourceRange{},
                           "conversion of a method to a regcall function pointer is not yet supported");
        return false;
    }
    else if (const auto sysvTarget = language::parseFunctionTypeIdentity(delegateTypeKey);
             targetSysV && !(sysvTarget && sysvCallback(*sysvTarget)))
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidConversion, diagnostics::DiagnosticSeverity::Error,
                           syntax != nullptr ? syntax->range() : SourceRange{},
                           "conversion of a method to this sysv_abi function pointer is not yet supported" +
                               std::string(kSysVCallbackLimit));
        return false;
    }
    // Interop Foundation (callbacks C -> NativeSharp): an extern C delegate value IS a raw C
    // function pointer -- no cell, no receiver channel, no closure environment. Only a STATIC
    // method can convert; an instance method would need somewhere to smuggle `this` and a C
    // function pointer has none. The pointer produced is the internal function itself, whose
    // LLVM signature is the Win64 C ABI for every C-expressible type since Stage 40.2 --
    // certified against an MSVC-ABI host executing under Wine.
    if (isExternCDelegateTypeKey(delegateTypeKey) && !target.isStatic)
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidConversion, diagnostics::DiagnosticSeverity::Error,
                           syntax != nullptr ? syntax->range() : SourceRange{},
                           "extern C delegate requires a static method; a C function pointer has no receiver");
        return false;
    }
    interfaceDispatch = !target.isStatic && methodGroup.receiverTypeOrdinal.has_value() && interfaceModel_ != nullptr &&
                        interfaceModel_->isInterface(*methodGroup.receiverTypeOrdinal);
    virtualDispatch = !target.isStatic && !interfaceDispatch && !methodGroup.baseReceiver &&
                      (target.isAbstract || target.isVirtual || target.isOverride);
    if (target.isAbstract && !virtualDispatch && !interfaceDispatch)
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidConversion, diagnostics::DiagnosticSeverity::Error,
                           syntax != nullptr ? syntax->range() : SourceRange{},
                           "an abstract method value requires virtual or interface dispatch through a receiver");
        return false;
    }
    if (!target.isStatic && target.declaringTypeIsStruct)
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidConversion, diagnostics::DiagnosticSeverity::Error,
                           syntax != nullptr ? syntax->range() : SourceRange{},
                           "Stage 42 delegate instance targets must be class references; "
                           "struct receiver lifetime capture is deferred");
        return false;
    }
    const bool receiverIsFreshObject = methodGroup.receiverSyntax != nullptr &&
                                       methodGroup.receiverSyntax->kind() == ast::AstNodeKind::ObjectCreationExpression;
    if (!target.isStatic && !methodGroup.methodGroupMovesReceiver &&
        (methodGroup.ownershipFreshOwner || receiverIsFreshObject))
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidConversion, diagnostics::DiagnosticSeverity::Error,
                           syntax != nullptr ? syntax->range() : SourceRange{},
                           "temporary receiver cannot be borrowed by a method value; use "
                           "move(receiver.Method) to transfer receiver ownership explicitly");
        return false;
    }
    return true;
}

ProjectMethodBodyModel::ExpressionResult ProjectMethodBodyModel::recordMethodGroupDelegateBinding(
    const ast::AstNode* syntax, const ExpressionResult& methodGroup, std::string_view delegateTypeKey,
    std::size_t delegateOrdinal, std::size_t selected, const ClassMemberSymbol& target, bool interfaceDispatch,
    bool virtualDispatch, std::size_t methodMemberOrdinal, std::size_t scopeOrdinal)
{
    MethodDelegateBinding binding;
    binding.kind = MethodDelegateOperationKind::Create;
    binding.syntax = syntax;
    binding.methodMemberOrdinal = methodMemberOrdinal;
    binding.scopeOrdinal = scopeOrdinal;
    binding.delegateTypeKey = std::string(delegateTypeKey);
    binding.delegateTypeOrdinal = delegateOrdinal;
    binding.selectedMemberOrdinal = selected;
    binding.staticTarget = target.isStatic;
    binding.virtualDispatch = virtualDispatch;
    binding.interfaceDispatch = interfaceDispatch;
    binding.ownsReceiver = methodGroup.methodGroupMovesReceiver;
    binding.receiverSourceLocalOrdinal = methodGroup.ownershipSourceLocalOrdinal;
    binding.receiverSourceParameterOrdinal = methodGroup.ownershipSourceParameterOrdinal;
    if (!target.isStatic)
    {
        binding.receiverSyntax = methodGroup.receiverSyntax;
        binding.receiverTypeKey = methodGroup.receiverTypeKey;
        binding.receiverTypeOrdinal = methodGroup.receiverTypeOrdinal;
        if (binding.receiverSyntax == nullptr && contextHasImplicitThis(methodMemberOrdinal))
        {
            binding.receiverTypeKey = implicitThisTypeKey(methodMemberOrdinal);
            binding.receiverTypeOrdinal = target.declaringTypeOrdinal;
        }
    }
    binding.resultTypeKey = std::string(delegateTypeKey);
    const bool ownsReceiver = binding.ownsReceiver;
    delegateBindings_.push_back(std::move(binding));
    ExpressionResult result;
    result.typeKey = std::string(delegateTypeKey);
    result.valid = true;
    result.assignable = false;
    if (!isExternCDelegateTypeKey(delegateTypeKey))
    {
        result.ownershipFreshOwner = true;
    }
    if (!target.isStatic && !ownsReceiver)
    {
        result.boundMethodBorrowsReceiver = true;
        result.ownershipSourceLocalOrdinal = methodGroup.ownershipSourceLocalOrdinal;
        result.ownershipSourceParameterOrdinal = methodGroup.ownershipSourceParameterOrdinal;
        result.borrowedLocalOrdinal = methodGroup.borrowedLocalOrdinal;
    }
    return result;
}

ProjectMethodBodyModel::ExpressionResult
ProjectMethodBodyModel::bindMethodGroupToDelegate(const ast::AstNode* syntax, const ExpressionResult& methodGroup,
                                                  std::string_view delegateTypeKey, std::size_t methodMemberOrdinal,
                                                  std::size_t scopeOrdinal, diagnostics::DiagnosticEngine& diagnostics)
{
    ExpressionResult result;
    if (!methodGroup.methodGroup || memberModel_ == nullptr)
    {
        return result;
    }
    // A delegate would bypass the readonly receiver check at its later invocation.
    if (methodGroup.readonlyBorrowedObject)
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                           syntax != nullptr ? syntax->range() : SourceRange{},
                           "readonly borrowed object cannot bind an unchecked class method");
        return result;
    }
    std::string returnType;
    std::vector<std::string> parameterTypes;
    std::size_t delegateOrdinal = 0;
    if (!delegateSignature(delegateTypeKey, returnType, parameterTypes, delegateOrdinal))
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidConversion, diagnostics::DiagnosticSeverity::Error,
                           syntax != nullptr ? syntax->range() : SourceRange{},
                           "method group target is not a Stage 42 delegate type");
        return result;
    }
    std::vector<std::size_t> compatible =
        compatibleDelegateMethods(methodGroup, parameterTypes, returnType,
                                  isExternCDelegateTypeKey(delegateTypeKey) ? std::string("extern-c-trap")
                                                                            : delegateErrorTypeKey(delegateTypeKey));
    if (nameLookup_ != nullptr && delegateOrdinal < nameLookup_->namedTypes().size())
    {
        const std::vector<ParameterPassKind> passKinds =
            declaredDelegatePassKinds(nameLookup_->namedTypes()[delegateOrdinal]);
        std::vector<std::size_t> matching;
        for (const std::size_t candidateOrdinal : compatible)
        {
            const ClassMemberSymbol* candidate = methodSymbol(candidateOrdinal);
            if (candidate != nullptr && passKindsMatch(*candidate, passKinds))
            {
                matching.push_back(candidateOrdinal);
            }
        }
        compatible = std::move(matching);
    }
    // EN: T08-002: a structural C callback type records volatile pointees; only a method whose
    //     signature carries exactly the same qualification may become that callback.
    // ES: T08-002: un tipo de callback C estructural registra datos apuntados volatile; solo un método
    //     cuya firma tenga exactamente la misma calificación puede convertirse en ese callback.
    // EN: Named delegates declared with C pointer aliases carry the same flags (T08-002).
    // ES: Los delegates con nombre declarados con alias de puntero C llevan las mismas marcas (T08-002).
    const std::optional<language::FunctionType> qualifiedTarget = delegatePointeeQualifiers(delegateTypeKey);
    std::vector<std::size_t> qualified;
    for (const std::size_t ordinal : compatible)
    {
        const ClassMemberSymbol* candidate = methodSymbol(ordinal);
        if (candidate != nullptr && methodPointeeVolatileMatches(*candidate, qualifiedTarget))
        {
            qualified.push_back(ordinal);
        }
    }
    compatible = std::move(qualified);
    if (compatible.empty())
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidConversion, diagnostics::DiagnosticSeverity::Error,
                           syntax != nullptr ? syntax->range() : SourceRange{},
                           "no method in the method group exactly matches delegate signature '" +
                               std::string(delegateTypeKey) + "' in Stage 42");
        return result;
    }
    if (compatible.size() != 1)
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidCall, diagnostics::DiagnosticSeverity::Error,
                           syntax != nullptr ? syntax->range() : SourceRange{},
                           "ambiguous method group conversion to delegate type '" + std::string(delegateTypeKey) + "'");
        return result;
    }
    const std::size_t selected = compatible.front();
    const ClassMemberSymbol* target = methodSymbol(selected);
    if (target == nullptr)
    {
        return result;
    }
    // EN: LKF-286: a method group bound without comparing ownership. A method taking an owned
    //     parameter, bound to a target that lends it, released the caller's object a second time
    //     (heap corruption); an owned return bound to a target that returns no owner leaked. A
    //     function type declares no ownership, so it lends every parameter and returns no owner.
    // ES: LKF-286: un grupo de métodos se enlazaba sin comparar la propiedad. Un método con un
    //     parámetro owned, enlazado a un destino que lo presta, liberaba otra vez el objeto del
    //     llamador (corrupción de heap); un retorno owned enlazado a un destino sin dueño se perdía.
    //     Un tipo función no declara propiedad: presta todos sus parámetros y no devuelve dueño.
    {
        const bool structuralTarget = !(nameLookup_ != nullptr && delegateOrdinal < nameLookup_->namedTypes().size());
        bool targetReturnsOwned = false;
        const std::vector<bool> targetOwnsParameter =
            ownedDelegateArgumentParameters(delegateOrdinal, target->parameters.size(), targetReturnsOwned);
        const std::string shown = structuralTarget
                                      ? std::string("the function type")
                                      : "delegate '" +
                                            std::string(nameLookup_->namedTypes()[delegateOrdinal].syntax != nullptr
                                                            ? nameLookup_->namedTypes()[delegateOrdinal].syntax->text()
                                                            : std::string_view(delegateTypeKey)) +
                                            "'";
        const std::string advice =
            structuralTarget
                ? "; a function type lends every parameter and returns no owner, so bind the method to a delegate "
                  "declared with the same ownership"
                : "; declare the delegate with the same ownership as the method";
        std::optional<std::string> mismatch;
        for (std::size_t index = 0; index < target->parameters.size() && !mismatch.has_value(); ++index)
        {
            const bool methodOwns = target->parameters[index].ownership == sema::OwnershipKind::Owned;
            const bool targetOwns = index < targetOwnsParameter.size() && targetOwnsParameter[index];
            if (methodOwns != targetOwns)
            {
                mismatch = "parameter '" + target->parameters[index].name + "' is " + (methodOwns ? "owned" : "lent") +
                           " by the method and " + (targetOwns ? "owned" : "lent") + " by " + shown;
            }
        }
        const bool methodReturnsOwned = target->declaredOwnership == sema::OwnershipKind::Owned;
        if (!mismatch.has_value() && methodReturnsOwned != targetReturnsOwned)
        {
            mismatch = std::string("the method returns ") + (methodReturnsOwned ? "an owner" : "no owner") + " and " +
                       shown + (targetReturnsOwned ? " returns an owner" : " returns no owner");
        }
        if (mismatch.has_value())
        {
            diagnostics.report(diagnostics::DiagnosticId::InvalidConversion, diagnostics::DiagnosticSeverity::Error,
                               syntax != nullptr ? syntax->range() : SourceRange{},
                               "method group '" + target->name + "' cannot bind to " + shown + ": " + *mismatch +
                                   advice);
            return result;
        }
    }
    bool interfaceDispatch = false;
    bool virtualDispatch = false;
    if (!validateDelegateMethodTarget(syntax, methodGroup, delegateTypeKey, selected, *target, interfaceDispatch,
                                      virtualDispatch, diagnostics))
    {
        return result;
    }
    return recordMethodGroupDelegateBinding(syntax, methodGroup, delegateTypeKey, delegateOrdinal, selected, *target,
                                            interfaceDispatch, virtualDispatch, methodMemberOrdinal, scopeOrdinal);
}

std::optional<std::size_t> ProjectMethodBodyModel::eventBackingMember(std::size_t eventMemberOrdinal) const noexcept
{
    if (memberModel_ == nullptr || eventMemberOrdinal >= memberModel_->members().size())
    {
        return std::nullopt;
    }
    const ClassMemberSymbol& event = memberModel_->members()[eventMemberOrdinal];
    if (event.kind != ClassMemberKind::Event)
    {
        return std::nullopt;
    }
    for (const std::size_t ordinal : memberModel_->membersOfType(event.declaringTypeOrdinal))
    {
        if (ordinal >= memberModel_->members().size())
        {
            continue;
        }
        const ClassMemberSymbol& candidate = memberModel_->members()[ordinal];
        if (candidate.isEventBacking && candidate.associatedName == event.name && candidate.isStatic == event.isStatic)
        {
            return ordinal;
        }
    }
    return std::nullopt;
}

} // namespace nativesharp::frontend
