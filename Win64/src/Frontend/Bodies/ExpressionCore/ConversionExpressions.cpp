#include "nativesharp/Frontend/ProjectMethodBodyModel.h"
#include "../Support/OwnershipArgumentClassification.h"
#include "../Support/OperatorClassification.h"
#include "../Support/IntegralConstantArithmetic.h"
#include "../Support/OwnershipFlowSnapshotQueries.h"

#include "../MethodBodyInternals.h"
#include "../../Internal/Stage37ConstantValue.h"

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
#include "nativesharp/Language/PointerLevelQualifiers.h"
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
using method_body_detail::pointerContract;
using method_body_detail::Stage37ConstantKind;
using method_body_detail::Stage37ConstantValue;
using method_body_detail::writeMethodBodyTrace;

ProjectMethodBodyModel::ExpressionResult ProjectMethodBodyModel::analyzeExpressionKindAssignmentExpression(
    const ast::AstNode* expression, [[maybe_unused]] std::size_t methodMemberOrdinal,
    [[maybe_unused]] std::size_t scopeOrdinal, [[maybe_unused]] diagnostics::DiagnosticEngine& diagnostics,
    [[maybe_unused]] bool allowMethodGroup, [[maybe_unused]] bool allowEvent, [[maybe_unused]] bool allowMove,
    [[maybe_unused]] bool allowConstructorPropertyWrite)
{
    ExpressionResult result;
    switch (expression->kind())
    {
    case ast::AstNodeKind::AssignmentExpression:
        result = analyzeAssignment(expression, methodMemberOrdinal, scopeOrdinal, diagnostics);
        break;
    default:
        break;
    }
    return result;
}

ProjectMethodBodyModel::ExpressionResult
ProjectMethodBodyModel::analyzeExpressionKindTypeTestExpressionOrSafeCastExpression(
    const ast::AstNode* expression, [[maybe_unused]] std::size_t methodMemberOrdinal,
    [[maybe_unused]] std::size_t scopeOrdinal, [[maybe_unused]] diagnostics::DiagnosticEngine& diagnostics,
    [[maybe_unused]] bool allowMethodGroup, [[maybe_unused]] bool allowEvent, [[maybe_unused]] bool allowMove,
    [[maybe_unused]] bool allowConstructorPropertyWrite)
{
    ExpressionResult result;
    switch (expression->kind())
    {
    case ast::AstNodeKind::TypeTestExpression:
    case ast::AstNodeKind::SafeCastExpression:
    {
        const ExpressionResult operand =
            analyzeExpression(expression->first(), methodMemberOrdinal, scopeOrdinal, diagnostics);
        if (memberModel_ == nullptr || nameLookup_ == nullptr)
        {
            break;
        }
        const std::string targetTypeKey = memberModel_->canonicalTypeKey(expression->typeSyntax(), *nameLookup_);
        // C++ pointer type tests use the C++ object's RTTI, never the
        // NativeSharp class descriptor. Other is/as rules remain unchanged.
        if (expression->kind() == ast::AstNodeKind::TypeTestExpression && operand.valid &&
            operand.typeKey.starts_with("type:") && operand.typeKey.ends_with('*') &&
            operand.typeKey.find('*') == operand.typeKey.size() - 1 && targetTypeKey.starts_with("type:") &&
            targetTypeKey.ends_with('*') && targetTypeKey.find('*') == targetTypeKey.size() - 1)
        {
            const auto sourceOrdinal = nameLookup_->typeOrdinalForIdentity(
                std::string_view(operand.typeKey).substr(5, operand.typeKey.size() - 6));
            const auto targetOrdinal = nameLookup_->typeOrdinalForIdentity(
                std::string_view(targetTypeKey).substr(5, targetTypeKey.size() - 6));
            const auto* source = sourceOrdinal ? nameLookup_->cppImportedType(*sourceOrdinal) : nullptr;
            const auto* target = targetOrdinal ? nameLookup_->cppImportedType(*targetOrdinal) : nullptr;
            if (source && target && source->origin == CppImportedTypeOrigin::CppRecord &&
                target->origin == CppImportedTypeOrigin::CppRecord && source->clangUsr && target->clangUsr)
            {
                result.typeKey = "builtin:bool";
                result.valid = true;
                runtimeTypeBindings_.push_back(
                    MethodRuntimeTypeBinding{MethodRuntimeTypeOperationKind::TypeTest, expression, methodMemberOrdinal,
                                             scopeOrdinal, operand.typeKey, targetTypeKey, *targetOrdinal, false});
                break;
            }
        }
        const std::optional<std::size_t> targetType = referenceTypeOrdinalForTypeKey(targetTypeKey);
        const bool sourceIsReference = operand.typeKey == "builtin:null" || isReferenceTypeKey(operand.typeKey);
        if (!operand.valid || isErrorType(targetTypeKey))
        {
            break;
        }
        if (!targetType.has_value())
        {
            diagnostics.report(diagnostics::DiagnosticId::InvalidConversion, diagnostics::DiagnosticSeverity::Error,
                               expression->range(),
                               std::string(expression->kind() == ast::AstNodeKind::TypeTestExpression ? "is" : "as") +
                                   " target must be a class or interface reference type");
            break;
        }
        if (!sourceIsReference || !canRuntimeReferenceConvert(operand.typeKey, targetTypeKey))
        {
            diagnostics.report(diagnostics::DiagnosticId::InvalidConversion, diagnostics::DiagnosticSeverity::Error,
                               expression->range(),
                               "no runtime reference conversion exists from '" + operand.typeKey + "' to '" +
                                   targetTypeKey + "'");
            break;
        }

        result.typeKey = expression->kind() == ast::AstNodeKind::TypeTestExpression ? "builtin:bool" : targetTypeKey;
        result.valid = true;
        if (expression->kind() == ast::AstNodeKind::SafeCastExpression)
        {
            result.objectLifetimeOwnership = operand.objectLifetimeOwnership;
            result.storageOwnership = operand.storageOwnership;
            if (operand.readonlyBorrowedObject)
            {
                result.readonlyBorrowedObject = true;
                result.readonlyReceiver = true;
                result.ownership = sema::OwnershipKind::Borrowed;
            }
        }
        runtimeTypeBindings_.push_back(MethodRuntimeTypeBinding{
            expression->kind() == ast::AstNodeKind::TypeTestExpression ? MethodRuntimeTypeOperationKind::TypeTest
                                                                       : MethodRuntimeTypeOperationKind::SafeCast,
            expression, methodMemberOrdinal, scopeOrdinal, operand.typeKey, targetTypeKey, *targetType,
            interfaceModel_ != nullptr && interfaceModel_->isInterface(*targetType)});
        break;
    }
    default:
        break;
    }
    return result;
}

bool ProjectMethodBodyModel::validateNamedCast(ExpressionResult& result, const ExpressionResult& operand,
                                               const ast::AstNode* expression, std::string_view namedCast,
                                               bool targetPointeeReadonly,
                                               [[maybe_unused]] diagnostics::DiagnosticEngine& diagnostics) const
{
    const bool sourcePointer = ProjectTypeConversion::isPointer(operand.typeKey);
    const bool targetPointer = ProjectTypeConversion::isPointer(result.typeKey);
    bool allowed = false;
    if (namedCast == "const_cast")
    {
        // Qualifiers are source-only and ABI-neutral. The
        // base/indirection identity must therefore remain byte-for-byte equal.
        allowed = sourcePointer && targetPointer && operand.typeKey == result.typeKey;
        if (allowed)
        {
            result.pointerPointeeReadonly = targetPointeeReadonly;
        }
    }
    else if (namedCast == "reinterpret_cast")
    {
        const bool sourceAddress = sourcePointer || isPointerSizedIntegralTypeKey(operand.typeKey);
        const bool targetAddress = targetPointer || isPointerSizedIntegralTypeKey(result.typeKey);
        allowed = sourceAddress && targetAddress &&
                  !(operand.pointerPointeeReadonly && targetPointer && !targetPointeeReadonly);
    }
    else if (namedCast == "static_cast")
    {
        const bool numeric =
            ProjectTypeConversion::isNumeric(operand.typeKey) && ProjectTypeConversion::isNumeric(result.typeKey);
        const bool enumNumeric =
            (isEnumTypeKey(operand.typeKey) && ProjectTypeConversion::isIntegral(result.typeKey)) ||
            (ProjectTypeConversion::isIntegral(operand.typeKey) && isEnumTypeKey(result.typeKey));
        const bool voidPointerRecovery =
            sourcePointer && targetPointer && (operand.typeKey == "builtin:void*" || result.typeKey == "builtin:void*");
        const ProjectImplicitConversion implicit =
            classifyImplicit(operand.typeKey, result.typeKey, operand.integerConstant);
        allowed =
            operand.typeKey == result.typeKey || numeric || enumNumeric || voidPointerRecovery || implicit.exists();
        if (operand.pointerPointeeReadonly && targetPointer && !targetPointeeReadonly)
        {
            allowed = false;
        }
    }
    if (allowed)
    {
        return true;
    }
    diagnostics.report(diagnostics::DiagnosticId::InvalidConversion, diagnostics::DiagnosticSeverity::Error,
                       expression->range(),
                       std::string(namedCast) + " cannot convert '" + operand.typeKey + "' to '" + result.typeKey +
                           "' under its restricted contract");
    result.valid = false;
    return false;
}

bool ProjectMethodBodyModel::applyUserDefinedCast(ExpressionResult& result, const ExpressionResult& operand,
                                                  const ast::AstNode* expression,
                                                  const ProjectConversionClassifier& classifier,
                                                  [[maybe_unused]] std::size_t methodMemberOrdinal,
                                                  [[maybe_unused]] std::size_t scopeOrdinal,
                                                  [[maybe_unused]] diagnostics::DiagnosticEngine& diagnostics)
{
    const ProjectImplicitConversion userConversion =
        classifier.classifyExplicitUserDefined(operand.typeKey, result.typeKey);
    if ((userConversion.kind != ProjectConversionKind::UserDefinedImplicit &&
         userConversion.kind != ProjectConversionKind::UserDefinedExplicit) ||
        !userConversion.userDefinedMemberOrdinal.has_value())
    {
        return false;
    }
    if (operand.readonlyBorrowedObject)
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidConversion, diagnostics::DiagnosticSeverity::Error,
                           expression->range(), "readonly borrowed object cannot be passed to an unchecked conversion");
        result.valid = false;
        return true;
    }
    const std::vector<ExpressionResult> arguments = {operand};
    ExpressionResult converted = resolveSyntheticCall(
        expression, methodMemberOrdinal, scopeOrdinal,
        userConversion.kind == ProjectConversionKind::UserDefinedImplicit ? "op_Implicit" : "op_Explicit",
        {*userConversion.userDefinedMemberOrdinal}, arguments, nullptr, {}, std::nullopt, false, false, diagnostics);
    if (converted.valid)
    {
        result = converted;
    }
    return true;
}

bool ProjectMethodBodyModel::validateFunctionPointerCast(
    ExpressionResult& result, const ExpressionResult& operand, const ast::AstNode* expression,
    [[maybe_unused]] diagnostics::DiagnosticEngine& diagnostics) const
{
    // C1.1 "function-pointer round trip". A delegate type key is neither a class
    // nor an interface, so before this existed NOTHING classified a cast that
    // touched one: `(nint)fp`, `(Fn)raw` and `(Other)fp` all sailed through the
    // frontend untyped and died in the backend as "Stage 34 local initialization
    // failed" (measured). The round trip is now a first-class, explicitly
    // classified conversion in BOTH directions, and the cases that are NOT part of
    // it get a real diagnostic here instead of a backend crash:
    //
    //   extern C delegate <-> nint/nuint      address in, address out
    //   extern C delegate <-> T* / void*      the GetProcAddress shape
    //   extern C delegate <-> extern C delegate   explicit reinterpret between
    //                                             two foreign signatures
    //
    // Why the reinterpret is EXPLICIT-only and never implicit: on Win64 there is
    // exactly one native C calling convention, so the convention is fixed by
    // `extern C` itself and is part of the type -- what distinguishes two extern C
    // delegate types is their SIGNATURE, and reinterpreting one signature as
    // another is precisely the unchecked act `wglGetProcAddress` forces on every
    // caller. Requiring the cast keeps that act visible in the source.
    //
    // An ORDINARY delegate stays out of all of this: it is a 16-byte heap cell
    // (code + receiver), not an address, so casting one to an integer or pointer
    // would hand out the cell -- exactly the miscompile Stage 55.x measured on the
    // creation side (a cell pointer handed to C, invoked, exit 5 for an answer of
    // 42). It is rejected by name.
    const bool sourceIsExternCFunctionPointer = isExternCDelegateTypeKey(operand.typeKey);
    const bool targetIsExternCFunctionPointer = isExternCDelegateTypeKey(result.typeKey);
    const bool sourceIsAddressLike = sourceIsExternCFunctionPointer || isRawPointerTypeKey(operand.typeKey) ||
                                     isPointerSizedIntegralTypeKey(operand.typeKey);
    const bool targetIsAddressLike = targetIsExternCFunctionPointer || isRawPointerTypeKey(result.typeKey) ||
                                     isPointerSizedIntegralTypeKey(result.typeKey);
    if (sourceIsExternCFunctionPointer || targetIsExternCFunctionPointer)
    {
        if (!sourceIsAddressLike || !targetIsAddressLike)
        {
            diagnostics.report(diagnostics::DiagnosticId::InvalidConversion, diagnostics::DiagnosticSeverity::Error,
                               expression->range(),
                               "an extern C function pointer converts only to and from another "
                               "extern C function pointer, a raw pointer or nint/nuint; cannot "
                               "convert '" +
                                   operand.typeKey + "' to '" + result.typeKey + "'");
            result.valid = false;
        }
        return true;
    }
    if (isAnyDelegateTypeKey(operand.typeKey) || isAnyDelegateTypeKey(result.typeKey))
    {
        if (operand.typeKey != result.typeKey && (sourceIsAddressLike || targetIsAddressLike))
        {
            diagnostics.report(diagnostics::DiagnosticId::InvalidConversion, diagnostics::DiagnosticSeverity::Error,
                               expression->range(),
                               "an ordinary delegate is a code+receiver cell, not an address; "
                               "declare the type 'extern C delegate' to convert between '" +
                                   operand.typeKey + "' and '" + result.typeKey + "'");
            result.valid = false;
            return true;
        }
    }
    return false;
}

bool ProjectMethodBodyModel::isNativeSharpClassReference(std::string_view typeKey) const noexcept
{
    if (nameLookup_ == nullptr)
    {
        return false;
    }
    const std::optional<std::size_t> ordinal = referenceTypeOrdinalForTypeKey(typeKey);
    return ordinal.has_value() && *ordinal < nameLookup_->namedTypes().size() &&
           nameLookup_->namedTypes()[*ordinal].kind == NamedTypeDeclarationKind::Class &&
           nameLookup_->cppImportedType(*ordinal) == nullptr;
}

void ProjectMethodBodyModel::validateReferenceCast(ExpressionResult& result, const ExpressionResult& operand,
                                                   const ast::AstNode* expression,
                                                   const ProjectConversionClassifier& classifier,
                                                   [[maybe_unused]] std::size_t methodMemberOrdinal,
                                                   [[maybe_unused]] std::size_t scopeOrdinal,
                                                   [[maybe_unused]] diagnostics::DiagnosticEngine& diagnostics)
{
    const bool sourceIsReference = operand.typeKey == "builtin:null" || isReferenceTypeKey(operand.typeKey);
    const std::optional<std::size_t> targetType = referenceTypeOrdinalForTypeKey(result.typeKey);
    const bool targetIsReference = targetType.has_value();
    if (!sourceIsReference && !targetIsReference)
    {
        return;
    }
    // EN: X3-04 / X3c. A class that derives from a C++ class converts to a pointer to that C++ class or any public
    //     non-virtual base of it: the object C++ sees, held in the class's hidden fields.
    // ES: X3-04 / X3c. Una clase que deriva de una clase C++ se convierte a un puntero a esa clase C++ o a cualquiera
    //     de sus bases publicas no virtuales: el objeto que ve C++, guardado en los campos ocultos de la clase.
    if (sourceIsReference && !targetIsReference && memberModel_ != nullptr && nameLookup_ != nullptr &&
        result.typeKey.starts_with("type:") && result.typeKey.ends_with('*') && !result.typeKey.ends_with("**"))
    {
        const ProjectImplicitConversion implicit =
            classifier.classifyImplicit(operand.typeKey, result.typeKey, operand.integerConstant);
        if (implicit.exists() && implicit.kind == ProjectConversionKind::CppPointerUpcast)
        {
            return;
        }
        const auto source = referenceTypeOrdinalForTypeKey(operand.typeKey);
        const auto target =
            nameLookup_->typeOrdinalForIdentity(std::string_view(result.typeKey).substr(5, result.typeKey.size() - 6));
        if (source && target)
        {
            for (const std::size_t member : memberModel_->membersOfType(*source))
            {
                if (member < memberModel_->members().size() &&
                    memberModel_->members()[member].cppInterfaceTypeOrdinal == target)
                {
                    return;
                }
            }
        }
    }
    // EN: CV1. A NativeSharp class object and an untyped C pointer convert explicitly into each other: the pointer is
    //     the object's address, as a C API keeps a `void*` context and hands it back to a callback. The conversion
    //     moves no ownership: the pointer does not own the object and the reference made from it does not either, so
    //     the object must outlive every use of the pointer. Only `void*`, so that no typed pointer reads the object as
    //     other storage, and only explicitly; the backend converts both directions as the same address.
    if ((result.typeKey == "builtin:void*" && isNativeSharpClassReference(operand.typeKey)) ||
        (operand.typeKey == "builtin:void*" && isNativeSharpClassReference(result.typeKey)))
    {
        return;
    }
    if (!sourceIsReference || !targetIsReference || !canRuntimeReferenceConvert(operand.typeKey, result.typeKey))
    {
        diagnostics.report(
            diagnostics::DiagnosticId::InvalidConversion, diagnostics::DiagnosticSeverity::Error, expression->range(),
            "invalid explicit reference conversion from '" + operand.typeKey + "' to '" + result.typeKey + "'");
        result.valid = false;
        return;
    }
    const ProjectImplicitConversion implicit =
        classifier.classifyImplicit(operand.typeKey, result.typeKey, operand.integerConstant);
    if (!implicit.exists() && operand.typeKey != "builtin:null")
    {
        runtimeTypeBindings_.push_back(MethodRuntimeTypeBinding{
            MethodRuntimeTypeOperationKind::CheckedCast, expression, methodMemberOrdinal, scopeOrdinal, operand.typeKey,
            result.typeKey, *targetType, interfaceModel_ != nullptr && interfaceModel_->isInterface(*targetType)});
    }
}

ProjectMethodBodyModel::ExpressionResult ProjectMethodBodyModel::analyzeExpressionKindCastExpression(
    const ast::AstNode* expression, [[maybe_unused]] std::size_t methodMemberOrdinal,
    [[maybe_unused]] std::size_t scopeOrdinal, [[maybe_unused]] diagnostics::DiagnosticEngine& diagnostics,
    [[maybe_unused]] bool allowMethodGroup, [[maybe_unused]] bool allowEvent, [[maybe_unused]] bool allowMove,
    [[maybe_unused]] bool allowConstructorPropertyWrite)
{
    ExpressionResult result;
    // EN: L-006. `(GLADloadproc)glfwGetProcAddress`: a function group cast to a function-pointer type. A single
    //     candidate is first bound to its own natural function type, as `var` infers it, and the explicit cast then
    //     reinterprets that function pointer as the target type (the existing explicit reinterpretation between
    //     function types). Before, the group was rejected as a cast operand.
    // ES: L-006. Un grupo de funciones convertido explicitamente a un tipo puntero a funcion. Una candidata unica se
    //     enlaza primero a su tipo de funcion natural, como lo infiere `var`, y el cast explicito reinterpreta ese
    //     puntero como el tipo destino. Antes, el grupo se rechazaba como operando de un cast.
    const std::string castTarget = memberModel_ != nullptr && nameLookup_ != nullptr
                                       ? memberModel_->canonicalTypeKey(expression->typeSyntax(), *nameLookup_)
                                       : std::string{};
    const bool functionCast = isDelegateTypeKey(castTarget);
    ExpressionResult operand =
        analyzeExpression(expression->first(), methodMemberOrdinal, scopeOrdinal, diagnostics, functionCast);
    if (functionCast && operand.methodGroup)
    {
        const ClassMemberSymbol* candidate =
            operand.methodCandidates.size() == 1U ? methodSymbol(operand.methodCandidates[0]) : nullptr;
        if (candidate == nullptr || candidate->kind != ClassMemberKind::Method)
        {
            diagnostics.report(diagnostics::DiagnosticId::InvalidType, diagnostics::DiagnosticSeverity::Error,
                               expression->range(),
                               "a function group cast to a function-pointer type needs exactly one overload");
            return result;
        }
        language::FunctionType signature;
        if (candidate->hasImplicitThis)
        {
            signature.parameters.emplace_back("abi:this");
        }
        for (const MethodParameterSymbol& parameter : candidate->parameters)
        {
            signature.parameters.push_back(parameter.typeKey);
        }
        signature.result = candidate->declaredTypeKey;
        // The pointee qualifiers of the natural `fn*`, as T08-002 copies them for `var`. / Los calificadores.
        if (candidate->hasImplicitThis)
        {
            signature.parameterPointeeVolatile.push_back(false);
        }
        for (const MethodParameterSymbol& parameter : candidate->parameters)
        {
            signature.parameterPointeeVolatile.push_back(parameter.pointerPointeeVolatile);
        }
        signature.resultPointeeVolatile = candidate->declaredPointerPointeeVolatile;
        if (candidate->hasImplicitThis)
        {
            signature.parameterPointeeReadonly.push_back(false);
        }
        for (const MethodParameterSymbol& parameter : candidate->parameters)
        {
            signature.parameterPointeeReadonly.push_back(parameter.pointerPointeeReadonly);
        }
        signature.resultPointeeReadonly = candidate->declaredPointerPointeeReadonly;
        signature.carrier = language::FunctionCarrier::Pointer;
        signature.callingConvention =
            candidate->isExternC ? language::CallingConvention::C : language::CallingConvention::NativeSharp;
        signature.errorType = candidate->declaredErrorTypeKey;
        signature.lifetime = candidate->returnLifetimeName;
        signature.variadic = candidate->isVariadic;
        signature.isUnsafe = candidate->isUnsafe;
        signature.isNoHeap = candidate->isNoHeap;
        operand = bindMethodGroupToDelegate(expression->first(), operand, language::functionTypeIdentity(signature),
                                            methodMemberOrdinal, scopeOrdinal, diagnostics);
    }
    if (memberModel_ == nullptr || nameLookup_ == nullptr)
    {
        return result;
    }
    result.typeKey = castTarget;
    result.valid = operand.valid && !isErrorType(result.typeKey);
    // EN: C2-06. A `void` expression has no value to convert (a C function or macro that returns nothing); before,
    //     the cast reached the backend and failed there.
    // ES: C2-06. Una expresion `void` no tiene valor que convertir (una funcion o macro C que no devuelve nada);
    //     antes, el cast llegaba al backend y fallaba ahi.
    if (operand.valid && operand.typeKey == "builtin:void" && result.typeKey != "builtin:void")
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidConversion, diagnostics::DiagnosticSeverity::Error,
                           expression->range(),
                           "cannot convert a 'void' expression to '" + result.typeKey + "': it has no value");
        result.valid = false;
        return result;
    }
    result.objectLifetimeOwnership = operand.objectLifetimeOwnership;
    result.storageOwnership = operand.storageOwnership;
    const bool targetPointeeReadonly =
        expression->typeSyntax() != nullptr && expression->typeSyntax()->isPointeeConst();
    const bool targetPointeeVolatile =
        expression->typeSyntax() != nullptr && expression->typeSyntax()->isPointeeVolatile();
    const language::PointerContract targetPointerContract = pointerContractFromSyntax(expression->typeSyntax());
    result.pointerPointeeReadonly = targetPointeeReadonly;
    result.pointerPointeeVolatile = targetPointeeVolatile;
    // C1-02: an explicit cast states every level. / Un cast explicito declara cada nivel.
    result.pointerLevelQualifiers =
        expression->typeSyntax() != nullptr ? expression->typeSyntax()->pointerLevelQualifiers() : 0U;
    result.pointerNullable = targetPointerContract.nullable;
    result.pointerHasProvenance = targetPointerContract.hasProvenance;
    result.pointerKnownAlignment = targetPointerContract.knownAlignment;
    result.pointerAddressSpace = targetPointerContract.addressSpace;
    result.onePastEndPointer = operand.onePastEndPointer;
    // A void pointer's immediate pointee is the pointer object for a multi-level target.
    const bool voidToPointerChain =
        operand.typeKey == "builtin:void*" && language::pointerDepthOfTypeKey(result.typeKey) > 1;
    const bool immediateTargetConst =
        voidToPointerChain ? language::pointerLevelConst(result.pointerLevelQualifiers, 0) : targetPointeeReadonly;
    const bool immediateTargetVolatile =
        voidToPointerChain ? language::pointerLevelVolatile(result.pointerLevelQualifiers, 0) : targetPointeeVolatile;
    if (result.valid && operand.pointerPointeeVolatile &&
        ((ProjectTypeConversion::isPointer(result.typeKey) && !immediateTargetVolatile) ||
         isPointerSizedIntegralTypeKey(result.typeKey)))
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidConversion, diagnostics::DiagnosticSeverity::Error,
                           expression->range(), "conversion would discard pointer pointee volatile qualification");
        result.valid = false;
        return result;
    }
    const std::string_view namedCast = expression->auxiliaryText().starts_with("cast:")
                                           ? std::string_view(expression->auxiliaryText()).substr(5U)
                                           : std::string_view{};
    if (result.valid && !namedCast.empty() &&
        !validateNamedCast(result, operand, expression, namedCast, targetPointeeReadonly, diagnostics))
    {
        return result;
    }
    if (result.valid && namedCast.empty() && operand.pointerPointeeReadonly &&
        ProjectTypeConversion::isPointer(result.typeKey) && !immediateTargetConst)
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidConversion, diagnostics::DiagnosticSeverity::Error,
                           expression->range(),
                           "a C-style cast cannot discard pointer pointee constness; "
                           "use const_cast<T*> explicitly");
        result.valid = false;
        return result;
    }
    if (!result.valid || inheritanceModel_ == nullptr)
    {
        return result;
    }
    const ProjectConversionClassifier classifier(*inheritanceModel_, interfaceModel_, memberModel_);
    if (applyUserDefinedCast(result, operand, expression, classifier, methodMemberOrdinal, scopeOrdinal, diagnostics))
    {
        return result;
    }
    if (validateFunctionPointerCast(result, operand, expression, diagnostics))
    {
        return result;
    }
    validateReferenceCast(result, operand, expression, classifier, methodMemberOrdinal, scopeOrdinal, diagnostics);
    // EN: X2. An imported C/C++ record cast to a builtin value with no user-defined conversion has no meaning (its
    //     bytes are not a number); it reached the backend and failed there ("unsupported Stage 34 LLVM conversion").
    // ES: X2. Un record C/C++ importado convertido a un valor builtin sin conversion de usuario no tiene sentido;
    // llegaba
    //     al backend y fallaba alli.
    if (result.valid && operand.typeKey != result.typeKey && result.typeKey.starts_with("builtin:") &&
        !ProjectTypeConversion::isPointer(result.typeKey) && operand.typeKey.starts_with("type:") &&
        !operand.typeKey.ends_with('*'))
    {
        if (const auto ordinal = nameLookup_->typeOrdinalForIdentity(std::string_view(operand.typeKey).substr(5)))
        {
            if (const auto* imported = nameLookup_->cppImportedType(*ordinal);
                imported && (imported->origin == CppImportedTypeOrigin::CppRecord ||
                             imported->origin == CppImportedTypeOrigin::CStruct ||
                             imported->origin == CppImportedTypeOrigin::CUnion))
            {
                diagnostics.report(diagnostics::DiagnosticId::InvalidConversion, diagnostics::DiagnosticSeverity::Error,
                                   expression->range(),
                                   "no conversion from C/C++ type '" + operand.typeKey.substr(5) + "' to '" +
                                       result.typeKey.substr(8) +
                                       "'; read one of its fields or call one of its methods");
                result.valid = false;
                return result;
            }
        }
    }
    const NamedTypeDeclaration* targetType =
        operand.readonlyBorrowedObject ? namedTypeForTypeKey(result.typeKey) : nullptr;
    if (result.valid && operand.readonlyBorrowedObject &&
        (isReferenceTypeKey(result.typeKey) || ProjectTypeConversion::isNativeArray(result.typeKey) ||
         (targetType != nullptr && targetType->kind == NamedTypeDeclarationKind::Struct)))
    {
        result.readonlyBorrowedObject = true;
        result.readonlyReceiver = true;
        result.ownership = sema::OwnershipKind::Borrowed;
    }
    return result;
}
} // namespace nativesharp::frontend
