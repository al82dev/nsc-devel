#include "../Internal/ClangAbiPlan.h"

#include <clang/AST/ASTContext.h>
#include <clang/AST/Attr.h>
#include <clang/AST/Decl.h>
#include <clang/AST/GlobalDecl.h>
#include <clang/AST/RecordLayout.h>
#include <clang/AST/DeclCXX.h>
#include <clang/Basic/TargetInfo.h>
#include <clang/CodeGen/CodeGenABITypes.h>
#include <clang/CodeGen/ModuleBuilder.h>
#include <llvm/IR/Attributes.h>
#include <llvm/IR/DataLayout.h>
#include <llvm/IR/DerivedTypes.h>
#include <llvm/IR/Function.h>
#include <llvm/IR/Module.h>
#include <cstdint>
#include <limits>
#include <algorithm>

namespace nativesharp::interop::abi_plan
{
namespace
{
bool supportedAttributes(llvm::AttributeSet attributes, bool isReturn)
{
    for (const auto attribute : attributes)
    {
        if (attribute.isStringAttribute())
        {
            return false;
        }
        switch (attribute.getKindAsEnum())
        {
        case llvm::Attribute::NoUndef:
        // NonNull is an optimization contract, not a calling-convention
        // attribute. Omitting it is conservative: never add a promise to
        // an NSC call that the source language has not proved.
        case llvm::Attribute::NonNull:
        case llvm::Attribute::SExt:
        case llvm::Attribute::ZExt:
            break;
        // Captures describes an optimization contract on a pointer, not
        // its physical passing. Omitting it preserves conservative behavior.
        case llvm::Attribute::Captures:
        case llvm::Attribute::NoAlias:
        case llvm::Attribute::InReg:
        case llvm::Attribute::StructRet:
        case llvm::Attribute::ByVal:
        case llvm::Attribute::Alignment:
        case llvm::Attribute::DeadOnUnwind:
        case llvm::Attribute::DeadOnReturn:
        case llvm::Attribute::Writable:
            if (isReturn)
            {
                return false;
            }
            break;
        default:
            return false;
        }
    }
    return true;
}

// EN: T19-036. Set by copyPlan for the declarations whose convention passes bare vectors in vector registers:
//     the widest bare vector represented (128 bits in XMM; 256 in YMM with AVX; 512 in ZMM with AVX-512), or 0.
// ES: T19-036. Lo fija copyPlan para las declaraciones cuya convencion pasa vectores sueltos en registros
//     vectoriales: el vector suelto mas ancho que se representa (128 bits en XMM; 256 en YMM con AVX; 512 en ZMM
//     con AVX-512), o 0.
thread_local unsigned bareVectorBitsAllowed = 0;
// 512-bit vectors under the Win64 C convention travel through memory, so their declaration needs no AVX-512.
// Los vectores de 512 bits con la convencion C de Win64 viajan por memoria: su declaracion no necesita AVX-512.
thread_local bool bareVector512InMemory = false;

struct BareVectorScope
{
    unsigned previous;

    explicit BareVectorScope(unsigned bits) : previous(bareVectorBitsAllowed)
    {
        bareVectorBitsAllowed = bits;
    }

    ~BareVectorScope()
    {
        bareVectorBitsAllowed = previous;
    }

    BareVectorScope(const BareVectorScope&) = delete;
    BareVectorScope& operator=(const BareVectorScope&) = delete;
};

std::optional<Type> copyType(const llvm::Type* input, unsigned depth)
{
    if (input == nullptr || depth > 32)
    {
        return std::nullopt;
    }
    Type result;
    if (input->isVoidTy())
    {
        result.kind = TypeKind::Void;
    }
    else if (input->isIntegerTy())
    {
        result.kind = TypeKind::Integer;
        result.widthOrCount = input->getIntegerBitWidth();
    }
    else if (input->isFloatTy())
    {
        result.kind = TypeKind::Float;
    }
    else if (input->isDoubleTy())
    {
        result.kind = TypeKind::Double;
    }
    else if (input->isPointerTy())
    {
        result.kind = TypeKind::Pointer;
        result.widthOrCount = input->getPointerAddressSpace();
    }
    else if (const auto* structure = llvm::dyn_cast<llvm::StructType>(input))
    {
        if (structure->isOpaque())
        {
            return std::nullopt;
        }
        result.kind = TypeKind::Structure;
        result.packed = structure->isPacked();
        for (const llvm::Type* member : structure->elements())
        {
            auto copied = copyType(member, depth + 1);
            if (!copied)
            {
                return std::nullopt;
            }
            result.elements.push_back(std::move(*copied));
        }
    }
    else if (const auto* vector = llvm::dyn_cast<llvm::FixedVectorType>(input))
    {
        const auto* lane = vector->getElementType();
        if (!vector->getNumElements() || vector->getNumElements() > (1U << 20) ||
            !(lane->isIntegerTy(8) || lane->isIntegerTy(16) || lane->isIntegerTy(32) || lane->isIntegerTy(64) ||
              lane->isFloatTy() || lane->isDoubleTy()))
        {
            return std::nullopt;
        }
        // Preserve the existing direct-vector gate; wider forms are represented
        // only when nested inside a physical aggregate such as an sret pointee.
        // EN: T19-036. With the Win64 C convention or `__vectorcall`, a bare vector value of 128 bits, and of 256
        //     or 512 bits when the target has AVX or AVX-512, is also represented, so its import can check the
        //     positions against this plan; other conventions stay outside.
        // ES: T19-036. Con la convencion C de Win64 o `__vectorcall`, un valor vector suelto de 128 bits, y de 256
        //     o 512 bits cuando el destino tiene AVX o AVX-512, tambien se representa, para que su importacion
        //     compare las posiciones con este plan; las demas convenciones quedan fuera.
        const std::uint64_t vectorBits = vector->getPrimitiveSizeInBits().getFixedValue();
        const bool bare =
            ((vectorBits == 128U || vectorBits == 256U || vectorBits == 512U) && vectorBits <= bareVectorBitsAllowed) ||
            (vectorBits == 512U && bareVector512InMemory);
        if (depth == 0 && !bare && (vector->getNumElements() != 2 || !lane->isFloatTy()))
        {
            return std::nullopt;
        }
        auto element = copyType(lane, depth + 1);
        if (!element)
        {
            return std::nullopt;
        }
        result.kind = TypeKind::Vector;
        result.widthOrCount = vector->getNumElements();
        result.elements.push_back(std::move(*element));
    }
    else if (const auto* array = llvm::dyn_cast<llvm::ArrayType>(input))
    {
        result.kind = TypeKind::Array;
        result.widthOrCount = array->getNumElements();
        auto element = copyType(array->getElementType(), depth + 1);
        if (!element)
        {
            return std::nullopt;
        }
        result.elements.push_back(std::move(*element));
    }
    else
    {
        return std::nullopt;
    }
    return result;
}

std::optional<LogicalValue> copyLogical(const clang::CodeGen::ABIArgInfo& input)
{
    LogicalValue result;
    if (input.isDirect() || input.isExtend())
    {
        result.passing = input.isDirect() ? Passing::Direct : Passing::Extend;
        result.offset = input.getDirectOffset();
        result.alignment = input.getDirectAlign();
        if (input.isDirect())
        {
            result.flatten = input.getCanBeFlattened();
        }
        if (input.isExtend())
        {
            result.signExtend = input.isSignExt();
            result.zeroExtend = input.isZeroExt();
        }
        if (input.getCoerceToType())
        {
            result.coercion = copyType(input.getCoerceToType(), 0);
            if (!result.coercion)
            {
                return std::nullopt;
            }
        }
    }
    else if (input.isIndirect())
    {
        result.passing = Passing::Indirect;
        result.alignment = static_cast<std::uint64_t>(input.getIndirectAlign().getQuantity());
        result.byValue = input.getIndirectByVal();
    }
    else if (input.isIgnore())
    {
        result.passing = Passing::Ignore;
    }
    else if (input.isExpand())
    {
        result.passing = Passing::Expand;
    }
    // EN: T19-028. Swift's coerce-and-expand: the value is laid out as the coercion struct and its unpadded
    //     elements travel as separate physical values; the offsets are filled from the struct layout.
    // ES: T19-028. El coerce-and-expand de Swift: el valor se dispone como el struct de coercion y sus elementos
    //     sin relleno viajan como valores fisicos separados; los offsets salen del layout del struct.
    else if (input.isCoerceAndExpand())
    {
        result.passing = Passing::Expand;
        result.coercion = copyType(input.getCoerceAndExpandType(), 0);
        if (!result.coercion)
        {
            return std::nullopt;
        }
    }
    else
    {
        return std::nullopt;
    }
    return result;
}

// EN: T19-028. The byte offsets of the unpadded elements of a coerce-and-expand struct, in order.
// ES: T19-028. Los offsets en bytes de los elementos sin relleno de un struct coerce-and-expand, en orden.
std::vector<std::pair<std::uint64_t, llvm::Type*>> coerceAndExpandPieces(const llvm::Module& module,
                                                                         const clang::CodeGen::ABIArgInfo& info)
{
    std::vector<std::pair<std::uint64_t, llvm::Type*>> pieces;
    auto* structure = info.getCoerceAndExpandType();
    if (!structure)
    {
        return pieces;
    }
    const auto* layout = module.getDataLayout().getStructLayout(structure);
    for (unsigned index = 0; index < structure->getNumElements(); ++index)
    {
        auto* element = structure->getElementType(index);
        if (clang::CodeGen::ABIArgInfo::isPaddingForCoerceAndExpand(element))
        {
            continue;
        }
        pieces.emplace_back(layout->getElementOffset(index), element);
    }
    return pieces;
}

// Clang's Expand walks scalar fields in source order. Capture the byte offset
// from the same AST layout, and later require every generated LLVM type to
// match Clang's physical signature. A union expands as its first largest
// field, at offset zero, as in Clang's getTypeExpansion. Bitfields and C++
// bases remain unavailable until their expansion rules can be represented and
// verified.
bool collectExpandedPieces(clang::CodeGenerator& generator, clang::ASTContext& context, clang::QualType type,
                           std::uint64_t offset, std::vector<std::pair<std::uint64_t, llvm::Type*>>& pieces,
                           unsigned depth)
{
    if (type.isNull() || type->isIncompleteType() || depth > 32 || pieces.size() >= 1024)
    {
        return false;
    }
    if (const auto* array = context.getAsConstantArrayType(type))
    {
        const auto count = array->getSize().getLimitedValue(1025);
        if (!count || count > 1024)
        {
            return false;
        }
        const auto element = array->getElementType();
        if (element.isNull() || element->isIncompleteType())
        {
            return false;
        }
        const auto stride = static_cast<std::uint64_t>(context.getTypeSizeInChars(element).getQuantity());
        if (!stride || count > (std::numeric_limits<std::uint64_t>::max() - offset) / stride)
        {
            return false;
        }
        for (std::uint64_t index = 0; index < count; ++index)
        {
            if (!collectExpandedPieces(generator, context, element, offset + index * stride, pieces, depth + 1))
            {
                return false;
            }
        }
        return true;
    }
    if (const auto* recordType = type->getAs<clang::RecordType>())
    {
        const auto* record = recordType->getDecl()->getDefinition();
        if (!record)
        {
            return false;
        }
        if (const auto* cpp = llvm::dyn_cast<clang::CXXRecordDecl>(record); cpp && cpp->getNumBases())
        {
            return false;
        }
        if (record->isUnion())
        {
            // T09-003: Clang keeps the first field of the largest size; every field must be representable.
            const clang::FieldDecl* largest = nullptr;
            std::int64_t largestSize = 0;
            for (const auto* field : record->fields())
            {
                if (field->isBitField())
                {
                    return false;
                }
                const auto size = context.getTypeSizeInChars(field->getType()).getQuantity();
                if (size > largestSize)
                {
                    largestSize = size;
                    largest = field;
                }
            }
            return largest && collectExpandedPieces(generator, context, largest->getType(), offset, pieces, depth + 1);
        }
        const auto& layout = context.getASTRecordLayout(record);
        unsigned index = 0;
        for (const auto* field : record->fields())
        {
            const auto bits = layout.getFieldOffset(index++);
            if (field->isBitField() || bits % 8 || bits / 8 > std::numeric_limits<std::uint64_t>::max() - offset ||
                !collectExpandedPieces(generator, context, field->getType(), offset + bits / 8, pieces, depth + 1))
            {
                return false;
            }
        }
        return index != 0;
    }
    if (!type->isScalarType())
    {
        return false;
    }
    auto* physical = clang::CodeGen::convertTypeForMemory(generator.CGM(), type);
    if (!physical || !copyType(physical, 0))
    {
        return false;
    }
    pieces.emplace_back(offset, physical);
    return true;
}
} // namespace

std::optional<Plan> copyPlan(clang::CodeGenerator& generator, const clang::FunctionDecl& function, std::string& error)
{
    error.clear();
    const auto canonical = function.getASTContext().getCanonicalType(function.getType());
    clang::CanQual<clang::FunctionProtoType> prototype = canonical.getAs<clang::FunctionProtoType>();
    if (!prototype)
    {
        error = "function prototype unavailable";
        return std::nullopt;
    }
    const auto convention = function.getType()->castAs<clang::FunctionType>()->getCallConv();
    const auto& targetInfo = function.getASTContext().getTargetInfo();
    const unsigned vectorRegisterBits = targetInfo.hasFeature("avx512f") ? 512U
                                        : targetInfo.hasFeature("avx")   ? 256U
                                                                         : 128U;
    const BareVectorScope bareVectors(convention == clang::CC_C || convention == clang::CC_Win64 ||
                                              convention == clang::CC_X86VectorCall
                                          ? vectorRegisterBits
                                          : 0U);
    // EN: Core 512-bit vectors. Win64 cdecl/ms_abi passes a 512-bit vector by the address of an aligned copy and
    //     returns it through memory; Clang declares `<N x T>` with or without AVX-512, and LLVM lowers it the same way.
    // ES: Vectores de 512 bits de Core. Win64 cdecl/ms_abi pasa un vector de 512 bits por la direccion de una copia
    //     alineada y lo devuelve por memoria; Clang declara `<N x T>` con o sin AVX-512 y LLVM lo baja igual.
    const bool previous512 = bareVector512InMemory;
    bareVector512InMemory = convention == clang::CC_C || convention == clang::CC_Win64;

    struct Restore512
    {
        bool value;

        ~Restore512()
        {
            bareVector512InMemory = value;
        }
    } restore512{previous512};

    auto* physical = clang::CodeGen::convertFreeFunctionType(generator.CGM(), &function);
    if (!physical || !generator.GetAddrOfGlobal(clang::GlobalDecl(&function), false))
    {
        error = "physical function unavailable";
        return std::nullopt;
    }
    auto* declaration = generator.GetModule()->getFunction(generator.GetMangledName(clang::GlobalDecl(&function)));
    if (!declaration || declaration->getFunctionType() != physical)
    {
        error = "physical declaration unavailable";
        return std::nullopt;
    }
    if (!supportedAttributes(declaration->getAttributes().getRetAttrs(), true))
    {
        error = "return attribute not represented";
        return std::nullopt;
    }
    const auto& logical = clang::CodeGen::arrangeFreeFunctionType(generator.CGM(), prototype);
    Plan result;
    result.symbol = declaration->getName().str();
    result.targetTriple = generator.GetModule()->getTargetTriple().str();
    result.dataLayout = generator.GetModule()->getDataLayoutStr();
    if (result.symbol.empty() || result.targetTriple.empty() || result.dataLayout.empty())
    {
        error = "symbol or target configuration unavailable";
        return std::nullopt;
    }
    result.callingConvention = declaration->getCallingConv();
    result.variadic = physical->isVarArg();
    if (result.variadic)
    {
        error = "variadic call plan not represented";
        return std::nullopt;
    }
    result.returnSignExtend = declaration->hasRetAttribute(llvm::Attribute::SExt);
    result.returnZeroExtend = declaration->hasRetAttribute(llvm::Attribute::ZExt);
    auto returnType = copyType(physical->getReturnType(), 0);
    auto returnInfo = copyLogical(logical.getReturnInfo());
    if (!returnType || !returnInfo)
    {
        error = "return plan not represented";
        return std::nullopt;
    }
    result.physicalReturn = std::move(*returnType);
    result.logicalReturn = std::move(*returnInfo);
    for (const auto& argument : logical.arguments())
    {
        auto value = copyLogical(argument.info);
        if (!value)
        {
            error = "logical argument plan not represented";
            return std::nullopt;
        }
        result.logicalParameters.push_back(std::move(*value));
    }
    for (unsigned index = 0; index < physical->getNumParams(); ++index)
    {
        if (!supportedAttributes(declaration->getAttributes().getParamAttrs(index), false))
        {
            error = "parameter attribute not represented";
            return std::nullopt;
        }
        PhysicalParameter parameter;
        auto type = copyType(physical->getParamType(index), 0);
        if (!type)
        {
            error = "physical parameter type not represented";
            return std::nullopt;
        }
        parameter.type = std::move(*type);
        parameter.structureReturn = declaration->hasParamAttribute(index, llvm::Attribute::StructRet);
        parameter.byValue = declaration->hasParamAttribute(index, llvm::Attribute::ByVal);
        parameter.signExtend = declaration->hasParamAttribute(index, llvm::Attribute::SExt);
        parameter.zeroExtend = declaration->hasParamAttribute(index, llvm::Attribute::ZExt);
        parameter.inRegister = declaration->hasParamAttribute(index, llvm::Attribute::InReg);
        parameter.noAlias = declaration->hasParamAttribute(index, llvm::Attribute::NoAlias);
        if (const auto alignment = declaration->getParamAlign(index))
        {
            parameter.alignment = alignment->value();
        }
        const llvm::Type* pointee = parameter.structureReturn ? declaration->getParamStructRetType(index)
                                    : parameter.byValue       ? declaration->getParamByValType(index)
                                                              : nullptr;
        if (pointee)
        {
            parameter.pointee = copyType(pointee, 0);
            if (!parameter.pointee)
            {
                error = "physical pointee type not represented";
                return std::nullopt;
            }
        }
        result.physicalParameters.push_back(std::move(parameter));
    }
    unsigned next = 0;
    if (logical.getReturnInfo().isIndirect())
    {
        if (result.physicalParameters.empty() || !result.physicalParameters[0].structureReturn)
        {
            error = "hidden return mapping not represented";
            return std::nullopt;
        }
        next = 1;
    }
    else if (logical.getReturnInfo().isCoerceAndExpand())
    {
        // T19-028: the unpadded struct is the physical result. / El struct sin relleno es el resultado fisico.
        const auto& ret = logical.getReturnInfo();
        if (ret.getUnpaddedCoerceAndExpandType() != physical->getReturnType())
        {
            error = "coerce-and-expand return mapping not represented";
            return std::nullopt;
        }
        const auto pieces = coerceAndExpandPieces(*generator.GetModule(), ret);
        if (pieces.empty())
        {
            error = "coerce-and-expand return pieces unavailable";
            return std::nullopt;
        }
        for (const auto& [offset, type] : pieces)
        {
            result.logicalReturn.expandedOffsets.push_back(offset);
        }
        result.logicalReturn.physicalCount = pieces.size();
    }
    else if (!logical.getReturnInfo().isIgnore())
    {
        const auto& ret = logical.getReturnInfo();
        if ((!ret.isDirect() && !ret.isExtend()) || ret.getCoerceToType() != physical->getReturnType())
        {
            error = "direct return mapping not represented";
            return std::nullopt;
        }
    }
    for (unsigned ordinal = 0; ordinal < logical.arg_size(); ++ordinal)
    {
        const auto& info = logical.arguments()[ordinal].info;
        auto& value = result.logicalParameters[ordinal];
        value.firstPhysical = next;
        if (info.getPaddingType())
        {
            error = "argument padding not represented";
            return std::nullopt;
        }
        if (info.isIgnore())
        {
            continue;
        }
        if (info.isCoerceAndExpand())
        {
            const auto pieces = coerceAndExpandPieces(*generator.GetModule(), info);
            if (pieces.empty())
            {
                error = "coerce-and-expand argument pieces unavailable";
                return std::nullopt;
            }
            for (const auto& [offset, type] : pieces)
            {
                if (next >= physical->getNumParams() || physical->getParamType(next) != type)
                {
                    error = "coerce-and-expand argument physical type mismatch";
                    return std::nullopt;
                }
                value.expandedOffsets.push_back(offset);
                ++next;
                ++value.physicalCount;
            }
            continue;
        }
        if (info.isExpand())
        {
            std::vector<std::pair<std::uint64_t, llvm::Type*>> pieces;
            if (!collectExpandedPieces(generator, function.getASTContext(), logical.arguments()[ordinal].type, 0,
                                       pieces, 0) ||
                pieces.empty())
            {
                error = "expanded argument fields not represented";
                return std::nullopt;
            }
            for (const auto& [offset, type] : pieces)
            {
                if (next >= physical->getNumParams() || physical->getParamType(next) != type)
                {
                    error = "expanded argument physical type mismatch";
                    return std::nullopt;
                }
                value.expandedOffsets.push_back(offset);
                ++next;
                ++value.physicalCount;
            }
            continue;
        }
        if (info.isIndirect())
        {
            if (next >= physical->getNumParams() || !physical->getParamType(next)->isPointerTy() ||
                result.physicalParameters[next].byValue != info.getIndirectByVal())
            {
                error = "indirect argument mapping not represented";
                return std::nullopt;
            }
            value.physicalCount = 1;
            ++next;
            continue;
        }
        if (!info.isDirect() && !info.isExtend())
        {
            error = "argument mapping not represented";
            return std::nullopt;
        }
        auto* coerce = info.getCoerceToType();
        if (!coerce)
        {
            error = "argument coercion unavailable";
            return std::nullopt;
        }
        if (const auto* structure = llvm::dyn_cast<llvm::StructType>(coerce);
            structure && info.isDirect() && info.getCanBeFlattened())
        {
            for (llvm::Type* part : structure->elements())
            {
                if (next >= physical->getNumParams() || physical->getParamType(next) != part)
                {
                    error = "flattened argument mapping not represented";
                    return std::nullopt;
                }
                ++next;
                ++value.physicalCount;
            }
        }
        else
        {
            if (next >= physical->getNumParams() || physical->getParamType(next) != coerce)
            {
                error = "direct argument mapping not represented";
                return std::nullopt;
            }
            ++next;
            value.physicalCount = 1;
        }
    }
    if (next != physical->getNumParams())
    {
        error = "unmapped physical parameters";
        return std::nullopt;
    }
    if (prototype->hasExtParameterInfos())
    {
        std::vector<LogicalValue> parameters;
        std::vector<std::uint8_t> objectSizes(prototype->getNumParams(), 0);
        std::size_t index = 0;
        const auto sizeBits = function.getASTContext().getTypeSize(function.getASTContext().getSizeType());
        for (unsigned i = 0; i < prototype->getNumParams(); ++i)
        {
            if (index >= result.logicalParameters.size())
            {
                error = "logical parameter count mismatch";
                return std::nullopt;
            }
            parameters.push_back(std::move(result.logicalParameters[index++]));
            if (!prototype.getTypePtr()->getExtParameterInfo(i).hasPassObjectSize())
            {
                continue;
            }
            if (!function.getParamDecl(i)->getType()->isPointerType() ||
                !function.getParamDecl(i)->hasAttr<clang::PassObjectSizeAttr>() ||
                index >= result.logicalParameters.size())
            {
                error = "object size parameter unavailable";
                return std::nullopt;
            }
            const auto& hidden = result.logicalParameters[index++];
            if (hidden.passing != Passing::Direct || hidden.physicalCount != 1 || !hidden.coercion ||
                hidden.coercion->kind != TypeKind::Integer || hidden.coercion->widthOrCount != sizeBits ||
                hidden.firstPhysical != parameters.back().firstPhysical + parameters.back().physicalCount ||
                hidden.firstPhysical >= result.physicalParameters.size() ||
                result.physicalParameters[hidden.firstPhysical].type.kind != TypeKind::Integer ||
                result.physicalParameters[hidden.firstPhysical].type.widthOrCount != sizeBits)
            {
                error = "object size physical parameter not represented";
                return std::nullopt;
            }
            objectSizes[i] = 1;
        }
        if (index != result.logicalParameters.size())
        {
            error = "logical parameter count mismatch";
            return std::nullopt;
        }
        result.logicalParameters = std::move(parameters);
        if (std::any_of(objectSizes.begin(), objectSizes.end(),
                        [](auto value)
                        {
                            return value != 0;
                        }))
        {
            result.objectSizeAfter = std::move(objectSizes);
        }
    }
    return result;
}

std::optional<VariadicCallPlan> copyVariadicCallPlan(clang::CodeGenerator& generator,
                                                     const clang::FunctionDecl& function,
                                                     std::span<const clang::QualType> argumentTypes, std::string& error)
{
    error.clear();
    auto& context = function.getASTContext();
    clang::CanQual<clang::FunctionProtoType> prototype =
        context.getCanonicalType(function.getType()).getAs<clang::FunctionProtoType>();
    if (!prototype || !prototype->isVariadic() || argumentTypes.size() < prototype->getNumParams())
    {
        error = "variadic prototype or required arguments unavailable";
        return std::nullopt;
    }
    if (prototype->getExtInfo().getCC() != clang::CC_X86_64SysV ||
        !generator.GetModule()->getTargetTriple().str().starts_with("x86_64-pc-windows-msvc"))
    {
        error = "variadic call target or convention not represented";
        return std::nullopt;
    }
    if (prototype->hasExtParameterInfos())
    {
        // NoEscape and the separately represented size argument are allowed;
        // all other extended parameter information stays rejected.
        const auto noEscape = clang::FunctionType::ExtParameterInfo{}.withIsNoEscape(true).getOpaqueValue();
        const auto objectSize = clang::FunctionType::ExtParameterInfo{}.withHasPassObjectSize().getOpaqueValue();
        for (unsigned i = 0; i < prototype->getNumParams(); ++i)
        {
            const auto info = prototype.getTypePtr()->getExtParameterInfo(i);
            if ((info.getOpaqueValue() & ~(noEscape | objectSize)) != 0)
            {
                error = "extended parameter information not represented";
                return std::nullopt;
            }
        }
    }
    std::vector<clang::CanQualType> canonical;
    std::vector<bool> syntheticSize;
    std::vector<std::uint8_t> objectSizeAfter(prototype->getNumParams(), 0);
    canonical.reserve(argumentTypes.size());
    for (std::size_t i = 0; i < argumentTypes.size(); ++i)
    {
        const auto type = argumentTypes[i];
        if (type.isNull() || type->isIncompleteType() || type->isVoidType() || type->isArrayType() ||
            type->isFunctionType())
        {
            error = "actual argument type not represented";
            return std::nullopt;
        }
        // Top-level qualifiers describe the local parameter object; they do not
        // change the adjusted function parameter type or the value passed.
        const auto value = context.getCanonicalType(type.getUnqualifiedType());
        if (i < prototype->getNumParams() && value != prototype->getParamType(i))
        {
            error = "fixed argument type mismatch";
            return std::nullopt;
        }
        if (i >= prototype->getNumParams() &&
            (type->isSpecificBuiltinType(clang::BuiltinType::Float) || context.isPromotableIntegerType(type)))
        {
            error = "variadic argument has not undergone default promotions";
            return std::nullopt;
        }
        canonical.push_back(value);
        syntheticSize.push_back(false);
        if (i < prototype->getNumParams() && prototype->hasExtParameterInfos() &&
            prototype.getTypePtr()->getExtParameterInfo(i).hasPassObjectSize())
        {
            if (!type->isPointerType() || !function.getParamDecl(i)->hasAttr<clang::PassObjectSizeAttr>())
            {
                error = "object size parameter unavailable";
                return std::nullopt;
            }
            objectSizeAfter[i] = 1;
            canonical.push_back(context.getCanonicalType(context.getSizeType()));
            syntheticSize.push_back(true);
        }
    }
    if (!generator.GetAddrOfGlobal(clang::GlobalDecl(&function), false))
    {
        error = "physical declaration unavailable";
        return std::nullopt;
    }
    auto* declaration = generator.GetModule()->getFunction(generator.GetMangledName(clang::GlobalDecl(&function)));
    if (!declaration || !supportedAttributes(declaration->getAttributes().getRetAttrs(), true))
    {
        error = "return declaration or attribute not represented";
        return std::nullopt;
    }
    for (unsigned i = 0; i < declaration->arg_size(); ++i)
    {
        if (!supportedAttributes(declaration->getAttributes().getParamAttrs(i), false))
        {
            error = "fixed parameter attribute not represented";
            return std::nullopt;
        }
    }
    const auto& call = clang::CodeGen::arrangeFreeFunctionCall(
        generator.CGM(), context.getCanonicalType(function.getReturnType()), canonical, prototype->getExtInfo(),
        clang::CodeGen::RequiredArgs::forPrototype(prototype));
    auto copiedReturn = copyLogical(call.getReturnInfo());
    if (!copiedReturn)
    {
        error = "return plan not represented";
        return std::nullopt;
    }
    VariadicCallPlan result;
    result.symbol = declaration->getName().str();
    result.targetTriple = generator.GetModule()->getTargetTriple().str();
    result.dataLayout = generator.GetModule()->getDataLayoutStr();
    result.callingConvention = declaration->getCallingConv();
    result.requiredArguments = prototype->getNumParams();
    if (std::any_of(objectSizeAfter.begin(), objectSizeAfter.end(),
                    [](auto value)
                    {
                        return value != 0;
                    }))
    {
        result.objectSizeAfter = objectSizeAfter;
    }
    result.result = std::move(*copiedReturn);
    auto physicalReturn = copyType(declaration->getReturnType(), 0);
    if (!physicalReturn)
    {
        error = "physical return type not represented";
        return std::nullopt;
    }
    result.physicalReturn = std::move(*physicalReturn);
    result.returnSignExtend = declaration->hasRetAttribute(llvm::Attribute::SExt);
    result.returnZeroExtend = declaration->hasRetAttribute(llvm::Attribute::ZExt);
    if (result.symbol.empty() || result.targetTriple.empty() || result.dataLayout.empty())
    {
        error = "symbol or target configuration unavailable";
        return std::nullopt;
    }
    std::vector<llvm::Type*> physicalTypes;
    if (call.getReturnInfo().isIndirect())
    {
        if (declaration->arg_size() == 0 || !declaration->hasParamAttribute(0, llvm::Attribute::StructRet))
        {
            error = "hidden return not represented";
            return std::nullopt;
        }
        PhysicalParameter hidden;
        hidden.type.kind = TypeKind::Pointer;
        hidden.structureReturn = true;
        if (const auto alignment = declaration->getParamAlign(0))
        {
            hidden.alignment = alignment->value();
        }
        hidden.pointee = copyType(declaration->getParamStructRetType(0), 0);
        if (!hidden.pointee)
        {
            error = "hidden return type not represented";
            return std::nullopt;
        }
        result.physicalParameters.push_back(std::move(hidden));
        physicalTypes.push_back(declaration->getFunctionType()->getParamType(0));
    }
    else if (!call.getReturnInfo().isIgnore() &&
             ((!call.getReturnInfo().isDirect() && !call.getReturnInfo().isExtend()) ||
              call.getReturnInfo().getCoerceToType() != declaration->getReturnType()))
    {
        error = "physical return mapping not represented";
        return std::nullopt;
    }
    std::size_t ordinal = 0;
    std::size_t fixedPhysicalCount = physicalTypes.size();
    for (const auto& argument : call.arguments())
    {
        const auto& info = argument.info;
        auto value = copyLogical(info);
        if (!value || info.getPaddingType())
        {
            error = "actual argument plan not represented";
            return std::nullopt;
        }
        value->firstPhysical = physicalTypes.size();
        if (info.isIndirect())
        {
            if (!info.getIndirectByVal())
            {
                error = "indirect argument without byval not represented";
                return std::nullopt;
            }
            auto* memory = clang::CodeGen::convertTypeForMemory(generator.CGM(), argument.type);
            PhysicalParameter parameter;
            parameter.type.kind = TypeKind::Pointer;
            parameter.byValue = true;
            parameter.alignment = static_cast<std::uint64_t>(info.getIndirectAlign().getQuantity());
            parameter.pointee = copyType(memory, 0);
            if (!parameter.pointee)
            {
                error = "indirect argument type not represented";
                return std::nullopt;
            }
            result.physicalParameters.push_back(std::move(parameter));
            physicalTypes.push_back(llvm::PointerType::getUnqual(generator.GetModule()->getContext()));
            value->physicalCount = 1;
        }
        else if (info.isDirect() || info.isExtend())
        {
            auto* coercion = info.getCoerceToType();
            if (!coercion || info.getDirectOffset() != 0)
            {
                error = "actual argument coercion or offset not represented";
                return std::nullopt;
            }
            const auto* structure = llvm::dyn_cast<llvm::StructType>(coercion);
            const auto appendPiece = [&](llvm::Type* part)
            {
                auto type = copyType(part, 0);
                if (!type)
                {
                    return false;
                }
                PhysicalParameter parameter;
                parameter.type = std::move(*type);
                parameter.signExtend = info.isExtend() && info.isSignExt();
                parameter.zeroExtend = info.isExtend() && info.isZeroExt();
                result.physicalParameters.push_back(std::move(parameter));
                physicalTypes.push_back(part);
                ++value->physicalCount;
                return true;
            };
            if (structure && info.isDirect() && info.getCanBeFlattened())
            {
                for (auto* part : structure->elements())
                {
                    if (!appendPiece(part))
                    {
                        error = "physical piece not represented";
                        return std::nullopt;
                    }
                }
            }
            else if (!appendPiece(coercion))
            {
                error = "physical piece not represented";
                return std::nullopt;
            }
        }
        else if (!info.isIgnore())
        {
            error = "actual argument mapping not represented";
            return std::nullopt;
        }
        if (ordinal >= syntheticSize.size())
        {
            error = "actual argument count mismatch";
            return std::nullopt;
        }
        if (!syntheticSize[ordinal])
        {
            result.arguments.push_back(std::move(*value));
        }
        if (++ordinal == clang::CodeGen::RequiredArgs::forPrototype(prototype).getNumRequiredArgs())
        {
            fixedPhysicalCount = physicalTypes.size();
        }
    }
    if (fixedPhysicalCount != declaration->arg_size())
    {
        error = "fixed physical argument count mismatch";
        return std::nullopt;
    }
    for (unsigned i = 0; i < declaration->arg_size(); ++i)
    {
        if (physicalTypes[i] != declaration->getFunctionType()->getParamType(i))
        {
            error = "fixed physical argument type mismatch";
            return std::nullopt;
        }
        auto& parameter = result.physicalParameters[i];
        if (parameter.structureReturn != declaration->hasParamAttribute(i, llvm::Attribute::StructRet) ||
            parameter.byValue != declaration->hasParamAttribute(i, llvm::Attribute::ByVal) ||
            parameter.signExtend != declaration->hasParamAttribute(i, llvm::Attribute::SExt) ||
            parameter.zeroExtend != declaration->hasParamAttribute(i, llvm::Attribute::ZExt))
        {
            error = "fixed physical argument attribute mismatch";
            return std::nullopt;
        }
        parameter.structureReturn = declaration->hasParamAttribute(i, llvm::Attribute::StructRet);
        parameter.byValue = declaration->hasParamAttribute(i, llvm::Attribute::ByVal);
        parameter.signExtend = declaration->hasParamAttribute(i, llvm::Attribute::SExt);
        parameter.zeroExtend = declaration->hasParamAttribute(i, llvm::Attribute::ZExt);
        parameter.inRegister = declaration->hasParamAttribute(i, llvm::Attribute::InReg);
        parameter.noAlias = declaration->hasParamAttribute(i, llvm::Attribute::NoAlias);
        if (const auto alignment = declaration->getParamAlign(i))
        {
            parameter.alignment = alignment->value();
        }
        const auto* pointee = parameter.structureReturn ? declaration->getParamStructRetType(i)
                              : parameter.byValue       ? declaration->getParamByValType(i)
                                                        : nullptr;
        if (pointee)
        {
            parameter.pointee = copyType(pointee, 0);
            if (!parameter.pointee)
            {
                error = "fixed pointee type not represented";
                return std::nullopt;
            }
        }
    }
    return result;
}
} // namespace nativesharp::interop::abi_plan
