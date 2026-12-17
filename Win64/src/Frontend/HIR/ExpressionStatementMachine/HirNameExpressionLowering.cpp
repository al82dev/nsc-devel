#include "../HirLoweringSupport.h"

#include "nativesharp/Frontend/ProjectOopHirModel.h"
#include "nativesharp/Language/CallableSemantics.h"

namespace nativesharp::frontend
{
// Baja los nombres core conservando diagnósticos, orden y addressability.
// Lowers core names while preserving diagnostics, order, and addressability.
std::unique_ptr<ProjectOopHirNode> ProjectOopHirModel::lowerCoreNameExpression(const ast::AstNode* expression,
                                                                               std::size_t memberOrdinal,
                                                                               bool addressContext,
                                                                               const MethodCoreBinding& core,
                                                                               [[maybe_unused]] std::string& error)
{
    if (core.kind == MethodCoreOperationKind::FixedArrayLength)
    {
        if (addressContext)
        {
            error = "NativeSharp fixed-array Length is a constant value and is not addressable";
            return nullptr;
        }
        const std::optional<std::uint64_t> count = ProjectMemberModel::fixedArrayCount(core.elementTypeKey);
        if (!count.has_value())
        {
            error = "NativeSharp fixed-array Length lost its canonical extent";
            return nullptr;
        }
        auto node = makeNode(ProjectOopHirNodeKind::IntegerConstant, expression, core.resultTypeKey);
        node->integerValue = *count;
        return node;
    }
    if (core.kind == MethodCoreOperationKind::ArrayLength || core.kind == MethodCoreOperationKind::StringLength)
    {
        if (addressContext)
        {
            error = "Stage 41 Length is an intrinsic value and is not addressable";
            return nullptr;
        }
        auto receiver = lowerExpression(expression->first(), memberOrdinal, false, error);
        if (receiver == nullptr)
        {
            return nullptr;
        }
        auto node = makeNode(core.kind == MethodCoreOperationKind::ArrayLength ? ProjectOopHirNodeKind::ArrayLength
                                                                               : ProjectOopHirNodeKind::StringLength,
                             expression, core.resultTypeKey);
        node->elementTypeKey = core.elementTypeKey;
        node->children.push_back(std::move(receiver));
        return node;
    }
    // NS304-T06-F05: a `ref:`/`refmut:` item Current IS a reference into the frame, so
    // taking it in address context is allowed (it yields the reference, not a value).
    const bool itemByReference = core.resultTypeKey.starts_with("ref:") || core.resultTypeKey.starts_with("refmut:");
    if (addressContext && !itemByReference)
    {
        error = "iterator Current is an intrinsic value and is not addressable";
        return nullptr;
    }
    auto receiver = lowerExpression(expression->first(), memberOrdinal, false, error);
    if (receiver == nullptr)
    {
        return nullptr;
    }
    auto node = makeNode(ProjectOopHirNodeKind::IteratorCurrent, expression, core.resultTypeKey);
    node->elementTypeKey = core.elementTypeKey;
    node->children.push_back(std::move(receiver));
    return node;
}

// Baja un nombre ligado al lambda activo sin cambiar su representación.
// Lowers a name bound to the active lambda without changing its representation.
std::unique_ptr<ProjectOopHirNode> ProjectOopHirModel::lowerLambdaNameExpression(const ast::AstNode* expression,
                                                                                 bool addressContext)
{
    const MethodLambdaValueBinding* lambdaValue = lambdaValueBinding(expression);
    if (lambdaValue->lambdaParameter)
    {
        if (lambdaValue->lambdaParameterByReference)
        {
            const std::string pointerType = lambdaValue->typeKey + "*";
            auto pointer = makeNode(ProjectOopHirNodeKind::ParameterValue, expression, pointerType);
            pointer->parameterOrdinal = lambdaValue->valueOrdinal;
            if (addressContext)
            {
                return pointer;
            }
            auto value = makeNode(ProjectOopHirNodeKind::PointerLoad, expression, lambdaValue->typeKey);
            value->children.push_back(std::move(pointer));
            return value;
        }
        auto node =
            makeNode(addressContext ? ProjectOopHirNodeKind::ParameterAddress : ProjectOopHirNodeKind::ParameterValue,
                     expression, lambdaValue->typeKey);
        node->parameterOrdinal = lambdaValue->valueOrdinal;
        return node;
    }
    auto node = makeNode(addressContext ? ProjectOopHirNodeKind::ClosureCaptureAddress
                                        : ProjectOopHirNodeKind::ClosureCaptureValue,
                         expression, lambdaValue->typeKey);
    node->integerValue = lambdaValue->valueOrdinal;
    return node;
}

// Baja un parámetro, incluida la convención física de parámetros por referencia.
// Lowers a parameter, including the physical by-reference parameter convention.
std::unique_ptr<ProjectOopHirNode> ProjectOopHirModel::lowerParameterNameBinding(const ast::AstNode* expression,
                                                                                 bool addressContext,
                                                                                 const MethodNameBinding& binding)
{
    // C4 "language references": a by-reference parameter physically receives an
    // ADDRESS, and every use of it means the value on the other side. So the
    // parameter slot itself is the pointer:
    //
    //   value context   -> load the pointer, then load through it (PointerLoad)
    //   address context -> the pointer IS the address; hand it over untouched
    //
    // which is exactly how `*p` already behaves for an explicit pointer parameter.
    // Nothing new reaches MIR or the backend: `ref`/`out`/`in` are rules on top of
    // machinery C1 already certified, not a second calling convention.
    const MethodParameterSymbol* parameter = nullptr;
    if (binding.parameterOrdinal.has_value() && memberModel_ != nullptr)
    {
        if (binding.methodMemberOrdinal < memberModel_->members().size())
        {
            const ClassMemberSymbol& owner = memberModel_->members()[binding.methodMemberOrdinal];
            if (*binding.parameterOrdinal < owner.parameters.size())
            {
                parameter = &owner.parameters[*binding.parameterOrdinal];
            }
        }
        else if (namespaceFunctionModel_ != nullptr)
        {
            const std::size_t functionOrdinal = binding.methodMemberOrdinal - memberModel_->members().size();
            if (functionOrdinal < namespaceFunctionModel_->functions().size())
            {
                const NamespaceFunctionSymbol& owner = namespaceFunctionModel_->functions()[functionOrdinal];
                if (*binding.parameterOrdinal < owner.parameters.size())
                {
                    parameter = &owner.parameters[*binding.parameterOrdinal];
                }
            }
        }
    }
    if (parameter != nullptr && parameter->passKind != ParameterPassKind::Value)
    {
        auto pointer = makeNode(ProjectOopHirNodeKind::ParameterValue, expression, parameter->typeKey);
        pointer->parameterOrdinal = binding.parameterOrdinal;
        if (addressContext)
        {
            return pointer;
        }
        auto value = makeNode(ProjectOopHirNodeKind::PointerLoad, expression, parameter->pointeeTypeKey);
        value->children.push_back(std::move(pointer));
        return value;
    }
    auto node =
        makeNode(addressContext ? ProjectOopHirNodeKind::ParameterAddress : ProjectOopHirNodeKind::ParameterValue,
                 expression, binding.typeKey);
    node->parameterOrdinal = binding.parameterOrdinal;
    return node;
}

// Baja un local normal o por referencia y conserva volatile.
// Lowers a normal or reference local and preserves volatile access.
std::unique_ptr<ProjectOopHirNode> ProjectOopHirModel::lowerLocalNameBinding(const ast::AstNode* expression,
                                                                             bool addressContext,
                                                                             const MethodNameBinding& binding)
{
    const MethodLocalSymbol* local =
        binding.localOrdinal.has_value() && *binding.localOrdinal < methodBodyModel_->locals().size()
            ? &methodBodyModel_->locals()[*binding.localOrdinal]
            : nullptr;
    if (local != nullptr && local->isReference)
    {
        // The reference local's slot stores a pointer. Address context consumes that
        // pointer directly; value context loads through it once more.
        auto pointer = makeNode(ProjectOopHirNodeKind::LocalValue, expression, binding.typeKey + "*");
        pointer->localOrdinal = binding.localOrdinal;
        if (addressContext)
        {
            return pointer;
        }
        auto value = makeNode(ProjectOopHirNodeKind::PointerLoad, expression, binding.typeKey);
        value->children.push_back(std::move(pointer));
        return value;
    }
    auto node = makeNode(addressContext ? ProjectOopHirNodeKind::LocalAddress : ProjectOopHirNodeKind::LocalValue,
                         expression, binding.typeKey);
    node->localOrdinal = binding.localOrdinal;
    node->volatileAccess = local != nullptr && local->isVolatile;
    return node;
}

// Baja un campo con el receptor y metadatos que ya resolvió Sema.
// Lowers a field with the receiver and metadata already resolved by Sema.
std::unique_ptr<ProjectOopHirNode> ProjectOopHirModel::lowerFieldNameBinding(const ast::AstNode* expression,
                                                                             std::size_t memberOrdinal,
                                                                             bool addressContext,
                                                                             const MethodNameBinding& binding,
                                                                             [[maybe_unused]] std::string& error)
{
    if (binding.candidateMemberOrdinals.empty())
    {
        error = "Macro A field binding has no candidate member";
        return nullptr;
    }
    const std::size_t fieldOrdinal = binding.candidateMemberOrdinals.front();
    auto receiver = lowerReceiver(binding.receiverSyntax, binding.receiverTypeKey, memberOrdinal, error);
    if (receiver == nullptr)
    {
        return nullptr;
    }
    receiver = wrapCppInterfaceReceiverIfNeeded(memberModel_, nameLookup_, inheritanceModel_, std::move(receiver),
                                                fieldOrdinal);
    auto node = makeNode(addressContext ? ProjectOopHirNodeKind::FieldAddress : ProjectOopHirNodeKind::FieldValue,
                         expression, binding.typeKey);
    node->memberOrdinal = fieldOrdinal;
    node->volatileAccess = memberModel_ != nullptr && *node->memberOrdinal < memberModel_->members().size() &&
                           memberModel_->members()[*node->memberOrdinal].isVolatile;
    if (memberModel_ != nullptr && *node->memberOrdinal < memberModel_->members().size())
    {
        node->cppMicrosoftVolatileSemantics =
            memberModel_->members()[*node->memberOrdinal].cppMicrosoftVolatileSemantics;
    }
    node->baseReceiver = binding.baseReceiver;
    node->children.push_back(std::move(receiver));
    return node;
}

// Baja el estado de namespace preservando ordinal y nombre de almacenamiento.
// Lowers namespace state while preserving its ordinal and storage name.
std::unique_ptr<ProjectOopHirNode>
ProjectOopHirModel::lowerNamespaceStateNameBinding(const ast::AstNode* expression, bool addressContext,
                                                   const MethodNameBinding& binding,
                                                   [[maybe_unused]] std::string& error)
{
    if (binding.candidateMemberOrdinals.size() != 1 || namespaceFunctionModel_ == nullptr ||
        binding.candidateMemberOrdinals.front() >= namespaceFunctionModel_->states().size())
    {
        error = "namespace state binding has no unique state ordinal";
        return nullptr;
    }
    const std::size_t stateOrdinal = binding.candidateMemberOrdinals.front();
    const NamespaceStateSymbol& state = namespaceFunctionModel_->states()[stateOrdinal];
    auto node = makeNode(addressContext ? ProjectOopHirNodeKind::NamespaceStateAddress
                                        : ProjectOopHirNodeKind::NamespaceStateValue,
                         expression, binding.typeKey);
    node->namespaceStateOrdinal = stateOrdinal;
    node->volatileAccess = state.isVolatile;
    node->cppAtomicAccess = state.isCppExternal && state.cppAtomicStorage;
    if (node->cppAtomicAccess && state.declaredTypeKey.starts_with("type:") && state.cppStorageSizeBits &&
        state.cppDeclarationAlignmentBits &&
        (*state.cppStorageSizeBits == 8 || *state.cppStorageSizeBits == 16 || *state.cppStorageSizeBits == 32 ||
         *state.cppStorageSizeBits == 64) &&
        *state.cppDeclarationAlignmentBits >= *state.cppStorageSizeBits)
    {
        node->cppAtomicAlignmentBytes = static_cast<std::size_t>(*state.cppStorageSizeBits / 8);
    }
    // EN: T08-D07: an atomic record of any width carries that width (1, 2, 4 and 8 bytes are lock-free).
    // ES: T08-D07: un record atomico de cualquier ancho lleva ese ancho (1, 2, 4 y 8 bytes sin bloqueo).
    if (node->cppAtomicAccess && !node->cppAtomicAlignmentBytes && state.declaredTypeKey.starts_with("type:") &&
        !state.declaredTypeKey.ends_with('*') && state.cppStorageSizeBits && *state.cppStorageSizeBits != 0 &&
        *state.cppStorageSizeBits % 8 == 0 && state.cppDeclarationAlignmentBits)
    {
        node->cppAtomicAlignmentBytes = static_cast<std::size_t>(*state.cppStorageSizeBits / 8);
    }
    node->cppCBoolStorage =
        state.isCppExternal && state.cppCGlobal && !state.cppAtomicStorage &&
        (state.declaredTypeKey == "builtin:bool" || state.declaredTypeKey.starts_with("builtin:bool["));
    if (node->cppAtomicAccess && state.declaredTypeKey.ends_with("*") &&
        state.cppStorageSizeBits == std::optional<std::uint64_t>{64} && state.cppDeclarationAlignmentBits &&
        *state.cppDeclarationAlignmentBits >= 64)
    {
        node->cppAtomicAlignmentBytes = 8;
    }
    if (node->cppAtomicAccess && state.declaredTypeKey == "builtin:bool" &&
        state.cppStorageSizeBits == std::optional<std::uint64_t>{8} && state.cppDeclarationAlignmentBits &&
        *state.cppDeclarationAlignmentBits >= 8)
    {
        node->cppAtomicAlignmentBytes = 1;
    }
    if (node->cppAtomicAccess && state.declaredTypeKey == "builtin:float" &&
        state.cppStorageSizeBits == std::optional<std::uint64_t>{32} && state.cppDeclarationAlignmentBits &&
        *state.cppDeclarationAlignmentBits >= 32)
    {
        node->cppAtomicAlignmentBytes = 4;
    }
    if (node->cppAtomicAccess && state.declaredTypeKey == "builtin:double" &&
        state.cppStorageSizeBits == std::optional<std::uint64_t>{64} && state.cppDeclarationAlignmentBits &&
        *state.cppDeclarationAlignmentBits >= 64)
    {
        node->cppAtomicAlignmentBytes = 8;
    }
    if (node->cppAtomicAccess &&
        (state.declaredTypeKey == "builtin:sbyte" || state.declaredTypeKey == "builtin:byte") &&
        state.cppStorageSizeBits == std::optional<std::uint64_t>{8} && state.cppDeclarationAlignmentBits &&
        *state.cppDeclarationAlignmentBits >= 8)
    {
        node->cppAtomicAlignmentBytes = 1;
    }
    if (node->cppAtomicAccess &&
        (state.declaredTypeKey == "builtin:short" || state.declaredTypeKey == "builtin:ushort") &&
        state.cppStorageSizeBits == std::optional<std::uint64_t>{16} && state.cppDeclarationAlignmentBits &&
        *state.cppDeclarationAlignmentBits >= 16)
    {
        node->cppAtomicAlignmentBytes = 2;
    }
    if (node->cppAtomicAccess && (state.declaredTypeKey == "builtin:int" || state.declaredTypeKey == "builtin:uint") &&
        state.cppStorageSizeBits == std::optional<std::uint64_t>{32} && state.cppDeclarationAlignmentBits &&
        *state.cppDeclarationAlignmentBits >= 32)
    {
        node->cppAtomicAlignmentBytes = 4;
    }
    if (node->cppAtomicAccess &&
        (state.declaredTypeKey == "builtin:long" || state.declaredTypeKey == "builtin:ulong") &&
        state.cppStorageSizeBits == std::optional<std::uint64_t>{64} && state.cppDeclarationAlignmentBits &&
        *state.cppDeclarationAlignmentBits >= 64)
    {
        node->cppAtomicAlignmentBytes = 8;
    }
    if (state.isCppExternal && state.isVolatile)
    {
        node->cppMicrosoftVolatileSemantics = state.cppMicrosoftVolatileSemantics;
        std::uint64_t bits = 0;
        if ((state.cppCGlobal && !state.cppAtomicStorage && state.declaredTypeKey == "builtin:bool") ||
            state.declaredTypeKey == "builtin:sbyte" || state.declaredTypeKey == "builtin:byte")
        {
            bits = 8;
        }
        else if (state.declaredTypeKey == "builtin:short" || state.declaredTypeKey == "builtin:ushort")
        {
            bits = 16;
        }
        else if (state.declaredTypeKey == "builtin:int" || state.declaredTypeKey == "builtin:uint" ||
                 state.declaredTypeKey == "builtin:float")
        {
            bits = 32;
        }
        else if (state.declaredTypeKey == "builtin:long" || state.declaredTypeKey == "builtin:ulong" ||
                 state.declaredTypeKey == "builtin:double")
        {
            bits = 64;
        }
        else if (state.declaredTypeKey.ends_with('*') || language::isFunctionTypeIdentity(state.declaredTypeKey))
        {
            bits = 64;
        }
        if (bits != 0 && state.cppMicrosoftVolatileSemantics == std::optional<bool>{true} &&
            state.cppStorageSizeBits == std::optional<std::uint64_t>{bits} && state.cppDeclarationAlignmentBits &&
            *state.cppDeclarationAlignmentBits >= bits)
        {
            node->cppAtomicAlignmentBytes = static_cast<std::size_t>(bits / 8);
        }
        // Preserve the alignment proven for the supported imported C scalar arrays.
        // The individual element's address is checked again against every stride.
        std::uint64_t arrayBits = 0;
        if (state.declaredTypeKey.starts_with("builtin:bool[") || state.declaredTypeKey.starts_with("builtin:sbyte[") ||
            state.declaredTypeKey.starts_with("builtin:byte["))
        {
            arrayBits = 8;
        }
        else if (state.declaredTypeKey.starts_with("builtin:short[") ||
                 state.declaredTypeKey.starts_with("builtin:ushort["))
        {
            arrayBits = 16;
        }
        else if (state.declaredTypeKey.starts_with("builtin:int[") ||
                 state.declaredTypeKey.starts_with("builtin:uint[") ||
                 state.declaredTypeKey.starts_with("builtin:float["))
        {
            arrayBits = 32;
        }
        else if (state.declaredTypeKey.starts_with("builtin:long[") ||
                 state.declaredTypeKey.starts_with("builtin:ulong[") ||
                 state.declaredTypeKey.starts_with("builtin:double["))
        {
            arrayBits = 64;
        }
        if (state.cppCGlobal && arrayBits != 0 && state.cppMicrosoftVolatileSemantics == std::optional<bool>{true} &&
            state.cppStorageSizeBits && *state.cppStorageSizeBits >= arrayBits && state.cppDeclarationAlignmentBits &&
            *state.cppDeclarationAlignmentBits >= arrayBits && *state.cppDeclarationAlignmentBits % arrayBits == 0)
        {
            node->cppAtomicAlignmentBytes = static_cast<std::size_t>(arrayBits / 8);
        }
    }
    node->memberOrdinal = (memberModel_ != nullptr ? memberModel_->members().size() : 0) + stateOrdinal;
    node->stringValue = state.storageName;
    return node;
}

// Baja un campo estático y conserva su semántica volatile.
// Lowers a static field and preserves its volatile semantics.
std::unique_ptr<ProjectOopHirNode> ProjectOopHirModel::lowerStaticFieldNameBinding(const ast::AstNode* expression,
                                                                                   bool addressContext,
                                                                                   const MethodNameBinding& binding,
                                                                                   [[maybe_unused]] std::string& error)
{
    if (binding.candidateMemberOrdinals.empty())
    {
        error = "Stage 37 static-field binding has no candidate member";
        return nullptr;
    }
    auto node =
        makeNode(addressContext ? ProjectOopHirNodeKind::StaticFieldAddress : ProjectOopHirNodeKind::StaticFieldValue,
                 expression, binding.typeKey);
    node->memberOrdinal = binding.candidateMemberOrdinals.front();
    node->volatileAccess = memberModel_ != nullptr && *node->memberOrdinal < memberModel_->members().size() &&
                           memberModel_->members()[*node->memberOrdinal].isVolatile;
    return node;
}

// Despacha una vinculación de nombre ya resuelta sin reordenar sus clases.
// Dispatches an already resolved name binding without reordering its classes.
std::unique_ptr<ProjectOopHirNode> ProjectOopHirModel::lowerBoundNameExpression(const ast::AstNode* expression,
                                                                                std::size_t memberOrdinal,
                                                                                bool addressContext,
                                                                                const MethodNameBinding& binding,
                                                                                [[maybe_unused]] std::string& error)
{
    if (binding.kind == MethodNameBindingKind::Parameter)
    {
        return lowerParameterNameBinding(expression, addressContext, binding);
    }
    if (binding.kind == MethodNameBindingKind::Local)
    {
        return lowerLocalNameBinding(expression, addressContext, binding);
    }
    if (binding.kind == MethodNameBindingKind::ImplicitField ||
        binding.kind == MethodNameBindingKind::ExplicitThisField ||
        binding.kind == MethodNameBindingKind::ExplicitObjectField ||
        binding.kind == MethodNameBindingKind::ExplicitBaseField)
    {
        return lowerFieldNameBinding(expression, memberOrdinal, addressContext, binding, error);
    }
    if (binding.kind == MethodNameBindingKind::NamespaceState)
    {
        return lowerNamespaceStateNameBinding(expression, addressContext, binding, error);
    }
    if (binding.kind == MethodNameBindingKind::StaticField)
    {
        return lowerStaticFieldNameBinding(expression, addressContext, binding, error);
    }
    if (binding.kind == MethodNameBindingKind::TypeReference)
    {
        error = "Stage 37 type reference may only appear as the receiver of a static member access";
        return nullptr;
    }
    error = "Stage 34 method-group expression can only appear as call target";
    return nullptr;
}
} // namespace nativesharp::frontend
