#include "nativesharp/Interop/CppAbiPlanQueries.h"
#include "nativesharp/Interop/CppRegCallAbiValidation.h"
#include "nativesharp/Interop/CppVariadicAbiValidation.h"
#include "../Internal/CppSysVRecordAbi.h"
#include "../Internal/CppSwiftRecordAbi.h"
#include "../Internal/CppRegCallFloatAbi.h"
#include "../Internal/OopLlvmImplementation.h"
#include "../Internal/DropCase.h"
#include "../Internal/LlvmExpressionFrame.h"
#include "../Internal/MatchValuePop.h"
#include "../Internal/CppBoolAbi.h"
#include "OopLlvmSupport.h"
#include "nativesharp/Target/TargetInfo.h"

#include <algorithm>
#include <string>

namespace nativesharp::llvm_backend
{
using namespace llvm_api;

LLVMTypeRef OopLlvmImplementation::createDeclaredFunctionType(const frontend::ProjectOopMirFunction& function,
                                                              bool sretReturn, std::string& error)
{
    if (function.cppVariadicBasePlan)
    {
        const auto& plan = *function.cppVariadicBasePlan;
        if (!interop::validateCppVariadicSysVCallPlan(plan, function.cAbiName, function.parameterTypeKeys.size()) ||
            plan.arguments.size() != function.parameterTypeKeys.size())
        {
            error = "invalid sysv_abi declaration plan";
            return nullptr;
        }
        const auto physicalType = [&](const interop::abi_plan::Type& type) -> LLVMTypeRef
        {
            using interop::abi_plan::TypeKind;
            switch (type.kind)
            {
            case TypeKind::Void:
                return LLVMVoidTypeInContext(context_);
            case TypeKind::Integer:
                return LLVMIntTypeInContext(context_, static_cast<unsigned>(type.widthOrCount));
            case TypeKind::Float:
                return LLVMFloatTypeInContext(context_);
            case TypeKind::Double:
                return LLVMDoubleTypeInContext(context_);
            case TypeKind::Pointer:
                return LLVMPointerTypeInContext(context_, 0);
            case TypeKind::Vector:
                return LLVMVectorType(LLVMFloatTypeInContext(context_), 2);
            default:
                return nullptr;
            }
        };
        auto* result = physicalType(plan.physicalReturn);
        if (plan.physicalReturn.kind == interop::abi_plan::TypeKind::Structure)
        {
            if (plan.physicalReturn.elements.empty() || plan.physicalReturn.elements.size() > 2)
            {
                error = "unsupported sysv_abi declaration return";
                return nullptr;
            }
            std::vector<LLVMTypeRef> fields;
            for (const auto& field : plan.physicalReturn.elements)
            {
                auto* type = physicalType(field);
                if (!type || field.kind == interop::abi_plan::TypeKind::Void)
                {
                    error = "unsupported sysv_abi declaration return field";
                    return nullptr;
                }
                fields.push_back(type);
            }
            result = LLVMStructTypeInContext(context_, fields.data(), static_cast<unsigned>(fields.size()),
                                             plan.physicalReturn.packed);
        }
        if (!result)
        {
            error = "unsupported sysv_abi declaration return";
            return nullptr;
        }
        std::vector<LLVMTypeRef> parameters;
        for (const auto& parameter : plan.physicalParameters)
        {
            auto* type = physicalType(parameter.type);
            if (!type || parameter.type.kind == interop::abi_plan::TypeKind::Void)
            {
                error = "unsupported sysv_abi declaration parameter";
                return nullptr;
            }
            parameters.push_back(type);
        }
        return LLVMFunctionType(result, parameters.data(), static_cast<unsigned>(parameters.size()),
                                function.isVariadic);
    }
    const auto* regCallLayout = findStructLayout(mirModel_, function.returnTypeKey);
    // T09-003: a reconciled C enum result is returned as its underlying integer.
    const std::string regCallReturnKey =
        regCallLayout
            ? function.returnTypeKey
            : frontend::cppEnumAbiScalarKey(&nameLookup_, function.returnTypeKey).value_or(function.returnTypeKey);
    const bool regCallPlainRecords =
        function.cppRegCall && function.cppAbiPlan && !regCallLayout &&
        interop::abi_plan::regCallPhysicalReturnMatchesKey(function.cppAbiPlan->physicalReturn, regCallReturnKey) &&
        interop::abi_plan::isRegCallWin64NonExpandedRecordsReturningScalar(
            *function.cppAbiPlan, function.cAbiName,
            std::any_of(function.parameterTypeKeys.begin(), function.parameterTypeKeys.end(),
                        [&](const std::string& key)
                        {
                            return findStructLayout(mirModel_, key) != nullptr;
                        }));
    const bool regCallScalarReturn =
        function.cppRegCall && function.cppAbiPlan &&
        (regCallPlainRecords ||
         ((regCallReturnKey == "builtin:int" || regCallReturnKey == "builtin:uint") &&
          (interop::abi_plan::isRegCallWin64FloatRecordsReturningInt(*function.cppAbiPlan, function.cAbiName) ||
           interop::abi_plan::isRegCallWin64IndirectRecordsReturningInt(*function.cppAbiPlan, function.cAbiName))) ||
         (regCallReturnKey == "builtin:bool" &&
          interop::abi_plan::isRegCallWin64FloatRecordsReturningBool(*function.cppAbiPlan, function.cAbiName)) ||
         (regCallReturnKey.ends_with('*') &&
          interop::abi_plan::isRegCallWin64FloatRecordsReturningPointer(*function.cppAbiPlan, function.cAbiName)) ||
         ((regCallReturnKey == "builtin:sbyte" || regCallReturnKey == "builtin:byte" ||
           regCallReturnKey == "builtin:short" || regCallReturnKey == "builtin:ushort") &&
          interop::abi_plan::isRegCallWin64FloatRecordsReturningNarrowInteger(*function.cppAbiPlan,
                                                                              function.cAbiName)) ||
         ((regCallReturnKey == "builtin:long" || regCallReturnKey == "builtin:ulong") &&
          interop::abi_plan::isRegCallWin64FloatRecordsReturningInt64(*function.cppAbiPlan, function.cAbiName)) ||
         (regCallReturnKey == "builtin:double" &&
          (interop::abi_plan::isRegCallWin64FloatRecordsReturningDouble(*function.cppAbiPlan, function.cAbiName) ||
           interop::abi_plan::isRegCallWin64IndirectRecordsReturningDouble(*function.cppAbiPlan, function.cAbiName))) ||
         (regCallReturnKey == "builtin:float" &&
          interop::abi_plan::isRegCallWin64FloatRecordsReturningFloat(*function.cppAbiPlan, function.cAbiName)) ||
         (regCallReturnKey == "builtin:void" &&
          (interop::abi_plan::isRegCallWin64FloatRecordsReturningVoid(*function.cppAbiPlan, function.cAbiName) ||
           interop::abi_plan::isRegCallWin64IndirectRecordsReturningVoid(*function.cppAbiPlan, function.cAbiName))));
    const bool regCallPlainRecordReturn =
        function.cppRegCall && function.cppAbiPlan && regCallLayout &&
        interop::abi_plan::isRegCallWin64NonExpandedRecordsReturningRecord(
            *function.cppAbiPlan, function.cAbiName, regCallLayout->size, regCallLayout->alignment);
    if (function.cppRegCall && function.cppAbiPlan &&
        (regCallScalarReturn || regCallPlainRecordReturn ||
         (regCallLayout &&
          (interop::abi_plan::isRegCallWin64FloatRecordInterleaved(*function.cppAbiPlan, function.cAbiName,
                                                                   regCallLayout->size, regCallLayout->alignment) ||
           (interop::abi_plan::isRegCallWin64DoubleRecordInterleaved(*function.cppAbiPlan, function.cAbiName,
                                                                     regCallLayout->size, regCallLayout->alignment) ||
            interop::abi_plan::isRegCallWin64HomogeneousRecordReturn(*function.cppAbiPlan, function.cAbiName,
                                                                     regCallLayout->size, regCallLayout->alignment)) ||
           interop::abi_plan::isRegCallWin64FloatRecordsReturningCompactRecord(
               *function.cppAbiPlan, function.cAbiName, regCallLayout->size, regCallLayout->alignment) ||
           interop::abi_plan::isRegCallWin64FloatRecordsReturningIndirectRecord(
               *function.cppAbiPlan, function.cAbiName, regCallLayout->size, regCallLayout->alignment)))))
    {
        std::vector<LLVMTypeRef> parts;
        const bool indirectReturn =
            regCallLayout &&
            (interop::abi_plan::isRegCallWin64FloatRecordsReturningIndirectRecord(
                 *function.cppAbiPlan, function.cAbiName, regCallLayout->size, regCallLayout->alignment) ||
             (regCallPlainRecordReturn &&
              function.cppAbiPlan->physicalReturn.kind == interop::abi_plan::TypeKind::Void));
        if (indirectReturn)
        {
            parts.push_back(LLVMPointerTypeInContext(context_, 0));
        }
        for (std::size_t i = 0; i < function.cppAbiPlan->logicalParameters.size(); ++i)
        {
            if (function.cppAbiPlan->logicalParameters[i].passing == interop::abi_plan::Passing::Expand)
            {
                const auto& logical = function.cppAbiPlan->logicalParameters[i];
                const auto kind = function.cppAbiPlan->physicalParameters[logical.firstPhysical].type.kind;
                const auto part = kind == interop::abi_plan::TypeKind::Double ? LLVMDoubleTypeInContext(context_)
                                                                              : LLVMFloatTypeInContext(context_);
                parts.insert(parts.end(), logical.physicalCount, part);
                continue;
            }
            const auto& type =
                function.cppAbiPlan->physicalParameters[function.cppAbiPlan->logicalParameters[i].firstPhysical].type;
            const auto kind = type.kind;
            parts.push_back(kind == interop::abi_plan::TypeKind::Float    ? LLVMFloatTypeInContext(context_)
                            : kind == interop::abi_plan::TypeKind::Double ? LLVMDoubleTypeInContext(context_)
                            : kind == interop::abi_plan::TypeKind::Pointer
                                ? LLVMPointerTypeInContext(context_, 0)
                                : LLVMIntTypeInContext(context_, static_cast<unsigned>(type.widthOrCount)));
        }
        LLVMTypeRef result =
            indirectReturn        ? LLVMVoidTypeInContext(context_)
            : regCallScalarReturn ? (regCallReturnKey == "builtin:void"   ? LLVMVoidTypeInContext(context_)
                                     : regCallReturnKey == "builtin:bool" ? LLVMIntTypeInContext(context_, 1)
                                     : regCallReturnKey.ends_with('*')    ? LLVMPointerTypeInContext(context_, 0)
                                     : (regCallReturnKey == "builtin:sbyte" || regCallReturnKey == "builtin:byte")
                                         ? LLVMIntTypeInContext(context_, 8)
                                     : (regCallReturnKey == "builtin:short" || regCallReturnKey == "builtin:ushort")
                                         ? LLVMIntTypeInContext(context_, 16)
                                     : (regCallReturnKey == "builtin:long" || regCallReturnKey == "builtin:ulong")
                                         ? LLVMIntTypeInContext(context_, 64)
                                     : regCallReturnKey == "builtin:float"  ? LLVMFloatTypeInContext(context_)
                                     : regCallReturnKey == "builtin:double" ? LLVMDoubleTypeInContext(context_)
                                                                            : LLVMIntTypeInContext(context_, 32))
            : function.cppAbiPlan->physicalReturn.kind == interop::abi_plan::TypeKind::Integer
                ? LLVMIntTypeInContext(context_,
                                       static_cast<unsigned>(function.cppAbiPlan->physicalReturn.widthOrCount))
                : regCallFloatRecordType(context_, function.cppAbiPlan->physicalReturn);
        if (!result)
        {
            return nullptr;
        }
        return LLVMFunctionType(result, parts.data(), static_cast<unsigned>(parts.size()), false);
    }
    if (function.cppSysVCall && function.cppAbiPlan &&
        (interop::abi_plan::isSysVIndirectRecordWithArguments(*function.cppAbiPlan, function.cAbiName) ||
         (function.cppSysVRecordArguments &&
          (interop::abi_plan::isSysVScalarReturnWithRecordArguments(*function.cppAbiPlan, function.cAbiName) ||
           interop::abi_plan::isSysVDirectPairReturnWithArguments(*function.cppAbiPlan, function.cAbiName) ||
           (function.cppSysVDirectRecordReturn &&
            interop::abi_plan::isSysVDirectSingleReturnWithArguments(*function.cppAbiPlan, function.cAbiName))))))
    {
        std::vector<LLVMTypeRef> parameters;
        for (const auto& parameter : function.cppAbiPlan->physicalParameters)
        {
            const auto& physical = parameter.type;
            parameters.push_back(
                physical.kind == interop::abi_plan::TypeKind::Pointer  ? LLVMPointerTypeInContext(context_, 0)
                : physical.kind == interop::abi_plan::TypeKind::Float  ? LLVMFloatTypeInContext(context_)
                : physical.kind == interop::abi_plan::TypeKind::Double ? LLVMDoubleTypeInContext(context_)
                : physical.kind == interop::abi_plan::TypeKind::Vector
                    ? LLVMVectorType(LLVMFloatTypeInContext(context_), 2)
                    : LLVMIntTypeInContext(context_, static_cast<unsigned>(physical.widthOrCount)));
        }
        const auto& physicalReturn = function.cppAbiPlan->physicalReturn;
        const auto physicalType = [&](const interop::abi_plan::Type& type)
        {
            return type.kind == interop::abi_plan::TypeKind::Float    ? LLVMFloatTypeInContext(context_)
                   : type.kind == interop::abi_plan::TypeKind::Double ? LLVMDoubleTypeInContext(context_)
                   : type.kind == interop::abi_plan::TypeKind::Vector
                       ? LLVMVectorType(LLVMFloatTypeInContext(context_), 2)
                       : LLVMIntTypeInContext(context_, static_cast<unsigned>(type.widthOrCount));
        };
        LLVMTypeRef pairTypes[2];
        if (physicalReturn.kind == interop::abi_plan::TypeKind::Structure)
        {
            pairTypes[0] = physicalType(physicalReturn.elements[0]);
            pairTypes[1] = physicalType(physicalReturn.elements[1]);
        }
        LLVMTypeRef result =
            physicalReturn.kind == interop::abi_plan::TypeKind::Structure
                ? LLVMStructTypeInContext(context_, pairTypes, 2, 0)
            : physicalReturn.kind == interop::abi_plan::TypeKind::Void    ? LLVMVoidTypeInContext(context_)
            : physicalReturn.kind == interop::abi_plan::TypeKind::Pointer ? LLVMPointerTypeInContext(context_, 0)
            : physicalReturn.kind == interop::abi_plan::TypeKind::Vector
                ? LLVMVectorType(LLVMFloatTypeInContext(context_), 2)
            : physicalReturn.kind == interop::abi_plan::TypeKind::Float ? LLVMFloatTypeInContext(context_)
            : physicalReturn.kind == interop::abi_plan::TypeKind::Double
                ? LLVMDoubleTypeInContext(context_)
                : LLVMIntTypeInContext(context_, static_cast<unsigned>(physicalReturn.widthOrCount));
        return LLVMFunctionType(result, parameters.data(), static_cast<unsigned>(parameters.size()), 0);
    }
    if (function.cppSysVCall && function.cppAbiPlan &&
        (interop::abi_plan::isSysVSmallRecordsRoundTrip(*function.cppAbiPlan, function.cAbiName) ||
         interop::abi_plan::isSysVSmallRecordRoundTrip(*function.cppAbiPlan, function.cAbiName) ||
         interop::abi_plan::isSysVSingleVector2FRecordRoundTrip(*function.cppAbiPlan, function.cAbiName) ||
         interop::abi_plan::isSysVSingleFloatingRecordRoundTrip(*function.cppAbiPlan, function.cAbiName) ||
         interop::abi_plan::isSysVTwoIntegerRecordWithScalars(*function.cppAbiPlan, function.cAbiName) ||
         interop::abi_plan::isSysVTwoIntegerRecordRoundTrip(*function.cppAbiPlan, function.cAbiName) ||
         interop::abi_plan::isSysVMixedRecordRoundTrip(*function.cppAbiPlan, function.cAbiName)))
    {
        const char* target = LLVMGetTarget(module_);
        if (!target || !std::string_view(target).starts_with("x86_64-pc-windows-msvc"))
        {
            error = "SysV small record requires the validated Windows x64 target";
            return nullptr;
        }
        if (interop::abi_plan::isSysVSmallRecordsRoundTrip(*function.cppAbiPlan, function.cAbiName))
        {
            LLVMTypeRef integer =
                LLVMIntTypeInContext(context_, static_cast<unsigned>(function.cppAbiPlan->physicalReturn.widthOrCount));
            std::vector<LLVMTypeRef> parameters;
            parameters.reserve(function.cppAbiPlan->physicalParameters.size());
            for (const auto& parameter : function.cppAbiPlan->physicalParameters)
            {
                parameters.push_back(
                    parameter.type.kind == interop::abi_plan::TypeKind::Float    ? LLVMFloatTypeInContext(context_)
                    : parameter.type.kind == interop::abi_plan::TypeKind::Double ? LLVMDoubleTypeInContext(context_)
                    : parameter.type.kind == interop::abi_plan::TypeKind::Pointer
                        ? LLVMPointerTypeInContext(context_, 0)
                        : LLVMIntTypeInContext(context_, static_cast<unsigned>(parameter.type.widthOrCount)));
            }
            return LLVMFunctionType(integer, parameters.data(), static_cast<unsigned>(parameters.size()), 0);
        }
        if (interop::abi_plan::isSysVTwoIntegerRecordWithScalars(*function.cppAbiPlan, function.cAbiName) ||
            interop::abi_plan::isSysVTwoIntegerRecordRoundTrip(*function.cppAbiPlan, function.cAbiName) ||
            interop::abi_plan::isSysVMixedRecordRoundTrip(*function.cppAbiPlan, function.cAbiName))
        {
            LLVMTypeRef first =
                function.cppAbiPlan->physicalReturn.elements[0].kind == interop::abi_plan::TypeKind::Double
                    ? LLVMDoubleTypeInContext(context_)
                : function.cppAbiPlan->physicalReturn.elements[0].kind == interop::abi_plan::TypeKind::Float
                    ? LLVMFloatTypeInContext(context_)
                : function.cppAbiPlan->physicalReturn.elements[0].kind == interop::abi_plan::TypeKind::Vector
                    ? LLVMVectorType(LLVMFloatTypeInContext(context_), 2)
                    : LLVMInt64TypeInContext(context_);
            LLVMTypeRef second =
                function.cppAbiPlan->physicalReturn.elements[1].kind == interop::abi_plan::TypeKind::Double
                    ? LLVMDoubleTypeInContext(context_)
                : function.cppAbiPlan->physicalReturn.elements[1].kind == interop::abi_plan::TypeKind::Float
                    ? LLVMFloatTypeInContext(context_)
                : function.cppAbiPlan->physicalReturn.elements[1].kind == interop::abi_plan::TypeKind::Vector
                    ? LLVMVectorType(LLVMFloatTypeInContext(context_), 2)
                    : LLVMIntTypeInContext(context_, static_cast<unsigned>(
                                                         function.cppAbiPlan->physicalReturn.elements[1].widthOrCount));
            LLVMTypeRef pieces[] = {first, second};
            LLVMTypeRef result = LLVMStructTypeInContext(context_, pieces, 2, 0);
            std::vector<LLVMTypeRef> parameters;
            for (std::size_t i = 0; i < function.cppAbiPlan->physicalParameters.size(); ++i)
            {
                const auto kind = function.cppAbiPlan->physicalParameters[i].type.kind;
                parameters.push_back(
                    kind == interop::abi_plan::TypeKind::Vector   ? LLVMVectorType(LLVMFloatTypeInContext(context_), 2)
                    : kind == interop::abi_plan::TypeKind::Float  ? LLVMFloatTypeInContext(context_)
                    : kind == interop::abi_plan::TypeKind::Double ? LLVMDoubleTypeInContext(context_)
                    : kind == interop::abi_plan::TypeKind::Pointer
                        ? LLVMPointerTypeInContext(context_, 0)
                        : LLVMIntTypeInContext(
                              context_,
                              static_cast<unsigned>(function.cppAbiPlan->physicalParameters[i].type.widthOrCount)));
            }
            return LLVMFunctionType(result, parameters.data(), static_cast<unsigned>(parameters.size()), 0);
        }
        LLVMTypeRef integer =
            interop::abi_plan::isSysVSingleVector2FRecordRoundTrip(*function.cppAbiPlan, function.cAbiName)
                ? LLVMVectorType(LLVMFloatTypeInContext(context_), 2)
            : function.cppAbiPlan->physicalReturn.kind == interop::abi_plan::TypeKind::Float
                ? LLVMFloatTypeInContext(context_)
            : function.cppAbiPlan->physicalReturn.kind == interop::abi_plan::TypeKind::Double
                ? LLVMDoubleTypeInContext(context_)
                : LLVMIntTypeInContext(context_,
                                       static_cast<unsigned>(function.cppAbiPlan->physicalReturn.widthOrCount));
        return LLVMFunctionType(integer, &integer, 1, 0);
    }
    // Win64 aggregate ABI (ground truth: clang for x86_64-pc-windows-msvc). An indirect
    // struct return becomes `void` plus a leading sret pointer parameter; an indirect
    // struct parameter becomes a plain pointer to a caller-owned per-call copy. For
    // instance methods the sret slot sits AFTER `this` (RCX = this, RDX = sret) --
    // confirmed against clang's own C++ output, where member functions carry
    // (ptr this, ptr sret) in that order.
    // Clang's Windows C++ ABI returns `this` from constructors. NSC keeps the
    // source-level constructor result void; only the external physical signature differs.
    const bool cppConstructorReturnsThis = function.isCppExternal && function.constructor;
    LLVMTypeRef returnType = cppConstructorReturnsThis || function.referenceReturn
                                 ? LLVMPointerTypeInContext(context_, 0)
                             : sretReturn ? LLVMVoidTypeInContext(context_)
                                          : llvmType(function.returnTypeKey, error);
    if (returnType == nullptr)
    {
        return nullptr;
    }
    // EN: T19-044. A variadic C import has no Clang plan; under the Win64 C convention its 128-bit integers
    //     follow Clang's rule directly: a fixed one by the address of an aligned copy, a result in XMM0.
    // ES: T19-044. Una importacion C variadica no tiene plan de Clang; con la convencion C de Win64 sus
    //     enteros de 128 bits siguen la regla de Clang: uno fijo por la direccion de una copia alineada, un
    //     resultado en XMM0.
    const bool variadicWide = cVariadicWideIntegers(function);
    if (variadicWide && !sretReturn && !function.referenceReturn &&
        (function.returnTypeKey == "builtin:i128" || function.returnTypeKey == "builtin:u128"))
    {
        returnType = LLVMVectorType(LLVMInt64TypeInContext(context_), 2);
    }
    std::vector<LLVMTypeRef> parameters;
    parameters.reserve(function.parameterTypeKeys.size() + (function.isStatic ? 0U : 1U) + (sretReturn ? 1U : 0U));
    if (!function.isStatic)
    {
        parameters.push_back(LLVMPointerTypeInContext(context_, 0));
    }
    if (sretReturn)
    {
        parameters.push_back(LLVMPointerTypeInContext(context_, 0));
    }
    for (std::size_t parameterOrdinal = 0; parameterOrdinal < function.parameterTypeKeys.size(); ++parameterOrdinal)
    {
        const std::string& parameter = function.parameterTypeKeys[parameterOrdinal];
        const frontend::ParameterPassKind passKind = parameterOrdinal < function.parameterPassKinds.size()
                                                         ? function.parameterPassKinds[parameterOrdinal]
                                                         : frontend::ParameterPassKind::Value;
        LLVMTypeRef type = passKind == frontend::ParameterPassKind::Value &&
                                   !(variadicWide && (parameter == "builtin:i128" || parameter == "builtin:u128"))
                               ? abiParameterType(parameter, error)
                               : LLVMPointerTypeInContext(context_, 0);
        if (type == nullptr || type == LLVMVoidTypeInContext(context_))
        {
            if (error.empty())
            {
                error = "invalid Stage 34 method parameter type: " + parameter;
            }
            return nullptr;
        }
        parameters.push_back(type);
        if (parameterOrdinal < function.cppObjectSizeModes.size() && function.cppObjectSizeModes[parameterOrdinal])
        {
            parameters.push_back(LLVMInt64TypeInContext(context_));
        }
    }
    return LLVMFunctionType(returnType, parameters.empty() ? nullptr : parameters.data(),
                            static_cast<unsigned>(parameters.size()), function.isVariadic ? 1 : 0);
}

// EN: T19-044. A variadic C import of the Win64 C convention, without a SysV plan.
// ES: T19-044. Una importacion C variadica de la convencion C de Win64, sin plan SysV.
bool OopLlvmImplementation::cVariadicWideIntegers(const frontend::ProjectOopMirFunction& function) const
{
    return function.isImportedC && function.isVariadic && !function.cppSysVCall && !function.cppVariadicBasePlan &&
           !function.cppVectorCall && !function.cppRegCall;
}

bool OopLlvmImplementation::cppIndirectReturnTypeKey(std::string_view typeKey) const
{
    const frontend::ProjectOopMirStructLayout* layout = findStructLayout(mirModel_, typeKey);
    return layout != nullptr && layout->cppIndirectReturn && !isEnumTypeKey(nameLookup_, typeKey);
}

bool OopLlvmImplementation::vectorCallPlanAgrees(const frontend::ProjectOopMirFunction& function, bool sretReturn,
                                                 const std::vector<VectorCallPassing>& passing,
                                                 std::string& error) const
{
    // EN: T19-036. A C++ record keeps the C++ ABI rules (MicrosoftCXXABI: a record that is not trivial for
    //     MSVC is returned through a hidden pointer), which the structural vectorcall classification of
    //     T08-D22 does not model. A C++ record value therefore needs Clang's plan of the exact declaration,
    //     and every value must travel as that plan says: the hidden result pointer, each homogeneous
    //     aggregate in vector registers or by address, and each other record directly or by address.
    // ES: T19-036. Un record C++ conserva las reglas del ABI C++ (MicrosoftCXXABI: un record que no es
    //     trivial para MSVC se devuelve por un puntero oculto), que la clasificacion estructural vectorcall de
    //     T08-D22 no modela. Un record C++ por valor necesita entonces el plan de Clang de la declaracion
    //     exacta, y cada valor debe viajar como dice ese plan: el puntero oculto del resultado, cada agregado
    //     homogeneo en registros vectoriales o por direccion, y cada otro record directo o por direccion.
    const auto cppRecord = [&](const std::string& typeKey)
    {
        if (!typeKey.starts_with("type:"))
        {
            return false;
        }
        const auto ordinal = nameLookup_.typeOrdinalForIdentity(std::string_view(typeKey).substr(5));
        const auto* imported = ordinal ? nameLookup_.cppImportedType(*ordinal) : nullptr;
        return imported && imported->origin == frontend::CppImportedTypeOrigin::CppRecord;
    };
    // EN: T19-036. A header import with a NativeSharp.Core.Numerics vector has Clang's plan too, and is checked
    //     against it.
    // ES: T19-036. Una importacion de encabezado con un vector de NativeSharp.Core.Numerics tambien tiene plan y
    //     se compara con el.
    const bool planVector =
        function.cppAbiPlan && (simdCarrierVectorType(function.returnTypeKey) != nullptr ||
                                std::any_of(function.parameterTypeKeys.begin(), function.parameterTypeKeys.end(),
                                            [&](const std::string& key)
                                            {
                                                return simdCarrierVectorType(key) != nullptr;
                                            }));
    const bool needsPlan = planVector || cppRecord(function.returnTypeKey) ||
                           std::any_of(function.parameterTypeKeys.begin(), function.parameterTypeKeys.end(), cppRecord);
    if (!function.isImportedC || !needsPlan)
    {
        return true;
    }
    const auto reject = [&](std::string_view reason)
    {
        error = "C++ vectorcall record value of " + function.cAbiName + " " + std::string(reason);
        return false;
    };
    if (!function.cppAbiPlan)
    {
        return reject("has no Clang ABI plan");
    }
    using interop::abi_plan::Passing;
    using interop::abi_plan::TypeKind;
    const interop::abi_plan::Plan& plan = *function.cppAbiPlan;
    if (plan.callingConvention != LLVMX86VectorCallCallConv || plan.variadic || plan.symbol != function.cAbiName ||
        plan.logicalParameters.size() != function.parameterTypeKeys.size() ||
        plan.physicalParameters.size() != function.parameterTypeKeys.size() + (sretReturn ? 1U : 0U) ||
        std::any_of(plan.objectSizeAfter.begin(), plan.objectSizeAfter.end(),
                    [](std::uint8_t set)
                    {
                        return set != 0U;
                    }))
    {
        return reject("has a Clang plan of another shape");
    }
    // EN: Clang's coerced type of a homogeneous aggregate or a Float32x4: a vector of four floats, or a
    //     structure of one to four equal members. / ES: El tipo coercionado de Clang de un agregado
    //     homogeneo o de un Float32x4: un vector de cuatro float, o una estructura de uno a cuatro miembros.
    [[maybe_unused]] const auto vectorType = [](const interop::abi_plan::Type& type)
    {
        return type.kind == TypeKind::Vector && type.widthOrCount == 4 && type.elements.size() == 1 &&
               type.elements[0].kind == TypeKind::Float;
    };
    // EN: any vector of the aggregate's member width, the member of a C++ vector aggregate (`__m128d` is
    //     `<2 x double>`, `__m256i` is `<4 x i64>`). / ES: cualquier vector del ancho del miembro del agregado,
    //     miembro de un agregado vectorial C++.
    const auto vectorOfBits = [](const interop::abi_plan::Type& type, std::uint64_t width)
    {
        if (type.kind != TypeKind::Vector || type.elements.size() != 1 || type.widthOrCount == 0)
        {
            return false;
        }
        const auto& lane = type.elements[0];
        const std::uint64_t bits = lane.kind == TypeKind::Float     ? 32U
                                   : lane.kind == TypeKind::Double  ? 64U
                                   : lane.kind == TypeKind::Integer ? lane.widthOrCount
                                                                    : 0U;
        return bits != 0U && bits * type.widthOrCount == width;
    };
    const auto aggregateMatches = [&](const interop::abi_plan::Type& type, const std::string& typeKey)
    {
        if (simdCarrierVectorType(typeKey) != nullptr)
        {
            return planVectorMatchesCarrier(type, typeKey);
        }
        const auto aggregate = vectorCallAggregate(typeKey);
        if (!aggregate || type.kind != TypeKind::Structure || type.packed)
        {
            return false;
        }
        // EN: Clang keeps the record's own LLVM type (nested structures and arrays); its leaves are the members.
        // ES: Clang conserva el tipo LLVM del record (estructuras y arreglos anidados); sus hojas son los miembros.
        std::vector<std::pair<const interop::abi_plan::Type*, std::uint64_t>> pending{{&type, 1U}};
        std::uint64_t members = 0;
        while (!pending.empty())
        {
            const auto [current, repeat] = pending.back();
            pending.pop_back();
            if (pending.size() > 64U || repeat > 4U)
            {
                return false;
            }
            if (current->kind == TypeKind::Structure)
            {
                if (current->packed)
                {
                    return false;
                }
                for (const auto& element : current->elements)
                {
                    pending.emplace_back(&element, repeat);
                }
                continue;
            }
            if (current->kind == TypeKind::Array)
            {
                if (current->elements.size() != 1 || current->widthOrCount == 0U)
                {
                    return false;
                }
                pending.emplace_back(&current->elements[0], repeat * current->widthOrCount);
                continue;
            }
            const bool leaf = aggregate->vector
                                  ? vectorOfBits(*current, aggregate->baseBytes * 8U)
                                  : current->kind == (aggregate->baseBytes == 4U ? TypeKind::Float : TypeKind::Double);
            if (!leaf)
            {
                return false;
            }
            members += repeat;
            if (members > 4U)
            {
                return false;
            }
        }
        return members == aggregate->members;
    };
    const auto directRecord = [&](const interop::abi_plan::LogicalValue& logical, const std::string& typeKey)
    {
        const auto* layout = findStructLayout(mirModel_, typeKey);
        return layout && logical.coercion && logical.coercion->kind == TypeKind::Integer &&
               logical.coercion->widthOrCount == layout->size * 8U;
    };
    const auto record = [&](const std::string& typeKey)
    {
        return findStructLayout(mirModel_, typeKey) != nullptr && !isEnumTypeKey(nameLookup_, typeKey);
    };
    const auto& result = plan.logicalReturn;
    if (sretReturn != (result.passing == Passing::Indirect))
    {
        return reject("returns differently than Clang");
    }
    if (!sretReturn)
    {
        const bool aggregate = vectorCallAbiType(function.returnTypeKey) != nullptr;
        if (aggregate &&
            (result.passing != Passing::Direct || !aggregateMatches(plan.physicalReturn, function.returnTypeKey)))
        {
            return reject("returns differently than Clang");
        }
        if (!aggregate && record(function.returnTypeKey) &&
            (result.passing != Passing::Direct || !directRecord(result, function.returnTypeKey)))
        {
            return reject("returns differently than Clang");
        }
    }
    else if (!plan.physicalParameters[0].structureReturn)
    {
        return reject("returns differently than Clang");
    }
    for (std::size_t index = 0; index < function.parameterTypeKeys.size(); ++index)
    {
        const std::string& typeKey = function.parameterTypeKeys[index];
        const auto& logical = plan.logicalParameters[index];
        const std::size_t physicalIndex = index + (sretReturn ? 1U : 0U);
        if (logical.physicalCount != 1 || logical.firstPhysical != physicalIndex)
        {
            return reject("is passed differently than Clang");
        }
        const auto& physical = plan.physicalParameters[physicalIndex];
        const VectorCallPassing kind = index < passing.size() ? passing[index] : VectorCallPassing::Ordinary;
        bool agrees = true;
        if (kind == VectorCallPassing::HvaInReg)
        {
            agrees =
                logical.passing == Passing::Direct && physical.inRegister && aggregateMatches(physical.type, typeKey);
        }
        else if (kind == VectorCallPassing::Vector)
        {
            agrees = logical.passing == Passing::Direct && planVectorMatchesCarrier(physical.type, typeKey);
        }
        else if (kind == VectorCallPassing::HvaIndirect)
        {
            agrees =
                logical.passing == Passing::Indirect && !logical.byValue && physical.type.kind == TypeKind::Pointer;
        }
        else if (record(typeKey))
        {
            agrees = isIndirectStructTypeKey(typeKey)
                         ? logical.passing == Passing::Indirect && !logical.byValue &&
                               physical.type.kind == TypeKind::Pointer
                         : logical.passing == Passing::Direct && directRecord(logical, typeKey);
        }
        else
        {
            agrees = logical.passing != Passing::Indirect && logical.passing != Passing::Expand;
        }
        if (!agrees)
        {
            return reject("is passed differently than Clang");
        }
    }
    return true;
}

LLVMTypeRef OopLlvmImplementation::vectorCallImportType(const frontend::ProjectOopMirFunction& function,
                                                        bool& sretReturn, std::vector<VectorCallPassing>& passing,
                                                        std::string& error)
{
    // EN: T08-D22: the same rules as emitExternCDelegateCall, so the declaration and its calls agree.
    // ES: T08-D22: las mismas reglas que emitExternCDelegateCall: la declaracion y sus llamadas coinciden.
    // EN: T19-036: the same hidden-pointer rule as emitExternCDelegateCall for a C++ record in memory.
    // ES: T19-036: la misma regla del puntero oculto que emitExternCDelegateCall para un record C++ en memoria.
    const bool cppMemoryReturn = cppIndirectReturnTypeKey(function.returnTypeKey);
    LLVMTypeRef vectorReturnType = cppMemoryReturn ? nullptr : vectorCallAbiType(function.returnTypeKey);
    sretReturn = cppMemoryReturn || (vectorReturnType == nullptr &&
                                     function.abi.returnPassing == frontend::ProjectOopMirAbiPassing::Indirect);
    LLVMTypeRef returnType = sretReturn                    ? LLVMVoidTypeInContext(context_)
                             : vectorReturnType != nullptr ? vectorReturnType
                                                           : llvmType(function.returnTypeKey, error);
    if (returnType == nullptr)
    {
        return nullptr;
    }
    passing = vectorCallPassing(function.parameterTypeKeys, function.parameterTypeKeys.size());
    if (!vectorCallPlanAgrees(function, sretReturn, passing, error))
    {
        return nullptr;
    }
    std::vector<LLVMTypeRef> parameterTypes;
    if (!appendExternCDelegateParameterTypes(function.parameterTypeKeys, function.parameterTypeKeys.size(), sretReturn,
                                             passing, parameterTypes, error))
    {
        return nullptr;
    }
    return LLVMFunctionType(returnType, parameterTypes.empty() ? nullptr : parameterTypes.data(),
                            static_cast<unsigned>(parameterTypes.size()), 0);
}

bool OopLlvmImplementation::declareFunction(const frontend::ProjectOopMirFunction& function,
                                            std::size_t functionOrdinal, std::string& error)
{
    if (!function.isImportedC && !function.isImportedNative &&
        (functionOrdinal >= reachableDefinitions_.size() || reachableDefinitions_[functionOrdinal] == 0U))
    {
        return true;
    }
    // X2-05: a C++ factory is reached through its factory constructor. / Se alcanza por su constructor.
    if (function.cppFactoryConstruction)
    {
        return true;
    }
    // The global unit defines runtime-binding wrappers, even if no ordinary
    // function in that unit requested their declarations explicitly.
    if (partitioned_ && restrictFunctionDeclarations_ && !functionDeclarations_[functionOrdinal] &&
        !(ownsModuleGlobals_ && function.importRequiresRuntimeBinding))
    {
        return true;
    }
    bool sretReturn = function.abi.returnPassing == frontend::ProjectOopMirAbiPassing::Indirect;
    const auto* regCallLayout = findStructLayout(mirModel_, function.returnTypeKey);
    if (function.cppRegCall && function.cppAbiPlan && regCallLayout &&
        (interop::abi_plan::isRegCallWin64FloatRecordInterleaved(*function.cppAbiPlan, function.cAbiName,
                                                                 regCallLayout->size, regCallLayout->alignment) ||
         (interop::abi_plan::isRegCallWin64DoubleRecordInterleaved(*function.cppAbiPlan, function.cAbiName,
                                                                   regCallLayout->size, regCallLayout->alignment) ||
          interop::abi_plan::isRegCallWin64HomogeneousRecordReturn(*function.cppAbiPlan, function.cAbiName,
                                                                   regCallLayout->size, regCallLayout->alignment)) ||
         interop::abi_plan::isRegCallWin64FloatRecordsReturningCompactRecord(
             *function.cppAbiPlan, function.cAbiName, regCallLayout->size, regCallLayout->alignment)))
    {
        sretReturn = false;
    }
    std::vector<VectorCallPassing> vectorCallPlan;
    LLVMTypeRef functionType = function.cppVectorCall
                                   ? vectorCallImportType(function, sretReturn, vectorCallPlan, error)
                                   : createDeclaredFunctionType(function, sretReturn, error);
    if (functionType == nullptr)
    {
        return false;
    }
    // EN: T19-036. A C/C++ import whose Clang plan passes a vector of 256 or 512 bits in registers (bare, or
    //     a member of a vectorcall aggregate) needs the CPU level of those registers; a precompiled plan
    //     can come from a producer with a higher level than this compilation.
    // ES: T19-036. Una importacion C/C++ cuyo plan de Clang pasa en registros un vector de 256 o 512 bits
    //     (suelto, o miembro de un agregado vectorcall) necesita el nivel de CPU de esos registros; un plan
    //     precompilado puede venir de un productor con un nivel mayor que esta compilacion.
    if (function.isImportedC && function.cppAbiPlan)
    {
        std::uint64_t widest = 0;
        std::vector<const interop::abi_plan::Type*> pending{&function.cppAbiPlan->physicalReturn};
        for (const auto& parameter : function.cppAbiPlan->physicalParameters)
        {
            pending.push_back(&parameter.type);
        }
        while (!pending.empty())
        {
            const interop::abi_plan::Type* current = pending.back();
            pending.pop_back();
            if (current->kind == interop::abi_plan::TypeKind::Structure ||
                current->kind == interop::abi_plan::TypeKind::Array)
            {
                for (const auto& element : current->elements)
                {
                    pending.push_back(&element);
                }
                continue;
            }
            if (current->kind != interop::abi_plan::TypeKind::Vector || current->elements.size() != 1)
            {
                continue;
            }
            const auto& lane = current->elements[0];
            const std::uint64_t laneBits = lane.kind == interop::abi_plan::TypeKind::Float     ? 32U
                                           : lane.kind == interop::abi_plan::TypeKind::Double  ? 64U
                                           : lane.kind == interop::abi_plan::TypeKind::Integer ? lane.widthOrCount
                                                                                               : 0U;
            // Core 512-bit vectors: under the Win64 C convention (LLVM C or Win64 calling convention) a
            //     512-bit vector travels through memory, not in ZMM registers. / Con la convencion C de Win64
            //     un vector de 512 bits viaja por memoria, no en registros ZMM.
            const auto convention = function.cppAbiPlan->callingConvention;
            if (laneBits * current->widthOrCount == 512U && (convention == 0U || convention == 79U))
            {
                continue; // llvm::CallingConv::C, Win64
            }
            widest = std::max(widest, laneBits * current->widthOrCount);
        }
        const target::CpuFeatureLevel level = target::selectedWindowsX64CpuFeatureLevel();
        const std::uint64_t available = level == target::CpuFeatureLevel::X86_64_V4   ? 512U
                                        : level == target::CpuFeatureLevel::X86_64_V3 ? 256U
                                                                                      : 128U;
        if (widest > available)
        {
            return fail(error, "C/C++ import " + function.cAbiName + " passes " + std::to_string(widest) +
                                   "-bit vectors in registers: set the project CpuLevel to " +
                                   (widest > 256U ? "x86-64-v4" : "x86-64-v3"));
        }
    }
    // EN: T19-036. A 128-bit vector of a C/C++ import travels as Clang's plan says, as an LLVM vector; the
    //     NativeSharp carrier is an ordinary struct, so only those positions change (MIR already returns
    //     a vector result directly).
    // ES: T19-036. Un vector de 128 bits de una importacion C/C++ viaja como dice el plan de Clang, como
    //     vector LLVM; el portador NativeSharp es un struct ordinario, asi que solo cambian esas posiciones
    //     (el MIR ya devuelve directo un resultado vector).
    std::vector<LLVMTypeRef> cVectorParameters;
    LLVMTypeRef cVectorResult = nullptr;
    if (cVectorPlanValues(function, cVectorParameters, cVectorResult))
    {
        const unsigned count = LLVMCountParamTypes(functionType);
        const unsigned first = sretReturn ? 1U : 0U;
        if (count != first + cVectorParameters.size() || LLVMIsFunctionVarArg(functionType) ||
            (cVectorResult != nullptr && sretReturn))
        {
            return fail(error, "C/C++ vector import has an unexpected declaration shape: " + function.cAbiName);
        }
        std::vector<LLVMTypeRef> parameterTypes(count);
        if (count != 0U)
        {
            LLVMGetParamTypes(functionType, parameterTypes.data());
        }
        for (std::size_t index = 0; index < cVectorParameters.size(); ++index)
        {
            if (cVectorParameters[index] != nullptr)
            {
                parameterTypes[first + index] = cVectorParameters[index];
            }
        }
        functionType = LLVMFunctionType(cVectorResult != nullptr ? cVectorResult : LLVMGetReturnType(functionType),
                                        parameterTypes.empty() ? nullptr : parameterTypes.data(), count, 0);
    }
    // EN: T19-028. A Swift import with records by value is declared with its plan's physical types.
    // ES: T19-028. Una importacion Swift con records por valor se declara con los tipos fisicos de su plan.
    if (function.isImportedC && function.cppAbiPlan && usesSwiftRecordPlan(*function.cppAbiPlan))
    {
        functionType = swiftRecordFunctionType(context_, *function.cppAbiPlan);
        if (!functionType)
        {
            return fail(error, "Swift record import has an unrepresented plan: " + function.cAbiName);
        }
        // The plan's hidden pointer is an ordinary first parameter. / El puntero oculto del plan es un
        //     primer parametro ordinario.
        sretReturn = false;
    }
    // C1.2 "import identity": the same triple (library, symbol, signature) may be
    // DECLARED more than once -- two classes may each wrap `kernel32!GetCurrentProcessId`,
    // and the frontend accepts that because it is ONE import, not a conflict. One import
    // is one LLVM declaration: asking LLVM for the name twice would silently mint
    // `GetCurrentProcessId.1` and the link would end with "undefined symbol:
    // GetCurrentProcessId.1" (measured, by this round's own suite). Every member keeps its
    // own MIR record and simply resolves to the shared declaration.
    if (function.isImportedC || function.isImportedNative)
    {
        const auto existing = functions_.find(function.mangledName);
        if (existing != functions_.end())
        {
            return true;
        }
    }
    LLVMValueRef llvmFunction = LLVMAddFunction(module_, function.mangledName.c_str(), functionType);
    if (llvmFunction == nullptr)
    {
        error = "Stage 34 failed to declare LLVM function " + function.mangledName;
        return false;
    }
    if (function.cppDllImport)
    {
        LLVMSetDLLStorageClass(llvmFunction, LLVMDLLImportStorageClass);
    }
    if (function.cppSysVCall)
    {
        LLVMSetFunctionCallConv(llvmFunction, LLVMX8664SysVCallConv);
    }
    if (function.cppRegCall)
    {
        LLVMSetFunctionCallConv(llvmFunction, LLVMX86RegCallCallConv);
    }
    if (function.cppPreserveMost)
    {
        LLVMSetFunctionCallConv(llvmFunction, LLVMPreserveMostCallConv);
    }
    if (function.cppPreserveAll)
    {
        LLVMSetFunctionCallConv(llvmFunction, LLVMPreserveAllCallConv);
    }
    if (function.cppPreserveNone)
    {
        LLVMSetFunctionCallConv(llvmFunction, LLVMPreserveNoneCallConv);
    }
    // EN: T09-003. swiftcall, swiftasynccall and intel_ocl_bicc imports carry the convention of their checked plan.
    // ES: T09-003. Las importaciones swiftcall, swiftasynccall e intel_ocl_bicc llevan la convencion de su plan.
    if (function.isImportedC && function.cppAbiPlan && !function.cppSysVCall && !function.cppRegCall &&
        !function.cppPreserveMost && !function.cppPreserveAll && !function.cppPreserveNone && !function.cppVectorCall)
    {
        if (const auto convention = interop::abi_plan::cppPlannedScalarConventionOfPlan(*function.cppAbiPlan))
        {
            LLVMSetFunctionCallConv(llvmFunction, convention);
        }
    }
    // EN: T08-D22: a `__vectorcall` C import keeps its convention on the declaration as well as on calls.
    // ES: T08-D22: una importacion C `__vectorcall` conserva su convencion en la declaracion y en las llamadas.
    if (function.cppVectorCall)
    {
        LLVMSetFunctionCallConv(llvmFunction, LLVMX86VectorCallCallConv);
        applyVectorCallInRegAttributes(
            [&](LLVMAttributeIndex index, LLVMAttributeRef attribute)
            {
                LLVMAddAttributeAtIndex(llvmFunction, index, attribute);
            },
            sretReturn ? 1U : 0U, vectorCallPlan);
    }
    const bool isInlineHelper = partitioned_ && !ownsModuleGlobals_ &&
                                functionOrdinal < inlineHelperDefinitions_.size() &&
                                inlineHelperDefinitions_[functionOrdinal];
    const bool ownsDefinition = !function.isImportedC && !function.isImportedNative &&
                                (!partitioned_ || (!ownsModuleGlobals_ && functionDefinitions_[functionOrdinal]));
    if (!function.isImportedC && !function.isImportedNative)
    {
        if (isInlineHelper)
        {
            LLVMSetLinkage(llvmFunction, LLVMAvailableExternallyLinkage);
        }
        else if (ownsDefinition && !function.genericSpecializationKey.empty())
        {
            applyGenericOdrDefinition(llvmFunction, function.genericSpecializationKey);
        }
        else if (ownsDefinition && function.isSyntheticImplicitConstructor)
        {
            // An implicit constructor is a compiler-owned ODR definition. The same nominal
            // type can legitimately reach a final native link through a source dependency
            // and through a static precompiled producer. Both compilations derive the same
            // physical symbol and semantics from the type declaration; leaving both copies
            // strong made the ubiquitous NativeSharp.Core.Object() root collide first.
            // Written constructors remain strong and therefore still diagnose real duplicate
            // user implementations.
            applyOdrDefinition(llvmFunction);
        }
        else if (ownsDefinition && (function.inliningPolicy == frontend::InliningPolicy::Preferred ||
                                    function.inliningPolicy == frontend::InliningPolicy::Required))
        {
            // A public inline body can be materialized by both its producer and any
            // NSMETA consumer. They share one deterministic physical identity and
            // therefore require symbol-scoped ODR/COMDAT linkage, never two strong defs.
            applyOdrDefinition(llvmFunction);
        }
    }
    applyUwtableAttribute(llvmFunction);
    const bool expandedRegCall =
        function.cppRegCall && function.cppAbiPlan &&
        (((function.returnTypeKey == "builtin:int" || function.returnTypeKey == "builtin:uint") &&
          (interop::abi_plan::isRegCallWin64FloatRecordsReturningInt(*function.cppAbiPlan, function.cAbiName) ||
           interop::abi_plan::isRegCallWin64IndirectRecordsReturningInt(*function.cppAbiPlan, function.cAbiName))) ||
         (function.returnTypeKey == "builtin:bool" &&
          interop::abi_plan::isRegCallWin64FloatRecordsReturningBool(*function.cppAbiPlan, function.cAbiName)) ||
         (function.returnTypeKey.ends_with('*') &&
          interop::abi_plan::isRegCallWin64FloatRecordsReturningPointer(*function.cppAbiPlan, function.cAbiName)) ||
         ((function.returnTypeKey == "builtin:sbyte" || function.returnTypeKey == "builtin:byte" ||
           function.returnTypeKey == "builtin:short" || function.returnTypeKey == "builtin:ushort") &&
          interop::abi_plan::isRegCallWin64FloatRecordsReturningNarrowInteger(*function.cppAbiPlan,
                                                                              function.cAbiName)) ||
         ((function.returnTypeKey == "builtin:long" || function.returnTypeKey == "builtin:ulong") &&
          interop::abi_plan::isRegCallWin64FloatRecordsReturningInt64(*function.cppAbiPlan, function.cAbiName)) ||
         (function.returnTypeKey == "builtin:double" &&
          (interop::abi_plan::isRegCallWin64FloatRecordsReturningDouble(*function.cppAbiPlan, function.cAbiName) ||
           interop::abi_plan::isRegCallWin64IndirectRecordsReturningDouble(*function.cppAbiPlan, function.cAbiName))) ||
         (function.returnTypeKey == "builtin:float" &&
          interop::abi_plan::isRegCallWin64FloatRecordsReturningFloat(*function.cppAbiPlan, function.cAbiName)) ||
         (function.returnTypeKey == "builtin:void" &&
          (interop::abi_plan::isRegCallWin64FloatRecordsReturningVoid(*function.cppAbiPlan, function.cAbiName) ||
           interop::abi_plan::isRegCallWin64IndirectRecordsReturningVoid(*function.cppAbiPlan, function.cAbiName))) ||
         (regCallLayout &&
          (interop::abi_plan::isRegCallWin64FloatRecordInterleaved(*function.cppAbiPlan, function.cAbiName,
                                                                   regCallLayout->size, regCallLayout->alignment) ||
           (interop::abi_plan::isRegCallWin64DoubleRecordInterleaved(*function.cppAbiPlan, function.cAbiName,
                                                                     regCallLayout->size, regCallLayout->alignment) ||
            interop::abi_plan::isRegCallWin64HomogeneousRecordReturn(*function.cppAbiPlan, function.cAbiName,
                                                                     regCallLayout->size, regCallLayout->alignment)) ||
           interop::abi_plan::isRegCallWin64FloatRecordsReturningCompactRecord(
               *function.cppAbiPlan, function.cAbiName, regCallLayout->size, regCallLayout->alignment) ||
           interop::abi_plan::isRegCallWin64FloatRecordsReturningIndirectRecord(
               *function.cppAbiPlan, function.cAbiName, regCallLayout->size, regCallLayout->alignment))));
    if (function.cppVariadicBasePlan)
    {
        const auto& plan = *function.cppVariadicBasePlan;
        const auto applyExtension = [&](unsigned index, bool sign, bool zero)
        {
            if (!sign && !zero)
            {
                return;
            }
            const std::string_view name = sign ? "signext" : "zeroext";
            const auto kind = LLVMGetEnumAttributeKindForName(name.data(), name.size());
            LLVMAddAttributeAtIndex(llvmFunction, index, LLVMCreateEnumAttribute(context_, kind, 0));
        };
        applyExtension(0, plan.returnSignExtend, plan.returnZeroExtend);
        for (std::size_t i = 0; i < plan.physicalParameters.size(); ++i)
        {
            applyExtension(static_cast<unsigned>(i + 1), plan.physicalParameters[i].signExtend,
                           plan.physicalParameters[i].zeroExtend);
        }
        for (std::size_t i = 0; i < plan.arguments.size(); ++i)
        {
            const auto& argument = plan.arguments[i];
            if (argument.passing != interop::abi_plan::Passing::Indirect)
            {
                continue;
            }
            auto* carrier = llvmType(function.parameterTypeKeys[i], error);
            if (!carrier)
            {
                return false;
            }
            const auto ordinal = static_cast<unsigned>(argument.firstPhysical);
            applySysVRecordByValue(context_, carrier, static_cast<unsigned>(plan.physicalParameters[ordinal].alignment),
                                   ordinal,
                                   [&](LLVMAttributeIndex index, LLVMAttributeRef attribute)
                                   {
                                       LLVMAddAttributeAtIndex(llvmFunction, index, attribute);
                                   });
        }
    }
    else if (expandedRegCall)
    {
        if (function.cppAbiPlan->returnZeroExtend)
        {
            applyBoolZeroExtension(context_, 0,
                                   [&](LLVMAttributeIndex index, LLVMAttributeRef attribute)
                                   {
                                       LLVMAddAttributeAtIndex(llvmFunction, index, attribute);
                                   });
        }
        for (std::size_t i = 0; i < function.cppAbiPlan->physicalParameters.size(); ++i)
        {
            if (function.cppAbiPlan->physicalParameters[i].zeroExtend)
            {
                applyBoolZeroExtension(context_, static_cast<unsigned>(i + 1),
                                       [&](LLVMAttributeIndex index, LLVMAttributeRef attribute)
                                       {
                                           LLVMAddAttributeAtIndex(llvmFunction, index, attribute);
                                       });
            }
        }
    }
    else
    {
        applyExternalBoolAbi(context_, &function,
                             [&](LLVMAttributeIndex index, LLVMAttributeRef attribute)
                             {
                                 LLVMAddAttributeAtIndex(llvmFunction, index, attribute);
                             });
    }
    if (!function.cppVariadicBasePlan)
    {
        applySysVIntegerExtension(
            context_, &function,
            [&](LLVMAttributeIndex index, LLVMAttributeRef attribute)
            {
                LLVMAddAttributeAtIndex(llvmFunction, index, attribute);
            },
            &nameLookup_);
    }
    applyDenormalFloatingPointAttribute(llvmFunction);
    if (function.inliningPolicy == frontend::InliningPolicy::Preferred && !function.isImportedC &&
        !function.isImportedNative)
    {
        applyFunctionAttribute(llvmFunction, "inlinehint");
    }
    else if (function.inliningPolicy == frontend::InliningPolicy::Required && !function.isImportedC &&
             !function.isImportedNative)
    {
        applyFunctionAttribute(llvmFunction, "alwaysinline");
    }
    else if (function.inliningPolicy == frontend::InliningPolicy::Forbidden && !function.isImportedC)
    {
        // A precompiled NativeSharp declaration owns no local body, but its producer's
        // noinline contract still constrains every consumer call site. LLVM accepts the
        // attribute on the declaration and preserves the external call boundary.
        applyFunctionAttribute(llvmFunction, "noinline");
    }
    if (function.cppVariadicBasePlan &&
        function.cppVariadicBasePlan->result.passing == interop::abi_plan::Passing::Indirect)
    {
        applySretAttributes(
            [&](LLVMAttributeIndex index, LLVMAttributeRef attribute)
            {
                LLVMAddAttributeAtIndex(llvmFunction, index, attribute);
            },
            0, function.returnTypeKey);
    }
    else if (sretReturn && !function.cppVariadicBasePlan)
    {
        applySretAttributes(
            [&](LLVMAttributeIndex index, LLVMAttributeRef attribute)
            {
                LLVMAddAttributeAtIndex(llvmFunction, index, attribute);
            },
            static_cast<unsigned>(*function.abi.hiddenReturnParameterOrdinal), function.returnTypeKey);
    }
    if (function.cppSysVCall && function.cppAbiPlan &&
        interop::abi_plan::isSysVIndirectRecordRoundTrip(*function.cppAbiPlan, function.cAbiName))
    {
        LLVMTypeRef carrier = llvmType(function.returnTypeKey, error);
        if (!carrier)
        {
            return false;
        }
        applySysVRecordByValue(context_, carrier,
                               static_cast<unsigned>(function.cppAbiPlan->physicalParameters[1].alignment), 1,
                               [&](LLVMAttributeIndex index, LLVMAttributeRef attribute)
                               {
                                   LLVMAddAttributeAtIndex(llvmFunction, index, attribute);
                               });
    }
    if (function.cppSysVCall && function.cppAbiPlan &&
        (interop::abi_plan::isSysVIndirectRecordWithArguments(*function.cppAbiPlan, function.cAbiName) ||
         (function.cppSysVRecordArguments &&
          (interop::abi_plan::isSysVScalarReturnWithRecordArguments(*function.cppAbiPlan, function.cAbiName) ||
           interop::abi_plan::isSysVDirectPairReturnWithArguments(*function.cppAbiPlan, function.cAbiName) ||
           (function.cppSysVDirectRecordReturn &&
            interop::abi_plan::isSysVDirectSingleReturnWithArguments(*function.cppAbiPlan, function.cAbiName))))))
    {
        for (std::size_t i = 0; i < function.cppAbiPlan->logicalParameters.size(); ++i)
        {
            const auto& logical = function.cppAbiPlan->logicalParameters[i];
            if (logical.passing != interop::abi_plan::Passing::Indirect)
            {
                continue;
            }
            LLVMTypeRef carrier = llvmType(function.parameterTypeKeys[i], error);
            if (!carrier)
            {
                return false;
            }
            const auto ordinal = static_cast<unsigned>(logical.firstPhysical);
            applySysVRecordByValue(context_, carrier,
                                   static_cast<unsigned>(function.cppAbiPlan->physicalParameters[ordinal].alignment),
                                   ordinal,
                                   [&](LLVMAttributeIndex index, LLVMAttributeRef attribute)
                                   {
                                       LLVMAddAttributeAtIndex(llvmFunction, index, attribute);
                                   });
        }
    }
    LLVMMetadataRef subprogram = ownsDefinition ? createDebugSubprogram(function) : nullptr;
    if (debugBuilder_ != nullptr && ownsDefinition && subprogram == nullptr)
    {
        error = "failed to create LLVM debug subprogram for " + function.mangledName;
        return false;
    }
    if (subprogram != nullptr)
    {
        LLVMSetSubprogram(llvmFunction, subprogram);
    }
    functions_[function.mangledName] =
        FunctionInfo{llvmFunction, functionType, subprogram, function.asyncFrameSize, function.frameStorage, &function};
    return true;
}

bool OopLlvmImplementation::declareFunctions(std::string& error)
{
    const std::span<const frontend::ProjectOopMirFunction> mirFunctions = mirModel_.functions();
    // T12-07: in non-partitioned (monolithic) mode, declare only imported functions that
    // reachable bodies, local static field initializers, or dispatch tables actually reference.
    std::vector<std::uint8_t> monolithicImportedReferenced;
    if (!partitioned_)
    {
        monolithicImportedReferenced.assign(mirFunctions.size(), 0U);
        std::unordered_map<std::string_view, std::vector<std::size_t>> byName;
        std::unordered_map<std::size_t, std::size_t> byMember;
        std::unordered_map<std::size_t, std::size_t> byNamespace;
        std::unordered_map<std::size_t, std::vector<std::size_t>> dtorsByType;
        byName.reserve(mirFunctions.size());
        byMember.reserve(mirFunctions.size());
        for (std::size_t ordinal = 0; ordinal < mirFunctions.size(); ++ordinal)
        {
            const auto& fn = mirFunctions[ordinal];
            byName[fn.mangledName].push_back(ordinal);
            if (!fn.isLambda && !fn.namespaceFunctionOrdinal.has_value())
            {
                byMember.emplace(fn.memberOrdinal, ordinal);
            }
            if (fn.namespaceFunctionOrdinal.has_value() && !fn.isLambda)
            {
                byNamespace.emplace(*fn.namespaceFunctionOrdinal, ordinal);
            }
            if (fn.destructor)
            {
                dtorsByType[fn.declaringTypeOrdinal].push_back(ordinal);
            }
            if ((fn.isImportedC || fn.isImportedNative) && fn.importRequiresRuntimeBinding)
            {
                monolithicImportedReferenced[ordinal] = 1U;
            }
        }
        const auto markName = [&](std::string_view name)
        {
            if (name.empty())
            {
                return;
            }
            if (const auto found = byName.find(name); found != byName.end())
            {
                for (const std::size_t ord : found->second)
                {
                    monolithicImportedReferenced[ord] = 1U;
                }
            }
        };
        const auto markMember = [&](std::optional<std::size_t> member)
        {
            if (!member.has_value())
            {
                return;
            }
            if (const auto found = byMember.find(*member); found != byMember.end())
            {
                monolithicImportedReferenced[found->second] = 1U;
            }
        };
        const auto markTypeKeyDtors = [&](std::string_view rootKey)
        {
            std::unordered_set<std::string_view> seenKeys;
            std::vector<std::string_view> work;
            if (!rootKey.empty())
            {
                work.push_back(rootKey);
            }
            while (!work.empty())
            {
                std::string_view key = work.back();
                work.pop_back();
                if (key.empty() || !seenKeys.insert(key).second)
                {
                    continue;
                }
                if (key.ends_with("[]"))
                {
                    work.push_back(key.substr(0, key.size() - 2));
                    continue;
                }
                if (key.starts_with("fixed-array:"))
                {
                    const std::size_t c = key.find(':', 12);
                    if (c != std::string_view::npos && c + 1 < key.size())
                    {
                        work.push_back(key.substr(c + 1));
                    }
                    continue;
                }
                if (key.size() >= 3 && key.back() == ']')
                {
                    const std::size_t open = key.rfind('[');
                    if (open != std::string_view::npos && open > 0)
                    {
                        work.push_back(key.substr(0, open));
                        continue;
                    }
                }
                if (key.starts_with("type:"))
                {
                    if (const auto ord = nameLookup_.typeOrdinalForIdentity(key.substr(5)))
                    {
                        if (const auto dtors = dtorsByType.find(*ord); dtors != dtorsByType.end())
                        {
                            for (const std::size_t d : dtors->second)
                            {
                                monolithicImportedReferenced[d] = 1U;
                            }
                        }
                    }
                }
                if (const auto* layout = mirModel_.structLayoutForTypeKey(key))
                {
                    if (const auto dtors = dtorsByType.find(layout->typeOrdinal); dtors != dtorsByType.end())
                    {
                        for (const std::size_t d : dtors->second)
                        {
                            monolithicImportedReferenced[d] = 1U;
                        }
                    }
                    for (const auto& field : layout->fields)
                    {
                        work.push_back(field.typeKey);
                    }
                }
            }
        };
        const auto scanNode = [&](const frontend::ProjectOopMirNode* root)
        {
            std::vector<const frontend::ProjectOopMirNode*> nodes;
            if (root != nullptr)
            {
                nodes.push_back(root);
            }
            while (!nodes.empty())
            {
                const auto* node = nodes.back();
                nodes.pop_back();
                if (node == nullptr)
                {
                    continue;
                }
                markName(node->calleeName);
                markName(node->secondaryCalleeName);
                markName(node->allocatorDeallocateCalleeName);
                markName(node->resultSuccessTestCalleeName);
                markName(node->resultSuccessExtractorCalleeName);
                markName(node->resultErrorExtractorCalleeName);
                markName(node->resultErrorFactoryCalleeName);
                markName(node->resultErrorConversionCalleeName);
                if (node->kind == frontend::ProjectOopMirNodeKind::PollAddress ||
                    node->kind == frontend::ProjectOopMirNodeKind::AwaitFuture)
                {
                    markName(node->stringValue);
                }
                if (node->kind == frontend::ProjectOopMirNodeKind::Panic)
                {
                    markName(mirModel_.panicHandlerMangledName());
                }
                markMember(node->memberOrdinal);
                if (node->namespaceFunctionOrdinal.has_value())
                {
                    if (const auto found = byNamespace.find(*node->namespaceFunctionOrdinal);
                        found != byNamespace.end())
                    {
                        monolithicImportedReferenced[found->second] = 1U;
                    }
                }
                markMember(node->secondaryMemberOrdinal);
                markMember(node->resultSuccessTestMemberOrdinal);
                markMember(node->resultSuccessExtractorMemberOrdinal);
                markMember(node->resultErrorExtractorMemberOrdinal);
                markMember(node->resultErrorFactoryMemberOrdinal);
                markMember(node->resultErrorConversionMemberOrdinal);
                markMember(node->disposeContractMemberOrdinal);
                markMember(node->disposeImplementationMemberOrdinal);
                markMember(node->allocatorDeallocateMemberOrdinal);
                if (node->automaticDestruction || (node->kind == frontend::ProjectOopMirNodeKind::ArrayAllocate &&
                                                   node->targetTypeOrdinal.has_value()))
                {
                    markTypeKeyDtors(node->typeKey);
                    markTypeKeyDtors(node->elementTypeKey);
                }
                for (const auto& child : node->children)
                {
                    if (child != nullptr)
                    {
                        nodes.push_back(child.get());
                    }
                }
            }
        };
        for (std::size_t ordinal = 0; ordinal < mirFunctions.size(); ++ordinal)
        {
            const auto& fn = mirFunctions[ordinal];
            if (fn.isImportedC || fn.isImportedNative)
            {
                continue;
            }
            if (ordinal >= reachableDefinitions_.size() || reachableDefinitions_[ordinal] == 0U)
            {
                continue;
            }
            scanNode(fn.body.get());
            for (const auto& cleanup : fn.cleanupRegions)
            {
                scanNode(cleanup.action);
            }
            for (const auto& exit : fn.exceptionFlow.nonlocalExits)
            {
                scanNode(exit.node);
            }
        }
        for (const auto& init : mirModel_.fieldInitializers())
        {
            scanNode(init.value.get());
        }
        for (const auto& table : mirModel_.dispatchTables())
        {
            if (table.isImported)
            {
                continue;
            }
            for (const auto& c : table.slotCalleeNames)
            {
                markName(c);
            }
            for (const auto& c : table.destructorCalleeNames)
            {
                markName(c);
            }
            for (const auto& iface : table.interfaceTables)
            {
                for (const auto& c : iface.calleeNames)
                {
                    markName(c);
                }
            }
            for (const auto& step : table.destructionSteps)
            {
                markName(step.destructorCalleeName);
                markName(step.cppFieldDestructorCalleeName);
                if (step.isValueFieldDrop)
                {
                    markTypeKeyDtors(step.valueFieldTypeKey);
                }
            }
        }
        for (const auto& layout : mirModel_.structLayouts())
        {
            if (layout.requiresDrop && !layout.isImported)
            {
                markTypeKeyDtors(layout.typeKey);
            }
        }
    }
    for (std::size_t functionOrdinal = 0; functionOrdinal < mirFunctions.size(); ++functionOrdinal)
    {
        const auto& fn = mirFunctions[functionOrdinal];
        if (!partitioned_ && (fn.isImportedC || fn.isImportedNative) &&
            monolithicImportedReferenced[functionOrdinal] == 0U)
        {
            continue;
        }
        if (!declareFunction(fn, functionOrdinal, error))
        {
            return false;
        }
    }
    return true;
}

bool OopLlvmImplementation::declareValueDropEntries(std::string& error)
{
    LLVMTypeRef pointer = LLVMPointerTypeInContext(context_, 0);
    LLVMTypeRef parameters[] = {pointer};
    valueDropEntryFunctionType_ = LLVMFunctionType(LLVMVoidTypeInContext(context_), parameters, 1, 0);
    if (valueDropEntryFunctionType_ == nullptr)
    {
        return fail(error, "NativeSharp could not create the value drop-glue ABI");
    }

    for (const frontend::ProjectOopMirStructLayout& layout : mirModel_.structLayouts())
    {
        if (!layout.requiresDrop || layout.dropGlueEntryName.empty())
        {
            continue;
        }
        LLVMValueRef function = LLVMAddFunction(module_, layout.dropGlueEntryName.c_str(), valueDropEntryFunctionType_);
        if (function == nullptr)
        {
            return fail(error, "NativeSharp could not declare value drop glue '" + layout.dropGlueEntryName + "'");
        }
        applyUwtableAttribute(function);
        valueDropEntries_[layout.typeKey] = FunctionInfo{function, valueDropEntryFunctionType_, nullptr};
    }
    return true;
}

bool OopLlvmImplementation::declareDestructionEntries(std::string& error)
{
    LLVMTypeRef ptr = LLVMPointerTypeInContext(context_, 0);
    LLVMTypeRef parameters[] = {ptr};
    destructionEntryFunctionType_ = LLVMFunctionType(LLVMVoidTypeInContext(context_), parameters, 1, 0);
    if (destructionEntryFunctionType_ == nullptr)
    {
        return fail(error, "Stage 35 failed to create destruction-entry function type");
    }

    for (const frontend::ProjectOopMirDispatchTable& table : mirModel_.dispatchTables())
    {
        if (table.isImported)
        {
            continue;
        }
        if (table.destructionEntryName.empty() || table.objectDestructionEntryName.empty())
        {
            return fail(error, "item 319 class descriptor has incomplete destruction-entry names");
        }
        LLVMValueRef function =
            LLVMAddFunction(module_, table.destructionEntryName.c_str(), destructionEntryFunctionType_);
        if (function == nullptr)
        {
            return fail(error, "Stage 35 failed to declare destruction entry " + table.destructionEntryName);
        }
        if (!partitioned_ || ownsModuleGlobals_)
        {
            applyGenericOdrDefinition(function, table.genericSpecializationKey);
        }
        const bool ownsDefinition = !partitioned_ || ownsModuleGlobals_;
        LLVMMetadataRef subprogram = nullptr;
        if (ownsDefinition && table.typeOrdinal < nameLookup_.namedTypes().size())
        {
            const frontend::NamedTypeDeclaration& type = nameLookup_.namedTypes()[table.typeOrdinal];
            const std::vector<std::string> parameters = {table.typeKey};
            const std::string displayName = type.identity.fullyQualifiedName() + ".destruction-entry [generated]";
            subprogram = createSynthesizedDebugSubprogram(type.range, displayName, table.destructionEntryName,
                                                          "builtin:void", parameters, true, false);
        }
        if (debugBuilder_ != nullptr && ownsDefinition && subprogram == nullptr)
        {
            return fail(error, "failed to create debug subprogram for destruction entry " + table.destructionEntryName);
        }
        if (subprogram != nullptr)
        {
            LLVMSetSubprogram(function, subprogram);
        }
        destructionFunctions_[table.typeOrdinal] = FunctionInfo{function, destructionEntryFunctionType_, subprogram};

        LLVMValueRef objectFunction =
            LLVMAddFunction(module_, table.objectDestructionEntryName.c_str(), destructionEntryFunctionType_);
        if (objectFunction == nullptr)
        {
            return fail(error,
                        "item 319 failed to declare object-only destruction entry " + table.objectDestructionEntryName);
        }
        if (!partitioned_ || ownsModuleGlobals_)
        {
            applyGenericOdrDefinition(objectFunction, table.genericSpecializationKey);
        }
        LLVMMetadataRef objectSubprogram = nullptr;
        if (ownsDefinition && table.typeOrdinal < nameLookup_.namedTypes().size())
        {
            const frontend::NamedTypeDeclaration& type = nameLookup_.namedTypes()[table.typeOrdinal];
            const std::vector<std::string> parameters = {table.typeKey};
            const std::string displayName =
                type.identity.fullyQualifiedName() + ".object-destruction-entry [generated]";
            objectSubprogram = createSynthesizedDebugSubprogram(
                type.range, displayName, table.objectDestructionEntryName, "builtin:void", parameters, true, false);
        }
        if (debugBuilder_ != nullptr && ownsDefinition && objectSubprogram == nullptr)
        {
            return fail(error, "failed to create debug subprogram for object-only destruction entry " +
                                   table.objectDestructionEntryName);
        }
        if (objectSubprogram != nullptr)
        {
            LLVMSetSubprogram(objectFunction, objectSubprogram);
        }
        objectDestructionFunctions_[table.typeOrdinal] =
            FunctionInfo{objectFunction, destructionEntryFunctionType_, objectSubprogram};
    }
    return true;
}

bool OopLlvmImplementation::declarePartitionedDispatchMetadata(std::string& error)
{
    // Function code units need only the externally visible descriptor data and accessor
    // declarations used by construction/casts. Vtables, interface maps, type-name data
    // and accessor bodies have exactly one definition in the coordinator module.
    for (const frontend::ProjectOopMirDispatchTable& table : mirModel_.dispatchTables())
    {
        if (table.descriptorAccessorName.empty())
        {
            return fail(error, "partitioned class has no descriptor accessor");
        }
        LLVMValueRef accessor =
            LLVMAddFunction(module_, table.descriptorAccessorName.c_str(), descriptorAccessorFunctionType_);
        if (accessor == nullptr)
        {
            return fail(error,
                        "failed to declare partitioned class-descriptor accessor " + table.descriptorAccessorName);
        }
        descriptorAccessorFunctions_[table.typeOrdinal] = FunctionInfo{accessor, descriptorAccessorFunctionType_};
        if (table.isImported)
        {
            continue;
        }
        LLVMValueRef descriptor = LLVMAddGlobal(module_, descriptorType_, table.descriptorName.c_str());
        if (descriptor == nullptr)
        {
            return fail(error, "failed to declare partitioned class descriptor " + table.descriptorName);
        }
        LLVMSetLinkage(descriptor, LLVMExternalLinkage);
        descriptorGlobals_[table.typeOrdinal] = descriptor;
    }
    return true;
}

bool OopLlvmImplementation::declareDispatchMetadataStorage(LLVMTypeRef ptr, LLVMTypeRef i64, std::string& error)
{
    for (const frontend::ProjectOopMirDispatchTable& table : mirModel_.dispatchTables())
    {
        if (table.isImported)
        {
            if (table.descriptorAccessorName.empty())
            {
                return fail(error, "1.0-E1 imported class has no descriptor accessor");
            }
            LLVMValueRef accessor =
                LLVMAddFunction(module_, table.descriptorAccessorName.c_str(), descriptorAccessorFunctionType_);
            if (accessor == nullptr)
            {
                return fail(error, "1.0-E1 failed to declare imported class-descriptor accessor " +
                                       table.descriptorAccessorName);
            }
            descriptorAccessorFunctions_[table.typeOrdinal] = FunctionInfo{accessor, descriptorAccessorFunctionType_};
            continue;
        }
        const auto lookupDispatchCallee = [&](std::string_view callee) -> LLVMValueRef
        {
            const auto found = functions_.find(std::string(callee));
            if (found != functions_.end())
            {
                return found->second.function;
            }
            if (const auto* mirFunction = mirModel_.functionForMangledName(callee))
            {
                const auto mirFunctions = mirModel_.functions();
                const std::size_t ordinal = static_cast<std::size_t>(mirFunction - mirFunctions.data());
                if (!mirFunction->isImportedC && !mirFunction->isImportedNative &&
                    ordinal < reachableDefinitions_.size() && reachableDefinitions_[ordinal] == 0U)
                {
                    return LLVMConstNull(ptr);
                }
            }
            return nullptr;
        };
        if (!emitVtableGlobal(module_, ptr, table, lookupDispatchCallee, vtableGlobals_, error))
        {
            return false;
        }

        if (!emitInterfaceMapGlobals(module_, ptr, i64, interfaceMapEntryType_, interfaceMapType_, table,
                                     lookupDispatchCallee, interfaceMapGlobals_, error))
        {
            return false;
        }

        LLVMValueRef descriptor = LLVMAddGlobal(module_, descriptorType_, table.descriptorName.c_str());
        if (descriptor == nullptr)
        {
            return fail(error, "Macro A failed to declare class descriptor " + table.descriptorName);
        }
        descriptorGlobals_[table.typeOrdinal] = descriptor;
        applyGenericOdrDefinition(descriptor, table.genericSpecializationKey);

        if (table.descriptorAccessorName.empty())
        {
            return fail(error, "1.0-E1 local class has no descriptor-accessor name");
        }
        LLVMValueRef accessor =
            LLVMAddFunction(module_, table.descriptorAccessorName.c_str(), descriptorAccessorFunctionType_);
        if (accessor == nullptr)
        {
            return fail(error, "1.0-E1 failed to declare class-descriptor accessor " + table.descriptorAccessorName);
        }
        descriptorAccessorFunctions_[table.typeOrdinal] = FunctionInfo{accessor, descriptorAccessorFunctionType_};
        applyGenericOdrDefinition(accessor, table.genericSpecializationKey);
    }
    return true;
}

bool OopLlvmImplementation::defineDispatchMetadataAccessors(LLVMTypeRef ptr, LLVMTypeRef i64, std::string& error)
{
    for (const frontend::ProjectOopMirDispatchTable& table : mirModel_.dispatchTables())
    {
        if (table.isImported)
        {
            continue;
        }
        if (!emitDescriptorInitializer(
                module_, ptr, i64, descriptorType_, table, runtimeDescriptorAccessorTypes_, descriptorGlobals_,
                vtableGlobals_,
                [&](std::size_t ordinal)
                {
                    const auto found = destructionFunctions_.find(ordinal);
                    return found == destructionFunctions_.end() ? nullptr : found->second.function;
                },
                [&](std::size_t ordinal)
                {
                    const auto found = objectDestructionFunctions_.find(ordinal);
                    return found == objectDestructionFunctions_.end() ? nullptr : found->second.function;
                },
                interfaceMapGlobals_,
                [&](const std::string& name, const std::string& text)
                {
                    return internTypeNameConstant(name, text);
                },
                error))
        {
            return false;
        }

        const auto descriptorFound = descriptorGlobals_.find(table.typeOrdinal);
        const auto accessorFound = descriptorAccessorFunctions_.find(table.typeOrdinal);
        if (accessorFound == descriptorAccessorFunctions_.end())
        {
            return fail(error, "1.0-E1 lost a declared class-descriptor accessor");
        }
        LLVMValueRef accessor = accessorFound->second.function;
        if (!emitDescriptorAccessorBody(
                context_, descriptorType_, ptr, accessor, descriptorFound->second, table,
                runtimeDescriptorAccessorTypes_.contains(table.typeOrdinal),
                [&](std::size_t ordinal, LLVMTypeRef& functionType, LLVMValueRef& function)
                {
                    const auto found = descriptorAccessorFunctions_.find(ordinal);
                    if (found == descriptorAccessorFunctions_.end())
                    {
                        return false;
                    }
                    functionType = found->second.functionType;
                    function = found->second.function;
                    return true;
                },
                error))
        {
            return false;
        }
    }
    return true;
}

bool OopLlvmImplementation::emitDispatchMetadata(std::string& error, bool defineStorage)
{
    // NSC305-L03. The carrier types live in createDispatchTypes (moved out as a pure move).
    if (!createDispatchTypes(context_, interfaceMapEntryType_, interfaceMapType_, descriptorType_,
                             descriptorAccessorFunctionType_, error))
    {
        return false;
    }
    LLVMTypeRef ptr = LLVMPointerTypeInContext(context_, 0);
    LLVMTypeRef i64 = LLVMInt64TypeInContext(context_);
    // NSC305-L03. The runtime-descriptor closure lives in computeRuntimeDescriptorAccessorTypes.
    computeRuntimeDescriptorAccessorTypes(mirModel_, runtimeDescriptorAccessorTypes_);
    if (!defineStorage)
    {
        return declarePartitionedDispatchMetadata(error);
    }
    if (!declareDispatchMetadataStorage(ptr, i64, error))
    {
        return false;
    }
    return defineDispatchMetadataAccessors(ptr, i64, error);
}

bool OopLlvmImplementation::defineRttiHelpers(std::string& error)
{
    if (descriptorType_ == nullptr || interfaceMapType_ == nullptr || interfaceMapEntryType_ == nullptr)
    {
        return fail(error, "Stage 39 RTTI helpers require completed descriptor/interface-map LLVM types");
    }

    if (!declareRttiHelpers(error))
    {
        return false;
    }
    // Composable libraries: these helpers inspect an object's public
    // descriptor shape but are implementation details of the module that emits the test.
    // External linkage made every independently compiled .lib define the same two strong
    // COFF symbols; the first real producer/consumer link therefore failed before main.
    // Keeping them internal is also stronger than COMDAT folding: no cross-module identity is
    // promised and each module may inline or optimize its own copy independently.
    LLVMSetLinkage(rttiClassTestFunction_, LLVMInternalLinkage);
    LLVMSetLinkage(rttiInterfaceTestFunction_, LLVMInternalLinkage);

    defineClassRttiHelper();
    defineInterfaceRttiHelper();
    // L-096: Emit a COMDAT/weak_odr C-linkage object destroyer used by `std::shared_ptr<NsClass>` deleters to
    //     invoke the runtime descriptor's virtual destruction + deallocation entry (field 5).
    if (destructionEntryFunctionType_ != nullptr &&
        LLVMGetNamedFunction(module_, "__nsc_destroy_class_object") == nullptr)
    {
        LLVMTypeRef ptr = LLVMPointerTypeInContext(context_, 0);
        LLVMValueRef fn = LLVMAddFunction(module_, "__nsc_destroy_class_object", destructionEntryFunctionType_);
        if (fn != nullptr)
        {
            applyOdrDefinition(fn);
            applyUwtableAttribute(fn);
            currentFunction_ = fn;
            blockCounter_ = 0;
            LLVMBasicBlockRef entry = appendBlock("destroy.entry");
            LLVMBasicBlockRef destroy = appendBlock("destroy.run");
            LLVMBasicBlockRef done = appendBlock("destroy.done");
            enterBlock(entry);
            LLVMValueRef obj = LLVMGetParam(fn, 0);
            LLVMValueRef isNull = LLVMBuildICmp(builder_, LLVMIntEQ, obj, LLVMConstNull(ptr), "obj.isnull");
            LLVMBuildCondBr(builder_, isNull, done, destroy);
            enterBlock(destroy);
            LLVMValueRef desc = LLVMBuildLoad2(builder_, ptr, obj, "obj.desc");
            LLVMValueRef slotAddr = LLVMBuildStructGEP2(builder_, descriptorType_, desc, 5, "obj.dtor.addr");
            LLVMValueRef dtorFn = LLVMBuildLoad2(builder_, ptr, slotAddr, "obj.dtor");
            LLVMValueRef args[] = {obj};
            LLVMBuildCall2(builder_, destructionEntryFunctionType_, dtorFn, args, 1, "");
            LLVMBuildBr(builder_, done);
            enterBlock(done);
            LLVMBuildRetVoid(builder_);
        }
    }
    currentFunction_ = nullptr;
    blockCounter_ = 0;
    return true;
}

bool OopLlvmImplementation::declareRttiHelpers(std::string& error)
{
    LLVMTypeRef parameters[] = {LLVMPointerTypeInContext(context_, 0), LLVMInt64TypeInContext(context_)};
    rttiTestFunctionType_ = LLVMFunctionType(LLVMInt1TypeInContext(context_), parameters, 2, 0);
    rttiClassTestFunction_ = LLVMAddFunction(module_, "__nativesharp_rtti_is_class", rttiTestFunctionType_);
    rttiInterfaceTestFunction_ = LLVMAddFunction(module_, "__nativesharp_rtti_is_interface", rttiTestFunctionType_);
    if (rttiTestFunctionType_ == nullptr || rttiClassTestFunction_ == nullptr || rttiInterfaceTestFunction_ == nullptr)
    {
        return fail(error, "Stage 39 failed to declare RTTI helper functions");
    }
    return true;
}

void OopLlvmImplementation::defineClassRttiHelper()
{
    LLVMTypeRef ptr = LLVMPointerTypeInContext(context_, 0);
    LLVMTypeRef i64 = LLVMInt64TypeInContext(context_);
    LLVMTypeRef i1 = LLVMInt1TypeInContext(context_);
    currentFunction_ = rttiClassTestFunction_;
    blockCounter_ = 0;
    LLVMBasicBlockRef classEntry = appendBlock("rtti.class.entry");
    LLVMBasicBlockRef classStart = appendBlock("rtti.class.start");
    LLVMBasicBlockRef classLoop = appendBlock("rtti.class.loop");
    LLVMBasicBlockRef classProbe = appendBlock("rtti.class.probe");
    LLVMBasicBlockRef classNext = appendBlock("rtti.class.next");
    LLVMBasicBlockRef classMatch = appendBlock("rtti.class.match");
    LLVMBasicBlockRef classFail = appendBlock("rtti.class.fail");
    enterBlock(classEntry);
    LLVMValueRef classObject = LLVMGetParam(rttiClassTestFunction_, 0);
    LLVMValueRef classTargetId = LLVMGetParam(rttiClassTestFunction_, 1);
    LLVMSetValueName2(classObject, "object", 6);
    LLVMSetValueName2(classTargetId, "target_type_id", 14);
    LLVMValueRef descriptorSlot = LLVMBuildAlloca(builder_, ptr, "descriptor.slot");
    LLVMValueRef classHasObject = LLVMBuildICmp(builder_, LLVMIntNE, classObject, LLVMConstNull(ptr), "object.nonnull");
    LLVMBuildCondBr(builder_, classHasObject, classStart, classFail);

    enterBlock(classStart);
    LLVMValueRef firstDescriptor = LLVMBuildLoad2(builder_, ptr, classObject, "descriptor");
    LLVMBuildStore(builder_, firstDescriptor, descriptorSlot);
    LLVMBuildBr(builder_, classLoop);

    enterBlock(classLoop);
    LLVMValueRef descriptor = LLVMBuildLoad2(builder_, ptr, descriptorSlot, "descriptor.current");
    LLVMValueRef hasDescriptor =
        LLVMBuildICmp(builder_, LLVMIntNE, descriptor, LLVMConstNull(ptr), "descriptor.nonnull");
    LLVMBuildCondBr(builder_, hasDescriptor, classProbe, classFail);

    enterBlock(classProbe);
    LLVMValueRef typeIdAddress =
        LLVMBuildStructGEP2(builder_, descriptorType_, descriptor, 3, "descriptor.type_id.addr");
    LLVMValueRef typeId = LLVMBuildLoad2(builder_, i64, typeIdAddress, "descriptor.type_id");
    LLVMValueRef classMatches = LLVMBuildICmp(builder_, LLVMIntEQ, typeId, classTargetId, "descriptor.matches");
    LLVMBuildCondBr(builder_, classMatches, classMatch, classNext);

    enterBlock(classNext);
    LLVMValueRef baseAddress = LLVMBuildStructGEP2(builder_, descriptorType_, descriptor, 0, "descriptor.base.addr");
    LLVMValueRef baseDescriptor = LLVMBuildLoad2(builder_, ptr, baseAddress, "descriptor.base");
    LLVMBuildStore(builder_, baseDescriptor, descriptorSlot);
    LLVMBuildBr(builder_, classLoop);

    enterBlock(classMatch);
    LLVMBuildRet(builder_, LLVMConstInt(i1, 1, 0));
    enterBlock(classFail);
    LLVMBuildRet(builder_, LLVMConstInt(i1, 0, 0));
}

void OopLlvmImplementation::defineInterfaceRttiHelper()
{
    LLVMTypeRef ptr = LLVMPointerTypeInContext(context_, 0);
    LLVMTypeRef i64 = LLVMInt64TypeInContext(context_);
    LLVMTypeRef i1 = LLVMInt1TypeInContext(context_);
    currentFunction_ = rttiInterfaceTestFunction_;
    blockCounter_ = 0;
    LLVMBasicBlockRef ifaceEntry = appendBlock("rtti.interface.entry");
    LLVMBasicBlockRef ifaceStart = appendBlock("rtti.interface.start");
    LLVMBasicBlockRef ifaceMap = appendBlock("rtti.interface.map");
    LLVMBasicBlockRef ifaceSearch = appendBlock("rtti.interface.search");
    LLVMBasicBlockRef ifaceProbe = appendBlock("rtti.interface.probe");
    LLVMBasicBlockRef ifaceNext = appendBlock("rtti.interface.next");
    LLVMBasicBlockRef ifaceMatch = appendBlock("rtti.interface.match");
    LLVMBasicBlockRef ifaceFail = appendBlock("rtti.interface.fail");
    enterBlock(ifaceEntry);
    LLVMValueRef ifaceObject = LLVMGetParam(rttiInterfaceTestFunction_, 0);
    LLVMValueRef ifaceTargetId = LLVMGetParam(rttiInterfaceTestFunction_, 1);
    LLVMSetValueName2(ifaceObject, "object", 6);
    LLVMSetValueName2(ifaceTargetId, "target_interface_id", 19);
    LLVMValueRef ifaceHasObject = LLVMBuildICmp(builder_, LLVMIntNE, ifaceObject, LLVMConstNull(ptr), "object.nonnull");
    LLVMBuildCondBr(builder_, ifaceHasObject, ifaceStart, ifaceFail);

    LLVMValueRef count = nullptr;
    LLVMValueRef entries = nullptr;
    beginInterfaceRttiSearch(ifaceObject, ifaceStart, ifaceMap, ifaceFail, count, entries);
    LLVMBuildBr(builder_, ifaceSearch);

    enterBlock(ifaceSearch);
    LLVMValueRef index = LLVMBuildPhi(builder_, i64, "interface_map.index");
    LLVMValueRef zero = LLVMConstInt(i64, 0, 0);
    LLVMValueRef initialValues[] = {zero};
    LLVMBasicBlockRef initialBlocks[] = {ifaceMap};
    LLVMAddIncoming(index, initialValues, initialBlocks, 1);
    LLVMValueRef inRange = LLVMBuildICmp(builder_, LLVMIntULT, index, count, "interface_map.inrange");
    LLVMBuildCondBr(builder_, inRange, ifaceProbe, ifaceFail);

    enterBlock(ifaceProbe);
    LLVMValueRef entryIndices[] = {index};
    LLVMValueRef entry = LLVMBuildGEP2(builder_, interfaceMapEntryType_, entries, entryIndices, 1, "interface_entry");
    LLVMValueRef idAddress = LLVMBuildStructGEP2(builder_, interfaceMapEntryType_, entry, 0, "interface_entry.id.addr");
    LLVMValueRef id = LLVMBuildLoad2(builder_, i64, idAddress, "interface_entry.id");
    LLVMValueRef ifaceMatches = LLVMBuildICmp(builder_, LLVMIntEQ, id, ifaceTargetId, "interface_entry.matches");
    LLVMBuildCondBr(builder_, ifaceMatches, ifaceMatch, ifaceNext);

    enterBlock(ifaceNext);
    LLVMValueRef one = LLVMConstInt(i64, 1, 0);
    LLVMValueRef nextIndex = LLVMBuildAdd(builder_, index, one, "interface_map.next");
    LLVMBuildBr(builder_, ifaceSearch);
    LLVMValueRef nextValues[] = {nextIndex};
    LLVMBasicBlockRef nextBlocks[] = {ifaceNext};
    LLVMAddIncoming(index, nextValues, nextBlocks, 1);

    enterBlock(ifaceMatch);
    LLVMBuildRet(builder_, LLVMConstInt(i1, 1, 0));
    enterBlock(ifaceFail);
    LLVMBuildRet(builder_, LLVMConstInt(i1, 0, 0));
}

void OopLlvmImplementation::beginInterfaceRttiSearch(LLVMValueRef object, LLVMBasicBlockRef startBlock,
                                                     LLVMBasicBlockRef mapBlock, LLVMBasicBlockRef failBlock,
                                                     LLVMValueRef& count, LLVMValueRef& entries)
{
    LLVMTypeRef ptr = LLVMPointerTypeInContext(context_, 0);
    LLVMTypeRef i64 = LLVMInt64TypeInContext(context_);
    enterBlock(startBlock);
    LLVMValueRef descriptor = LLVMBuildLoad2(builder_, ptr, object, "descriptor");
    LLVMValueRef mapAddress =
        LLVMBuildStructGEP2(builder_, descriptorType_, descriptor, 4, "descriptor.interface_map.addr");
    LLVMValueRef map = LLVMBuildLoad2(builder_, ptr, mapAddress, "interface_map");
    LLVMValueRef hasMap = LLVMBuildICmp(builder_, LLVMIntNE, map, LLVMConstNull(ptr), "interface_map.nonnull");
    LLVMBuildCondBr(builder_, hasMap, mapBlock, failBlock);
    enterBlock(mapBlock);
    LLVMValueRef countAddress = LLVMBuildStructGEP2(builder_, interfaceMapType_, map, 0, "interface_map.count.addr");
    count = LLVMBuildLoad2(builder_, i64, countAddress, "interface_map.count");
    LLVMValueRef entriesAddress =
        LLVMBuildStructGEP2(builder_, interfaceMapType_, map, 1, "interface_map.entries.addr");
    entries = LLVMBuildLoad2(builder_, ptr, entriesAddress, "interface_map.entries");
}

void OopLlvmImplementation::collectTypedCatchTypeOrdinals(const frontend::ProjectOopMirNode* node,
                                                          std::vector<std::size_t>& ordinals) const
{
    if (node == nullptr)
    {
        return;
    }
    if (node->kind == frontend::ProjectOopMirNodeKind::CatchRegion && !node->catchAll &&
        node->exceptionTypeOrdinal.has_value() &&
        std::find(ordinals.begin(), ordinals.end(), *node->exceptionTypeOrdinal) == ordinals.end())
    {
        ordinals.push_back(*node->exceptionTypeOrdinal);
    }
    for (const auto& child : node->children)
    {
        collectTypedCatchTypeOrdinals(child.get(), ordinals);
    }
}

bool OopLlvmImplementation::defineTypedCatchFilters(std::string& error)
{
    if (ehFilterFunctionType_ == nullptr || ehFilterFunction_ == nullptr || exceptionCurrentFunctionType_ == nullptr ||
        exceptionCurrentFunction_ == nullptr || rttiTestFunctionType_ == nullptr || rttiClassTestFunction_ == nullptr)
    {
        return fail(error, "Stage 45.11 typed catch filters require runtime and RTTI helpers");
    }

    std::vector<std::size_t> typedCatchOrdinals;
    for (const frontend::ProjectOopMirFunction& function : mirModel_.functions())
    {
        const std::size_t ordinal = static_cast<std::size_t>(&function - mirModel_.functions().data());
        if (!function.isImportedC && !function.isImportedNative &&
            (ordinal >= reachableDefinitions_.size() || reachableDefinitions_[ordinal] == 0U))
        {
            continue;
        }
        if (function.body == nullptr)
        {
            continue; // imported C declarations carry no body
        }
        collectTypedCatchTypeOrdinals(function.body.get(), typedCatchOrdinals);
    }

    // A poll can convert an escaping typed exception to its future even
    // when the producer contains no source-level catch for that type.
    // Only add types with an existing descriptor; otherwise the poll's
    // bridge retains its conservative unwind fallback.
    std::unordered_set<std::size_t> availableTypes;
    for (const auto& table : mirModel_.dispatchTables())
    {
        availableTypes.insert(table.typeOrdinal);
    }
    std::unordered_set<std::size_t> includedTypes(typedCatchOrdinals.begin(), typedCatchOrdinals.end());
    for (const frontend::ProjectOopMirFunction& function : mirModel_.functions())
    {
        const std::size_t ordinal = static_cast<std::size_t>(&function - mirModel_.functions().data());
        if (!function.isImportedC && !function.isImportedNative &&
            (ordinal >= reachableDefinitions_.size() || reachableDefinitions_[ordinal] == 0U))
        {
            continue;
        }
        if (function.body == nullptr || !function.mangledName.ends_with("$poll") || function.errorTypeKey.empty() ||
            memberModel_ == nullptr)
        {
            continue;
        }
        const auto typeOrdinal = memberModel_->typeOrdinalForTypeKey(function.errorTypeKey);
        if (typeOrdinal.has_value() && availableTypes.contains(*typeOrdinal) &&
            isClassReferenceType(nameLookup_, function.errorTypeKey) && includedTypes.insert(*typeOrdinal).second)
        {
            typedCatchOrdinals.push_back(*typeOrdinal);
        }
    }

    for (std::size_t typeOrdinal : typedCatchOrdinals)
    {
        const auto* imported = nameLookup_.cppImportedType(typeOrdinal);
        if (imported && imported->origin == frontend::CppImportedTypeOrigin::CppRecord)
        {
            continue;
        }
        const frontend::ProjectOopMirDispatchTable* table = nullptr;
        for (const frontend::ProjectOopMirDispatchTable& candidate : mirModel_.dispatchTables())
        {
            if (candidate.typeOrdinal == typeOrdinal)
            {
                table = &candidate;
                break;
            }
        }
        if (table == nullptr)
        {
            return fail(error, "Stage 45.11 typed catch has no class descriptor dispatch table");
        }
        if (!defineTypedCatchFilter(typeOrdinal, *table, error))
        {
            return false;
        }
    }

    currentFunction_ = nullptr;
    currentDebugSubprogram_ = nullptr;
    currentDebugScope_ = nullptr;
    currentDebugFileKey_ = 0;
    blockCounter_ = 0;
    return true;
}

LLVMMetadataRef OopLlvmImplementation::createTypedCatchFilterDebugSubprogram(std::size_t typeOrdinal,
                                                                             std::string_view name,
                                                                             SourceRange& debugRange)
{
    if (typeOrdinal >= nameLookup_.namedTypes().size())
    {
        return nullptr;
    }
    const frontend::NamedTypeDeclaration& type = nameLookup_.namedTypes()[typeOrdinal];
    debugRange = type.range;
    const std::vector<std::string> parameters = {"builtin:void*", "builtin:void*"};
    const std::string displayName = type.identity.fullyQualifiedName() + ".catch-filter [generated]";
    return createSynthesizedDebugSubprogram(debugRange, displayName, name, "builtin:int", parameters, true, false);
}

bool OopLlvmImplementation::defineTypedCatchFilter(std::size_t typeOrdinal,
                                                   const frontend::ProjectOopMirDispatchTable& table,
                                                   std::string& error)
{
    const std::string name = "__nativesharp_eh_filter_type_" + std::to_string(table.stableTypeId);
    LLVMValueRef function = LLVMAddFunction(module_, name.c_str(), ehFilterFunctionType_);
    if (function == nullptr)
    {
        return fail(error, "Stage 45.11 failed to declare typed catch filter " + name);
    }
    // A typed filter is referenced only by this module's own Win64 EH tables. It is not a
    // runtime ABI entry and must not compete with the identical implementation detail
    // emitted by another precompiled producer or consumer for the same caught type.
    LLVMSetLinkage(function, LLVMInternalLinkage);
    SourceRange debugRange;
    LLVMMetadataRef subprogram = createTypedCatchFilterDebugSubprogram(typeOrdinal, name, debugRange);
    if (debugBuilder_ != nullptr && subprogram == nullptr)
    {
        return fail(error, "failed to create debug subprogram for typed catch filter " + name);
    }
    if (subprogram != nullptr)
    {
        LLVMSetSubprogram(function, subprogram);
    }
    typedCatchFilters_[typeOrdinal] = function;
    // Multi-catch fix (see lowerTryRegion's catchswitch comment): the parent-side clause
    // dispatch tests the caught object with __nativesharp_rtti_is_class, which needs the
    // same stable type id this filter compiles in, so remember it here rather than
    // re-scanning the dispatch tables at every catch site.
    typedCatchTypeIds_[typeOrdinal] = table.stableTypeId;
    currentFunction_ = function;
    currentDebugSubprogram_ = subprogram;
    currentDebugScope_ = currentDebugSubprogram_;
    currentDebugFileKey_ = debugRange.isValid() ? debugRange.begin().fileId().value() : 0;
    blockCounter_ = 0;
    LLVMBasicBlockRef entry = appendBlock("eh.typed.filter.entry");
    LLVMBasicBlockRef typeCheck = appendBlock("eh.typed.filter.type");
    LLVMBasicBlockRef reject = appendBlock("eh.typed.filter.reject");
    enterBlock(entry);
    ScopedDebugLocation generatedLocation(builder_, debugSubprogramLocation(debugRange, currentDebugSubprogram_));
    LLVMTypeRef i32 = LLVMInt32TypeInContext(context_);
    LLVMValueRef domainArguments[] = {LLVMGetParam(function, 0), LLVMGetParam(function, 1)};
    LLVMValueRef domainResult =
        LLVMBuildCall2(builder_, ehFilterFunctionType_, ehFilterFunction_, domainArguments, 2, "eh.domain.match");
    LLVMValueRef domainMatches =
        LLVMBuildICmp(builder_, LLVMIntNE, domainResult, LLVMConstInt(i32, 0, 0), "eh.domain.matches");
    LLVMBuildCondBr(builder_, domainMatches, typeCheck, reject);
    enterBlock(typeCheck);
    LLVMValueRef exception = LLVMBuildCall2(builder_, exceptionCurrentFunctionType_, exceptionCurrentFunction_, nullptr,
                                            0, "eh.filter.exception");
    LLVMValueRef rttiArguments[] = {exception, LLVMConstInt(LLVMInt64TypeInContext(context_), table.stableTypeId, 0)};
    LLVMValueRef classMatches =
        LLVMBuildCall2(builder_, rttiTestFunctionType_, rttiClassTestFunction_, rttiArguments, 2, "eh.type.matches");
    LLVMValueRef filterResult = LLVMBuildZExt(builder_, classMatches, i32, "eh.type.filter.result");
    LLVMBuildRet(builder_, filterResult);
    enterBlock(reject);
    LLVMBuildRet(builder_, LLVMConstInt(i32, 0, 0));
    return true;
}

} // namespace nativesharp::llvm_backend
