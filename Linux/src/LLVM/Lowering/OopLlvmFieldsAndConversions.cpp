#include "../Internal/OopLlvmImplementation.h"
#include "../Internal/DropCase.h"
#include "../Internal/LlvmExpressionFrame.h"
#include "../Internal/MatchValuePop.h"
#include "OopLlvmSupport.h"
#include "nativesharp/Interop/CppScalarTypeMapping.h"
#include "nativesharp/Language/AbiSemantics.h"

#include <cmath>

namespace nativesharp::llvm_backend
{
using namespace llvm_api;

namespace
{
// EN: T19-004. A constant of a bit-field allocation unit of up to 128 bits (a C `__int128` bit-field).
// ES: T19-004. Una constante de una unidad de asignacion de bit-field de hasta 128 bits (un bit-field C
//     `__int128`).
LLVMValueRef bitFieldUnitConstant(LLVMTypeRef type, std::uint64_t storageBits, unsigned __int128 value)
{
    if (storageBits <= 64U) return LLVMConstInt(type, static_cast<std::uint64_t>(value), 0);
    const std::uint64_t words[] = {static_cast<std::uint64_t>(value), static_cast<std::uint64_t>(value >> 64)};
    return LLVMConstIntOfArbitraryPrecision(type, 2, words);
}

unsigned __int128 bitFieldLowMask(std::uint64_t width)
{
    return width >= 128U ? ~static_cast<unsigned __int128>(0)
                         : (static_cast<unsigned __int128>(1) << width) - 1U;
}
}

LLVMTypeRef OopLlvmImplementation::bitFieldStorageType(
        const frontend::ProjectOopMirNode* node,
        std::string& error) const
{
        if (node == nullptr || !node->bitOffset.has_value() || !node->bitWidth.has_value() ||
            node->bitStorageSize == 0 || node->bitStorageSize > 16)
        {
            error = "item 329 bit-field access has incomplete allocation-unit metadata";
            return nullptr;
        }
        const std::uint64_t storageBits = node->bitStorageSize * 8U;
        if (*node->bitWidth == 0 || *node->bitOffset >= storageBits ||
            *node->bitWidth > storageBits - *node->bitOffset)
        {
            error = "item 329 bit-field coordinates exceed their allocation unit";
            return nullptr;
        }
        switch (storageBits)
        {
            case 8U: return LLVMInt8TypeInContext(context_);
            case 16U: return LLVMInt16TypeInContext(context_);
            case 32U: return LLVMInt32TypeInContext(context_);
            case 64U: return LLVMInt64TypeInContext(context_);
            // T19-004: a C `__int128` bit-field. / Un bit-field C `__int128`.
            case 128U: return LLVMIntTypeInContext(context_, 128);
            default:
                error = "item 329 bit-field allocation unit has an unsupported integer width";
                return nullptr;
        }
    }

LLVMValueRef OopLlvmImplementation::extractBitField(
        const frontend::ProjectOopMirNode* node,
        LLVMValueRef storage,
        std::string& error)
{
        LLVMTypeRef storageType = bitFieldStorageType(node, error);
        if (storageType == nullptr || storage == nullptr) return nullptr;

        const std::uint64_t storageBits = node->bitStorageSize * 8U;
        const std::uint64_t bitOffset = *node->bitOffset;
        const std::uint64_t bitWidth = *node->bitWidth;
        const unsigned __int128 lowMask = bitFieldLowMask(bitWidth);
        LLVMValueRef extracted = storage;
        if (bitOffset != 0)
        {
            extracted = LLVMBuildLShr(
                builder_, extracted, LLVMConstInt(storageType, bitOffset, 0), "bitfield.shift");
        }
        if (bitWidth != storageBits)
        {
            extracted = LLVMBuildAnd(
                builder_, extracted, bitFieldUnitConstant(storageType, storageBits, lowMask), "bitfield.mask");
        }
        if (node->typeKey == "builtin:bool")
        {
            return LLVMBuildICmp(
                builder_, LLVMIntNE, extracted, LLVMConstNull(storageType), "bitfield.bool");
        }

        const frontend::builtins::IntegerTypeInfo* enumInfo = findEnumUnderlyingInfo(nameLookup_, node->typeKey);
        const unsigned logicalWidth = enumInfo != nullptr
            ? enumInfo->width : integerWidth(node->typeKey);
        if (logicalWidth == 0 || logicalWidth > 128 || bitWidth > logicalWidth)
        {
            return failValue(error, "item 329 bit-field logical width is invalid");
        }
        const bool signedField = enumInfo != nullptr ? enumInfo->isSigned : isSignedInteger(node->typeKey);
        if (signedField && bitWidth < storageBits)
        {
            const std::uint64_t extensionShift = storageBits - bitWidth;
            LLVMValueRef shift = LLVMConstInt(storageType, extensionShift, 0);
            extracted = LLVMBuildShl(builder_, extracted, shift, "bitfield.sign.left");
            extracted = LLVMBuildAShr(builder_, extracted, shift, "bitfield.sign.extend");
        }
        if (logicalWidth > storageBits)
        {
            LLVMTypeRef logicalType = LLVMIntTypeInContext(context_, logicalWidth);
            extracted = signedField ? LLVMBuildSExt(builder_, extracted, logicalType, "bitfield.logical.sext")
                                    : LLVMBuildZExt(builder_, extracted, logicalType, "bitfield.logical.zext");
        }
        else if (logicalWidth < storageBits)
            extracted = LLVMBuildTrunc(builder_, extracted, LLVMIntTypeInContext(context_, logicalWidth), "bitfield.logical.trunc");
        return extracted;
    }

LLVMValueRef OopLlvmImplementation::insertBitField(
        const frontend::ProjectOopMirNode* node,
        LLVMValueRef previousStorage,
        LLVMValueRef value,
        std::string& error)
{
        LLVMTypeRef storageType = bitFieldStorageType(node, error);
        if (storageType == nullptr || previousStorage == nullptr || value == nullptr) return nullptr;

        const std::uint64_t storageBits = node->bitStorageSize * 8U;
        const std::uint64_t bitOffset = *node->bitOffset;
        const std::uint64_t bitWidth = *node->bitWidth;
        const unsigned __int128 lowMask = bitFieldLowMask(bitWidth);
        const unsigned __int128 fieldMask = lowMask << bitOffset;
        // EN: The preserve mask must stay inside the allocation unit. LLVMConstInt does not truncate a value
        //     wider than its type, and the stray high bits make a non-canonical constant that the backend
        //     cannot lower (a `MOV8mi` with an `i8` constant operand at -O1, T08-010-04d).
        // ES: La mascara de preservacion debe quedar dentro de la unidad de asignacion. LLVMConstInt no trunca un
        //     valor mas ancho que su tipo, y los bits altos sobrantes forman una constante no canonica que el
        //     backend no sabe bajar (un `MOV8mi` con operando constante `i8` en -O1, T08-010-04d).
        const unsigned __int128 storageMask = bitFieldLowMask(storageBits);

        LLVMValueRef widened = value;
        if (node->typeKey == "builtin:bool")
        {
            widened = LLVMBuildZExt(builder_, value, storageType, "bitfield.bool.widen");
        }
        else
        {
            const frontend::builtins::IntegerTypeInfo* enumInfo = findEnumUnderlyingInfo(nameLookup_, node->typeKey);
            const unsigned logicalWidth = enumInfo != nullptr
                ? enumInfo->width : integerWidth(node->typeKey);
            if (logicalWidth == 0 || logicalWidth > 128 || bitWidth > logicalWidth)
            {
                return failValue(error, "item 329 bit-field store logical width is invalid");
            }
            if (logicalWidth > storageBits)
                widened = LLVMBuildTrunc(builder_, value, storageType, "bitfield.store.trunc");
            else if (logicalWidth < storageBits)
                widened = LLVMBuildZExt(builder_, value, storageType, "bitfield.store.zext");
        }
        LLVMValueRef bits = LLVMBuildAnd(
            builder_, widened, bitFieldUnitConstant(storageType, storageBits, lowMask), "bitfield.value.mask");
        if (bitOffset != 0)
        {
            bits = LLVMBuildShl(
                builder_, bits, LLVMConstInt(storageType, bitOffset, 0), "bitfield.value.shift");
        }
        LLVMValueRef preserved = LLVMBuildAnd(
            builder_, previousStorage, bitFieldUnitConstant(storageType, storageBits, ~fieldMask & storageMask),
            "bitfield.storage.preserve");
        return LLVMBuildOr(builder_, preserved, bits, "bitfield.storage.merge");
    }

LLVMValueRef OopLlvmImplementation::fieldAddressFromReceiver(
        const frontend::ProjectOopMirNode* node, LLVMValueRef receiver, std::string& error)
{
        const bool structReceiver = node->children.front() != nullptr &&
            isStructValue(node->children.front()->typeKey);
        if (!structReceiver)
        {
            receiver = checkedReceiver(receiver, error);
            if (receiver == nullptr) return nullptr;
        }
        LLVMValueRef offset = LLVMConstInt(LLVMInt64TypeInContext(context_), node->immediate, 0);
        LLVMValueRef indices[] = {offset};
        return LLVMBuildGEP2(
            builder_, LLVMInt8TypeInContext(context_), receiver, indices, 1, "field.addr");
    }

unsigned OopLlvmImplementation::placeAlignment(const frontend::ProjectOopMirNode* place) const noexcept
{
        unsigned result = 0;
        const frontend::ProjectOopMirNode* current = place;
        while (current != nullptr && current->alignment > 0 &&
            (current->kind == frontend::ProjectOopMirNodeKind::FieldAddress ||
             current->kind == frontend::ProjectOopMirNodeKind::FieldLoad))
        {
            const auto field = static_cast<unsigned>(current->alignment);
            if (result == 0 || field < result) result = field;
            if (current->children.empty() || current->children.front() == nullptr) break;
            const frontend::ProjectOopMirNode* receiver = current->children.front().get();
            // A class receiver is an object pointer from the allocator; only a struct value can
            // place the field below its own alignment. / Un receptor de clase es un puntero del
            // asignador; solo un struct puede dejar el campo bajo su propia alineación.
            if (!isStructValue(receiver->typeKey)) break;
            const unsigned enclosing = structAlignmentFor(receiver->typeKey);
            if (enclosing > 0 && enclosing < result) result = enclosing;
            current = receiver;
        }
        return result;
    }

void OopLlvmImplementation::clampAccessAlignmentTo(LLVMValueRef access, unsigned alignment) noexcept
{
        if (access != nullptr && alignment != 0 && alignment < LLVMGetAlignment(access))
            LLVMSetAlignment(access, alignment);
    }

void OopLlvmImplementation::clampAccessAlignment(
        LLVMValueRef access, const frontend::ProjectOopMirNode* place) const noexcept
{
        clampAccessAlignmentTo(access, placeAlignment(place));
    }

LLVMValueRef OopLlvmImplementation::checkedReceiver(LLVMValueRef receiver, std::string& error)
{
        if (receiver == nullptr || trapFunction_ == nullptr || trapFunctionType_ == nullptr ||
            currentFunction_ == nullptr)
        {
            return failValue(error, "Macro A cannot emit null-reference receiver guard");
        }

        LLVMValueRef nullValue = LLVMConstNull(LLVMPointerTypeInContext(context_, 0));
        LLVMValueRef valid = LLVMBuildICmp(builder_, LLVMIntNE, receiver, nullValue, "receiver.nonnull");
        LLVMBasicBlockRef okBlock = appendBlock("receiver.ok");
        LLVMBasicBlockRef trapBlock = appendBlock("receiver.null");
        LLVMBuildCondBr(builder_, valid, okBlock, trapBlock);

        enterBlock(trapBlock);
        LLVMValueRef reason = LLVMConstInt(
            LLVMInt32TypeInContext(context_),
            static_cast<std::uint64_t>(LlvmTrapReason::NullReference),
            0);
        LLVMValueRef trapArguments[] = {reason};
        buildNoUnwindCall(trapFunctionType_, trapFunction_, trapArguments, 1, "");
        LLVMBuildUnreachable(builder_);

        enterBlock(okBlock);
        return receiver;
    }

LLVMValueRef OopLlvmImplementation::convert(
        LLVMValueRef value,
        std::string_view source,
        std::string_view target,
        std::string& error)
{
        if (source == target || source == "builtin:null") return value;
        LLVMTypeRef destination = llvmType(target, error);
        if (destination == nullptr) return nullptr;
        if (source.starts_with("mask<") && target.starts_with("simd<"))
        {
            const auto sourceSimd = language::parsePortableSimdType(source);
            const auto targetSimd = language::parsePortableSimdType(target);
            if (sourceSimd.has_value() && targetSimd.has_value() &&
                (sourceSimd->laneTypeKey == targetSimd->laneTypeKey ||
                 (sourceSimd->laneTypeKey == "builtin:float" && targetSimd->laneTypeKey == "builtin:uint") ||
                 (sourceSimd->laneTypeKey == "builtin:double" && targetSimd->laneTypeKey == "builtin:ulong")) &&
                sourceSimd->laneCount == targetSimd->laneCount)
            {
                const bool floating = targetSimd->laneKind == language::SimdLaneKind::FloatingPoint;
                LLVMTypeRef integerDestination = floating
                    ? LLVMVectorType(LLVMIntTypeInContext(context_, static_cast<unsigned>(targetSimd->laneBits)),
                                     static_cast<unsigned>(targetSimd->laneCount))
                    : destination;
                LLVMValueRef bits = LLVMBuildSExt(builder_, value, integerDestination, "mask.to.integer.lanes");
                return floating ? LLVMBuildBitCast(builder_, bits, destination, "mask.to.float.lanes") : bits;
            }
        }
        if (const std::optional<language::AnonymousLambdaType> lambdaType =
                language::parseAnonymousLambdaTypeIdentity(source))
        {
            const std::optional<language::FunctionType> targetFunction =
                language::parseFunctionTypeIdentity(target);
            if (!targetFunction.has_value() ||
                targetFunction->carrier != language::FunctionCarrier::Pointer ||
                !language::functionTypesAssignable(
                    language::lambdaSignatureForTarget(lambdaType->signature, *targetFunction), *targetFunction))
                return failValue(error, "invalid T08-F02 anonymous lambda function-pointer conversion");
            struct CppUnwindScope
            {
                bool& flag;
                bool saved;
                ~CppUnwindScope() { flag = saved; }
            } cppUnwindScope{callbackGuardCppUnwind_, callbackGuardCppUnwind_};
            callbackGuardCppUnwind_ =
                cppUnwindLambdas_.contains(language::anonymousLambdaGeneratedName(*lambdaType));
            return callbackGuardThunk(
                language::anonymousLambdaGeneratedName(*lambdaType), error,
                targetFunction->callingConvention == language::CallingConvention::VectorCall, true,
                targetFunction->callingConvention == language::CallingConvention::SysV, target);
        }
        const std::optional<std::vector<std::string>> sourceTuple =
            frontend::ProjectTypeConversion::tupleElementTypeKeys(source);
        const std::optional<std::vector<std::string>> targetTuple =
            frontend::ProjectTypeConversion::tupleElementTypeKeys(target);
        if (sourceTuple.has_value() || targetTuple.has_value())
            return convertStructuralTuple(value, source, target, destination, error);
        // NS304-T11-F01: Span<T> -> ReadOnlySpan<T> is a structural two-field view. The pointer
        // field converts by opaque-pointer identity (const is erased in LLVM), the length field is
        // identity; both are copied into the target struct exactly like the tuple conversion above.
        bool spanViewHandled = false;
        LLVMValueRef spanView = tryConvertSpanView(
            value, source, target, destination, spanViewHandled, error);
        if (spanViewHandled) return spanView;
        // EN: C3-01. An explicit conversion between Half (IEEE binary16, C `_Float16`) and a number converts the value,
        //     as C converts `_Float16` and C# converts Half: the carrier's bits are a binary16 value. A number other than
        //     float or double becomes binary16 directly (one rounding); Half reaches other numbers through float, which
        //     holds every binary16 value exactly.
        // ES: C3-01. Una conversion explicita entre Half (IEEE binary16, `_Float16` de C) y un numero convierte el valor,
        //     como C convierte `_Float16` y C# convierte Half: los bits del portador son un valor binary16. Un numero
        //     distinto de float o double pasa a binary16 directo (un redondeo); Half llega a otros numeros por float, que
        //     contiene exactamente todo valor binary16.
        if (source == interop::kCppHalfTypeKey || target == interop::kCppHalfTypeKey)
            return convertHalf(value, source, target, destination, error);
        return convertScalar(value, source, target, destination, error);
}

LLVMValueRef OopLlvmImplementation::halfFromCarrier(LLVMValueRef carrier)
{
        LLVMValueRef slot = entryBlockAlloca(LLVMTypeOf(carrier), 2U, "half.abi.carrier");
        LLVMSetAlignment(LLVMBuildStore(builder_, carrier, slot), 2U);
        LLVMValueRef half = LLVMBuildLoad2(builder_, LLVMHalfTypeInContext(context_), slot, "half.abi.value");
        LLVMSetAlignment(half, 2U);
        return half;
}

LLVMValueRef OopLlvmImplementation::carrierFromHalf(LLVMValueRef half, std::string& error)
{
        LLVMTypeRef carrier = llvmType(interop::kCppHalfTypeKey, error);
        if (carrier == nullptr) return nullptr;
        LLVMValueRef slot = entryBlockAlloca(carrier, 2U, "half.abi.slot");
        LLVMSetAlignment(LLVMBuildStore(builder_, half, slot), 2U);
        LLVMValueRef value = LLVMBuildLoad2(builder_, carrier, slot, "half.abi.carrier.value");
        LLVMSetAlignment(value, 2U);
        return value;
}

LLVMValueRef OopLlvmImplementation::convertHalf(
        LLVMValueRef value,
        std::string_view source,
        std::string_view target,
        LLVMTypeRef destination,
        std::string& error)
{
        LLVMTypeRef binary16 = LLVMHalfTypeInContext(context_);
        if (source == interop::kCppHalfTypeKey)
        {
            LLVMValueRef slot = entryBlockAlloca(LLVMTypeOf(value), 2U, "half.cast.source.addr");
            LLVMSetAlignment(LLVMBuildStore(builder_, value, slot), 2U);
            LLVMValueRef half = LLVMBuildLoad2(builder_, binary16, slot, "half.cast.source");
            LLVMSetAlignment(half, 2U);
            if (target == "builtin:double") return LLVMBuildFPExt(builder_, half, destination, "half.to.double");
            LLVMTypeRef floatType = LLVMFloatTypeInContext(context_);
            LLVMValueRef widened = LLVMBuildFPExt(builder_, half, floatType, "half.to.float");
            if (target == "builtin:float") return widened;
            return convertScalar(widened, "builtin:float", target, destination, error);
        }
        LLVMValueRef half = nullptr;
        const auto* sourceEnum = findEnumUnderlyingInfo(nameLookup_, source);
        const unsigned sourceWidth = sourceEnum != nullptr ? sourceEnum->width : integerWidth(source);
        const bool sourceSigned = sourceEnum != nullptr ? sourceEnum->isSigned : isSignedInteger(source);
        if (source == "builtin:float" || source == "builtin:double")
            half = LLVMBuildFPTrunc(builder_, value, binary16, "half.from.floating");
        else if (source == "builtin:bool")
            half = LLVMBuildUIToFP(builder_, value, binary16, "half.from.bool");
        else if (sourceWidth != 0)
            half = sourceSigned ? LLVMBuildSIToFP(builder_, value, binary16, "half.from.signed")
                                : LLVMBuildUIToFP(builder_, value, binary16, "half.from.unsigned");
        else if (source == "builtin:decimal")
        {
            LLVMValueRef asDouble = convertScalar(
                value, source, "builtin:double", LLVMDoubleTypeInContext(context_), error);
            if (asDouble == nullptr) return nullptr;
            half = LLVMBuildFPTrunc(builder_, asDouble, binary16, "half.from.decimal");
        }
        else
            return failValue(error, "unsupported conversion from '" + std::string(source) + "' to Half");
        LLVMValueRef slot = entryBlockAlloca(destination, 2U, "half.cast.result.addr");
        LLVMSetAlignment(LLVMBuildStore(builder_, half, slot), 2U);
        LLVMValueRef result = LLVMBuildLoad2(builder_, destination, slot, "half.cast.result");
        LLVMSetAlignment(result, 2U);
        return result;
}

LLVMValueRef OopLlvmImplementation::convertStructuralTuple(
        LLVMValueRef value,
        std::string_view source,
        std::string_view target,
        LLVMTypeRef destination,
        std::string& error)
{
        const std::optional<std::vector<std::string>> sourceTuple =
            frontend::ProjectTypeConversion::tupleElementTypeKeys(source);
        const std::optional<std::vector<std::string>> targetTuple =
            frontend::ProjectTypeConversion::tupleElementTypeKeys(target);
        const frontend::ProjectOopMirStructLayout* sourceLayout = findStructLayout(mirModel_, source);
        const frontend::ProjectOopMirStructLayout* targetLayout = findStructLayout(mirModel_, target);
        if (!sourceTuple.has_value() || !targetTuple.has_value() ||
            sourceTuple->size() != targetTuple->size() || sourceLayout == nullptr ||
            targetLayout == nullptr || sourceLayout->fields.size() != sourceTuple->size() ||
            targetLayout->fields.size() != targetTuple->size())
            return failValue(error, "malformed structural tuple conversion");
        std::string ignored;
        LLVMTypeRef sourceCarrier = llvmType(source, ignored);
        if (sourceCarrier == nullptr) return failValue(error, "tuple source has no LLVM carrier");
        LLVMValueRef sourceSlot = entryBlockAlloca(
            sourceCarrier, static_cast<unsigned>(sourceLayout->alignment), "tuple.convert.source");
        LLVMValueRef sourceStore = LLVMBuildStore(builder_, value, sourceSlot);
        if (sourceLayout->alignment > 1U)
            LLVMSetAlignment(sourceStore, static_cast<unsigned>(sourceLayout->alignment));
        LLVMValueRef targetSlot = entryBlockAlloca(
            destination, static_cast<unsigned>(targetLayout->alignment), "tuple.convert.target");
        LLVMValueRef targetZero = LLVMBuildStore(builder_, LLVMConstNull(destination), targetSlot);
        if (targetLayout->alignment > 1U)
            LLVMSetAlignment(targetZero, static_cast<unsigned>(targetLayout->alignment));
        for (std::size_t index = 0; index < sourceTuple->size(); ++index)
        {
            LLVMTypeRef sourceType = llvmType((*sourceTuple)[index], error);
            if (sourceType == nullptr) return nullptr;
            LLVMValueRef sourceAddress = byteOffset(
                sourceSlot, sourceLayout->fields[index].offset, "tuple.convert.source.element");
            LLVMValueRef element = LLVMBuildLoad2(
                builder_, sourceType, sourceAddress, "tuple.convert.element");
            if (sourceLayout->fields[index].alignment > 1U)
                LLVMSetAlignment(element, static_cast<unsigned>(sourceLayout->fields[index].alignment));
            element = convert(element, (*sourceTuple)[index], (*targetTuple)[index], error);
            if (element == nullptr) return nullptr;
            LLVMValueRef targetAddress = byteOffset(
                targetSlot, targetLayout->fields[index].offset, "tuple.convert.target.element");
            LLVMValueRef store = LLVMBuildStore(builder_, element, targetAddress);
            if (targetLayout->fields[index].alignment > 1U)
                LLVMSetAlignment(store, static_cast<unsigned>(targetLayout->fields[index].alignment));
        }
        LLVMValueRef converted = LLVMBuildLoad2(
            builder_, destination, targetSlot, "tuple.convert.value");
        if (targetLayout->alignment > 1U)
            LLVMSetAlignment(converted, static_cast<unsigned>(targetLayout->alignment));
        return converted;
}

std::string_view OopLlvmImplementation::terminalTypeKey(std::string_view key) const
{
        const std::size_t separator = key.find_last_of(".:+");
        return separator == std::string_view::npos ? key : key.substr(separator + 1U);
}

LLVMValueRef OopLlvmImplementation::tryConvertSpanView(
        LLVMValueRef value,
        std::string_view source,
        std::string_view target,
        LLVMTypeRef destination,
        bool& handled,
        std::string& error)
{
        handled = false;
        constexpr std::string_view spanPrefix = "Span__g1__";
        constexpr std::string_view readOnlySpanPrefix = "ReadOnlySpan__g1__";
        if (!terminalTypeKey(source).starts_with(spanPrefix) ||
            !terminalTypeKey(target).starts_with(readOnlySpanPrefix)) return nullptr;
        const frontend::ProjectOopMirStructLayout* sourceLayout = findStructLayout(mirModel_, source);
        const frontend::ProjectOopMirStructLayout* targetLayout = findStructLayout(mirModel_, target);
        // EN: Freeze P4: Span and ReadOnlySpan have the same fields (four since P4); all are
        //     carried, so the converted view keeps its array and first index.
        // ES: Congelamiento P4: Span y ReadOnlySpan tienen los mismos campos (cuatro desde P4); se
        //     copian todos, asi la vista convertida conserva su arreglo y su primer indice.
        if (sourceLayout == nullptr || targetLayout == nullptr || sourceLayout->fields.size() < 2U ||
            sourceLayout->fields.size() != targetLayout->fields.size()) return nullptr;
        handled = true;
        std::string ignored;
        LLVMTypeRef sourceCarrier = llvmType(source, ignored);
        if (sourceCarrier == nullptr) return failValue(error, "span view source has no LLVM carrier");
        LLVMValueRef sourceSlot = entryBlockAlloca(
            sourceCarrier, static_cast<unsigned>(sourceLayout->alignment), "span.view.source");
        LLVMValueRef sourceStore = LLVMBuildStore(builder_, value, sourceSlot);
        if (sourceLayout->alignment > 1U)
            LLVMSetAlignment(sourceStore, static_cast<unsigned>(sourceLayout->alignment));
        LLVMValueRef targetSlot = entryBlockAlloca(
            destination, static_cast<unsigned>(targetLayout->alignment), "span.view.target");
        LLVMValueRef targetZero = LLVMBuildStore(builder_, LLVMConstNull(destination), targetSlot);
        if (targetLayout->alignment > 1U)
            LLVMSetAlignment(targetZero, static_cast<unsigned>(targetLayout->alignment));
        for (std::size_t index = 0; index < sourceLayout->fields.size(); ++index)
        {
            LLVMTypeRef sourceType = llvmType(sourceLayout->fields[index].typeKey, error);
            if (sourceType == nullptr) return nullptr;
            LLVMValueRef sourceAddress = byteOffset(
                sourceSlot, sourceLayout->fields[index].offset, "span.view.source.element");
            LLVMValueRef element = LLVMBuildLoad2(
                builder_, sourceType, sourceAddress, "span.view.element");
            if (sourceLayout->fields[index].alignment > 1U)
                LLVMSetAlignment(element, static_cast<unsigned>(sourceLayout->fields[index].alignment));
            element = convert(element, sourceLayout->fields[index].typeKey,
                targetLayout->fields[index].typeKey, error);
            if (element == nullptr) return nullptr;
            LLVMValueRef targetAddress = byteOffset(
                targetSlot, targetLayout->fields[index].offset, "span.view.target.element");
            LLVMValueRef store = LLVMBuildStore(builder_, element, targetAddress);
            if (targetLayout->fields[index].alignment > 1U)
                LLVMSetAlignment(store, static_cast<unsigned>(targetLayout->fields[index].alignment));
        }
        LLVMValueRef converted = LLVMBuildLoad2(builder_, destination, targetSlot, "span.view.value");
        if (targetLayout->alignment > 1U)
            LLVMSetAlignment(converted, static_cast<unsigned>(targetLayout->alignment));
        return converted;
}

LLVMValueRef OopLlvmImplementation::convertDecimalToInteger(
        LLVMValueRef value, LLVMTypeRef destination, unsigned destinationWidth)
{
        // Divide the complete 96-bit coefficient by 10 once per scale digit.  Each
        // division processes three 32-bit limbs, using only 64-bit divisions.
        LLVMTypeRef wide = LLVMIntTypeInContext(context_, 128);
        std::uint64_t coefficientWords[2] = {0xFFFFFFFFFFFFFFFFull, 0xFFFFFFFFull};
        LLVMValueRef coefficientMask = LLVMConstIntOfArbitraryPrecision(wide, 2, coefficientWords);
        LLVMValueRef coefficient = LLVMBuildAnd(builder_, value, coefficientMask, "decimal.coeff");
        LLVMValueRef scaleShift = LLVMConstInt(wide, 96, 0);
        LLVMValueRef scaleRaw = LLVMBuildLShr(builder_, value, scaleShift, "decimal.scale.raw");
        // The scale occupies bits 96..101; the sign sits at bit 127. Mask the scale so a negative
        // decimal's sign bit never leaks into the pow10 loop as a bogus exponent.
        LLVMValueRef scale = LLVMBuildAnd(
            builder_, scaleRaw, LLVMConstInt(wide, 0x3F, 0), "decimal.scale");
        LLVMValueRef signBit = LLVMBuildLShr(
            builder_, value, LLVMConstInt(wide, 127, 0), "decimal.sign.bit");
        LLVMValueRef isNegative = LLVMBuildTrunc(
            builder_, signBit, LLVMInt1TypeInContext(context_), "decimal.negative");
        LLVMTypeRef lane = LLVMInt64TypeInContext(context_);
        LLVMValueRef scaleLane = LLVMBuildTrunc(builder_, scale, lane, "decimal.scale64");
        LLVMBasicBlockRef preheader = LLVMGetInsertBlock(builder_);
        LLVMBasicBlockRef header = LLVMAppendBasicBlockInContext(
            context_, currentFunction_, "decimal.pow10.header");
        LLVMBasicBlockRef body = LLVMAppendBasicBlockInContext(
            context_, currentFunction_, "decimal.pow10.body");
        LLVMBasicBlockRef exit = LLVMAppendBasicBlockInContext(
            context_, currentFunction_, "decimal.pow10.exit");
        LLVMValueRef one = LLVMConstInt(lane, 1, 0);
        LLVMValueRef ten = LLVMConstInt(lane, 10, 0);
        LLVMBuildBr(builder_, header);
        enterBlock(header);
        LLVMValueRef current = LLVMBuildPhi(builder_, wide, "decimal.coeff.current");
        LLVMValueRef remaining = LLVMBuildPhi(builder_, lane, "decimal.pow10.scale");
        LLVMValueRef done = LLVMBuildICmp(
            builder_, LLVMIntEQ, remaining, LLVMConstInt(lane, 0, 0), "decimal.pow10.done");
        LLVMBuildCondBr(builder_, done, exit, body);
        enterBlock(body);
        LLVMValueRef mask32 = LLVMConstInt(lane, 0xFFFFFFFFull, 0);
        LLVMValueRef remainder = LLVMConstInt(lane, 0, 0);
        LLVMValueRef next = LLVMConstNull(wide);
        for (int shift = 64; shift >= 0; shift -= 32)
        {
            LLVMValueRef part = LLVMBuildTrunc(builder_, LLVMBuildLShr(
                builder_, current, LLVMConstInt(wide, static_cast<unsigned>(shift), 0), "decimal.part.shift"),
                lane, "decimal.part.low64");
            part = LLVMBuildAnd(builder_, part, mask32, "decimal.part");
            LLVMValueRef dividend = LLVMBuildOr(builder_, LLVMBuildShl(
                builder_, remainder, LLVMConstInt(lane, 32, 0), "decimal.rem.shift"), part, "decimal.dividend");
            LLVMValueRef quotient = LLVMBuildUDiv(builder_, dividend, ten, "decimal.limb.quotient");
            remainder = LLVMBuildURem(builder_, dividend, ten, "decimal.limb.remainder");
            LLVMValueRef extended = LLVMBuildZExt(builder_, quotient, wide, "decimal.limb.wide");
            next = LLVMBuildOr(builder_, next, LLVMBuildShl(builder_, extended,
                LLVMConstInt(wide, static_cast<unsigned>(shift), 0), "decimal.limb.shift"), "decimal.next");
        }
        LLVMValueRef nextRemaining = LLVMBuildSub(builder_, remaining, one, "decimal.pow10.dec");
        LLVMBuildBr(builder_, header);
        LLVMAddIncoming(current, &coefficient, &preheader, 1);
        LLVMAddIncoming(current, &next, &body, 1);
        LLVMAddIncoming(remaining, &scaleLane, &preheader, 1);
        LLVMAddIncoming(remaining, &nextRemaining, &body, 1);
        enterBlock(exit);
        LLVMValueRef truncated = destinationWidth == 128
            ? current : LLVMBuildTrunc(builder_, current, destination, "decimal.trunc");
        LLVMValueRef negated = LLVMBuildSub(
            builder_, LLVMConstNull(destination), truncated, "decimal.neg");
        return LLVMBuildSelect(builder_, isNegative, negated, truncated, "decimal.toint");
}

LLVMValueRef OopLlvmImplementation::convertIntegerToDecimal(
        LLVMValueRef value, const bool sourceSigned)
{
        // NS304-T15-F06: integer -> decimal = |value| coefficient, scale 0, sign bit 127 for
        // negatives. Implicit and exact (no rounding, no overflow for the closed integral set).
        LLVMTypeRef wide = LLVMIntTypeInContext(context_, 128);
        LLVMValueRef extended = sourceSigned
            ? LLVMBuildSExt(builder_, value, wide, "decimal.from.sext")
            : LLVMBuildZExt(builder_, value, wide, "decimal.from.zext");
        LLVMValueRef isNegative = LLVMBuildICmp(
            builder_, LLVMIntSLT, extended, LLVMConstNull(wide), "decimal.from.neg");
        LLVMValueRef negated = LLVMBuildNeg(builder_, extended, "decimal.from.negated");
        LLVMValueRef coefficient = LLVMBuildSelect(
            builder_, isNegative, negated, extended, "decimal.from.coeff");
        LLVMValueRef sign = LLVMBuildShl(
            builder_, LLVMBuildZExt(builder_, isNegative, wide, "decimal.from.signext"),
            LLVMConstInt(wide, 127, 0), "decimal.from.sign");
        return LLVMBuildOr(builder_, coefficient, sign, "decimal.from.value");
}

LLVMValueRef OopLlvmImplementation::convertDecimalToFloating(
        LLVMValueRef value, LLVMTypeRef destination)
{
        // NS304-T15-F06: decimal -> float/double = |coefficient| / 10^scale, sign applied. Precision
        // loss is accepted (the destination FP format decides it).
        LLVMTypeRef wide = LLVMIntTypeInContext(context_, 128);
        LLVMValueRef scaleRaw = LLVMBuildLShr(
            builder_, value, LLVMConstInt(wide, 96, 0), "decimal.scale.raw");
        LLVMValueRef scale = LLVMBuildAnd(
            builder_, scaleRaw, LLVMConstInt(wide, 0x3F, 0), "decimal.scale");
        LLVMValueRef signBit = LLVMBuildLShr(
            builder_, value, LLVMConstInt(wide, 127, 0), "decimal.sign.bit");
        LLVMValueRef isNegative = LLVMBuildTrunc(
            builder_, signBit, LLVMInt1TypeInContext(context_), "decimal.negative");
        LLVMTypeRef lane = LLVMInt64TypeInContext(context_);
        LLVMValueRef coeff64 = LLVMBuildTrunc(builder_, value, lane, "decimal.coeff64");
        LLVMValueRef high = LLVMBuildTrunc(builder_, LLVMBuildLShr(
            builder_, value, LLVMConstInt(wide, 64, 0), "decimal.coeff.high.shift"),
            LLVMInt32TypeInContext(context_), "decimal.coeff.high");
        LLVMValueRef scale64 = LLVMBuildTrunc(builder_, scale, lane, "decimal.scale64");
        LLVMValueRef lowFp = LLVMBuildUIToFP(builder_, coeff64, destination, "decimal.coeff.low.fp");
        LLVMValueRef highFp = LLVMBuildUIToFP(builder_, high, destination, "decimal.coeff.high.fp");
        LLVMValueRef coeffFp = LLVMBuildFAdd(builder_, lowFp, LLVMBuildFMul(
            builder_, highFp, LLVMConstReal(destination, 18446744073709551616.0),
            "decimal.coeff.high.scaled"), "decimal.coeff.fp");
        LLVMBasicBlockRef preheader = LLVMGetInsertBlock(builder_);
        LLVMBasicBlockRef header = appendBlock("decimal.tofp.pow10.header");
        LLVMBasicBlockRef body = appendBlock("decimal.tofp.pow10.body");
        LLVMBasicBlockRef exit = appendBlock("decimal.tofp.pow10.exit");
        LLVMBuildBr(builder_, header);
        enterBlock(header);
        LLVMValueRef divisorFp = LLVMBuildPhi(builder_, destination, "decimal.pow10.fp");
        LLVMValueRef remaining = LLVMBuildPhi(builder_, lane, "decimal.pow10.remaining");
        LLVMValueRef done = LLVMBuildICmp(builder_, LLVMIntEQ, remaining,
            LLVMConstInt(lane, 0, 0), "decimal.pow10.done");
        LLVMBuildCondBr(builder_, done, exit, body);
        enterBlock(body);
        LLVMValueRef nextDivisor = LLVMBuildFMul(
            builder_, divisorFp, LLVMConstReal(destination, 10.0), "decimal.pow10.next");
        LLVMValueRef nextRemaining = LLVMBuildSub(
            builder_, remaining, LLVMConstInt(lane, 1, 0), "decimal.pow10.dec");
        LLVMBuildBr(builder_, header);
        LLVMValueRef one = LLVMConstReal(destination, 1.0);
        LLVMAddIncoming(divisorFp, &one, &preheader, 1);
        LLVMAddIncoming(divisorFp, &nextDivisor, &body, 1);
        LLVMAddIncoming(remaining, &scale64, &preheader, 1);
        LLVMAddIncoming(remaining, &nextRemaining, &body, 1);
        enterBlock(exit);
        LLVMValueRef result = LLVMBuildFDiv(builder_, coeffFp, divisorFp, "decimal.tofp");
        LLVMValueRef negated = LLVMBuildFNeg(builder_, result, "decimal.tofp.neg");
        return LLVMBuildSelect(builder_, isNegative, negated, result, "decimal.tofp.signed");
}

LLVMValueRef OopLlvmImplementation::convertFloatingToDecimal(
        LLVMValueRef value, std::string_view source, std::string& error)
{
        // Round to six fractional digits when the coefficient fits. Above that range,
        // binary float inputs have no fractional bits, so use scale zero; trap values
        // whose magnitude is outside the 96-bit decimal coefficient.
        LLVMTypeRef sourceFp = llvmType(source, error);
        if (sourceFp == nullptr) return nullptr;
        LLVMValueRef isNegative = LLVMBuildFCmp(
            builder_, LLVMRealOLT, value, LLVMConstReal(sourceFp, 0.0), "decimal.from.neg");
        LLVMValueRef negValue = LLVMBuildFNeg(builder_, value, "decimal.from.negval");
        LLVMValueRef abs = LLVMBuildSelect(builder_, isNegative, negValue, value, "decimal.from.abs");
        // NaN and infinities are rejected before any decimal bits are produced.
        LLVMValueRef isNan = LLVMBuildFCmp(builder_, LLVMRealUNO, value, value, "decimal.from.nan");
        LLVMValueRef inf = LLVMConstReal(sourceFp, std::numeric_limits<double>::infinity());
        LLVMValueRef isInf = LLVMBuildFCmp(builder_, LLVMRealOEQ, abs, inf, "decimal.from.inf");
        LLVMValueRef invalid = LLVMBuildOr(builder_, isNan, isInf, "decimal.from.invalid");
        LLVMBasicBlockRef okBlock = appendBlock("decimal.from.ok");
        LLVMBasicBlockRef trapBlock = appendBlock("decimal.from.trap");
        LLVMBuildCondBr(builder_, invalid, trapBlock, okBlock);
        enterBlock(trapBlock);
        if (trapFunction_ == nullptr || trapFunctionType_ == nullptr)
            return failValue(error, "decimal float conversion rejects non-finite input but no trap is configured");
        LLVMValueRef reason = LLVMConstInt(
            LLVMInt32TypeInContext(context_),
            static_cast<std::uint64_t>(LlvmTrapReason::DecimalOverflow), 0);
        LLVMValueRef trapArgs[] = { reason };
        buildNoUnwindCall(trapFunctionType_, trapFunction_, trapArgs, 1, "");
        LLVMBuildUnreachable(builder_);
        enterBlock(okBlock);
        LLVMTypeRef calculationType = LLVMDoubleTypeInContext(context_);
        LLVMValueRef magnitude = sourceFp == calculationType
            ? abs : LLVMBuildFPExt(builder_, abs, calculationType, "decimal.from.extended");
        LLVMValueRef scaled = LLVMBuildFMul(
            builder_, magnitude, LLVMConstReal(calculationType, 1e6), "decimal.from.scaled");
        LLVMValueRef limit = LLVMConstReal(calculationType, std::ldexp(1.0, 96));
        LLVMValueRef useScale = LLVMBuildFCmp(builder_, LLVMRealOLT, scaled, limit, "decimal.from.use.scale");
        LLVMValueRef coefficient = LLVMBuildSelect(builder_, useScale, scaled, magnitude, "decimal.from.coefficient");
        LLVMValueRef fits = LLVMBuildFCmp(builder_, LLVMRealOLT, coefficient, limit, "decimal.from.fits");
        if (!emitGuard(fits, LlvmTrapReason::DecimalOverflow, "decimal.from.overflow", error))
            return nullptr;
        LLVMTypeRef wide = LLVMIntTypeInContext(context_, 128);
        LLVMTypeRef lane = LLVMInt64TypeInContext(context_);
        LLVMValueRef chunkBase = LLVMConstReal(calculationType, std::ldexp(1.0, 48));
        LLVMValueRef highPart = LLVMBuildFDiv(builder_, coefficient, chunkBase, "decimal.from.high.fp");
        LLVMValueRef high = LLVMBuildFPToUI(builder_, highPart, lane, "decimal.from.high");
        LLVMValueRef highFp = LLVMBuildUIToFP(builder_, high, calculationType, "decimal.from.high.exact");
        LLVMValueRef remainder = LLVMBuildFSub(builder_, coefficient,
            LLVMBuildFMul(builder_, highFp, chunkBase, "decimal.from.high.scaled"), "decimal.from.low.fp");
        LLVMValueRef low = LLVMBuildFPToUI(builder_, remainder, lane, "decimal.from.low");
        LLVMValueRef fractional = LLVMBuildFSub(builder_, remainder,
            LLVMBuildUIToFP(builder_, low, calculationType, "decimal.from.low.exact"), "decimal.from.fraction");
        LLVMValueRef roundUp = LLVMBuildFCmp(builder_, LLVMRealOGE, fractional,
            LLVMConstReal(calculationType, 0.5), "decimal.from.round.up");
        LLVMValueRef roundedLow = LLVMBuildAdd(builder_, low,
            LLVMBuildZExt(builder_, roundUp, lane, "decimal.from.round.increment"), "decimal.from.low.rounded");
        LLVMValueRef coeffWide = LLVMBuildAdd(builder_,
            LLVMBuildShl(builder_, LLVMBuildZExt(builder_, high, wide, "decimal.from.high.wide"),
                         LLVMConstInt(wide, 48, 0), "decimal.from.high.shift"),
            LLVMBuildZExt(builder_, roundedLow, wide, "decimal.from.low.wide"), "decimal.from.coeff");
        LLVMValueRef scaleValue = LLVMBuildSelect(
            builder_, useScale, LLVMConstInt(wide, 6, 0), LLVMConstNull(wide), "decimal.from.scale.value");
        LLVMValueRef scaleShifted = LLVMBuildShl(
            builder_, scaleValue, LLVMConstInt(wide, 96, 0), "decimal.from.scale");
        LLVMValueRef combined = LLVMBuildOr(builder_, coeffWide, scaleShifted, "decimal.from.value");
        LLVMValueRef sign = LLVMBuildShl(
            builder_, LLVMBuildZExt(builder_, isNegative, wide, "decimal.from.signext"),
            LLVMConstInt(wide, 127, 0), "decimal.from.sign");
        return LLVMBuildOr(builder_, combined, sign, "decimal.from.signed");
}

LLVMValueRef OopLlvmImplementation::convertScalar(
        LLVMValueRef value,
        std::string_view source,
        std::string_view target,
        LLVMTypeRef destination,
        std::string& error)
{
        // UN ENUM SE CONVIERTE COMO SU TIPO SUBYACENTE. `integerWidth()` e `isSignedInteger()` solo
        // saben de claves "builtin:", asi que la clave de un enum tiene que traer su ancho y su
        // signo de la declaracion. Antes esto decia "32 bits y con signo" sin preguntar, y con un
        // `enum : byte` emitia `icmp ne i8 %v, i32 200` -- el verificador de LLVM lo rechazaba,
        // que es la forma AFORTUNADA del defecto; en `enum : sbyte` habria sido peor, porque
        // extender sin signo un -1 da 255 y eso compila y responde mal.
        const frontend::builtins::IntegerTypeInfo* sourceEnum = findEnumUnderlyingInfo(nameLookup_, source);
        const frontend::builtins::IntegerTypeInfo* targetEnum = findEnumUnderlyingInfo(nameLookup_, target);
        const unsigned sourceWidth = sourceEnum != nullptr ? sourceEnum->width : integerWidth(source);
        const unsigned targetWidth = targetEnum != nullptr ? targetEnum->width : integerWidth(target);
        const bool sourceSigned =
            sourceEnum != nullptr ? sourceEnum->isSigned : isSignedInteger(source);
        const bool targetSigned =
            targetEnum != nullptr ? targetEnum->isSigned : isSignedInteger(target);
        // EN: Item 3.4 (D3). A number becomes `bool` as C converts it to `_Bool`: any nonzero value is true. A
        //     truncation to the low bit made `(bool)2` false.
        // ES: Item 3.4 (D3). Un numero pasa a `bool` como C lo convierte a `_Bool`: todo valor distinto de cero es
        //     verdadero. Truncar al bit bajo hacia que `(bool)2` fuera falso.
        if (target == "builtin:bool" && source != "builtin:bool" &&
            (sourceWidth != 0 || source == "builtin:float" || source == "builtin:double"))
        {
            LLVMValueRef truth = sourceWidth != 0
                ? LLVMBuildICmp(builder_, LLVMIntNE, value, LLVMConstNull(LLVMTypeOf(value)), "to.bool")
                : LLVMBuildFCmp(builder_, LLVMRealUNE, value, LLVMConstNull(LLVMTypeOf(value)), "to.bool");
            return destination == LLVMInt1TypeInContext(context_)
                ? truth : LLVMBuildZExt(builder_, truth, destination, "to.bool.storage");
        }
        if (sourceWidth != 0 && targetWidth != 0)
        {
            // EN: A checked conversion between built-in integers traps when the value does not fit,
            //     for every source width; only i128/u128 sources were checked before. A widening
            //     signed-to-unsigned conversion only needs the sign check.
            // ES: Una conversion checked entre enteros incorporados atrapa si el valor no cabe, con
            //     todo ancho de origen; antes solo se comprobaban origenes i128/u128. Una conversion
            //     que ensancha de con signo a sin signo solo necesita la comprobacion de signo.
            const bool checkedIntegers = currentOverflowPolicy_ == "checked" && sourceEnum == nullptr &&
                targetEnum == nullptr && frontend::builtins::findIntegerType(source) != nullptr &&
                frontend::builtins::findIntegerType(target) != nullptr;
            if (checkedIntegers && targetWidth > sourceWidth && sourceSigned && !targetSigned)
            {
                LLVMValueRef nonnegative = LLVMBuildICmp(
                    builder_, LLVMIntSGE, value, LLVMConstNull(LLVMTypeOf(value)), "checked.widen.nonnegative");
                if (!emitGuard(nonnegative, LlvmTrapReason::IntegerOverflow, "checked.widen.overflow", error))
                    return nullptr;
                return LLVMBuildZExt(builder_, value, destination, "checked.widen");
            }
            if (checkedIntegers && targetWidth <= sourceWidth)
            {
                LLVMValueRef narrowed = sourceWidth == targetWidth
                    ? value : LLVMBuildTrunc(builder_, value, destination, "checked.cast.trunc");
                LLVMValueRef fits = LLVMConstInt(LLVMInt1TypeInContext(context_), 1, 0);
                if (sourceWidth != targetWidth)
                {
                    LLVMValueRef restored = targetSigned
                        ? LLVMBuildSExt(builder_, narrowed, LLVMTypeOf(value), "checked.cast.restore")
                        : LLVMBuildZExt(builder_, narrowed, LLVMTypeOf(value), "checked.cast.restore");
                    fits = LLVMBuildICmp(builder_, LLVMIntEQ, value, restored, "checked.cast.fits");
                }
                if (sourceSigned != targetSigned)
                {
                    LLVMValueRef nonnegative = LLVMBuildICmp(
                        builder_, LLVMIntSGE, value, LLVMConstNull(LLVMTypeOf(value)), "checked.cast.nonnegative");
                    fits = LLVMBuildAnd(builder_, fits, nonnegative, "checked.cast.sign.fits");
                }
                if (!emitGuard(fits, LlvmTrapReason::IntegerOverflow, "checked.cast.overflow", error))
                    return nullptr;
                return narrowed;
            }
            if (sourceWidth == targetWidth) return value;
            if (source == "builtin:int" && (target == "builtin:short" || target == "builtin:byte") &&
                currentOverflowPolicy_ == "saturating")
            {
                LLVMTypeRef type = LLVMTypeOf(value);
                const std::int64_t minimum = target == "builtin:short" ? -32768 : 0;
                const std::uint64_t maximum = target == "builtin:short" ? 32767U : 255U;
                LLVMValueRef lower = LLVMConstInt(type, static_cast<std::uint64_t>(minimum), 1);
                LLVMValueRef upper = LLVMConstInt(type, maximum, 0);
                LLVMValueRef below = LLVMBuildICmp(builder_, LLVMIntSLT, value, lower, "sat.below");
                LLVMValueRef above = LLVMBuildICmp(builder_, LLVMIntSGT, value, upper, "sat.above");
                LLVMValueRef clampedLow = LLVMBuildSelect(builder_, below, lower, value, "sat.low");
                LLVMValueRef clamped = LLVMBuildSelect(builder_, above, upper, clampedLow, "sat.high");
                return LLVMBuildTrunc(builder_, clamped, destination, "sat.trunc");
            }
            if (sourceWidth > targetWidth) return LLVMBuildTrunc(builder_, value, destination, "trunc");
            return sourceSigned
                ? LLVMBuildSExt(builder_, value, destination, "sext")
                : LLVMBuildZExt(builder_, value, destination, "zext");
        }
        if (sourceWidth != 0 && isFloating(target))
            return sourceSigned
                ? LLVMBuildSIToFP(builder_, value, destination, "sitofp")
                : LLVMBuildUIToFP(builder_, value, destination, "uitofp");
        if (isFloating(source) && targetWidth != 0)
        {
            const unsigned precision = source == "builtin:float" ? 24U : 53U;
            const bool minimumIsBoundary = targetSigned && targetWidth - 1U >= precision;
            const double magnitude = std::ldexp(1.0, static_cast<int>(targetSigned ? targetWidth - 1U : targetWidth));
            const double lowerValue = targetSigned
                ? (minimumIsBoundary ? -magnitude : -magnitude - 1.0)
                : -1.0;
            LLVMTypeRef inputType = LLVMTypeOf(value);
            LLVMValueRef lower = LLVMConstReal(inputType, lowerValue);
            LLVMValueRef upper = LLVMConstReal(inputType, magnitude);
            LLVMValueRef aboveLower = LLVMBuildFCmp(builder_, minimumIsBoundary ? LLVMRealOGE : LLVMRealOGT,
                value, lower, "fptoi.above_lower");
            LLVMValueRef belowUpper = LLVMBuildFCmp(builder_, LLVMRealOLT, value, upper, "fptoi.below_upper");
            LLVMValueRef valid = LLVMBuildAnd(builder_, aboveLower, belowUpper, "fptoi.valid");
            if (!emitGuard(valid, LlvmTrapReason::FloatingToIntegerOutOfRange, "fptoi.range", error))
                return nullptr;
            return targetSigned
                ? LLVMBuildFPToSI(builder_, value, destination, "fptosi")
                : LLVMBuildFPToUI(builder_, value, destination, "fptoui");
        }
        if (source == "builtin:float" && target == "builtin:double")
            return LLVMBuildFPExt(builder_, value, destination, "fpext");
        if (source == "builtin:double" && target == "builtin:float")
            return LLVMBuildFPTrunc(builder_, value, destination, "fptrunc");
        if ((isPointerLikeType(source) || isClassReferenceType(nameLookup_, source)) &&
            (isPointerLikeType(target) || isClassReferenceType(nameLookup_, target))) return value;

        // C1.1 "function-pointer round trip". Everything above is the numeric/reference world;
        // these three lines are the address world. An extern C delegate, a raw `T*`/`void*` and a
        // pointer-sized integral are the same 64 bits in three spellings, so the round trip is
        // exactly one LLVM instruction in each direction -- and NONE between two pointer-shaped
        // ends, since opaque pointers make that a no-op. The frontend has already refused every
        // combination that is not part of the trip (see ProjectMethodBodyModel's CastExpression
        // case), so reaching here means the conversion is one of the sanctioned three.
        const bool sourceIsAddress =
            isPointerLikeType(source) || isClassReferenceType(nameLookup_, source) || isExternCDelegateType(source);
        const bool targetIsAddress =
            isPointerLikeType(target) || isClassReferenceType(nameLookup_, target) || isExternCDelegateType(target);
        if (sourceIsAddress && targetIsAddress) return value;
        if (sourceIsAddress && targetWidth != 0)
            return LLVMBuildPtrToInt(builder_, value, destination, "ptrtoint");
        if (sourceWidth != 0 && targetIsAddress)
            return LLVMBuildIntToPtr(builder_, value, destination, "inttoptr");
        if (source == "builtin:decimal" && targetWidth != 0)
            return convertDecimalToInteger(value, destination, targetWidth);
        if (sourceWidth != 0 && target == "builtin:decimal")
            return convertIntegerToDecimal(value, sourceSigned);
        if (source == "builtin:decimal" && (target == "builtin:float" || target == "builtin:double"))
            return convertDecimalToFloating(value, destination);
        if ((source == "builtin:float" || source == "builtin:double") && target == "builtin:decimal")
            return convertFloatingToDecimal(value, source, error);
        return failValue(
            error, "unsupported Stage 34 LLVM conversion from '" + std::string(source) +
                "' to '" + std::string(target) + "'");
}

}
