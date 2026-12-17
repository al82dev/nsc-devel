#include "../HirLoweringSupport.h"
#include "HirExpressionStatementMachineTypes.h"

#include "nativesharp/Frontend/ProjectOopHirModel.h"

#include <algorithm>
#include <ranges>
#include <utility>

namespace nativesharp::frontend
{
using internal::AllocatorConstructionFrameStage;
using internal::AllocatorConstructionFrameState;
using internal::IterativeExpressionFrame;
using internal::OrdinaryConstructionFrameStage;
using internal::OrdinaryConstructionFrameState;

bool ProjectOopHirModel::prepareOrdinaryConstructionTail(OrdinaryConstructionFrameState& construction,
                                                         [[maybe_unused]] std::string& error)
{
    if (!appendOrdinaryConstructionDefaults(construction, error))
    {
        return false;
    }
    if (!appendEmptyOrdinaryConstructionPack(construction, error))
    {
        return false;
    }
    construction.node->argumentCount = construction.node->argumentParameterOrdinals.size();
    collectImplicitOrdinaryConstructionFields(construction);
    construction.stage = construction.fieldMemberOrdinals.empty() ? OrdinaryConstructionFrameStage::Ready
                                                                  : OrdinaryConstructionFrameStage::FieldInitializers;
    return appendCppDefaultFieldConstructions(construction, error);
}

// X2-06: the C++ fields without an initializer at the cursor are constructed by default in their place, in
//     declaration order with the initialized ones. / Los campos C++ sin inicializador en el cursor se construyen por
//     defecto, en orden de declaracion con los inicializados.
bool ProjectOopHirModel::appendCppDefaultFieldConstructions(OrdinaryConstructionFrameState& construction,
                                                            std::string& error)
{
    while (construction.stage == OrdinaryConstructionFrameStage::FieldInitializers &&
           construction.nextFieldInitializer < construction.fieldMemberOrdinals.size())
    {
        const std::size_t memberOrdinal = construction.fieldMemberOrdinals[construction.nextFieldInitializer];
        if (!isCppDefaultConstructedField(memberModel_->members()[memberOrdinal]))
        {
            break;
        }
        auto assignment = cppDefaultFieldConstruction(memberOrdinal, error);
        if (assignment == nullptr)
        {
            return false;
        }
        construction.node->children.push_back(std::move(assignment));
        if (++construction.nextFieldInitializer == construction.fieldMemberOrdinals.size())
        {
            construction.stage = OrdinaryConstructionFrameStage::Ready;
        }
    }
    return true;
}

bool ProjectOopHirModel::appendOrdinaryConstructionDefaults(OrdinaryConstructionFrameState& construction,
                                                            [[maybe_unused]] std::string& error)
{
    const ObjectConstructionBinding& binding = *construction.binding;
    if (binding.selectedDefaultArguments.empty())
    {
        return true;
    }
    if (!binding.selectedConstructorMemberOrdinal.has_value() || memberModel_ == nullptr ||
        *binding.selectedConstructorMemberOrdinal >= memberModel_->members().size())
    {
        error = "NSC-LIMIT-020 selected construction has no callable metadata";
        return false;
    }
    const ClassMemberSymbol& selectedConstructor = memberModel_->members()[*binding.selectedConstructorMemberOrdinal];
    for (std::size_t index = 0; index < binding.selectedDefaultArguments.size(); ++index)
    {
        if (index >= binding.selectedDefaultArgumentParameterOrdinals.size())
        {
            error = "selected construction default has no parameter ordinal";
            return false;
        }
        const std::size_t parameterIndex = binding.selectedDefaultArgumentParameterOrdinals[index];
        if (parameterIndex >= selectedConstructor.parameters.size())
        {
            error = "NSC-LIMIT-020 construction default has no parameter";
            return false;
        }
        auto argument = lowerDefaultArgument(binding.selectedDefaultArguments[index],
                                             selectedConstructor.parameters[parameterIndex].typeKey, error);
        if (argument == nullptr)
        {
            return false;
        }
        construction.node->children.push_back(std::move(argument));
        construction.node->argumentParameterOrdinals.push_back(parameterIndex);
    }
    return true;
}

bool ProjectOopHirModel::appendEmptyOrdinaryConstructionPack(OrdinaryConstructionFrameState& construction,
                                                             [[maybe_unused]] std::string& error)
{
    const ObjectConstructionBinding& binding = *construction.binding;
    if (!binding.selectedSynthesizesEmptyParameterPack)
    {
        return true;
    }
    if (!binding.selectedConstructorMemberOrdinal.has_value() || memberModel_ == nullptr ||
        *binding.selectedConstructorMemberOrdinal >= memberModel_->members().size() ||
        !binding.selectedParameterPackOrdinal.has_value())
    {
        error = "T01-F02 empty construction parameter pack has no constructor metadata";
        return false;
    }
    const ClassMemberSymbol& constructor = memberModel_->members()[*binding.selectedConstructorMemberOrdinal];
    const std::size_t parameterIndex = *binding.selectedParameterPackOrdinal;
    if (parameterIndex >= constructor.parameters.size())
    {
        error = "T01-F02 empty construction parameter pack has no parameter";
        return false;
    }
    const std::string& elementType = constructor.parameters[parameterIndex].parameterPackElementTypeKey;
    if (elementType.empty())
    {
        error = "T01-F02 empty construction parameter pack lost its element type";
        return false;
    }
    auto pack = makeNode(ProjectOopHirNodeKind::ParameterPack, construction.node->syntax,
                         constructor.parameters[parameterIndex].typeKey);
    pack->elementTypeKey = elementType;
    construction.node->children.push_back(std::move(pack));
    construction.node->argumentParameterOrdinals.push_back(parameterIndex);
    return true;
}

void ProjectOopHirModel::collectImplicitOrdinaryConstructionFields(OrdinaryConstructionFrameState& construction)
{
    const ObjectConstructionBinding& binding = *construction.binding;
    if (!binding.selectedImplicitDefault || memberModel_ == nullptr)
    {
        return;
    }
    for (const std::size_t typeOrdinal :
         implicitInitializerTypes(binding.targetTypeOrdinal, binding.implicitDefaultBaseConstructorMemberOrdinal))
    {
        for (const std::size_t memberOrdinal : memberModel_->membersOfType(typeOrdinal))
        {
            if (memberOrdinal >= memberModel_->members().size())
            {
                continue;
            }
            const ClassMemberSymbol& field = memberModel_->members()[memberOrdinal];
            if ((field.kind == ClassMemberKind::Field && !field.isStatic && field.syntax != nullptr &&
                 field.syntax->first() != nullptr) ||
                isCppDefaultConstructedField(field)) // X2-06
            {
                construction.fieldMemberOrdinals.push_back(memberOrdinal);
            }
        }
    }
}

bool ProjectOopHirModel::initializeOrdinaryConstructionFrame([[maybe_unused]] IterativeExpressionFrame& frame,
                                                             [[maybe_unused]] std::string& error)
{
    const ObjectConstructionBinding* binding = constructionBinding(frame.syntax);
    if (binding == nullptr || constructionModel_ == nullptr ||
        (binding->resolution != ConstructionResolutionKind::ResolvedExplicit &&
         binding->resolution != ConstructionResolutionKind::ResolvedImplicitDefault))
    {
        error = "Stage 34 requires a resolved Stage 28 object construction";
        return false;
    }
    if (binding->allocatorSelection && binding->allocatorAllocateMemberOrdinal.has_value())
    {
        error = "Stage 34 ordinary construction captured allocator construction";
        return false;
    }

    const bool placement = frame.syntax->kind() == ast::AstNodeKind::PlacementConstructionExpression;
    OrdinaryConstructionFrameState construction;
    construction.binding = binding;
    construction.node =
        makeNode(placement                 ? ProjectOopHirNodeKind::PlacementConstruction
                 : binding->targetIsStruct ? ProjectOopHirNodeKind::ValueConstruction
                                           : ProjectOopHirNodeKind::ObjectConstruction,
                 frame.syntax,
                 (placement && binding->targetIsStruct) || binding->cppHeap ? binding->targetTypeKey + "*"
                                                                            : binding->targetTypeKey);
    construction.node->constructionOrdinal =
        static_cast<std::size_t>(binding - constructionModel_->constructions().data());
    if (placement)
    {
        construction.node->objectLifetimeOwnership = sema::OwnershipKind::Owned;
        construction.node->storageOwnership = sema::OwnershipKind::Borrowed;
    }
    else if (!binding->targetIsStruct)
    {
        construction.node->objectLifetimeOwnership = sema::OwnershipKind::Owned;
        construction.node->storageOwnership = sema::OwnershipKind::Owned;
    }
    // EN: HN1. A C++ object created on the heap is not a value of its type: without a target type, no rule for a C++
    //     value (construction in a destination, cleanup of a temporary) applies to it; MIR lowers it as a pointer.
    // ES: HN1. Un objeto C++ creado en el heap no es un valor de su tipo: sin tipo destino, ninguna regla de un valor
    //     C++ se le aplica; MIR lo baja como un puntero.
    if (binding->cppHeap)
    {
        construction.node->targetTypeOrdinal.reset();
    }
    else
    {
        construction.node->targetTypeOrdinal = binding->targetTypeOrdinal;
    }
    construction.node->memberOrdinal = binding->selectedConstructorMemberOrdinal.has_value()
                                           ? binding->selectedConstructorMemberOrdinal
                                           : binding->implicitDefaultBaseConstructorMemberOrdinal;
    construction.node->argumentCount = 0U;
    if (placement)
    {
        construction.stage = OrdinaryConstructionFrameStage::Storage;
    }
    else if (!frame.syntax->children().empty())
    {
        construction.stage = OrdinaryConstructionFrameStage::Arguments;
    }
    else if (!prepareOrdinaryConstructionTail(construction, error))
    {
        return false;
    }
    frame.ordinaryConstruction.emplace(std::move(construction));
    return true;
}

bool ProjectOopHirModel::nextOrdinaryConstructionChild(const OrdinaryConstructionFrameState& construction,
                                                       const ast::AstNode*& syntax, bool& addressContext) const
{
    addressContext = false;
    if (construction.stage == OrdinaryConstructionFrameStage::Storage)
    {
        syntax = construction.node->syntax->first();
        return true;
    }
    if (construction.stage == OrdinaryConstructionFrameStage::Arguments &&
        construction.nextArgument < construction.node->syntax->children().size())
    {
        syntax = construction.node->syntax->children()[construction.nextArgument];
        addressContext = std::ranges::find(construction.binding->selectedPlaceReferenceArgumentOrdinals,
                                           construction.nextArgument) !=
                         construction.binding->selectedPlaceReferenceArgumentOrdinals.end();
        return true;
    }
    if (construction.stage != OrdinaryConstructionFrameStage::FieldInitializers ||
        construction.nextFieldInitializer >= construction.fieldMemberOrdinals.size() || memberModel_ == nullptr)
    {
        return false;
    }
    const std::size_t memberOrdinal = construction.fieldMemberOrdinals[construction.nextFieldInitializer];
    if (memberOrdinal >= memberModel_->members().size())
    {
        return false;
    }
    const ClassMemberSymbol& field = memberModel_->members()[memberOrdinal];
    syntax = field.syntax->first();
    return true;
}

bool ProjectOopHirModel::acceptOrdinaryConstructionChild(OrdinaryConstructionFrameState& construction,
                                                         std::unique_ptr<ProjectOopHirNode> child,
                                                         [[maybe_unused]] std::string& error)
{
    if (construction.stage == OrdinaryConstructionFrameStage::Storage)
    {
        construction.node->children.push_back(std::move(child));
        if (!construction.node->syntax->children().empty())
        {
            construction.stage = OrdinaryConstructionFrameStage::Arguments;
            return true;
        }
        return prepareOrdinaryConstructionTail(construction, error);
    }
    if (construction.stage == OrdinaryConstructionFrameStage::Arguments)
    {
        return acceptOrdinaryConstructionArgument(construction, std::move(child), error);
    }
    if (construction.stage == OrdinaryConstructionFrameStage::FieldInitializers)
    {
        return acceptOrdinaryConstructionFieldInitializer(construction, std::move(child), error);
    }
    error = "Stage 34 ordinary-construction frame accepted an unexpected child";
    return false;
}

bool ProjectOopHirModel::acceptOrdinaryConstructionArgument(OrdinaryConstructionFrameState& construction,
                                                            std::unique_ptr<ProjectOopHirNode> child,
                                                            [[maybe_unused]] std::string& error)
{
    const std::size_t index = construction.nextArgument++;
    const ast::AstNode* argumentSyntax = construction.node->syntax->children()[index];
    if (index < construction.binding->selectedConversions.size() &&
        construction.binding->selectedConversions[index].kind != ProjectConversionKind::Identity)
    {
        child =
            wrapImplicitConversion(std::move(child), construction.binding->selectedConversions[index], argumentSyntax);
    }
    if (index >= construction.binding->selectedArgumentParameterOrdinals.size())
    {
        error = "named construction argument has no selected parameter ordinal";
        return false;
    }
    const std::size_t parameterIndex = construction.binding->selectedArgumentParameterOrdinals[index];
    const bool packElement = index < construction.binding->selectedParameterPackElements.size() &&
                             construction.binding->selectedParameterPackElements[index];
    if (packElement)
    {
        if (!appendOrdinaryConstructionPackElement(construction, std::move(child), argumentSyntax, parameterIndex,
                                                   error))
        {
            return false;
        }
    }
    else
    {
        if (std::ranges::find(construction.binding->selectedFullExpressionBorrowArgumentOrdinals, index) !=
            construction.binding->selectedFullExpressionBorrowArgumentOrdinals.end())
        {
            child = wrapFreshOwnedTemporaryBorrow(std::move(child), argumentSyntax, construction.hasOwnedTemporary);
        }
        child = wrapOwnedArgumentTransfer(
            std::move(child), argumentSyntax,
            constructionParameterOwned(construction.binding->selectedConstructorMemberOrdinal, parameterIndex),
            construction.hasOwnedTemporary);
        child = materializeCppConstructionReferenceArgument(
            std::move(child), argumentSyntax, construction.binding->selectedConstructorMemberOrdinal, parameterIndex,
            std::ranges::find(construction.binding->selectedPlaceReferenceArgumentOrdinals, index) !=
                construction.binding->selectedPlaceReferenceArgumentOrdinals.end());
        construction.node->children.push_back(std::move(child));
        construction.node->argumentParameterOrdinals.push_back(parameterIndex);
    }
    if (construction.nextArgument == construction.node->syntax->children().size())
    {
        return prepareOrdinaryConstructionTail(construction, error);
    }
    return true;
}

std::unique_ptr<ProjectOopHirNode> ProjectOopHirModel::materializeCppConstructionReferenceArgument(
    std::unique_ptr<ProjectOopHirNode> child, const ast::AstNode* argumentSyntax,
    std::optional<std::size_t> constructorOrdinal, std::size_t parameterIndex, bool placeReference) const
{
    // EN: T19-007. A value for a C++ constructor's `T&&` parameter is materialized in a temporary whose
    //     address the constructor receives, as C++ binds a prvalue.
    // ES: T19-007. Un valor para un parametro `T&&` de un constructor C++ se materializa en un temporal cuya
    //     direccion recibe el constructor, como C++ enlaza un prvalue.
    if (memberModel_ == nullptr || !constructorOrdinal.has_value() ||
        *constructorOrdinal >= memberModel_->members().size() ||
        parameterIndex >= memberModel_->members()[*constructorOrdinal].parameters.size())
    {
        return child;
    }
    const MethodParameterSymbol& parameter = memberModel_->members()[*constructorOrdinal].parameters[parameterIndex];
    if (placeReference)
    {
        auto address = makeNode(ProjectOopHirNodeKind::AddressValue, argumentSyntax, parameter.typeKey);
        address->children.push_back(std::move(child));
        return address;
    }
    // X1-04/STL: also a value for a `const T&` whose T is not a C++ record. / Tambien un valor para un
    //     `const T&` cuyo T no es un record C++.
    const bool constReferenceValue = parameter.cppConstReference && !parameter.pointeeTypeKey.empty() &&
                                     !parameter.pointeeTypeKey.starts_with("type:");
    // EN: T3. A C++ record argument the analysis bound to a `const T&` by value (its type is the referent,
    //     not the parameter's pointer) is materialized the same way.
    const bool constReferenceRecord = parameter.cppConstReference && parameter.pointeeTypeKey.starts_with("type:") &&
                                      child->typeKey == parameter.pointeeTypeKey;
    // L-091: a prvalue C++ record bound to a NativeSharp constructor's `in` parameter is materialized the same way.
    const bool inTemporaryRecord = parameter.passKind == ParameterPassKind::In && !parameter.cppConstReference &&
                                   !parameter.cppRvalueReference && parameter.pointeeTypeKey.starts_with("type:") &&
                                   child->typeKey == parameter.pointeeTypeKey;
    if ((!parameter.cppRvalueReference && !constReferenceValue && !constReferenceRecord && !inTemporaryRecord) ||
        parameter.isParameterPack || argumentSyntax->auxiliaryText().starts_with("pass:"))
    {
        return child;
    }
    auto temporary =
        makeNode(ProjectOopHirNodeKind::TemporaryAddress, argumentSyntax, std::string(parameter.pointeeTypeKey));
    temporary->elementTypeKey = parameter.pointeeTypeKey;
    temporary->children.push_back(std::move(child));
    return temporary;
}

bool ProjectOopHirModel::appendOrdinaryConstructionPackElement(OrdinaryConstructionFrameState& construction,
                                                               std::unique_ptr<ProjectOopHirNode> child,
                                                               const ast::AstNode* argumentSyntax,
                                                               std::size_t parameterIndex,
                                                               [[maybe_unused]] std::string& error)
{
    if (!construction.binding->selectedConstructorMemberOrdinal.has_value() || memberModel_ == nullptr ||
        *construction.binding->selectedConstructorMemberOrdinal >= memberModel_->members().size())
    {
        error = "T01-F02 construction parameter pack has no constructor metadata";
        return false;
    }
    const ClassMemberSymbol& constructor =
        memberModel_->members()[*construction.binding->selectedConstructorMemberOrdinal];
    if (parameterIndex >= constructor.parameters.size())
    {
        error = "T01-F02 construction parameter pack has no parameter";
        return false;
    }
    const std::string& elementType = constructor.parameters[parameterIndex].parameterPackElementTypeKey;
    if (elementType.empty())
    {
        error = "T01-F02 construction parameter pack lost its element type";
        return false;
    }
    if (!construction.expandedPackChildIndex.has_value())
    {
        auto pack = makeNode(ProjectOopHirNodeKind::ParameterPack, argumentSyntax,
                             constructor.parameters[parameterIndex].typeKey);
        pack->elementTypeKey = elementType;
        construction.expandedPackChildIndex = construction.node->children.size();
        construction.node->children.push_back(std::move(pack));
        construction.node->argumentParameterOrdinals.push_back(parameterIndex);
    }
    construction.node->children[*construction.expandedPackChildIndex]->children.push_back(std::move(child));
    return true;
}

bool ProjectOopHirModel::acceptOrdinaryConstructionFieldInitializer(OrdinaryConstructionFrameState& construction,
                                                                    std::unique_ptr<ProjectOopHirNode> child,
                                                                    [[maybe_unused]] std::string& error)
{
    if (memberModel_ == nullptr || inheritanceModel_ == nullptr ||
        construction.nextFieldInitializer >= construction.fieldMemberOrdinals.size())
    {
        error = "Stage 37 cannot lower an invalid instance field initializer";
        return false;
    }
    const std::size_t fieldMemberOrdinal = construction.fieldMemberOrdinals[construction.nextFieldInitializer++];
    if (fieldMemberOrdinal >= memberModel_->members().size())
    {
        error = "Stage 37 cannot lower an invalid instance field initializer";
        return false;
    }
    const ClassMemberSymbol& field = memberModel_->members()[fieldMemberOrdinal];
    if (field.kind != ClassMemberKind::Field || field.isStatic || field.syntax == nullptr ||
        field.syntax->first() == nullptr)
    {
        error = "Stage 37 instance initializer helper received a non-instance field";
        return false;
    }
    // EN: L-067. `null` for a delegate field (`public QuitFn Quit = null;`) was validated by the semantic analysis,
    //     but the delegate types are not part of the numeric conversion table re-read here: the literal is the
    //     field's null value. / `null` para un campo delegado ya lo valido el analisis: el literal es el nulo del
    //     campo.
    if (field.syntax->first()->kind() == ast::AstNodeKind::NullLiteralExpression)
    {
        child->typeKey = field.declaredTypeKey;
    }
    const ProjectImplicitConversion conversion =
        classifyExpressionConversion(field.syntax->first(), child->typeKey, field.declaredTypeKey);
    if (!conversion.exists())
    {
        error = "Stage 37 field initializer lost its validated implicit conversion";
        return false;
    }
    if (conversion.kind != ProjectConversionKind::Identity)
    {
        child = wrapImplicitConversion(std::move(child), conversion, field.syntax->first());
    }
    auto target = makeNode(ProjectOopHirNodeKind::FieldAddress, field.syntax, field.declaredTypeKey);
    target->memberOrdinal = fieldMemberOrdinal;
    target->volatileAccess = field.isVolatile;
    target->children.push_back(makeNode(ProjectOopHirNodeKind::ThisValue, field.syntax,
                                        inheritanceModel_->typeKeyForOrdinal(field.declaringTypeOrdinal)));
    auto assignment = makeNode(ProjectOopHirNodeKind::Assignment, field.syntax, field.declaredTypeKey);
    assignment->operation = lexer::TokenKind::Equal;
    assignment->children.push_back(std::move(target));
    assignment->children.push_back(std::move(child));
    construction.node->children.push_back(std::move(assignment));
    if (construction.nextFieldInitializer == construction.fieldMemberOrdinals.size())
    {
        construction.stage = OrdinaryConstructionFrameStage::Ready;
    }
    return appendCppDefaultFieldConstructions(construction, error); // X2-06
}

std::unique_ptr<ProjectOopHirNode>
ProjectOopHirModel::finishOrdinaryConstructionFrame([[maybe_unused]] IterativeExpressionFrame& frame)
{
    OrdinaryConstructionFrameState& construction = *frame.ordinaryConstruction;
    return wrapFullExpressionCleanup(std::move(construction.node), frame.syntax, construction.hasOwnedTemporary);
}

bool ProjectOopHirModel::initializeAllocatorConstructionFrame([[maybe_unused]] IterativeExpressionFrame& frame,
                                                              [[maybe_unused]] std::string& error)
{
    const ObjectConstructionBinding* binding = constructionBinding(frame.syntax);
    if (binding == nullptr ||
        (binding->resolution != ConstructionResolutionKind::ResolvedExplicit &&
         binding->resolution != ConstructionResolutionKind::ResolvedImplicitDefault) ||
        !binding->allocatorSelection || !binding->allocatorAllocateMemberOrdinal.has_value() ||
        constructionModel_ == nullptr)
    {
        error = "Stage 34 requires a resolved Stage 28 object construction";
        return false;
    }

    AllocatorConstructionFrameState construction;
    construction.binding = binding;
    construction.constructionOrdinal = static_cast<std::size_t>(binding - constructionModel_->constructions().data());
    if (objectLayoutModel_ != nullptr)
    {
        if (binding->targetIsStruct)
        {
            const auto* layout = objectLayoutModel_->structLayoutForType(binding->targetTypeOrdinal);
            if (layout != nullptr)
            {
                construction.computedSize = layout->size;
                construction.computedAlignment = static_cast<std::size_t>(layout->alignment);
            }
        }
        else
        {
            const auto* layout = objectLayoutModel_->layoutForType(binding->targetTypeOrdinal);
            if (layout != nullptr)
            {
                construction.computedSize = layout->size;
                construction.computedAlignment = static_cast<std::size_t>(layout->alignment);
            }
        }
        if (construction.computedAlignment == 0U)
        {
            construction.computedAlignment = 1U;
        }
    }
    const bool trailingConstruction = frame.syntax->auxiliaryText() == "trailing";
    if (trailingConstruction && !frame.syntax->children().empty())
    {
        const MethodExpressionTypeBinding* capacityType = expressionType(frame.syntax->children().back());
        if (capacityType != nullptr && capacityType->integerConstant.has_value())
        {
            construction.computedSize += static_cast<std::size_t>(capacityType->integerConstant->value);
        }
    }
    construction.temporaryOrdinal = nextSyntheticLocalOrdinal_++;
    construction.contextOrdinal = nextSyntheticLocalOrdinal_++;
    construction.receiverSyntax = frame.syntax->first();

    if (inheritanceModel_ != nullptr && nameLookup_ != nullptr)
    {
        construction.allocatorTypeOrdinal = inheritanceModel_->typeOrdinalForTypeKey(binding->allocatorTypeKey);
        if (construction.allocatorTypeOrdinal.has_value() &&
            *construction.allocatorTypeOrdinal < nameLookup_->namedTypes().size())
        {
            construction.allocatorIsStruct =
                nameLookup_->namedTypes()[*construction.allocatorTypeOrdinal].kind == NamedTypeDeclarationKind::Struct;
        }
    }

    const std::size_t argumentCount = frame.syntax->children().size() - (trailingConstruction ? 1U : 0U);
    construction.argumentSyntaxes.assign(frame.syntax->children().begin(),
                                         frame.syntax->children().begin() + argumentCount);
    construction.arguments.reserve(argumentCount);
    construction.argumentParameterOrdinals.reserve(argumentCount);
    frame.allocatorConstruction.emplace(std::move(construction));
    return true;
}

bool ProjectOopHirModel::nextAllocatorConstructionChild(const AllocatorConstructionFrameState& construction,
                                                        const ast::AstNode*& syntax, bool& addressContext)
{
    if (construction.stage == AllocatorConstructionFrameStage::Receiver)
    {
        syntax = construction.receiverSyntax;
        addressContext = construction.allocatorIsStruct;
        return true;
    }
    if (construction.stage != AllocatorConstructionFrameStage::Arguments ||
        construction.nextArgument >= construction.argumentSyntaxes.size())
    {
        return false;
    }
    syntax = construction.argumentSyntaxes[construction.nextArgument];
    addressContext =
        std::ranges::find(construction.binding->selectedPlaceReferenceArgumentOrdinals, construction.nextArgument) !=
        construction.binding->selectedPlaceReferenceArgumentOrdinals.end();
    return true;
}

bool ProjectOopHirModel::acceptAllocatorConstructionChild(AllocatorConstructionFrameState& construction,
                                                          std::unique_ptr<ProjectOopHirNode> child,
                                                          [[maybe_unused]] std::string& error)
{
    if (construction.stage == AllocatorConstructionFrameStage::Receiver)
    {
        construction.receiver = std::move(child);
        construction.stage = construction.argumentSyntaxes.empty() ? AllocatorConstructionFrameStage::Ready
                                                                   : AllocatorConstructionFrameStage::Arguments;
        return true;
    }
    const std::size_t index = construction.nextArgument++;
    if (index < construction.binding->selectedConversions.size() &&
        construction.binding->selectedConversions[index].kind != ProjectConversionKind::Identity)
    {
        child = wrapImplicitConversion(std::move(child), construction.binding->selectedConversions[index],
                                       construction.argumentSyntaxes[index]);
    }
    if (index >= construction.binding->selectedArgumentParameterOrdinals.size())
    {
        error = "named construction argument has no selected parameter ordinal";
        return false;
    }
    // EN: T8. As for an ordinary construction, a value for a C++ constructor's `const T&` or `T&&` parameter is
    //     materialized, and the constructor placed in the allocator's storage receives its address.
    child = materializeCppConstructionReferenceArgument(
        std::move(child), construction.argumentSyntaxes[index], construction.binding->selectedConstructorMemberOrdinal,
        construction.binding->selectedArgumentParameterOrdinals[index],
        std::ranges::find(construction.binding->selectedPlaceReferenceArgumentOrdinals, index) !=
            construction.binding->selectedPlaceReferenceArgumentOrdinals.end());
    construction.arguments.push_back(std::move(child));
    construction.argumentParameterOrdinals.push_back(construction.binding->selectedArgumentParameterOrdinals[index]);
    if (construction.nextArgument == construction.argumentSyntaxes.size())
    {
        construction.stage = AllocatorConstructionFrameStage::Ready;
    }
    return true;
}

std::unique_ptr<ProjectOopHirNode>
ProjectOopHirModel::finishAllocatorConstructionFrame([[maybe_unused]] IterativeExpressionFrame& frame,
                                                     [[maybe_unused]] std::string& error)
{
    AllocatorConstructionFrameState& construction = *frame.allocatorConstruction;
    return finishAllocatorConstructionExpression(
        frame.syntax, *construction.binding, construction.constructionOrdinal, construction.computedSize,
        construction.computedAlignment, construction.temporaryOrdinal, construction.contextOrdinal,
        construction.allocatorTypeOrdinal, std::move(construction.receiver), std::move(construction.arguments),
        std::move(construction.argumentParameterOrdinals), error);
}
} // namespace nativesharp::frontend
