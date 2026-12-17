#include "../CComplexConversion.h"
#include "../ForeignCallResultConversion.h"
#include "HirLoweringSupport.h"

#include "nativesharp/AST/AstNode.h"
#include "nativesharp/AST/OwnershipQualifierSyntaxKind.h"
#include "nativesharp/AST/TypeSyntax.h"
#include "nativesharp/Frontend/ProjectConversionClassifier.h"

#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace nativesharp::frontend
{
std::unique_ptr<ProjectOopHirNode>
ProjectOopHirModel::wrapImplicitConversion(std::unique_ptr<ProjectOopHirNode> value,
                                           const ProjectImplicitConversion& conversion, const ast::AstNode* syntax)
{
    // `never -> T` is a semantic coercion only. There is no source value to convert and no
    // destination value to materialize, so HIR preserves the divergent node itself. Parents use
    // their declared result type for reachable paths and LLVM observes the terminating block.
    if (conversion.kind == ProjectConversionKind::Never)
    {
        return value;
    }
    // L10: slicing a derived NativeSharp struct value to its base struct subobject at offset 0.
    if (conversion.kind == ProjectConversionKind::CppPointerUpcast && !conversion.sourceTypeKey.ends_with('*') &&
        !conversion.targetTypeKey.ends_with('*'))
    {
        auto temporary = makeNode(ProjectOopHirNodeKind::TemporaryAddress, syntax, conversion.sourceTypeKey);
        temporary->elementTypeKey = conversion.sourceTypeKey;
        temporary->children.push_back(std::move(value));
        auto address = makeNode(ProjectOopHirNodeKind::AddressValue, syntax, conversion.sourceTypeKey + "*");
        address->children.push_back(std::move(temporary));
        ProjectImplicitConversion ptrUpcast = conversion;
        ptrUpcast.sourceTypeKey += "*";
        ptrUpcast.targetTypeKey += "*";
        auto basePtr = makeNode(ProjectOopHirNodeKind::Conversion, syntax, ptrUpcast.targetTypeKey);
        basePtr->conversion = ptrUpcast;
        basePtr->children.push_back(std::move(address));
        auto load = makeNode(ProjectOopHirNodeKind::PointerLoad, syntax, conversion.targetTypeKey);
        load->children.push_back(std::move(basePtr));
        return load;
    }
    if (conversion.kind == ProjectConversionKind::CFlexibleArrayToPointer &&
        value->kind == ProjectOopHirNodeKind::FieldValue)
    {
        value->kind = ProjectOopHirNodeKind::FieldAddress;
        auto address = makeNode(ProjectOopHirNodeKind::AddressValue, syntax, conversion.targetTypeKey);
        address->children.push_back(std::move(value));
        return address;
    }
    // A C global `extern T name[];` (T[*]) decays to the address of its first element.
    // Una global C `extern T name[];` (T[*]) decae a la dirección de su primer elemento.
    // EN: Item 4.7. A local or parameter fixed array passed to a C pointer decays to its address.
    // ES: Item 4.7. Un arreglo fijo local o parametro pasado a un puntero C decae a su direccion.
    if (conversion.kind == ProjectConversionKind::CFlexibleArrayToPointer &&
        (value->kind == ProjectOopHirNodeKind::LocalValue || value->kind == ProjectOopHirNodeKind::ParameterValue))
    {
        value->kind = value->kind == ProjectOopHirNodeKind::LocalValue ? ProjectOopHirNodeKind::LocalAddress
                                                                       : ProjectOopHirNodeKind::ParameterAddress;
        auto address = makeNode(ProjectOopHirNodeKind::AddressValue, syntax, conversion.targetTypeKey);
        address->children.push_back(std::move(value));
        return address;
    }
    if (conversion.kind == ProjectConversionKind::CFlexibleArrayToPointer &&
        value->kind == ProjectOopHirNodeKind::NamespaceStateValue)
    {
        value->kind = ProjectOopHirNodeKind::NamespaceStateAddress;
        auto address = makeNode(ProjectOopHirNodeKind::AddressValue, syntax, conversion.targetTypeKey);
        address->children.push_back(std::move(value));
        return address;
    }
    // EN: T19-039. A C `_Complex` conversion is a call to the C function that performs it.
    // ES: T19-039. Una conversion C `_Complex` es una llamada a la funcion C que la realiza.
    if (conversion.kind == ProjectConversionKind::CComplexValue && conversion.namespaceFunctionOrdinal &&
        namespaceFunctionModel_ && *conversion.namespaceFunctionOrdinal < namespaceFunctionModel_->functions().size())
    {
        const auto& target = namespaceFunctionModel_->functions()[*conversion.namespaceFunctionOrdinal];
        auto node = makeNode(ProjectOopHirNodeKind::StaticCall, syntax, conversion.targetTypeKey);
        node->namespaceFunctionOrdinal = *conversion.namespaceFunctionOrdinal;
        node->stringValue = target.mangledName;
        node->children.push_back(std::move(value));
        node->argumentParameterOrdinals.push_back(0);
        node->argumentTypeKeys.push_back(target.parameters.front().typeKey);
        node->argumentCount = 1;
        return node;
    }
    if ((conversion.kind == ProjectConversionKind::UserDefinedImplicit ||
         conversion.kind == ProjectConversionKind::UserDefinedExplicit) &&
        conversion.userDefinedMemberOrdinal.has_value())
    {
        if (memberModel_ != nullptr && *conversion.userDefinedMemberOrdinal < memberModel_->members().size() &&
            memberModel_->members()[*conversion.userDefinedMemberOrdinal].kind == ClassMemberKind::Constructor)
        {
            // L11: C++ converting constructor (`half(float)` -> ValueConstruction).
            const ClassMemberSymbol& ctor = memberModel_->members()[*conversion.userDefinedMemberOrdinal];
            if (!ctor.parameters.empty())
            {
                const MethodParameterSymbol& param = ctor.parameters[0];
                const std::string& paramType =
                    param.passKind == ParameterPassKind::Value ? param.typeKey : param.pointeeTypeKey;
                if (value->typeKey != paramType && !paramType.empty())
                {
                    ProjectImplicitConversion preConv =
                        ProjectTypeConversion::classifyImplicit(value->typeKey, paramType);
                    if (!preConv.exists() && value->typeKey == "string-literal" &&
                        param.passKind == ParameterPassKind::Value && param.pointerPointeeReadonly &&
                        (paramType == "builtin:sbyte*" || paramType == "builtin:byte*" || paramType == "builtin:char*"))
                    {
                        preConv = ProjectImplicitConversion{ProjectConversionKind::StringLiteralToCharPointer, 5,
                                                            value->typeKey, paramType, std::nullopt};
                    }
                    if (!preConv.exists() && ProjectTypeConversion::isNumeric(value->typeKey) &&
                        ProjectTypeConversion::isNumeric(paramType))
                    {
                        preConv = ProjectImplicitConversion{ProjectConversionKind::Numeric, 3, value->typeKey,
                                                            paramType, std::nullopt};
                    }
                    if (preConv.exists() && preConv.kind != ProjectConversionKind::Identity)
                    {
                        value = wrapImplicitConversion(std::move(value), preConv, syntax);
                    }
                }
                if (param.passKind == ParameterPassKind::In)
                {
                    if (value->kind == ProjectOopHirNodeKind::LocalValue && value->localOrdinal.has_value())
                    {
                        auto addr = makeNode(ProjectOopHirNodeKind::LocalAddress, value->syntax, param.pointeeTypeKey);
                        addr->localOrdinal = value->localOrdinal;
                        addr->staticLocal = value->staticLocal;
                        addr->referenceLocal = value->referenceLocal;
                        auto ptr = makeNode(ProjectOopHirNodeKind::AddressValue, value->syntax, param.typeKey);
                        ptr->children.push_back(std::move(addr));
                        value = std::move(ptr);
                    }
                    else if (value->kind == ProjectOopHirNodeKind::ParameterValue &&
                             value->parameterOrdinal.has_value())
                    {
                        auto addr =
                            makeNode(ProjectOopHirNodeKind::ParameterAddress, value->syntax, param.pointeeTypeKey);
                        addr->parameterOrdinal = value->parameterOrdinal;
                        auto ptr = makeNode(ProjectOopHirNodeKind::AddressValue, value->syntax, param.typeKey);
                        ptr->children.push_back(std::move(addr));
                        value = std::move(ptr);
                    }
                    else if (value->kind == ProjectOopHirNodeKind::StaticFieldValue && value->memberOrdinal.has_value())
                    {
                        value->kind = ProjectOopHirNodeKind::StaticFieldAddress;
                        auto ptr = makeNode(ProjectOopHirNodeKind::AddressValue, value->syntax, param.typeKey);
                        ptr->children.push_back(std::move(value));
                        value = std::move(ptr);
                    }
                    else if (value->kind == ProjectOopHirNodeKind::NamespaceStateValue &&
                             value->namespaceStateOrdinal.has_value())
                    {
                        value->kind = ProjectOopHirNodeKind::NamespaceStateAddress;
                        auto ptr = makeNode(ProjectOopHirNodeKind::AddressValue, value->syntax, param.typeKey);
                        ptr->children.push_back(std::move(value));
                        value = std::move(ptr);
                    }
                    else if (value->kind == ProjectOopHirNodeKind::PointerLoad && value->children.size() == 1 &&
                             value->children[0] != nullptr)
                    {
                        value = std::move(value->children[0]);
                    }
                    else
                    {
                        auto temp = makeNode(ProjectOopHirNodeKind::TemporaryAddress, syntax, param.pointeeTypeKey);
                        temp->elementTypeKey = param.pointeeTypeKey;
                        temp->children.push_back(std::move(value));
                        value = std::move(temp);
                    }
                }
            }
            auto node = makeNode(ProjectOopHirNodeKind::ValueConstruction, syntax, conversion.targetTypeKey);
            node->targetTypeOrdinal = ctor.declaringTypeOrdinal;
            node->memberOrdinal = conversion.userDefinedMemberOrdinal;
            node->argumentCount = 1;
            node->children.push_back(std::move(value));
            return node;
        }
        auto node = makeNode(ProjectOopHirNodeKind::StaticCall, syntax, conversion.targetTypeKey);
        node->memberOrdinal = conversion.userDefinedMemberOrdinal;
        node->children.push_back(std::move(value));
        return node;
    }
    // NS304-T11-F02: a native array view (`Span<T>`/`ReadOnlySpan<T>`) reuses the SpanFromArray
    // core lowering (base+length, no temporary array). Two children signal the WHOLE array: the
    // lowering derives count from the object's own length header.
    if (conversion.kind == ProjectConversionKind::View &&
        ProjectTypeConversion::isNativeArray(conversion.sourceTypeKey))
    {
        if (const std::optional<std::string> element =
                ProjectTypeConversion::nativeArrayElementType(conversion.sourceTypeKey))
        {
            const auto terminal = [](std::string_view key) -> std::string_view
            {
                const std::size_t separator = key.find_last_of(".:+");
                return separator == std::string_view::npos ? key : key.substr(separator + 1U);
            };
            const bool readOnly = terminal(conversion.targetTypeKey).starts_with("ReadOnlySpan__g1__");
            auto node =
                makeNode(readOnly ? ProjectOopHirNodeKind::ReadOnlySpanFromArray : ProjectOopHirNodeKind::SpanFromArray,
                         syntax, conversion.targetTypeKey);
            node->elementTypeKey = *element;
            node->children.push_back(std::move(value));
            auto zero = makeNode(ProjectOopHirNodeKind::IntegerConstant, syntax, "builtin:int");
            zero->integerValue = 0;
            node->children.push_back(std::move(zero));
            return node;
        }
    }
    // NS304-T11-F02: a native string view (`StringView`) reuses the StringViewFromString core
    // lowering (UTF-8 base+length). Two children signal the WHOLE string.
    if (conversion.kind == ProjectConversionKind::View && conversion.sourceTypeKey == "builtin:string")
    {
        auto node = makeNode(ProjectOopHirNodeKind::StringViewFromString, syntax, conversion.targetTypeKey);
        node->elementTypeKey = "builtin:string";
        node->children.push_back(std::move(value));
        auto zero = makeNode(ProjectOopHirNodeKind::IntegerConstant, syntax, "builtin:int");
        zero->integerValue = 0;
        node->children.push_back(std::move(zero));
        return node;
    }
    auto node = makeNode(ProjectOopHirNodeKind::Conversion, syntax, conversion.targetTypeKey);
    node->conversion = conversion;
    node->children.push_back(std::move(value));
    return node;
}

std::unique_ptr<ProjectOopHirNode> ProjectOopHirModel::wrapCallArgumentBorrow(std::unique_ptr<ProjectOopHirNode> value,
                                                                              const ast::AstNode* argumentSyntax,
                                                                              std::size_t targetMemberOrdinal,
                                                                              std::size_t targetParameterOrdinal,
                                                                              bool& hasOwnedTemporary)
{
    const MethodBorrowBinding* borrow = borrowBinding(argumentSyntax);
    if (borrow == nullptr || borrow->targetMemberOrdinal != targetMemberOrdinal ||
        borrow->targetParameterOrdinal != targetParameterOrdinal)
    {
        return value;
    }

    if (borrow->kind == MethodBorrowKind::FreshOwnedTemporaryToBorrowedParameter)
    {
        return wrapFreshOwnedTemporaryBorrow(std::move(value), argumentSyntax, hasOwnedTemporary);
    }

    auto borrowed = makeNode(ProjectOopHirNodeKind::BorrowValue, argumentSyntax, value->typeKey);
    borrowed->borrowKind = borrow->kind;
    borrowed->localOrdinal = borrow->sourceLocalOrdinal;
    borrowed->parameterOrdinal = borrow->sourceParameterOrdinal;
    borrowed->children.push_back(std::move(value));
    value = std::move(borrowed);

    return value;
}

std::unique_ptr<ProjectOopHirNode>
ProjectOopHirModel::wrapFreshOwnedTemporaryBorrow(std::unique_ptr<ProjectOopHirNode> value,
                                                  const ast::AstNode* argumentSyntax, bool& hasOwnedTemporary)
{
    auto borrowed = makeNode(ProjectOopHirNodeKind::BorrowValue, argumentSyntax, value->typeKey);
    borrowed->borrowKind = MethodBorrowKind::FreshOwnedTemporaryToBorrowedParameter;
    borrowed->children.push_back(std::move(value));
    value = std::move(borrowed);

    // The slot is both the owner and the exactly-once guard. It is initialized only after the
    // fresh expression succeeds; from that point until FullExpressionCleanup finishes, every
    // potentially-throwing nested call sees the synthetic cleanup as active.
    auto temporary = makeNode(ProjectOopHirNodeKind::OwnedTemporaryBorrow, argumentSyntax, value->typeKey);
    temporary->localOrdinal = nextSyntheticLocalOrdinal_++;
    temporary->cleanupRegionOrdinal = nextSyntheticCleanupRegionOrdinal_++;
    temporary->children.push_back(std::move(value));
    hasOwnedTemporary = true;
    return temporary;
}

// EN: Freeze (plan item 118): an object handed to an `owned` parameter (a `new`, a `move`, an owned
//     return) is owned by a hidden slot from its evaluation until the call starts. A later argument that
//     throws, or an exception that leaves the coroutine before the call, destroys it through the slot's
//     cleanup; the call clears the slot right before it runs (booleanValue marks the transfer).
// ES: Congelamiento (elemento 118 del plan): un objeto entregado a un parámetro `owned` (un `new`, un
//     `move`, un retorno owned) es de un slot oculto desde su evaluación hasta que empieza la llamada. Un
//     argumento posterior que lanza, o una excepción que sale de la corrutina antes de la llamada, lo destruye
//     por el cleanup del slot; la llamada limpia el slot justo antes de correr (booleanValue marca la entrega).
std::unique_ptr<ProjectOopHirNode>
ProjectOopHirModel::wrapOwnedArgumentTransfer(std::unique_ptr<ProjectOopHirNode> value,
                                              const ast::AstNode* argumentSyntax, bool ownedParameter,
                                              bool& hasOwnedTemporary)
{
    if (!ownedParameter || value == nullptr || value->kind == ProjectOopHirNodeKind::OwnedTemporaryBorrow ||
        !ownedTransferType(value->typeKey))
    {
        return value;
    }
    auto temporary = makeNode(ProjectOopHirNodeKind::OwnedTemporaryBorrow, argumentSyntax, value->typeKey);
    temporary->localOrdinal = nextSyntheticLocalOrdinal_++;
    temporary->cleanupRegionOrdinal = nextSyntheticCleanupRegionOrdinal_++;
    temporary->booleanValue = true;
    temporary->children.push_back(std::move(value));
    hasOwnedTemporary = true;
    return temporary;
}

bool ProjectOopHirModel::ownedValueParameter(const MethodParameterSymbol& parameter) noexcept
{
    return parameter.ownership == sema::OwnershipKind::Owned && parameter.passKind == ParameterPassKind::Value &&
           !parameter.isParameterPack;
}

bool ProjectOopHirModel::ownedTransferType(std::string_view typeKey) const
{
    if (nameLookup_ == nullptr || !typeKey.starts_with("type:"))
    {
        return false;
    }
    const std::optional<std::size_t> ordinal = nameLookup_->typeOrdinalForIdentity(typeKey.substr(5));
    const NamedTypeDeclaration* type = ordinal.has_value() ? nameLookup_->typeForOrdinal(*ordinal) : nullptr;
    return type != nullptr &&
           (type->kind == NamedTypeDeclarationKind::Class || type->kind == NamedTypeDeclarationKind::Interface);
}

bool ProjectOopHirModel::constructionParameterOwned(std::optional<std::size_t> constructorOrdinal,
                                                    std::size_t parameterIndex) const
{
    if (memberModel_ == nullptr || !constructorOrdinal.has_value() ||
        *constructorOrdinal >= memberModel_->members().size())
    {
        return false;
    }
    const ClassMemberSymbol& constructor = memberModel_->members()[*constructorOrdinal];
    return parameterIndex < constructor.parameters.size() &&
           ownedValueParameter(constructor.parameters[parameterIndex]);
}

// EN: A delegate parameter is owned when its declaration says `owned` (a structural function type has none).
// ES: Un parámetro de delegate es owned cuando su declaración dice `owned` (un tipo función estructural no
//     tiene declaración).
bool ProjectOopHirModel::delegateParameterOwned(std::size_t delegateTypeOrdinal, std::size_t index) const
{
    if (nameLookup_ == nullptr || delegateTypeOrdinal >= nameLookup_->namedTypes().size())
    {
        return false;
    }
    const NamedTypeDeclaration& declaration = nameLookup_->namedTypes()[delegateTypeOrdinal];
    if (declaration.kind != NamedTypeDeclarationKind::Delegate || declaration.syntax == nullptr)
    {
        return false;
    }
    std::size_t position = 0;
    for (const ast::AstNode* child : declaration.syntax->children())
    {
        if (child == nullptr || child->kind() != ast::AstNodeKind::ParameterDeclaration)
        {
            continue;
        }
        if (position++ != index)
        {
            continue;
        }
        const ast::TypeSyntax* type = child->typeSyntax();
        return type != nullptr && type->ownershipQualifier() == ast::OwnershipQualifierSyntaxKind::Owned;
    }
    return false;
}

void ProjectOopHirModel::convertForeignCondition(std::unique_ptr<ProjectOopHirNode>& value, const ast::AstNode* syntax)
{
    if (!value || value->typeKey == "builtin:bool")
    {
        return;
    }
    const auto* binding = expressionType(syntax);
    if (!binding || (!binding->cppForeignCallResult && !binding->cppCOrigin))
    {
        return;
    }
    ProjectImplicitConversion conversion = classifyExpressionConversion(syntax, value->typeKey, "builtin:bool");
    if (!conversion.exists() && binding->cppCOrigin)
    {
        conversion = classifyForeignCallNumericResult(nameLookup_, value->typeKey, "builtin:bool");
    }
    if (conversion.exists() && conversion.kind != ProjectConversionKind::Identity)
    {
        value = wrapImplicitConversion(std::move(value), conversion, syntax);
    }
}

ProjectImplicitConversion ProjectOopHirModel::classifyExpressionConversion(const ast::AstNode* syntax,
                                                                           std::string_view sourceTypeKey,
                                                                           std::string_view targetTypeKey) const
{
    const auto* binding = expressionType(syntax);
    const auto element = ProjectMemberModel::flexibleArrayElementTypeKey(sourceTypeKey);
    if (binding && binding->cppFlexibleArrayMember && binding->cppFlexibleArrayDecaySafe && element &&
        targetTypeKey == *element + "*")
    {
        return {ProjectConversionKind::CFlexibleArrayToPointer, 1, std::string(sourceTypeKey),
                std::string(targetTypeKey), std::nullopt};
    }
    ProjectImplicitConversion conversion =
        classifyImplicit(sourceTypeKey, targetTypeKey, binding ? binding->integerConstant : std::nullopt);
    // L2: a read of C/C++ storage converts as a C/C++ call result does, as in the body model.
    if (!conversion.exists() && binding && (binding->cppForeignCallResult || binding->cppCOrigin))
    {
        conversion = classifyForeignCallNumericResult(nameLookup_, sourceTypeKey, targetTypeKey);
    }
    return conversion;
}

ProjectImplicitConversion
ProjectOopHirModel::classifyImplicit(std::string_view sourceTypeKey, std::string_view targetTypeKey,
                                     std::optional<ProjectIntegerConstant> integerConstant) const
{
    if (inheritanceModel_ != nullptr)
    {
        ProjectImplicitConversion conversion =
            ProjectConversionClassifier(*inheritanceModel_, interfaceModel_, memberModel_)
                .classifyImplicit(sourceTypeKey, targetTypeKey, integerConstant);
        // T19-039: C `_Complex` conversions, as in the body model. / Conversiones C `_Complex`, como en el cuerpo.
        if (!conversion.exists())
        {
            if (auto complex = classifyCComplexConversion(inheritanceModel_, memberModel_, namespaceFunctionModel_,
                                                          sourceTypeKey, targetTypeKey, integerConstant))
            {
                conversion = std::move(*complex);
            }
        }
        // EN: L-078. A literal stored in a `const char*` place (the body model checked the readonly pointee) points at
        //     its static NUL-terminated bytes, as for an argument.
        // ES: L-078. Un literal guardado en un lugar `const char*` (el modelo de cuerpos comprobo el pointee readonly)
        //     apunta a sus bytes estaticos con NUL, como un argumento.
        if (!conversion.exists() && sourceTypeKey == "string-literal" &&
            (targetTypeKey == "builtin:sbyte*" || targetTypeKey == "builtin:byte*"))
        {
            conversion =
                ProjectImplicitConversion{ProjectConversionKind::StringLiteralToCharPointer, 5,
                                          std::string(sourceTypeKey), std::string(targetTypeKey), std::nullopt};
        }
        return conversion;
    }
    return ProjectTypeConversion::classifyImplicit(sourceTypeKey, targetTypeKey, integerConstant,
                                                   isReferenceType(targetTypeKey));
}

std::unique_ptr<ProjectOopHirNode> ProjectOopHirModel::lowerConversionExpression(const ast::AstNode* expression,
                                                                                 std::size_t memberOrdinal, bool,
                                                                                 std::string& error,
                                                                                 const MethodExpressionTypeBinding*,
                                                                                 std::string_view resultType)
{
    if (expression->kind() == ast::AstNodeKind::TypeTestExpression ||
        expression->kind() == ast::AstNodeKind::SafeCastExpression)
    {
        const MethodRuntimeTypeBinding* binding = runtimeTypeBinding(expression);
        if (binding == nullptr)
        {
            error = "Stage 39 runtime type operation lost its semantic binding";
            return nullptr;
        }
        auto operand = lowerExpression(expression->first(), memberOrdinal, false, error);
        if (operand == nullptr)
        {
            return nullptr;
        }
        auto node = makeNode(binding->kind == MethodRuntimeTypeOperationKind::TypeTest
                                 ? ProjectOopHirNodeKind::RuntimeTypeTest
                                 : ProjectOopHirNodeKind::SafeReferenceCast,
                             expression, std::string(resultType));
        node->targetTypeOrdinal = binding->targetTypeOrdinal;
        node->targetIsInterface = binding->targetIsInterface;
        node->children.push_back(std::move(operand));
        return node;
    }

    const MethodRuntimeTypeBinding* runtimeBinding = runtimeTypeBinding(expression);
    if (runtimeBinding != nullptr && runtimeBinding->kind == MethodRuntimeTypeOperationKind::CheckedCast)
    {
        auto operand = lowerExpression(expression->first(), memberOrdinal, false, error);
        if (operand == nullptr)
        {
            return nullptr;
        }
        auto node = makeNode(ProjectOopHirNodeKind::CheckedReferenceCast, expression, std::string(resultType));
        node->targetTypeOrdinal = runtimeBinding->targetTypeOrdinal;
        node->targetIsInterface = runtimeBinding->targetIsInterface;
        node->children.push_back(std::move(operand));
        return node;
    }
    const MethodCallBinding* conversionCall = callBinding(expression);
    if (conversionCall != nullptr && conversionCall->resolution == MethodCallResolutionKind::Resolved &&
        conversionCall->selectedMemberOrdinal.has_value() && memberModel_ != nullptr &&
        *conversionCall->selectedMemberOrdinal < memberModel_->members().size() &&
        memberModel_->members()[*conversionCall->selectedMemberOrdinal].isUserConversion)
    {
        error = "user conversion escaped iterative Stage 34 OOP HIR lowering";
        return nullptr;
    }
    auto operand = lowerExpression(expression->first(), memberOrdinal, false, error);
    if (operand == nullptr)
    {
        return nullptr;
    }
    auto node = makeNode(ProjectOopHirNodeKind::Conversion, expression, std::string(resultType));
    node->children.push_back(std::move(operand));
    return node;
}
} // namespace nativesharp::frontend
