// System V x86-64 C boundary of the Linux compiler.
//
// NativeSharp functions keep their own convention inside the image: a record of 1, 2, 4 or 8 bytes travels as a
// value, any other record by the address of a copy, and a record result of another size through a hidden pointer
// (the Win64 shape, shared with the interop of the Windows tree). At an `extern C` boundary the C side follows the
// System V AMD64 ABI, so each boundary gets an adapter between both conventions:
//
// - an imported C function is declared with its System V signature, and the function the program calls is a
//   private adapter with the NativeSharp shape that calls it;
// - an `export extern C` function and the callback thunk of an `extern C delegate` are reached by C through an
//   adapter with the System V signature that calls the NativeSharp shape;
// - a call through a C function pointer goes through a private adapter that takes the pointer as its last
//   parameter.
//
// Classification (System V AMD64 ABI 3.2.3): a record larger than 16 bytes, or with a field that is not at its
// natural alignment, is MEMORY: passed by value on the stack (byval) and returned through a hidden pointer (sret).
// Otherwise each eightbyte is INTEGER when any integer, pointer or bit-field byte falls in it and SSE when only
// float and double fields do; it travels as one value per eightbyte (iN, float, <2 x float> or double), as Clang
// coerces it. A record whose eightbytes do not fit in the registers left (6 general, 8 vector) is passed in memory
// as a whole.

#include "../Internal/OopLlvmImplementation.h"
#include "nativesharp/Frontend/ProjectMemberModel.h"
#include "nativesharp/Interop/CppMemberThunk.h"
#include "nativesharp/Interop/CppScalarTypeMapping.h"
#include "nativesharp/LLVM/LlvmTypeLayout.h"
#include "nativesharp/Target/TargetInfo.h"
#include "OopLlvmSupport.h"

#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace nativesharp::llvm_backend
{
using namespace llvm_api;

namespace
{
constexpr unsigned kSysVGeneralRegisters = 6U;
constexpr unsigned kSysVVectorRegisters = 8U;
constexpr unsigned kSysVRecordDepthLimit = 32U;

enum class SysVScalarKind
{
    Integer,
    Float,
    Double
};

struct SysVScalar
{
    std::uint64_t offset = 0;
    std::uint64_t size = 0;
    SysVScalarKind kind = SysVScalarKind::Integer;
};

enum class SysVEightbyteClass
{
    None,
    Integer,
    Sse
};
}

enum class OopLlvmImplementation::SysVPassing
{
    Scalar,
    Coerced,
    Memory,
    // A 128-bit integer that the NativeSharp shape passes by the address of a copy (WideAddress) or returns as
    // <2 x i64> (WideVector), while System V passes and returns it as i128 in two general registers.
    WideAddress,
    WideVector
};

struct OopLlvmImplementation::SysVBoundaryValue
{
    SysVPassing passing = SysVPassing::Scalar;
    // Coerced: the eightbyte values, and the literal struct of them (or the single value) used in memory.
    std::vector<LLVMTypeRef> parts;
    LLVMTypeRef coerced = nullptr;
    // Records: the NativeSharp carrier, its size and alignment, and whether NativeSharp passes it by address.
    LLVMTypeRef carrier = nullptr;
    // The type of the value in the NativeSharp shape when it is not an address (the carrier, or `half`).
    LLVMTypeRef internal = nullptr;
    std::uint64_t size = 0;
    unsigned alignment = 1U;
    // Memory: the alignment of the copy on the stack (byval) or of the hidden result.
    unsigned memoryAlignment = 8U;
    bool internalIndirect = false;
    // Scalar: the type both conventions share, and the NativeSharp type that decides its extension.
    LLVMTypeRef scalar = nullptr;
    std::string typeKey;
};

struct OopLlvmImplementation::SysVBoundaryPlan
{
    SysVBoundaryValue result;
    bool resultVoid = false;
    std::vector<SysVBoundaryValue> parameters;
    LLVMTypeRef internalType = nullptr;
    LLVMTypeRef externalType = nullptr;
    // The NativeSharp shape takes a hidden result pointer, at internalSretPosition among its parameters (after
    // `this` for a C++ instance method, whose System V side takes it first).
    bool internalSret = false;
    unsigned internalSretPosition = 0U;
    // The NativeSharp parameter that carries logical parameter index.
    unsigned internalIndex(std::size_t index) const
    {
        const unsigned position = static_cast<unsigned>(index);
        if (internalSret && position >= internalSretPosition)
        {
            return position + 1U;
        }
        return position;
    }
};

static bool sysvWideIntegerTypeKey(std::string_view typeKey)
{
    if (typeKey == "builtin:i128")
    {
        return true;
    }
    return typeKey == "builtin:u128";
}

bool OopLlvmImplementation::sysvIsRecordTypeKey(std::string_view typeKey) const
{
    if (typeKey.empty())
    {
        return false;
    }
    if (isEnumTypeKey(nameLookup_, typeKey))
    {
        return false;
    }
    return findStructLayout(mirModel_, typeKey) != nullptr;
}

bool OopLlvmImplementation::sysvBoundaryNeeded(
    const std::vector<std::string>& parameterTypeKeys,
    const std::vector<bool>& recordByValue,
    std::string_view returnTypeKey) const
{
    if (sysvIsRecordTypeKey(returnTypeKey))
    {
        return true;
    }
    if (sysvWideIntegerTypeKey(returnTypeKey))
    {
        return true;
    }
    for (std::size_t index = 0; index < parameterTypeKeys.size(); ++index)
    {
        if (index < recordByValue.size() && recordByValue[index])
        {
            return true;
        }
        if (sysvWideIntegerTypeKey(parameterTypeKeys[index]))
        {
            return true;
        }
    }
    return false;
}

static bool sysvCollectScalars(
    const frontend::ProjectOopMirModel& model,
    const frontend::ProjectNameLookup& names,
    std::string_view typeKey,
    std::uint64_t base,
    unsigned depth,
    std::vector<SysVScalar>& scalars);

// Collects the scalar leaves of one value of typeKey and size bytes at offset: a record field by field, a fixed
// array element by element (System V classifies an array as its elements), float and double as SSE and anything
// else as INTEGER. False when the value cannot be classified in registers.
static bool sysvCollectValue(
    const frontend::ProjectOopMirModel& model,
    const frontend::ProjectNameLookup& names,
    std::string_view typeKey,
    std::uint64_t size,
    std::uint64_t offset,
    unsigned depth,
    std::vector<SysVScalar>& scalars)
{
    if (depth > kSysVRecordDepthLimit)
    {
        return false;
    }
    const std::optional<std::string> element = frontend::ProjectMemberModel::fixedArrayElementTypeKey(typeKey);
    if (element.has_value())
    {
        const std::optional<std::uint64_t> count = frontend::ProjectMemberModel::fixedArrayCount(typeKey);
        if (!count.has_value())
        {
            return false;
        }
        if (*count == 0U)
        {
            return true;
        }
        if (size % *count != 0U)
        {
            return false;
        }
        const std::uint64_t elementSize = size / *count;
        for (std::uint64_t index = 0; index < *count; ++index)
        {
            if (!sysvCollectValue(model, names, *element, elementSize, offset + index * elementSize, depth + 1U,
                    scalars))
            {
                return false;
            }
        }
        return true;
    }
    // _Float16 (the Half carrier) is an SSE value.
    if (typeKey == interop::kCppHalfTypeKey)
    {
        scalars.push_back(SysVScalar{offset, 2U, SysVScalarKind::Float});
        return true;
    }
    const bool record = !isEnumTypeKey(names, typeKey) && findStructLayout(model, typeKey) != nullptr;
    if (record)
    {
        return sysvCollectScalars(model, names, typeKey, offset, depth + 1U, scalars);
    }
    if (typeKey == "builtin:float")
    {
        scalars.push_back(SysVScalar{offset, 4U, SysVScalarKind::Float});
        return true;
    }
    if (typeKey == "builtin:double")
    {
        scalars.push_back(SysVScalar{offset, 8U, SysVScalarKind::Double});
        return true;
    }
    if (size != 0U)
    {
        scalars.push_back(SysVScalar{offset, size, SysVScalarKind::Integer});
    }
    return true;
}

// Collects the scalar leaves of a record with their offsets; false when a field is not at its natural alignment
// (the record is then MEMORY) or the record nests too deeply.
static bool sysvCollectScalars(
    const frontend::ProjectOopMirModel& model,
    const frontend::ProjectNameLookup& names,
    std::string_view typeKey,
    std::uint64_t base,
    unsigned depth,
    std::vector<SysVScalar>& scalars)
{
    if (depth > kSysVRecordDepthLimit)
    {
        return false;
    }
    const frontend::ProjectOopMirStructLayout* layout = findStructLayout(model, typeKey);
    if (layout == nullptr)
    {
        return false;
    }
    for (const frontend::ObjectFieldLayout& field : layout->fields)
    {
        const std::uint64_t offset = base + field.offset;
        if (field.bitOffset.has_value())
        {
            scalars.push_back(SysVScalar{offset, std::max<std::uint64_t>(field.size, 1U), SysVScalarKind::Integer});
            continue;
        }
        if (field.alignment > 1U)
        {
            if (offset % field.alignment != 0U)
            {
                return false;
            }
        }
        if (!sysvCollectValue(model, names, field.typeKey, field.size, offset, depth, scalars))
        {
            return false;
        }
    }
    return true;
}

bool OopLlvmImplementation::sysvClassifyRecord(
    std::string_view typeKey, SysVBoundaryValue& value, std::string& error) const
{
    const frontend::ProjectOopMirStructLayout* layout = findStructLayout(mirModel_, typeKey);
    if (layout == nullptr)
    {
        return fail(error, "SysV boundary lost the layout of " + std::string(typeKey));
    }
    value.carrier = llvmType(typeKey, error);
    if (value.carrier == nullptr)
    {
        return false;
    }
    value.size = layout->size;
    value.alignment = static_cast<unsigned>(std::max<std::uint64_t>(layout->alignment, 1U));
    value.internalIndirect = isIndirectStructTypeKey(typeKey);
    value.parts.clear();
    value.coerced = nullptr;
    // A _Float16 by value travels in the low half of an XMM register.
    if (typeKey == interop::kCppHalfTypeKey)
    {
        value.parts.push_back(LLVMHalfTypeInContext(context_));
        value.coerced = value.parts.front();
        value.passing = SysVPassing::Coerced;
        return true;
    }
    // A SIMD carrier of NativeSharp.Core.Numerics is the C vector of its width (__m128, __m256, __m512): one SSE
    // value in one register when the selected CPU level has registers of that width (AVX for 256 bits, AVX-512
    // for 512), otherwise in memory, as Clang passes it without those features.
    LLVMTypeRef vector = simdCarrierVectorType(typeKey);
    if (vector != nullptr)
    {
        const target::CpuFeatureLevel level = target::selectedWindowsX64CpuFeatureLevel();
        bool inRegister = value.size == 16U;
        if (value.size == 32U)
        {
            inRegister = level == target::CpuFeatureLevel::X86_64_V3 || level == target::CpuFeatureLevel::X86_64_V4;
        }
        if (value.size == 64U)
        {
            inRegister = level == target::CpuFeatureLevel::X86_64_V4;
        }
        if (!inRegister)
        {
            value.passing = SysVPassing::Memory;
            value.memoryAlignment = static_cast<unsigned>(value.size);
            return true;
        }
        value.parts.push_back(vector);
        value.coerced = vector;
        value.passing = SysVPassing::Coerced;
        return true;
    }
    std::vector<SysVScalar> scalars;
    const bool natural = sysvCollectScalars(mirModel_, nameLookup_, typeKey, 0U, 0U, scalars);
    value.memoryAlignment = std::max(8U, value.alignment);
    if (!natural || value.size == 0U || value.size > 16U)
    {
        value.passing = SysVPassing::Memory;
        return true;
    }
    // A C++ record that Clang returns through memory (a class the C rules do not describe) stays in memory.
    if (layout->cppIndirectReturn)
    {
        value.passing = SysVPassing::Memory;
        return true;
    }
    const std::size_t eightbytes = static_cast<std::size_t>((value.size + 7U) / 8U);
    SysVEightbyteClass classes[2] = {SysVEightbyteClass::None, SysVEightbyteClass::None};
    bool hasDouble[2] = {false, false};
    bool floatHigh[2] = {false, false};
    for (const SysVScalar& scalar : scalars)
    {
        const std::uint64_t end = scalar.offset + scalar.size;
        for (std::size_t chunk = 0; chunk < eightbytes; ++chunk)
        {
            const std::uint64_t chunkBegin = chunk * 8U;
            const std::uint64_t chunkEnd = chunkBegin + 8U;
            if (end <= chunkBegin)
            {
                continue;
            }
            if (scalar.offset >= chunkEnd)
            {
                continue;
            }
            if (scalar.kind == SysVScalarKind::Integer)
            {
                classes[chunk] = SysVEightbyteClass::Integer;
                continue;
            }
            if (classes[chunk] == SysVEightbyteClass::None)
            {
                classes[chunk] = SysVEightbyteClass::Sse;
            }
            if (scalar.kind == SysVScalarKind::Double)
            {
                hasDouble[chunk] = true;
            }
            else if (scalar.offset - chunkBegin >= 4U)
            {
                floatHigh[chunk] = true;
            }
        }
    }
    for (std::size_t chunk = 0; chunk < eightbytes; ++chunk)
    {
        const std::uint64_t bytes = std::min<std::uint64_t>(8U, value.size - chunk * 8U);
        if (classes[chunk] == SysVEightbyteClass::Sse)
        {
            if (hasDouble[chunk])
            {
                value.parts.push_back(LLVMDoubleTypeInContext(context_));
            }
            else if (floatHigh[chunk])
            {
                value.parts.push_back(LLVMVectorType(LLVMFloatTypeInContext(context_), 2U));
            }
            else
            {
                value.parts.push_back(LLVMFloatTypeInContext(context_));
            }
            continue;
        }
        // INTEGER, and padding-only eightbytes (NO_CLASS), which travel as integers of their bytes.
        value.parts.push_back(LLVMIntTypeInContext(context_, static_cast<unsigned>(bytes * 8U)));
    }
    if (value.parts.size() == 1U)
    {
        value.coerced = value.parts.front();
    }
    else
    {
        value.coerced = LLVMStructTypeInContext(
            context_, value.parts.data(), static_cast<unsigned>(value.parts.size()), 0);
    }
    value.passing = SysVPassing::Coerced;
    return true;
}

static void sysvCountRegisters(LLVMTypeRef type, unsigned& general, unsigned& vector)
{
    const LLVMTypeKind kind = LLVMGetTypeKind(type);
    if (kind == LLVMFloatTypeKind)
    {
        ++vector;
        return;
    }
    if (kind == LLVMDoubleTypeKind)
    {
        ++vector;
        return;
    }
    if (kind == LLVMVectorTypeKind)
    {
        ++vector;
        return;
    }
    if (kind == LLVMHalfTypeKind)
    {
        ++vector;
        return;
    }
    if (kind == LLVMIntegerTypeKind)
    {
        if (LLVMGetIntTypeWidth(type) > 64U)
        {
            general += 2U;
            return;
        }
        ++general;
        return;
    }
    ++general;
}

bool OopLlvmImplementation::sysvBuildPlan(
    LLVMTypeRef internalType,
    const std::vector<std::string>& parameterTypeKeys,
    const std::vector<bool>& recordByValue,
    std::string_view returnTypeKey,
    SysVBoundaryPlan& plan,
    std::string& error,
    unsigned internalSretPosition) const
{
    plan = SysVBoundaryPlan{};
    plan.internalType = internalType;
    const unsigned internalCount = LLVMCountParamTypes(internalType);
    std::vector<LLVMTypeRef> internalParameters(internalCount);
    if (internalCount != 0U)
    {
        LLVMGetParamTypes(internalType, internalParameters.data());
    }
    LLVMTypeRef internalReturn = LLVMGetReturnType(internalType);
    const bool recordResult = sysvIsRecordTypeKey(returnTypeKey);
    plan.internalSret = recordResult && isIndirectStructTypeKey(returnTypeKey);
    plan.internalSretPosition = plan.internalSret ? internalSretPosition : 0U;
    const std::size_t leading = plan.internalSret ? 1U : 0U;
    if (internalCount != leading + parameterTypeKeys.size())
    {
        return fail(error, "SysV boundary signature does not match its NativeSharp shape");
    }
    if (plan.internalSretPosition > parameterTypeKeys.size())
    {
        return fail(error, "SysV boundary hidden result pointer is outside its NativeSharp shape");
    }
    unsigned general = 0U;
    unsigned vector = 0U;
    std::vector<LLVMTypeRef> externalParameters;
    LLVMTypeRef externalReturn = nullptr;
    if (recordResult)
    {
        if (!sysvClassifyRecord(returnTypeKey, plan.result, error))
        {
            return false;
        }
        plan.result.internal = internalReturn;
        if (LLVMGetTypeKind(internalReturn) == LLVMVoidTypeKind)
        {
            plan.result.internal = plan.result.carrier;
        }
        // Clang returns a SIMD vector directly at every CPU level (without AVX a 256-bit vector comes back in two
        // XMM registers), although it passes one as an argument in memory.
        LLVMTypeRef vectorResult = simdCarrierVectorType(returnTypeKey);
        if (vectorResult != nullptr)
        {
            if (plan.result.passing == SysVPassing::Memory)
            {
                plan.result.parts.assign(1U, vectorResult);
                plan.result.coerced = vectorResult;
                plan.result.passing = SysVPassing::Coerced;
            }
        }
        if (plan.result.passing == SysVPassing::Memory)
        {
            externalReturn = LLVMVoidTypeInContext(context_);
            externalParameters.push_back(LLVMPointerTypeInContext(context_, 0));
            ++general;
        }
        else
        {
            externalReturn = plan.result.coerced;
        }
    }
    else
    {
        plan.result.passing = SysVPassing::Scalar;
        plan.result.scalar = internalReturn;
        plan.result.typeKey = std::string(returnTypeKey);
        plan.resultVoid = LLVMGetTypeKind(internalReturn) == LLVMVoidTypeKind;
        externalReturn = internalReturn;
        if (sysvWideIntegerTypeKey(returnTypeKey))
        {
            if (LLVMGetTypeKind(internalReturn) == LLVMVectorTypeKind)
            {
                plan.result.passing = SysVPassing::WideVector;
                externalReturn = LLVMIntTypeInContext(context_, 128U);
            }
        }
    }
    plan.parameters.resize(parameterTypeKeys.size());
    for (std::size_t index = 0; index < parameterTypeKeys.size(); ++index)
    {
        SysVBoundaryValue& value = plan.parameters[index];
        LLVMTypeRef internalParameter = internalParameters[plan.internalIndex(index)];
        const bool record = index < recordByValue.size() && recordByValue[index];
        if (!record)
        {
            value.passing = SysVPassing::Scalar;
            value.scalar = internalParameter;
            value.typeKey = parameterTypeKeys[index];
            if (sysvWideIntegerTypeKey(parameterTypeKeys[index]))
            {
                if (LLVMGetTypeKind(internalParameter) != LLVMIntegerTypeKind)
                {
                    value.passing = SysVPassing::WideAddress;
                    value.scalar = LLVMIntTypeInContext(context_, 128U);
                }
            }
            sysvCountRegisters(value.scalar, general, vector);
            externalParameters.push_back(value.scalar);
            continue;
        }
        if (!sysvClassifyRecord(parameterTypeKeys[index], value, error))
        {
            return false;
        }
        value.internal = internalParameter;
        if (value.passing == SysVPassing::Coerced)
        {
            unsigned partGeneral = 0U;
            unsigned partVector = 0U;
            for (LLVMTypeRef part : value.parts)
            {
                sysvCountRegisters(part, partGeneral, partVector);
            }
            const bool fits = general + partGeneral <= kSysVGeneralRegisters &&
                vector + partVector <= kSysVVectorRegisters;
            // A SIMD carrier stays a vector when no register is left, as Clang passes it: the backend then puts
            // it on the stack at the vector's own alignment (64 bytes for __m512) and realigns the frame.
            const bool simdCarrier = simdCarrierVectorType(parameterTypeKeys[index]) != nullptr;
            if (!fits)
            {
                if (simdCarrier)
                {
                    for (LLVMTypeRef part : value.parts)
                    {
                        externalParameters.push_back(part);
                    }
                    continue;
                }
                value.passing = SysVPassing::Memory;
            }
            else
            {
                general += partGeneral;
                vector += partVector;
                for (LLVMTypeRef part : value.parts)
                {
                    externalParameters.push_back(part);
                }
                continue;
            }
        }
        externalParameters.push_back(LLVMPointerTypeInContext(context_, 0));
    }
    plan.externalType = LLVMFunctionType(
        externalReturn,
        externalParameters.empty() ? nullptr : externalParameters.data(),
        static_cast<unsigned>(externalParameters.size()), 0);
    return true;
}

// The byval and sret attributes of the System V side, at a function or at a call.
static void sysvAddTypeAttribute(
    LLVMContextRef context, LLVMValueRef target, bool callSite, unsigned position, const char* name,
    LLVMTypeRef type, unsigned alignment)
{
    const unsigned typeKind = LLVMGetEnumAttributeKindForName(name, std::char_traits<char>::length(name));
    const unsigned alignKind = LLVMGetEnumAttributeKindForName("align", 5);
    LLVMAttributeRef typed = LLVMCreateTypeAttribute(context, typeKind, type);
    LLVMAttributeRef aligned = LLVMCreateEnumAttribute(context, alignKind, alignment);
    const LLVMAttributeIndex index = position + 1U;
    if (callSite)
    {
        LLVMAddCallSiteAttribute(target, index, typed);
        LLVMAddCallSiteAttribute(target, index, aligned);
        return;
    }
    LLVMAddAttributeAtIndex(target, index, typed);
    LLVMAddAttributeAtIndex(target, index, aligned);
}

// System V: the caller extends integers narrower than 32 bits, signed or unsigned by their type, as Clang marks them.
static void sysvAddExtension(
    LLVMContextRef context, LLVMValueRef target, bool callSite, LLVMAttributeIndex index, std::string_view typeKey)
{
    const char* name = nullptr;
    if (typeKey == "builtin:sbyte" || typeKey == "builtin:short")
    {
        name = "signext";
    }
    else if (typeKey == "builtin:byte" || typeKey == "builtin:ushort" || typeKey == "builtin:bool")
    {
        name = "zeroext";
    }
    if (name == nullptr)
    {
        return;
    }
    const unsigned kind = LLVMGetEnumAttributeKindForName(name, std::char_traits<char>::length(name));
    LLVMAttributeRef attribute = LLVMCreateEnumAttribute(context, kind, 0);
    if (callSite)
    {
        LLVMAddCallSiteAttribute(target, index, attribute);
        return;
    }
    LLVMAddAttributeAtIndex(target, index, attribute);
}

void OopLlvmImplementation::sysvApplyExternalAttributes(
    const SysVBoundaryPlan& plan, LLVMValueRef target, bool callSite) const
{
    unsigned position = 0U;
    if (plan.result.passing == SysVPassing::Scalar)
    {
        sysvAddExtension(context_, target, callSite, 0U, plan.result.typeKey);
    }
    if (plan.result.passing == SysVPassing::Memory)
    {
        sysvAddTypeAttribute(context_, target, callSite, position, "sret", plan.result.carrier,
            plan.result.memoryAlignment);
        ++position;
    }
    for (const SysVBoundaryValue& value : plan.parameters)
    {
        if (value.passing == SysVPassing::Coerced)
        {
            position += static_cast<unsigned>(value.parts.size());
            continue;
        }
        if (value.passing == SysVPassing::Memory)
        {
            sysvAddTypeAttribute(context_, target, callSite, position, "byval", value.carrier,
                value.memoryAlignment);
        }
        else
        {
            sysvAddExtension(context_, target, callSite, position + 1U, value.typeKey);
        }
        ++position;
    }
}

// An entry-block slot large enough for both the carrier and the coerced form of a record.
LLVMValueRef OopLlvmImplementation::sysvRecordSlot(
    LLVMValueRef function, const SysVBoundaryValue& value, const char* name)
{
    LLVMBasicBlockRef saved = LLVMGetInsertBlock(builder_);
    LLVMBasicBlockRef entry = LLVMGetEntryBasicBlock(function);
    LLVMValueRef first = LLVMGetFirstInstruction(entry);
    if (first != nullptr)
    {
        LLVMPositionBuilderBefore(builder_, first);
    }
    else
    {
        LLVMPositionBuilderAtEnd(builder_, entry);
    }
    LLVMTypeRef bytes = LLVMArrayType2(LLVMInt8TypeInContext(context_), 16U + value.size);
    LLVMValueRef slot = LLVMBuildAlloca(builder_, bytes, name);
    LLVMSetAlignment(slot, std::max(std::max(16U, value.alignment), value.memoryAlignment));
    LLVMPositionBuilderAtEnd(builder_, saved);
    return slot;
}

// Loads the eightbyte values of a record that is in memory at address.
void OopLlvmImplementation::sysvLoadParts(
    const SysVBoundaryValue& value, LLVMValueRef address, std::vector<LLVMValueRef>& output)
{
    for (std::size_t index = 0; index < value.parts.size(); ++index)
    {
        LLVMValueRef partAddress = address;
        if (index != 0U)
        {
            LLVMValueRef offset = LLVMConstInt(LLVMInt64TypeInContext(context_), index * 8U, 0);
            partAddress = LLVMBuildGEP2(builder_, LLVMInt8TypeInContext(context_), address, &offset, 1,
                "sysv.part.address");
        }
        LLVMValueRef load = LLVMBuildLoad2(builder_, value.parts[index], partAddress, "sysv.part");
        LLVMSetAlignment(load, 8U);
        output.push_back(load);
    }
}

// Stores eightbyte values into memory at address.
void OopLlvmImplementation::sysvStoreParts(LLVMValueRef address, const std::vector<LLVMValueRef>& parts)
{
    for (std::size_t index = 0; index < parts.size(); ++index)
    {
        LLVMValueRef partAddress = address;
        if (index != 0U)
        {
            LLVMValueRef offset = LLVMConstInt(LLVMInt64TypeInContext(context_), index * 8U, 0);
            partAddress = LLVMBuildGEP2(builder_, LLVMInt8TypeInContext(context_), address, &offset, 1,
                "sysv.part.address");
        }
        LLVMValueRef store = LLVMBuildStore(builder_, parts[index], partAddress);
        LLVMSetAlignment(store, 8U);
    }
}

void OopLlvmImplementation::sysvCopyRecord(
    const SysVBoundaryValue& value, LLVMValueRef destination, LLVMValueRef source)
{
    LLVMValueRef load = LLVMBuildLoad2(builder_, value.carrier, source, "sysv.copy");
    LLVMSetAlignment(load, value.alignment);
    LLVMValueRef store = LLVMBuildStore(builder_, load, destination);
    LLVMSetAlignment(store, value.alignment);
}

// Body of an adapter whose parameters have the NativeSharp shape and that calls the System V side: callee, or the
// function pointer in the adapter's last parameter when callee is null.
bool OopLlvmImplementation::sysvEmitCallerBody(
    LLVMValueRef adapter, const SysVBoundaryPlan& plan, LLVMValueRef callee, std::string& error)
{
    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context_, adapter, "sysv.entry");
    LLVMPositionBuilderAtEnd(builder_, entry);
    LLVMValueRef internalSret = plan.internalSret ? LLVMGetParam(adapter, plan.internalSretPosition) : nullptr;
    LLVMValueRef target = callee;
    if (target == nullptr)
    {
        target = LLVMGetParam(adapter, LLVMCountParamTypes(LLVMGlobalGetValueType(adapter)) - 1U);
    }
    std::vector<LLVMValueRef> arguments;
    LLVMValueRef resultSlot = nullptr;
    if (plan.result.passing == SysVPassing::Memory)
    {
        resultSlot = internalSret;
        if (resultSlot == nullptr)
        {
            resultSlot = sysvRecordSlot(adapter, plan.result, "sysv.result");
        }
        arguments.push_back(resultSlot);
    }
    for (std::size_t index = 0; index < plan.parameters.size(); ++index)
    {
        const SysVBoundaryValue& value = plan.parameters[index];
        LLVMValueRef incoming = LLVMGetParam(adapter, plan.internalIndex(index));
        if (value.passing == SysVPassing::Scalar)
        {
            arguments.push_back(incoming);
            continue;
        }
        if (value.passing == SysVPassing::WideAddress)
        {
            LLVMValueRef wide = LLVMBuildLoad2(builder_, value.scalar, incoming, "sysv.wide");
            LLVMSetAlignment(wide, 16U);
            arguments.push_back(wide);
            continue;
        }
        LLVMValueRef address = incoming;
        if (!value.internalIndirect)
        {
            address = sysvRecordSlot(adapter, value, "sysv.argument");
            LLVMValueRef store = LLVMBuildStore(builder_, incoming, address);
            LLVMSetAlignment(store, value.alignment);
        }
        if (value.passing == SysVPassing::Memory)
        {
            // byval promises the alignment of the System V copy for the address it receives, so the record is
            // first copied to a slot with that alignment.
            if (value.internalIndirect)
            {
                LLVMValueRef aligned = sysvRecordSlot(adapter, value, "sysv.argument.memory");
                sysvCopyRecord(value, aligned, address);
                address = aligned;
            }
            arguments.push_back(address);
            continue;
        }
        LLVMValueRef widened = sysvRecordSlot(adapter, value, "sysv.argument.parts");
        sysvCopyRecord(value, widened, address);
        sysvLoadParts(value, widened, arguments);
    }
    const bool externalVoid =
        LLVMGetTypeKind(LLVMGetReturnType(plan.externalType)) == LLVMVoidTypeKind;
    LLVMValueRef call = LLVMBuildCall2(
        builder_, plan.externalType, target, arguments.empty() ? nullptr : arguments.data(),
        static_cast<unsigned>(arguments.size()), externalVoid ? "" : "sysv.call");
    if (call == nullptr)
    {
        return fail(error, "SysV boundary could not emit its call");
    }
    sysvApplyExternalAttributes(plan, call, true);
    if (plan.result.passing == SysVPassing::WideVector)
    {
        LLVMBuildRet(builder_, LLVMBuildBitCast(builder_, call, plan.result.scalar, "sysv.wide.result"));
        return true;
    }
    if (plan.result.passing == SysVPassing::Scalar)
    {
        if (plan.resultVoid)
        {
            LLVMBuildRetVoid(builder_);
        }
        else
        {
            LLVMBuildRet(builder_, call);
        }
        return true;
    }
    LLVMValueRef recordAddress = resultSlot;
    if (plan.result.passing == SysVPassing::Coerced)
    {
        recordAddress = sysvRecordSlot(adapter, plan.result, "sysv.result.parts");
        std::vector<LLVMValueRef> parts;
        if (plan.result.parts.size() == 1U)
        {
            parts.push_back(call);
        }
        else
        {
            for (std::size_t index = 0; index < plan.result.parts.size(); ++index)
            {
                parts.push_back(LLVMBuildExtractValue(builder_, call, static_cast<unsigned>(index), "sysv.result"));
            }
        }
        sysvStoreParts(recordAddress, parts);
    }
    if (plan.internalSret)
    {
        if (recordAddress != internalSret)
        {
            sysvCopyRecord(plan.result, internalSret, recordAddress);
        }
        LLVMBuildRetVoid(builder_);
        return true;
    }
    LLVMValueRef load = LLVMBuildLoad2(builder_, plan.result.internal, recordAddress, "sysv.result.value");
    LLVMSetAlignment(load, plan.result.alignment);
    LLVMBuildRet(builder_, load);
    return true;
}

// Body of an adapter with the System V signature that calls internal, which has the NativeSharp shape.
bool OopLlvmImplementation::sysvEmitCalleeBody(
    LLVMValueRef adapter, const SysVBoundaryPlan& plan, LLVMValueRef internal, std::string& error)
{
    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context_, adapter, "sysv.entry");
    LLVMPositionBuilderAtEnd(builder_, entry);
    unsigned position = 0U;
    LLVMValueRef externalSret = nullptr;
    if (plan.result.passing == SysVPassing::Memory)
    {
        externalSret = LLVMGetParam(adapter, position);
        ++position;
    }
    std::vector<LLVMValueRef> arguments;
    LLVMValueRef recordSlot = nullptr;
    if (plan.internalSret)
    {
        recordSlot = externalSret;
        if (recordSlot == nullptr)
        {
            recordSlot = sysvRecordSlot(adapter, plan.result, "sysv.result");
        }
        arguments.push_back(recordSlot);
    }
    for (const SysVBoundaryValue& value : plan.parameters)
    {
        if (value.passing == SysVPassing::Scalar)
        {
            arguments.push_back(LLVMGetParam(adapter, position));
            ++position;
            continue;
        }
        if (value.passing == SysVPassing::WideAddress)
        {
            LLVMValueRef copy = sysvRecordSlot(adapter, value, "sysv.wide.copy");
            LLVMValueRef store = LLVMBuildStore(builder_, LLVMGetParam(adapter, position), copy);
            LLVMSetAlignment(store, 16U);
            arguments.push_back(copy);
            ++position;
            continue;
        }
        LLVMValueRef address = nullptr;
        if (value.passing == SysVPassing::Memory)
        {
            address = LLVMGetParam(adapter, position);
            ++position;
        }
        else
        {
            address = sysvRecordSlot(adapter, value, "sysv.parameter");
            std::vector<LLVMValueRef> parts;
            for (std::size_t index = 0; index < value.parts.size(); ++index)
            {
                parts.push_back(LLVMGetParam(adapter, position));
                ++position;
            }
            sysvStoreParts(address, parts);
        }
        if (value.internalIndirect)
        {
            // NativeSharp may write to a record it receives by address; it gets its own copy.
            LLVMValueRef copy = sysvRecordSlot(adapter, value, "sysv.parameter.copy");
            sysvCopyRecord(value, copy, address);
            arguments.push_back(copy);
            continue;
        }
        LLVMValueRef load = LLVMBuildLoad2(builder_, value.internal, address, "sysv.parameter.value");
        LLVMSetAlignment(load, value.alignment);
        arguments.push_back(load);
    }
    const bool internalVoid =
        LLVMGetTypeKind(LLVMGetReturnType(plan.internalType)) == LLVMVoidTypeKind;
    LLVMValueRef call = LLVMBuildCall2(
        builder_, plan.internalType, internal, arguments.empty() ? nullptr : arguments.data(),
        static_cast<unsigned>(arguments.size()), internalVoid ? "" : "sysv.internal");
    if (call == nullptr)
    {
        return fail(error, "SysV boundary could not emit its internal call");
    }
    if (plan.result.passing == SysVPassing::WideVector)
    {
        LLVMTypeRef wide = LLVMIntTypeInContext(context_, 128U);
        LLVMBuildRet(builder_, LLVMBuildBitCast(builder_, call, wide, "sysv.wide.result"));
        return true;
    }
    if (plan.result.passing == SysVPassing::Scalar)
    {
        if (plan.resultVoid)
        {
            LLVMBuildRetVoid(builder_);
        }
        else
        {
            LLVMBuildRet(builder_, call);
        }
        return true;
    }
    if (!plan.internalSret)
    {
        if (recordSlot == nullptr)
        {
            recordSlot = externalSret;
        }
        if (recordSlot == nullptr)
        {
            recordSlot = sysvRecordSlot(adapter, plan.result, "sysv.result");
        }
        LLVMValueRef store = LLVMBuildStore(builder_, call, recordSlot);
        LLVMSetAlignment(store, plan.result.alignment);
    }
    if (plan.result.passing == SysVPassing::Memory)
    {
        LLVMBuildRetVoid(builder_);
        return true;
    }
    std::vector<LLVMValueRef> parts;
    sysvLoadParts(plan.result, recordSlot, parts);
    if (parts.size() == 1U)
    {
        LLVMBuildRet(builder_, parts.front());
        return true;
    }
    LLVMValueRef aggregate = LLVMGetUndef(plan.result.coerced);
    for (std::size_t index = 0; index < parts.size(); ++index)
    {
        aggregate = LLVMBuildInsertValue(builder_, aggregate, parts[index], static_cast<unsigned>(index), "sysv.ret");
    }
    LLVMBuildRet(builder_, aggregate);
    return true;
}

// Saves and restores the builder and the per-function state an adapter body overwrites.
struct SysVBuilderState
{
    LLVMBasicBlockRef block = nullptr;
    LLVMMetadataRef location = nullptr;
};

static SysVBuilderState sysvSaveBuilder(LLVMBuilderRef builder)
{
    SysVBuilderState state;
    state.block = LLVMGetInsertBlock(builder);
    state.location = LLVMGetCurrentDebugLocation2(builder);
    LLVMSetCurrentDebugLocation2(builder, nullptr);
    return state;
}

static void sysvRestoreBuilder(LLVMBuilderRef builder, const SysVBuilderState& state)
{
    if (state.block != nullptr)
    {
        LLVMPositionBuilderAtEnd(builder, state.block);
    }
    LLVMSetCurrentDebugLocation2(builder, state.location);
}

LLVMValueRef OopLlvmImplementation::sysvImportAdapter(
    const std::string& symbol,
    LLVMTypeRef internalType,
    const std::vector<std::string>& parameterTypeKeys,
    const std::vector<bool>& recordByValue,
    std::string_view returnTypeKey,
    std::string& error,
    unsigned internalSretPosition)
{
    SysVBoundaryPlan plan;
    if (!sysvBuildPlan(internalType, parameterTypeKeys, recordByValue, returnTypeKey, plan, error,
            internalSretPosition))
    {
        return nullptr;
    }
    LLVMValueRef external = LLVMGetNamedFunction(module_, symbol.c_str());
    if (external == nullptr)
    {
        external = LLVMAddFunction(module_, symbol.c_str(), plan.externalType);
        sysvApplyExternalAttributes(plan, external, false);
    }
    const std::string adapterName = "__nsc_sysv_import." + symbol;
    LLVMValueRef adapter = LLVMGetNamedFunction(module_, adapterName.c_str());
    if (adapter != nullptr)
    {
        return adapter;
    }
    adapter = LLVMAddFunction(module_, adapterName.c_str(), internalType);
    LLVMSetLinkage(adapter, LLVMPrivateLinkage);
    const SysVBuilderState state = sysvSaveBuilder(builder_);
    const bool emitted = sysvEmitCallerBody(adapter, plan, external, error);
    sysvRestoreBuilder(builder_, state);
    if (!emitted)
    {
        return nullptr;
    }
    sysvImportExternals_[adapter] = external;
    return adapter;
}

LLVMValueRef OopLlvmImplementation::sysvPointerCallAdapter(
    LLVMTypeRef internalType,
    const std::vector<std::string>& parameterTypeKeys,
    std::string_view returnTypeKey,
    LLVMTypeRef& adapterType,
    std::string& error)
{
    std::string key(returnTypeKey);
    for (const std::string& parameter : parameterTypeKeys)
    {
        key += "|";
        key += parameter;
    }
    std::vector<bool> recordByValue;
    for (const std::string& parameter : parameterTypeKeys)
    {
        recordByValue.push_back(sysvIsRecordTypeKey(parameter));
    }
    SysVBoundaryPlan plan;
    if (!sysvBuildPlan(internalType, parameterTypeKeys, recordByValue, returnTypeKey, plan, error))
    {
        return nullptr;
    }
    const unsigned count = LLVMCountParamTypes(internalType);
    std::vector<LLVMTypeRef> parameters(count);
    if (count != 0U)
    {
        LLVMGetParamTypes(internalType, parameters.data());
    }
    parameters.push_back(LLVMPointerTypeInContext(context_, 0));
    adapterType = LLVMFunctionType(LLVMGetReturnType(internalType), parameters.data(),
        static_cast<unsigned>(parameters.size()), 0);
    const auto found = sysvPointerCallAdapters_.find(key);
    if (found != sysvPointerCallAdapters_.end())
    {
        return found->second;
    }
    const std::string name = "__nsc_sysv_call." + std::to_string(sysvPointerCallAdapters_.size());
    LLVMValueRef adapter = LLVMAddFunction(module_, name.c_str(), adapterType);
    LLVMSetLinkage(adapter, LLVMPrivateLinkage);
    const SysVBuilderState state = sysvSaveBuilder(builder_);
    const bool emitted = sysvEmitCallerBody(adapter, plan, nullptr, error);
    sysvRestoreBuilder(builder_, state);
    if (!emitted)
    {
        return nullptr;
    }
    sysvPointerCallAdapters_[key] = adapter;
    return adapter;
}

LLVMValueRef OopLlvmImplementation::sysvExportAdapter(
    LLVMValueRef internal,
    LLVMTypeRef internalType,
    const std::vector<std::string>& parameterTypeKeys,
    std::string_view returnTypeKey,
    const std::string& name,
    bool shared,
    std::string& error)
{
    std::vector<bool> recordByValue;
    for (const std::string& parameter : parameterTypeKeys)
    {
        recordByValue.push_back(sysvIsRecordTypeKey(parameter));
    }
    SysVBoundaryPlan plan;
    if (!sysvBuildPlan(internalType, parameterTypeKeys, recordByValue, returnTypeKey, plan, error))
    {
        return nullptr;
    }
    LLVMValueRef existing = LLVMGetNamedFunction(module_, name.c_str());
    if (existing != nullptr)
    {
        if (LLVMGetFirstBasicBlock(existing) != nullptr)
        {
            return existing;
        }
    }
    LLVMValueRef adapter = existing;
    if (adapter == nullptr)
    {
        adapter = LLVMAddFunction(module_, name.c_str(), plan.externalType);
    }
    sysvApplyExternalAttributes(plan, adapter, false);
    if (shared)
    {
        LLVMSetLinkage(adapter, LLVMLinkOnceODRLinkage);
    }
    const SysVBuilderState state = sysvSaveBuilder(builder_);
    const bool emitted = sysvEmitCalleeBody(adapter, plan, internal, error);
    sysvRestoreBuilder(builder_, state);
    if (!emitted)
    {
        return nullptr;
    }
    return adapter;
}

LLVMValueRef OopLlvmImplementation::sysvExternalAddress(LLVMValueRef function) const
{
    const auto found = sysvImportExternals_.find(function);
    if (found == sysvImportExternals_.end())
    {
        return function;
    }
    return found->second;
}
} // namespace nativesharp::llvm_backend

namespace nativesharp::llvm_backend
{
using namespace llvm_api;

// The address C receives for a NativeSharp callback: the callback thunk itself when its signature has no record by
// value, otherwise its System V adapter (one per thunk, shared by the partitions of the image).
LLVMValueRef OopLlvmImplementation::sysvCallbackPointer(
    LLVMValueRef thunk, const std::string& calleeName, std::string_view delegateTypeKey, std::string& error)
{
    if (thunk == nullptr)
    {
        return nullptr;
    }
    if (isVectorCallDelegateType(delegateTypeKey))
    {
        return thunk;
    }
    if (isSysVDelegateType(delegateTypeKey))
    {
        return thunk;
    }
    const frontend::ProjectOopMirFunction* function = findCallbackMirFunction(calleeName);
    if (function == nullptr)
    {
        return thunk;
    }
    if (!function->isStatic)
    {
        return thunk;
    }
    std::vector<bool> recordByValue;
    for (const std::string& parameter : function->parameterTypeKeys)
    {
        recordByValue.push_back(sysvIsRecordTypeKey(parameter));
    }
    const std::string_view returnTypeKey =
        function->referenceReturn ? std::string_view{} : std::string_view(function->returnTypeKey);
    if (!sysvBoundaryNeeded(function->parameterTypeKeys, recordByValue, returnTypeKey))
    {
        return thunk;
    }
    const auto cached = sysvCallbackAdapters_.find(thunk);
    if (cached != sysvCallbackAdapters_.end())
    {
        return cached->second;
    }
    std::size_t length = 0;
    const char* thunkName = LLVMGetValueName2(thunk, &length);
    const std::string name = std::string(thunkName, length) + ".sysv";
    LLVMValueRef adapter = sysvExportAdapter(
        thunk, LLVMGlobalGetValueType(thunk), function->parameterTypeKeys, returnTypeKey, name, true, error);
    if (adapter == nullptr)
    {
        return nullptr;
    }
    sysvCallbackAdapters_[thunk] = adapter;
    return adapter;
}
} // namespace nativesharp::llvm_backend

namespace nativesharp::llvm_backend
{
using namespace llvm_api;

// A C import of the default C convention, without a C++ plan or another convention, whose physical signature is
// the NativeSharp shape.
bool OopLlvmImplementation::sysvPlainCImport(const frontend::ProjectOopMirFunction& function) const
{
    if (!function.isImportedC)
    {
        return false;
    }
    if (function.isImportedNative)
    {
        return false;
    }
    if (!function.isStatic)
    {
        return false;
    }
    if (function.isVariadic)
    {
        return false;
    }
    if (function.isCppExternal)
    {
        return false;
    }
    if (function.cppAbiPlan || function.cppVariadicBasePlan)
    {
        return false;
    }
    if (function.cppVectorCall || function.cppSysVCall || function.cppRegCall)
    {
        return false;
    }
    if (function.cppPreserveMost || function.cppPreserveAll || function.cppPreserveNone)
    {
        return false;
    }
    if (function.importRequiresRuntimeBinding)
    {
        return false;
    }
    for (const auto mode : function.cppObjectSizeModes)
    {
        if (mode != 0)
        {
            return false;
        }
    }
    return true;
}

// A C++ method, constructor or destructor, or a Clang member adapter (`__nsc_cpp_call_*`), declared by its symbol.
// Under the Itanium C++ ABI a trivially copyable record by value follows the System V C rules, and a record result
// travels through a hidden pointer that comes before `this`.
bool OopLlvmImplementation::sysvCppMemberImport(const frontend::ProjectOopMirFunction& function) const
{
    if (!function.isCppExternal)
    {
        return false;
    }
    if (function.isVariadic)
    {
        return false;
    }
    if (function.cppAbiPlan || function.cppVariadicBasePlan)
    {
        return false;
    }
    if (function.cppVectorCall || function.cppSysVCall || function.cppRegCall)
    {
        return false;
    }
    if (function.cppPreserveMost || function.cppPreserveAll || function.cppPreserveNone)
    {
        return false;
    }
    if (function.importRequiresRuntimeBinding)
    {
        return false;
    }
    for (const auto mode : function.cppObjectSizeModes)
    {
        if (mode != 0)
        {
            return false;
        }
    }
    return true;
}

// The private adapter of a C++ member import (sysvCppMemberImport), or null without error when its signature has no
// record or 128-bit integer by value. A Clang member adapter returns a class result through its ordinary `out`
// pointer after self, so that pointer is one more parameter there.
LLVMValueRef OopLlvmImplementation::sysvCppMemberImportAdapter(
    const frontend::ProjectOopMirFunction& function, LLVMTypeRef internalType, bool sretReturn, std::string& error)
{
    std::vector<std::string> parameterTypeKeys;
    std::vector<bool> recordByValue;
    const bool instance = !function.isStatic;
    if (instance)
    {
        parameterTypeKeys.emplace_back("builtin:byte*");
        recordByValue.push_back(false);
    }
    const bool memberAdapter = std::string_view(function.mangledName).starts_with(interop::cppMemberThunkPrefix);
    const bool adapterOut = memberAdapter && instance && sretReturn;
    if (adapterOut)
    {
        parameterTypeKeys.emplace_back("builtin:byte*");
        recordByValue.push_back(false);
    }
    for (std::size_t index = 0; index < function.parameterTypeKeys.size(); ++index)
    {
        const bool byValue = index >= function.parameterPassKinds.size() ||
            function.parameterPassKinds[index] == frontend::ParameterPassKind::Value;
        parameterTypeKeys.push_back(function.parameterTypeKeys[index]);
        recordByValue.push_back(byValue && sysvIsRecordTypeKey(function.parameterTypeKeys[index]));
    }
    std::string_view returnTypeKey = function.returnTypeKey;
    if (function.referenceReturn)
    {
        returnTypeKey = {};
    }
    if (adapterOut)
    {
        returnTypeKey = {};
    }
    if (!sysvBoundaryNeeded(parameterTypeKeys, recordByValue, returnTypeKey))
    {
        return nullptr;
    }
    const unsigned sretPosition = instance ? 1U : 0U;
    return sysvImportAdapter(function.mangledName, internalType, parameterTypeKeys, recordByValue, returnTypeKey,
        error, sretPosition);
}

// `export extern C`: the wrapper with the NativeSharp shape keeps its exception boundary under a private name, and
// the C name becomes its System V adapter.
bool OopLlvmImplementation::sysvExportBoundary(const frontend::ProjectOopMirFunction& function, std::string& error)
{
    std::vector<bool> recordByValue;
    for (const std::string& parameter : function.parameterTypeKeys)
    {
        recordByValue.push_back(sysvIsRecordTypeKey(parameter));
    }
    const std::string_view returnTypeKey =
        function.referenceReturn ? std::string_view{} : std::string_view(function.returnTypeKey);
    if (!sysvBoundaryNeeded(function.parameterTypeKeys, recordByValue, returnTypeKey))
    {
        return true;
    }
    LLVMValueRef wrapper = LLVMGetNamedFunction(module_, function.cAbiName.c_str());
    if (wrapper == nullptr)
    {
        return fail(error, "SysV export boundary lost the C ABI wrapper " + function.cAbiName);
    }
    const std::string privateName = "__nsc_cabi." + function.cAbiName;
    LLVMSetValueName2(wrapper, privateName.c_str(), privateName.size());
    LLVMSetLinkage(wrapper, LLVMPrivateLinkage);
    return sysvExportAdapter(wrapper, LLVMGlobalGetValueType(wrapper), function.parameterTypeKeys, returnTypeKey,
        function.cAbiName, false, error) != nullptr;
}
} // namespace nativesharp::llvm_backend
