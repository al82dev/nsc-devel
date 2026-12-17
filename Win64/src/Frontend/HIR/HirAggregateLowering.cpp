#include "HirLoweringSupport.h"
#include "Internal/HirAggregateFrame.h"
#include "nativesharp/Frontend/ProjectMetaprogrammingModel.h"
#include "nativesharp/Target/TargetDataLayout.h"

#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace nativesharp::frontend
{
using internal::HirAggregateFrame;
using internal::HirAggregateSlot;

std::unique_ptr<ProjectOopHirNode> ProjectOopHirModel::lowerDeconstructionSource(const ast::AstNode* bindingSyntax,
                                                                                 const ast::AstNode* sourceSyntax,
                                                                                 std::size_t memberOrdinal,
                                                                                 std::string& error)
{
    const MethodDeconstructionBinding* binding =
        methodBodyModel_ != nullptr ? methodBodyModel_->deconstructionBinding(bindingSyntax) : nullptr;
    if (binding == nullptr)
    {
        error = "T02-F03 deconstruction has no semantic source binding";
        return nullptr;
    }
    if (!binding->selectedMemberOrdinal.has_value())
    {
        return lowerExpression(sourceSyntax, memberOrdinal, false, error);
    }

    auto receiver = lowerReceiver(sourceSyntax, binding->sourceTypeKey, memberOrdinal, error);
    if (receiver == nullptr)
    {
        return nullptr;
    }
    auto call = makeNode(ProjectOopHirNodeKind::InstanceCall, sourceSyntax, binding->tupleTypeKey);
    call->memberOrdinal = *binding->selectedMemberOrdinal;
    call->children.push_back(std::move(receiver));
    return call;
}

// C7 "aggregate initializer". Semantic analysis has already established that the shape is legal
// (see ProjectMethodBodyModel::bindAggregateInitializer); this only has to say WHERE each value
// goes. Nesting is resolved here, against the same StructValueLayout the C header generator emits
// offsets from, so an initializer and a C host cannot disagree about which bytes a field occupies.
bool ProjectOopHirModel::populateTupleAggregateSlots(HirAggregateFrame& frame, std::string& error)
{
    const auto tupleElements = ProjectTypeConversion::tupleElementTypeKeys(frame.targetTypeKey);
    if (objectLayoutModel_ == nullptr || nameLookup_ == nullptr)
    {
        error = "tuple initializer requires the object layout model";
        return false;
    }
    const auto layout = objectLayoutModel_->tupleLayoutForTypeKey(*nameLookup_, frame.targetTypeKey);
    if (!layout.has_value() || layout->offsets.size() != tupleElements->size())
    {
        error = "tuple initializer has no structural layout for '" + frame.targetTypeKey + "'";
        return false;
    }
    for (std::size_t index = 0; index < tupleElements->size(); ++index)
    {
        const auto elementLayout = objectLayoutModel_->valueLayoutForTypeKey(*nameLookup_, (*tupleElements)[index]);
        if (!elementLayout.has_value())
        {
            error = "tuple initializer cannot size element " + std::to_string(index);
            return false;
        }
        frame.slots.push_back(HirAggregateSlot{(*tupleElements)[index],
                                               static_cast<std::uint64_t>(layout->offsets[index]), std::nullopt,
                                               std::nullopt, 0, elementLayout->second, false});
    }
    return true;
}

bool ProjectOopHirModel::populateFixedArrayAggregateSlots(HirAggregateFrame& frame, const std::string& elementTypeKey,
                                                          std::string& error)
{
    const auto count = ProjectMemberModel::fixedArrayCount(frame.targetTypeKey);
    if (objectLayoutModel_ == nullptr || nameLookup_ == nullptr)
    {
        error = "C7 aggregate initializer requires the object layout model";
        return false;
    }
    const auto layout = objectLayoutModel_->valueLayoutForTypeKey(*nameLookup_, elementTypeKey);
    if (!count.has_value() || !layout.has_value() || layout->first == 0)
    {
        error = "C7 aggregate initializer cannot size the element type of '" + frame.targetTypeKey + "'";
        return false;
    }
    for (std::uint64_t index = 0; index < *count; ++index)
    {
        frame.slots.push_back(HirAggregateSlot{elementTypeKey, index * layout->first, std::nullopt, std::nullopt, 0,
                                               layout->second, false});
    }
    return true;
}

bool ProjectOopHirModel::populateStructAggregateSlots(HirAggregateFrame& frame, std::string& error)
{
    if (objectLayoutModel_ == nullptr || inheritanceModel_ == nullptr)
    {
        error = "C7 aggregate initializer requires the object layout model";
        return false;
    }
    const auto typeOrdinal = inheritanceModel_->typeOrdinalForTypeKey(frame.targetTypeKey);
    const StructValueLayout* layout =
        typeOrdinal.has_value() ? objectLayoutModel_->structLayoutForType(*typeOrdinal) : nullptr;
    if (layout == nullptr)
    {
        error = "C7 aggregate initializer has no value layout for '" + frame.targetTypeKey + "'";
        return false;
    }
    for (const ObjectFieldLayout& field : layout->fields)
    {
        const ClassMemberSymbol* member =
            memberModel_ != nullptr && field.memberOrdinal < memberModel_->members().size()
                ? &memberModel_->members()[field.memberOrdinal]
                : nullptr;
        if (member != nullptr && member->isUnnamedBitField)
        {
            continue;
        }
        frame.slots.push_back(HirAggregateSlot{field.typeKey, field.offset, field.bitOffset, field.bitWidth,
                                               field.bitWidth.has_value() ? field.size : 0, field.alignment,
                                               member != nullptr && member->isVolatile});
        if (layout->isUnion)
        {
            break;
        }
    }
    return true;
}

bool ProjectOopHirModel::initializeAggregateFrame(HirAggregateFrame& frame, std::string& error)
{
    const auto tupleElements = ProjectTypeConversion::tupleElementTypeKeys(frame.targetTypeKey);
    const auto elementTypeKey = ProjectMemberModel::fixedArrayElementTypeKey(frame.targetTypeKey);
    const bool slotsReady = tupleElements.has_value() ? populateTupleAggregateSlots(frame, error)
                            : elementTypeKey.has_value()
                                ? populateFixedArrayAggregateSlots(frame, *elementTypeKey, error)
                                : populateStructAggregateSlots(frame, error);
    if (!slotsReady)
    {
        return false;
    }
    frame.binding = methodBodyModel_ != nullptr ? methodBodyModel_->aggregateInitializerBinding(frame.syntax) : nullptr;
    if (frame.binding == nullptr || frame.binding->entries.size() != frame.syntax->children().size())
    {
        error = "T01-F05 aggregate initializer has no semantic element mapping";
        return false;
    }
    if (frame.syntax->kind() == ast::AstNodeKind::WithExpression)
    {
        if (frame.syntax->first() == nullptr)
        {
            error = "T01-F07 with expression has no source value";
            return false;
        }
        error = "Stage 34 aggregate with source escaped iterative lowering";
        return false;
    }
    frame.initialized = true;
    return true;
}

bool ProjectOopHirModel::processAggregateFrame(std::vector<HirAggregateFrame>& pending, std::string& error)
{
    HirAggregateFrame& frame = pending.back();
    if (frame.entryIndex >= frame.binding->entries.size())
    {
        pending.pop_back();
        return true;
    }
    const MethodAggregateInitializerEntryBinding& entry = frame.binding->entries[frame.entryIndex++];
    const ast::AstNode* element = entry.syntax;
    if (entry.spread)
    {
        if (element == nullptr || element->kind() != ast::AstNodeKind::SpreadElementExpression ||
            element->first() == nullptr)
        {
            error = "T01-F05 aggregate spread has no source expression";
            return false;
        }
        const ast::AstNode* sourceSyntax = element->first();
        if (entry.moveSpread && sourceSyntax != nullptr && sourceSyntax->kind() == ast::AstNodeKind::MoveExpression)
        {
            sourceSyntax = sourceSyntax->first();
        }
        (void)sourceSyntax;
        error = "Stage 34 aggregate spread source escaped iterative lowering";
        return false;
    }
    if (entry.targetElementOrdinals.size() != 1U || entry.targetElementOrdinals.front() >= frame.slots.size())
    {
        error = "T01-F05 aggregate value has no unique target element";
        return false;
    }
    const HirAggregateSlot& target = frame.slots[entry.targetElementOrdinals.front()];
    const std::string& slotTypeKey = target.typeKey;
    const std::uint64_t slotOffset = frame.baseOffset + target.offset;
    if (element->kind() == ast::AstNodeKind::AggregateInitializerExpression)
    {
        HirAggregateFrame child;
        child.syntax = element;
        child.targetTypeKey = slotTypeKey;
        child.baseOffset = slotOffset;
        pending.push_back(std::move(child));
        return true;
    }
    (void)slotOffset;
    error = "Stage 34 aggregate value escaped iterative lowering";
    return false;
}

bool ProjectOopHirModel::appendAggregateElements(const ast::AstNode* syntax, const std::string& targetTypeKey,
                                                 std::uint64_t baseOffset, std::size_t memberOrdinal,
                                                 std::vector<std::unique_ptr<ProjectOopHirNode>>& elements,
                                                 std::string& error)
{
    (void)memberOrdinal;
    (void)elements;

    // Per-element type and offset, for the two aggregate shapes the language has.
    HirAggregateFrame root;
    root.syntax = syntax;
    root.targetTypeKey = targetTypeKey;
    root.baseOffset = baseOffset;
    std::vector<HirAggregateFrame> pending;
    pending.push_back(std::move(root));
    while (!pending.empty())
    {
        HirAggregateFrame& frame = pending.back();
        if (!frame.initialized && !initializeAggregateFrame(frame, error))
        {
            return false;
        }
        if (!processAggregateFrame(pending, error))
        {
            return false;
        }
    }
    return true;
}

// C8 "type root", struct half: flattens a struct into its SCALAR LEAVES -- one AggregateElement
// per primitive field, with nested structs and fixed arrays expanded in place and their absolute
// byte offsets computed here. Padding bytes are deliberately not leaves: a struct that crossed a C
// boundary carries whatever the other side left in its padding, so comparing or hashing those
// bytes would make two equal values disagree.
//
// The contract these leaves define, and the reason it is stated in exactly one place: the
// synthesized Equals is BIT equality of the fields, and the synthesized GetHashCode mixes the
// same bits. That keeps the two in agreement by construction -- which a "compare floats with
// fcmp, hash their bits" pairing would not, since +0.0 and -0.0 compare equal but hash apart, and
// a NaN would never equal itself while hashing identically. Anything wanting other semantics --
// value comparison of a string field, deep comparison through a reference -- declares its own
// Equals and GetHashCode, and the compiler then steps aside entirely.
bool ProjectOopHirModel::appendAggregateLeaves(const std::string& typeKey, std::uint64_t baseOffset,
                                               const ast::AstNode* syntax,
                                               std::vector<std::unique_ptr<ProjectOopHirNode>>& leaves,
                                               std::string& error)
{
    // A record explicitly deriving both equality and hashing uses the same
    // selected fields for both operations. Ordinary struct comparison keeps
    // its existing physical-field semantics.
    std::optional<std::size_t> derivedTypeOrdinal;
    if (metaprogrammingModel_ != nullptr && inheritanceModel_ != nullptr)
    {
        const auto ordinal = inheritanceModel_->typeOrdinalForTypeKey(typeKey);
        bool equality = false;
        bool hash = false;
        for (const StaticDeriveInfo& derive : metaprogrammingModel_->derives())
        {
            if (ordinal.has_value() && derive.typeOrdinal == *ordinal)
            {
                equality = equality || derive.traitName == "Equality";
                hash = hash || derive.traitName == "Hash";
            }
        }
        if (equality && hash)
        {
            derivedTypeOrdinal = ordinal;
        }
    }
    std::vector<std::pair<std::string, std::uint64_t>> pending;
    pending.emplace_back(typeKey, baseOffset);
    while (!pending.empty())
    {
        auto [currentTypeKey, currentBaseOffset] = std::move(pending.back());
        pending.pop_back();
        const std::optional<std::string> elementTypeKey = ProjectMemberModel::fixedArrayElementTypeKey(currentTypeKey);
        if (elementTypeKey.has_value())
        {
            const std::optional<std::uint64_t> count = ProjectMemberModel::fixedArrayCount(currentTypeKey);
            if (objectLayoutModel_ == nullptr || nameLookup_ == nullptr || !count.has_value())
            {
                error = "C8 cannot expand fixed-array field '" + currentTypeKey + "'";
                return false;
            }
            const auto stride = objectLayoutModel_->valueLayoutForTypeKey(*nameLookup_, *elementTypeKey);
            if (!stride.has_value() || stride->first == 0)
            {
                error = "C8 cannot size fixed-array element '" + *elementTypeKey + "'";
                return false;
            }
            for (std::uint64_t remaining = *count; remaining > 0; --remaining)
            {
                pending.emplace_back(*elementTypeKey, currentBaseOffset + (remaining - 1U) * stride->first);
            }
            continue;
        }

        if (isStructValueType(currentTypeKey))
        {
            if (objectLayoutModel_ == nullptr || inheritanceModel_ == nullptr)
            {
                error = "C8 struct root member requires the object layout model";
                return false;
            }
            const std::optional<std::size_t> typeOrdinal = inheritanceModel_->typeOrdinalForTypeKey(currentTypeKey);
            const StructValueLayout* layout =
                typeOrdinal.has_value() ? objectLayoutModel_->structLayoutForType(*typeOrdinal) : nullptr;
            if (layout == nullptr)
            {
                error = "C8 struct root member has no value layout for '" + currentTypeKey + "'";
                return false;
            }
            for (std::size_t remaining = layout->fields.size(); remaining > 0; --remaining)
            {
                const ObjectFieldLayout& field = layout->fields[remaining - 1U];
                bool ignored = false;
                if (derivedTypeOrdinal.has_value() && typeOrdinal == derivedTypeOrdinal &&
                    currentBaseOffset == baseOffset)
                {
                    for (const StaticAttributeInfo& attribute : metaprogrammingModel_->attributes())
                    {
                        if (attribute.memberOrdinal == field.memberOrdinal &&
                            (attribute.identity == "NativeSharp.DeriveIgnore" ||
                             attribute.identity.ends_with(".DeriveIgnore")))
                        {
                            ignored = true;
                            break;
                        }
                    }
                }
                if (ignored)
                {
                    continue;
                }
                pending.emplace_back(field.typeKey, currentBaseOffset + field.offset);
            }
            continue;
        }

        auto leaf = makeNode(ProjectOopHirNodeKind::AggregateElement, syntax, currentTypeKey);
        leaf->integerValue = currentBaseOffset;
        leaves.push_back(std::move(leaf));
    }
    return true;
}

std::unique_ptr<ProjectOopHirNode>
ProjectOopHirModel::finishCollectionBuilderExpression(const ast::AstNode* expression, const MethodCoreBinding& core,
                                                      std::size_t temporaryOrdinal,
                                                      std::vector<std::unique_ptr<ProjectOopHirNode>> elements)
{
    const std::string& temporaryTypeKey = core.resultTypeKey;
    auto block = makeNode(ProjectOopHirNodeKind::BlockExpression, expression, core.resultTypeKey);
    auto create = makeNode(ProjectOopHirNodeKind::StaticCall, expression, temporaryTypeKey);
    create->memberOrdinal = core.builderMemberOrdinals[0];
    auto declaration = makeNode(ProjectOopHirNodeKind::LocalDeclaration, expression, temporaryTypeKey);
    declaration->localOrdinal = temporaryOrdinal;
    declaration->stringValue = "builder";
    declaration->children.push_back(std::move(create));
    block->children.push_back(std::move(declaration));

    for (std::size_t index = 0; index < elements.size(); ++index)
    {
        const ast::AstNode* child = expression->children()[index];
        auto add = makeNode(ProjectOopHirNodeKind::InstanceCall, child, "builtin:void");
        add->memberOrdinal = core.builderMemberOrdinals[1];
        auto receiver = makeNode(ProjectOopHirNodeKind::LocalAddress, expression, temporaryTypeKey + "*");
        receiver->localOrdinal = temporaryOrdinal;
        add->children.push_back(std::move(receiver));
        if (memberModel_ != nullptr && core.builderMemberOrdinals[1] < memberModel_->members().size())
        {
            const auto& addMember = memberModel_->members()[core.builderMemberOrdinals[1]];
            if (addMember.parameters.size() == 1U)
            {
                const ProjectImplicitConversion conversion =
                    classifyExpressionConversion(child, elements[index]->typeKey, addMember.parameters[0].typeKey);
                if (conversion.exists() && conversion.kind != ProjectConversionKind::Identity)
                {
                    elements[index] = wrapImplicitConversion(std::move(elements[index]), conversion, child);
                }
            }
        }
        add->children.push_back(std::move(elements[index]));
        auto statement = makeNode(ProjectOopHirNodeKind::ExpressionStatement, child, "builtin:void");
        statement->children.push_back(std::move(add));
        block->children.push_back(std::move(statement));
    }

    auto toCollection = makeNode(ProjectOopHirNodeKind::InstanceCall, expression, core.resultTypeKey);
    toCollection->memberOrdinal = core.builderMemberOrdinals[2];
    auto receiver = makeNode(ProjectOopHirNodeKind::LocalAddress, expression, temporaryTypeKey + "*");
    receiver->localOrdinal = temporaryOrdinal;
    toCollection->children.push_back(std::move(receiver));
    block->children.push_back(std::move(toCollection));
    return block;
}

std::unique_ptr<ProjectOopHirNode> ProjectOopHirModel::lowerStackAllocationExpression(const ast::AstNode* expression,
                                                                                      std::size_t memberOrdinal,
                                                                                      bool addressContext,
                                                                                      std::string& error)
{
    const MethodCoreBinding* core = coreBinding(expression);
    if (core == nullptr || core->kind != MethodCoreOperationKind::StackAllocation)
    {
        error = "CC1 stackalloc reached OOP lowering without its resolved element type";
        return nullptr;
    }
    if (addressContext)
    {
        error = "CC1 stackalloc yields a pointer value, not addressable storage";
        return nullptr;
    }
    auto count = lowerExpression(expression->first(), memberOrdinal, false, error);
    if (count == nullptr)
    {
        return nullptr;
    }

    // =================================================================================
    // ID 123 (3/3). QUE LA RESERVA QUEPA.
    //
    // Esta comprobacion vive AQUI y no en el modelo semantico porque necesita el TAMANO
    // DEL ELEMENTO, y aquel corre antes que ProjectObjectLayoutModel -- lo dice el
    // comentario de SizeofConstant en ProjectMethodBodyModel.h. El tamano se lo pregunta
    // al MISMO servicio del que salen `sizeof`, el stride de un arreglo y el offset de un
    // campo: ni una tabla de tamanos nueva.
    //
    // SOLO CUANDO EL CONTADOR ES CONSTANTE. Con un contador en tiempo de ejecucion no hay
    // nada que decidir en compilacion, y este lenguaje no promete comprobar la pila.
    //
    // NO SE MULTIPLICA NUNCA, y esa es la parte que importa. La forma obvia
    //
    //     if (elements * elementSize > kLimit)
    //
    // desborda en 64 bits justo en los casos que quiere atrapar: `stackalloc int[1<<62]`
    // da un producto que envuelve a 0 y pasa la comprobacion. Dividiendo el limite entre
    // el tamano, la comparacion es exacta para todo `elements` de 64 bits y el
    // desbordamiento del producto deja de existir por construccion, en vez de vigilarse
    // aparte. Por eso las dos ultimas comprobaciones del ID 123 son UNA sola.
    //
    // EL LIMITE, y de donde sale. Nada en el arbol le pasa `/STACK` a `lld-link`
    // (comprobado: cero apariciones en src/Linker/), asi que el PE se queda con la
    // reserva por omision del enlazador, que en Windows x64 es 1 MiB. Una sola reserva de
    // 1 MiB no puede caber ahi -- el marco de la funcion tambien ocupa -- asi que el
    // limite rechaza SOLO lo que falla seguro y no opina sobre lo que quiza quepa. Si
    // algun dia el enlazador recibe un `/STACK` mayor, este numero se mueve con el.
    constexpr std::uint64_t kMaximumStackallocBytes = std::uint64_t{1} << 20;

    if (count->kind == ProjectOopHirNodeKind::IntegerConstant)
    {
        if (objectLayoutModel_ == nullptr || nameLookup_ == nullptr)
        {
            error = "CC1 stackalloc requires the object layout model to size it";
            return nullptr;
        }
        std::optional<std::pair<std::uint64_t, std::uint64_t>> elementLayout =
            objectLayoutModel_->valueLayoutForTypeKey(*nameLookup_, core->elementTypeKey);
        if (!elementLayout.has_value() && core->elementTypeKey == "builtin:decimal")
        {
            const auto decimal = target::TargetDataLayout::WindowsX64().layoutOf(target::BuiltinLayoutKind::Decimal);
            elementLayout = {{decimal.size, decimal.alignment}};
        }
        if (!elementLayout.has_value())
        {
            error = "stackalloc cannot size '" + core->elementTypeKey + "': it has no value layout";
            return nullptr;
        }
        const std::uint64_t elementSize = elementLayout->first;
        const std::uint64_t elements = count->integerValue;
        if (elementSize != 0 && elements > kMaximumStackallocBytes / elementSize)
        {
            error = "stackalloc of " + std::to_string(elements) + " x " + std::to_string(elementSize) +
                    " bytes does not fit on the stack; the "
                    "default reserve is " +
                    std::to_string(kMaximumStackallocBytes) + " bytes -- allocate it on the heap instead";
            return nullptr;
        }
    }

    auto node = makeNode(ProjectOopHirNodeKind::StackAllocation, expression, core->resultTypeKey);
    node->elementTypeKey = core->elementTypeKey;
    node->children.push_back(std::move(count));
    return node;
}

std::unique_ptr<ProjectOopHirNode>
ProjectOopHirModel::lowerNewArrayConstructionExpression(const ast::AstNode* expression, bool addressContext,
                                                        std::string& error)
{
    const MethodCoreBinding* core = coreBinding(expression);
    // CC1 fase 4C -- `new T` escalar. Hasta esta ronda el mensaje de abajo decia que el
    // raw new "remains outside this pipeline", y era cierto: el modelo semantico lo
    // aceptaba y lo tipaba `T*`, y aqui moria. Ahora trae binding y se baja.
    if (core != nullptr && core->kind == MethodCoreOperationKind::RawAllocation)
    {
        if (addressContext)
        {
            error = "CC1 raw allocation yields a pointer value, not addressable storage";
            return nullptr;
        }
        auto node = makeNode(ProjectOopHirNodeKind::RawAllocation, expression, core->resultTypeKey);
        node->elementTypeKey = core->elementTypeKey;
        return node;
    }
    if (core != nullptr && core->kind == MethodCoreOperationKind::CollectionBuilder)
    {
        if (addressContext)
        {
            error = "collection builder result is a value, not addressable storage";
            return nullptr;
        }
        const std::size_t tempOrdinal = nextSyntheticLocalOrdinal_++;
        if (!expression->children().empty())
        {
            error = "Stage 34 collection builder escaped iterative lowering";
            return nullptr;
        }
        return finishCollectionBuilderExpression(expression, *core, tempOrdinal, {});
    }
    if (core == nullptr || (core->kind != MethodCoreOperationKind::ArrayAllocation &&
                            core->kind != MethodCoreOperationKind::RangeArrayAllocation))
    {
        error = "Stage 41 OOP HIR only owns dynamic new T[count]; raw new remains outside this pipeline";
        return nullptr;
    }
    if (addressContext)
    {
        error = "Stage 41 array allocation result is a reference value, not addressable storage";
        return nullptr;
    }
    if (core->kind == MethodCoreOperationKind::RangeArrayAllocation)
    {
        error = expression->first() == nullptr && expression->children().empty()
                    ? "null expression reached Stage 34 OOP HIR"
                    : "Stage 34 range array construction escaped iterative lowering";
        return nullptr;
    }
    // NS304-T09-F05: preserve every materialized segment in source order. A parallel
    // kind vector makes spread position explicit through HIR and MIR.
    bool spreadSeen = false;
    for (const ast::AstNode* child : expression->children())
    {
        if (child != nullptr && child->kind() == ast::AstNodeKind::SpreadElementExpression)
        {
            spreadSeen = true;
            break;
        }
    }
    if (spreadSeen)
    {
        error = "Stage 34 segmented array construction escaped iterative lowering";
        return nullptr;
    }
    const bool inferredInitializer = expression->auxiliaryText() == "inferred-array-initializer";
    if (inferredInitializer)
    {
        if (!expression->children().empty())
        {
            error = "Stage 34 inferred array construction escaped iterative lowering";
            return nullptr;
        }
        auto count = makeNode(ProjectOopHirNodeKind::IntegerConstant, expression, "builtin:int");
        count->integerValue = expression->children().size();
        auto node = makeNode(ProjectOopHirNodeKind::ArrayAllocation, expression, core->resultTypeKey);
        node->elementTypeKey = core->elementTypeKey;
        node->booleanValue = true;
        node->children.push_back(std::move(count));
        return node;
    }
    error = expression->first() == nullptr ? "Stage 34 OOP HIR requires an expression"
                                           : "Stage 34 array construction escaped iterative lowering";
    return nullptr;
}

std::unique_ptr<ProjectOopHirNode> ProjectOopHirModel::lowerArrayConstructionExpression(const ast::AstNode* expression,
                                                                                        std::size_t memberOrdinal,
                                                                                        bool addressContext,
                                                                                        std::string& error)
{
    switch (expression->kind())
    {
    case ast::AstNodeKind::StackallocExpression:
        return lowerStackAllocationExpression(expression, memberOrdinal, addressContext, error);
    case ast::AstNodeKind::NewExpression:
    case ast::AstNodeKind::CollectionExpression:
        return lowerNewArrayConstructionExpression(expression, addressContext, error);
    default:
        error = "non-array construction reached HIR array lowering";
        return nullptr;
    }
}

void ProjectOopHirModel::appendAllocatorPreamble(ProjectOopHirNode& block, const ast::AstNode* expression,
                                                 const ObjectConstructionBinding& binding, std::size_t computedSize,
                                                 std::size_t computedAlignment, std::size_t temporaryOrdinal,
                                                 std::size_t contextOrdinal,
                                                 std::unique_ptr<ProjectOopHirNode> receiver)
{
    const std::string allocatorReceiverTypeKey = receiver->typeKey;
    auto contextDecl = makeNode(ProjectOopHirNodeKind::LocalDeclaration, expression, allocatorReceiverTypeKey);
    contextDecl->localOrdinal = contextOrdinal;
    contextDecl->stringValue = "allocator.context";
    contextDecl->children.push_back(std::move(receiver));
    block.children.push_back(std::move(contextDecl));

    auto contextValue = makeNode(ProjectOopHirNodeKind::LocalValue, expression, allocatorReceiverTypeKey);
    contextValue->localOrdinal = contextOrdinal;
    auto allocate = makeNode(ProjectOopHirNodeKind::InstanceCall, expression, "builtin:byte*");
    allocate->memberOrdinal = *binding.allocatorAllocateMemberOrdinal;
    allocate->children.push_back(std::move(contextValue));
    // EN: Freeze C-08: IAllocator.Allocate(long bytes, int alignment) receives sizeof(T)
    //     and alignof(T), so an over-aligned T is never placed at the allocator's default.
    // ES: Congelamiento C-08: IAllocator.Allocate(long bytes, int alignment) recibe
    //     sizeof(T) y alignof(T); un T sobre-alineado nunca queda en la alineacion por omision.
    auto sizeArg = makeNode(ProjectOopHirNodeKind::IntegerConstant, expression, "builtin:long");
    sizeArg->integerValue = computedSize;
    allocate->children.push_back(std::move(sizeArg));
    auto alignmentArg = makeNode(ProjectOopHirNodeKind::IntegerConstant, expression, "builtin:int");
    alignmentArg->integerValue = computedAlignment;
    allocate->children.push_back(std::move(alignmentArg));
    auto allocationDecl = makeNode(ProjectOopHirNodeKind::LocalDeclaration, expression, "builtin:byte*");
    allocationDecl->localOrdinal = temporaryOrdinal;
    allocationDecl->stringValue = "allocator.bytes";
    allocationDecl->children.push_back(std::move(allocate));
    block.children.push_back(std::move(allocationDecl));
}

std::unique_ptr<ProjectOopHirNode> ProjectOopHirModel::createAllocatorPlacementConstruction(
    const ast::AstNode* expression, const ObjectConstructionBinding& binding, std::size_t constructionOrdinal,
    std::size_t temporaryOrdinal, std::size_t contextOrdinal, std::optional<std::size_t> allocatorTypeOrdinal,
    std::vector<std::unique_ptr<ProjectOopHirNode>> arguments, std::vector<std::size_t> argumentParameterOrdinals)
{
    const bool trailingConstruction = expression->auxiliaryText() == "trailing";
    auto construction = makeNode(ProjectOopHirNodeKind::PlacementConstruction, expression,
                                 (binding.targetIsStruct && !trailingConstruction) ? binding.targetTypeKey + "*"
                                                                                   : binding.targetTypeKey);
    construction->constructionOrdinal = constructionOrdinal;
    construction->objectLifetimeOwnership = sema::OwnershipKind::Owned;
    construction->storageOwnership = sema::OwnershipKind::Owned;
    construction->targetTypeOrdinal = binding.targetTypeOrdinal;
    construction->memberOrdinal = binding.selectedConstructorMemberOrdinal.has_value()
                                      ? binding.selectedConstructorMemberOrdinal
                                      : binding.implicitDefaultBaseConstructorMemberOrdinal;
    construction->allocatorContextLocalOrdinal = contextOrdinal;
    construction->allocatorDeallocateMemberOrdinal = binding.allocatorDeallocateMemberOrdinal;
    construction->allocatorTypeOrdinal = allocatorTypeOrdinal;
    auto storage = makeNode(ProjectOopHirNodeKind::LocalValue, expression, "builtin:byte*");
    storage->localOrdinal = temporaryOrdinal;
    construction->children.push_back(std::move(storage));
    for (auto& argument : arguments)
    {
        construction->children.push_back(std::move(argument));
    }
    construction->argumentParameterOrdinals = std::move(argumentParameterOrdinals);
    construction->argumentCount = construction->argumentParameterOrdinals.size();
    return construction;
}

std::unique_ptr<ProjectOopHirNode> ProjectOopHirModel::createAllocatorThrowsFailure(const ast::AstNode* expression,
                                                                                    std::string& error)
{
    constexpr std::string_view exceptionTypeKey = "type:NativeSharpCore::NativeSharp.Core.AllocationFailureException";
    const std::optional<std::size_t> exceptionType =
        inheritanceModel_ != nullptr ? inheritanceModel_->typeOrdinalForTypeKey(std::string(exceptionTypeKey))
                                     : std::nullopt;
    if (!exceptionType.has_value() || memberModel_ == nullptr)
    {
        error = "NS304-T13-F08 failure:throws cannot resolve AllocationFailureException";
        return nullptr;
    }
    std::optional<std::size_t> createMethod;
    for (const std::size_t memberOrdinal : memberModel_->findMembers(*exceptionType, "Create"))
    {
        if (memberOrdinal >= memberModel_->members().size())
        {
            continue;
        }
        if (!memberModel_->members()[memberOrdinal].isStatic)
        {
            continue;
        }
        createMethod = memberOrdinal;
        break;
    }
    if (!createMethod.has_value())
    {
        error = "NS304-T13-F08 failure:throws cannot resolve AllocationFailureException.Create()";
        return nullptr;
    }
    auto createCall = makeNode(ProjectOopHirNodeKind::StaticCall, expression, std::string(exceptionTypeKey));
    createCall->memberOrdinal = *createMethod;
    auto whenFalse = makeNode(ProjectOopHirNodeKind::Throw, expression, "builtin:never");
    whenFalse->exceptionTypeOrdinal = *exceptionType;
    whenFalse->cleanupContinuationKind = MethodCleanupContinuationKind::Exception;
    const std::size_t retainedDepth =
        activeHirExceptionHandlers_.empty() ? 0U : activeHirExceptionHandlers_.back().retainedCleanupDepth;
    for (std::size_t index = activeHirCleanupRegions_.size(); index > retainedDepth; --index)
    {
        whenFalse->cleanupRegionOrdinals.push_back(activeHirCleanupRegions_[index - 1U]);
    }
    if (!activeHirExceptionHandlers_.empty())
    {
        whenFalse->exceptionTargetRegionOrdinal = activeHirExceptionHandlers_.back().hirRegionOrdinal;
    }
    whenFalse->children.push_back(std::move(createCall));
    return whenFalse;
}

std::unique_ptr<ProjectOopHirNode> ProjectOopHirModel::createAllocatorResultFailure(
    const ast::AstNode* expression, const ObjectConstructionBinding& binding,
    std::unique_ptr<ProjectOopHirNode>& construction, std::string& resultType, std::string& error)
{
    if (!binding.allocatorResultOkFactoryMemberOrdinal.has_value() ||
        !binding.allocatorResultErrorFactoryMemberOrdinal.has_value() || binding.allocatorResultCarrierTypeKey.empty())
    {
        error = "NS304-T13-F08 failure:result cannot resolve Result<T,E> Ok/Error factories";
        return nullptr;
    }
    resultType = binding.allocatorResultCarrierTypeKey;
    auto errorArg = makeNode(ProjectOopHirNodeKind::IntegerConstant, expression, "builtin:int");
    errorArg->integerValue = 0U;
    auto errorCall = makeNode(ProjectOopHirNodeKind::StaticCall, expression, binding.allocatorResultCarrierTypeKey);
    errorCall->memberOrdinal = *binding.allocatorResultErrorFactoryMemberOrdinal;
    errorCall->children.push_back(std::move(errorArg));
    auto okCall = makeNode(ProjectOopHirNodeKind::StaticCall, expression, binding.allocatorResultCarrierTypeKey);
    okCall->memberOrdinal = *binding.allocatorResultOkFactoryMemberOrdinal;
    okCall->children.push_back(std::move(construction));
    construction = std::move(okCall);
    return errorCall;
}

std::unique_ptr<ProjectOopHirNode> ProjectOopHirModel::createAllocatorFailureValue(
    const ast::AstNode* expression, const ObjectConstructionBinding& binding,
    std::unique_ptr<ProjectOopHirNode>& construction, std::string& resultType, std::string& error)
{
    if (binding.allocatorFailureProfile == ProjectAllocatorFailureProfile::Null)
    {
        return makeNode(ProjectOopHirNodeKind::NullConstant, expression, resultType);
    }
    if (binding.allocatorFailureProfile == ProjectAllocatorFailureProfile::Panic)
    {
        auto whenFalse = makeNode(ProjectOopHirNodeKind::Panic, expression, "builtin:never");
        whenFalse->cleanupContinuationKind = MethodCleanupContinuationKind::Exception;
        for (std::size_t index = activeHirCleanupRegions_.size(); index > 0; --index)
        {
            whenFalse->cleanupRegionOrdinals.push_back(activeHirCleanupRegions_[index - 1U]);
        }
        return whenFalse;
    }
    if (binding.allocatorFailureProfile == ProjectAllocatorFailureProfile::Throws)
    {
        return createAllocatorThrowsFailure(expression, error);
    }
    if (binding.allocatorFailureProfile == ProjectAllocatorFailureProfile::Result)
    {
        return createAllocatorResultFailure(expression, binding, construction, resultType, error);
    }
    error = "NS304-T13-F08 allocator failure profile is not implemented yet";
    return nullptr;
}

std::unique_ptr<ProjectOopHirNode> ProjectOopHirModel::finishAllocatorConstructionExpression(
    const ast::AstNode* expression, const ObjectConstructionBinding& binding, std::size_t constructionOrdinal,
    std::size_t computedSize, std::size_t computedAlignment, std::size_t temporaryOrdinal, std::size_t contextOrdinal,
    std::optional<std::size_t> allocatorTypeOrdinal, std::unique_ptr<ProjectOopHirNode> receiver,
    std::vector<std::unique_ptr<ProjectOopHirNode>> arguments, std::vector<std::size_t> argumentParameterOrdinals,
    std::string& error)
{
    auto block = makeNode(ProjectOopHirNodeKind::BlockExpression, expression,
                          binding.allocatorFailureProfile == ProjectAllocatorFailureProfile::Result
                              ? binding.allocatorResultCarrierTypeKey
                              : binding.targetTypeKey);
    appendAllocatorPreamble(*block, expression, binding, computedSize, computedAlignment, temporaryOrdinal,
                            contextOrdinal, std::move(receiver));
    auto construction = createAllocatorPlacementConstruction(expression, binding, constructionOrdinal, temporaryOrdinal,
                                                             contextOrdinal, allocatorTypeOrdinal, std::move(arguments),
                                                             std::move(argumentParameterOrdinals));
    if (binding.allocatorFailureProfile == ProjectAllocatorFailureProfile::None)
    {
        block->children.push_back(std::move(construction));
        return block;
    }

    std::string resultType = construction->typeKey;
    auto bytesValue = makeNode(ProjectOopHirNodeKind::LocalValue, expression, "builtin:byte*");
    bytesValue->localOrdinal = temporaryOrdinal;
    auto nullBytes = makeNode(ProjectOopHirNodeKind::NullConstant, expression, "builtin:byte*");
    auto compare = makeNode(ProjectOopHirNodeKind::Binary, expression, "builtin:bool");
    compare->operation = lexer::TokenKind::BangEqual;
    compare->children.push_back(std::move(bytesValue));
    compare->children.push_back(std::move(nullBytes));
    auto whenFalse = createAllocatorFailureValue(expression, binding, construction, resultType, error);
    if (whenFalse == nullptr)
    {
        return nullptr;
    }

    auto conditional = makeNode(ProjectOopHirNodeKind::Conditional, expression, resultType);
    conditional->children.push_back(std::move(compare));
    conditional->children.push_back(std::move(construction));
    conditional->children.push_back(std::move(whenFalse));
    block->children.push_back(std::move(conditional));
    return block;
}

std::unique_ptr<ProjectOopHirNode> ProjectOopHirModel::lowerObjectConstructionExpression(const ast::AstNode* expression,
                                                                                         std::size_t memberOrdinal,
                                                                                         bool addressContext,
                                                                                         std::string& error)
{
    (void)memberOrdinal;
    const bool placement = expression->kind() == ast::AstNodeKind::PlacementConstructionExpression;
    const ObjectConstructionBinding* binding = constructionBinding(expression);
    if (binding == nullptr || (binding->resolution != ConstructionResolutionKind::ResolvedExplicit &&
                               binding->resolution != ConstructionResolutionKind::ResolvedImplicitDefault))
    {
        error = "Stage 34 requires a resolved Stage 28 object construction";
        return nullptr;
    }
    const auto ordinal = static_cast<std::size_t>(binding - constructionModel_->constructions().data());
    if (binding->allocatorSelection && binding->allocatorAllocateMemberOrdinal.has_value())
    {
        if (addressContext)
        {
            error = "allocator construction result is a value, not addressable storage";
            return nullptr;
        }
        error = "Stage 34 allocator construction escaped iterative lowering";
        return nullptr;
    }
    (void)ordinal;
    error = placement ? "Stage 34 ordinary placement construction escaped iterative lowering"
                      : "Stage 34 ordinary construction escaped iterative lowering";
    return nullptr;
}

std::unique_ptr<ProjectOopHirNode>
ProjectOopHirModel::lowerCppBracedInitializer(const ast::AstNode* expression,
                                              const MethodAggregateInitializerBinding& binding,
                                              std::size_t memberOrdinal, std::string& error)
{
    const auto lowerCppArg = [&](const ast::AstNode* argSyntax, const ProjectImplicitConversion& conv,
                                 const MethodParameterSymbol& param,
                                 bool& hasOwnedTemp) -> std::unique_ptr<ProjectOopHirNode>
    {
        const bool hasConv = conv.exists() && conv.kind != ProjectConversionKind::Identity;
        if (param.passKind == ParameterPassKind::Value)
        {
            auto val = lowerExpression(argSyntax, memberOrdinal, false, error);
            if (val == nullptr)
            {
                return nullptr;
            }
            if (hasConv)
            {
                val = wrapImplicitConversion(std::move(val), conv, argSyntax);
            }
            return val;
        }
        if (!hasConv && isNaturallyAddressable(argSyntax) && !param.cppRvalueReference)
        {
            auto addr = lowerExpression(argSyntax, memberOrdinal, true, error);
            if (addr == nullptr)
            {
                return nullptr;
            }
            auto ptr = makeNode(ProjectOopHirNodeKind::AddressValue, argSyntax, param.typeKey);
            ptr->children.push_back(std::move(addr));
            return ptr;
        }
        auto val = lowerExpression(argSyntax, memberOrdinal, false, error);
        if (val == nullptr)
        {
            return nullptr;
        }
        if (hasConv)
        {
            val = wrapImplicitConversion(std::move(val), conv, argSyntax);
        }
        const bool needsDrop = memberModel_ != nullptr && memberModel_->typeRequiresValueDrop(val->typeKey);
        auto temp =
            makeNode(needsDrop ? ProjectOopHirNodeKind::OwnedTemporaryBorrow : ProjectOopHirNodeKind::TemporaryAddress,
                     argSyntax, val->typeKey);
        temp->elementTypeKey = val->typeKey;
        if (needsDrop)
        {
            temp->localOrdinal = nextSyntheticLocalOrdinal_++;
            temp->cleanupRegionOrdinal = nextSyntheticCleanupRegionOrdinal_++;
            temp->referenceResult = true;
            temp->automaticDestruction = true;
            hasOwnedTemp = true;
        }
        temp->children.push_back(std::move(val));
        return temp;
    };

    if (binding.cppKind == CppBracedInitKind::DefaultConstruct)
    {
        auto node = makeNode(ProjectOopHirNodeKind::ValueConstruction, expression, binding.targetTypeKey);
        node->targetTypeOrdinal = binding.cppTargetTypeOrdinal;
        node->memberOrdinal = binding.cppConstructorOrdinal;
        node->argumentCount = 0;
        return node;
    }

    if (binding.cppKind == CppBracedInitKind::SingleValueUnwrap)
    {
        if (binding.cppElements.empty() || binding.cppElements[0].valueSyntax == nullptr)
        {
            error = "C++ single-element braced initializer is missing its value";
            return nullptr;
        }
        const auto& elem = binding.cppElements[0];
        auto val = lowerExpression(elem.valueSyntax, memberOrdinal, false, error);
        if (val == nullptr)
        {
            return nullptr;
        }
        if (elem.valueConversion.exists() && elem.valueConversion.kind != ProjectConversionKind::Identity)
        {
            val = wrapImplicitConversion(std::move(val), elem.valueConversion, elem.valueSyntax);
        }
        return val;
    }

    if (binding.cppKind == CppBracedInitKind::DirectConstruct)
    {
        if (!binding.cppConstructorOrdinal.has_value() || memberModel_ == nullptr ||
            *binding.cppConstructorOrdinal >= memberModel_->members().size())
        {
            error = "C++ direct braced construction is missing its constructor";
            return nullptr;
        }
        const ClassMemberSymbol& ctor = memberModel_->members()[*binding.cppConstructorOrdinal];
        auto node = makeNode(ProjectOopHirNodeKind::ValueConstruction, expression, binding.targetTypeKey);
        node->targetTypeOrdinal = binding.cppTargetTypeOrdinal;
        node->memberOrdinal = binding.cppConstructorOrdinal;
        node->argumentCount = binding.cppElements.size();
        bool hasOwnedTemp = false;
        for (std::size_t i = 0; i < binding.cppElements.size(); ++i)
        {
            const auto& elem = binding.cppElements[i];
            auto arg = lowerCppArg(elem.valueSyntax, elem.valueConversion, ctor.parameters[i], hasOwnedTemp);
            if (arg == nullptr)
            {
                return nullptr;
            }
            node->argumentParameterOrdinals.push_back(i);
            node->argumentTypeKeys.push_back(ctor.parameters[i].typeKey);
            node->children.push_back(std::move(arg));
        }
        return wrapFullExpressionCleanup(std::move(node), expression, hasOwnedTemp);
    }

    // Container population: ArrayElements, MapEntries, SequenceInsert.
    if (!binding.cppConstructorOrdinal.has_value() || memberModel_ == nullptr)
    {
        error = "C++ container braced initializer is missing its default constructor";
        return nullptr;
    }
    const std::size_t tmpLocal = nextSyntheticLocalOrdinal_++;
    auto block = makeNode(ProjectOopHirNodeKind::BlockExpression, expression, binding.targetTypeKey);
    block->targetTypeOrdinal = binding.cppTargetTypeOrdinal;

    auto defaultCtor = makeNode(ProjectOopHirNodeKind::ValueConstruction, expression, binding.targetTypeKey);
    defaultCtor->targetTypeOrdinal = binding.cppTargetTypeOrdinal;
    defaultCtor->memberOrdinal = binding.cppConstructorOrdinal;
    defaultCtor->argumentCount = 0;

    auto decl = makeNode(ProjectOopHirNodeKind::LocalDeclaration, expression, binding.targetTypeKey);
    decl->localOrdinal = tmpLocal;
    decl->stringValue = "$cpp_braced_init";
    decl->children.push_back(std::move(defaultCtor));
    block->children.push_back(std::move(decl));

    const auto emitSlotAssign = [&](std::unique_ptr<ProjectOopHirNode> slotExpr,
                                    const CppBracedInitElementBinding& elem,
                                    bool& hasOwnedTemp) -> std::unique_ptr<ProjectOopHirNode>
    {
        if (elem.assignFunctionOrdinal.has_value() && namespaceFunctionModel_ != nullptr &&
            *elem.assignFunctionOrdinal < namespaceFunctionModel_->functions().size())
        {
            const auto& fn = namespaceFunctionModel_->functions()[*elem.assignFunctionOrdinal];
            auto lhsPtr = makeNode(ProjectOopHirNodeKind::AddressValue, elem.valueSyntax, fn.parameters[0].typeKey);
            lhsPtr->children.push_back(std::move(slotExpr));
            std::unique_ptr<ProjectOopHirNode> rhs;
            if (!elem.assignRightByAddress)
            {
                rhs = lowerExpression(elem.valueSyntax, memberOrdinal, false, error);
                if (rhs == nullptr)
                {
                    return nullptr;
                }
                if (elem.assignRightHasConversion)
                {
                    rhs = wrapImplicitConversion(std::move(rhs), elem.assignRightConversion, elem.valueSyntax);
                }
            }
            else if (!elem.assignRightHasConversion && isNaturallyAddressable(elem.valueSyntax) &&
                     !fn.parameters[1].cppRvalueReference)
            {
                auto addr = lowerExpression(elem.valueSyntax, memberOrdinal, true, error);
                if (addr == nullptr)
                {
                    return nullptr;
                }
                rhs = makeNode(ProjectOopHirNodeKind::AddressValue, elem.valueSyntax, fn.parameters[1].typeKey);
                rhs->children.push_back(std::move(addr));
            }
            else
            {
                auto val = lowerExpression(elem.valueSyntax, memberOrdinal, false, error);
                if (val == nullptr)
                {
                    return nullptr;
                }
                if (elem.assignRightHasConversion)
                {
                    val = wrapImplicitConversion(std::move(val), elem.assignRightConversion, elem.valueSyntax);
                }
                const bool needsDrop = memberModel_->typeRequiresValueDrop(val->typeKey);
                auto temp = makeNode(needsDrop ? ProjectOopHirNodeKind::OwnedTemporaryBorrow
                                               : ProjectOopHirNodeKind::TemporaryAddress,
                                     elem.valueSyntax, val->typeKey);
                temp->elementTypeKey = val->typeKey;
                if (needsDrop)
                {
                    temp->localOrdinal = nextSyntheticLocalOrdinal_++;
                    temp->cleanupRegionOrdinal = nextSyntheticCleanupRegionOrdinal_++;
                    temp->referenceResult = true;
                    temp->automaticDestruction = true;
                    hasOwnedTemp = true;
                }
                temp->children.push_back(std::move(val));
                rhs = std::move(temp);
            }
            auto call = makeNode(ProjectOopHirNodeKind::StaticCall, elem.valueSyntax, fn.declaredTypeKey);
            call->namespaceFunctionOrdinal = *elem.assignFunctionOrdinal;
            call->stringValue = fn.mangledName;
            call->children.push_back(std::move(lhsPtr));
            call->children.push_back(std::move(rhs));
            call->argumentParameterOrdinals = {0, 1};
            call->argumentTypeKeys = {fn.parameters[0].typeKey, fn.parameters[1].typeKey};
            call->argumentCount = 2;
            call->referenceResult = fn.isReferenceReturn;
            return call;
        }
        auto rhs = lowerExpression(elem.valueSyntax, memberOrdinal, false, error);
        if (rhs == nullptr)
        {
            return nullptr;
        }
        if (elem.valueConversion.exists() && elem.valueConversion.kind != ProjectConversionKind::Identity)
        {
            rhs = wrapImplicitConversion(std::move(rhs), elem.valueConversion, elem.valueSyntax);
        }
        auto assign = makeNode(ProjectOopHirNodeKind::Assignment, elem.valueSyntax, binding.cppElementTypeKey);
        assign->operation = lexer::TokenKind::Equal;
        assign->children.push_back(std::move(slotExpr));
        assign->children.push_back(std::move(rhs));
        return assign;
    };

    for (std::size_t i = 0; i < binding.cppElements.size(); ++i)
    {
        const auto& elem = binding.cppElements[i];
        if (!elem.callMemberOrdinal.has_value() || *elem.callMemberOrdinal >= memberModel_->members().size())
        {
            error = "C++ container braced initializer element is missing its target method";
            return nullptr;
        }
        const ClassMemberSymbol& method = memberModel_->members()[*elem.callMemberOrdinal];
        auto recv = makeNode(ProjectOopHirNodeKind::LocalAddress, elem.valueSyntax, binding.targetTypeKey);
        recv->localOrdinal = tmpLocal;
        bool hasOwnedTemp = false;

        if (binding.cppKind == CppBracedInitKind::ArrayElements)
        {
            auto idxConst =
                makeNode(ProjectOopHirNodeKind::IntegerConstant, elem.valueSyntax, method.parameters[0].typeKey);
            idxConst->integerValue = static_cast<std::int64_t>(i);
            auto slotCall = makeNode(ProjectOopHirNodeKind::InstanceCall, elem.valueSyntax, binding.cppElementTypeKey);
            slotCall->memberOrdinal = *elem.callMemberOrdinal;
            slotCall->referenceResult = true;
            slotCall->children.push_back(std::move(recv));
            slotCall->children.push_back(std::move(idxConst));
            slotCall->argumentParameterOrdinals = {0};
            slotCall->argumentTypeKeys = {method.parameters[0].typeKey};
            slotCall->argumentCount = 1;

            auto assignExpr = emitSlotAssign(std::move(slotCall), elem, hasOwnedTemp);
            if (assignExpr == nullptr)
            {
                return nullptr;
            }
            assignExpr = wrapFullExpressionCleanup(std::move(assignExpr), elem.valueSyntax, hasOwnedTemp);
            auto stmt = makeNode(ProjectOopHirNodeKind::ExpressionStatement, elem.valueSyntax, "builtin:void");
            stmt->children.push_back(std::move(assignExpr));
            block->children.push_back(std::move(stmt));
        }
        else if (binding.cppKind == CppBracedInitKind::MapEntries)
        {
            auto keyArg = lowerCppArg(elem.keySyntax, elem.keyConversion, method.parameters[0], hasOwnedTemp);
            if (keyArg == nullptr)
            {
                return nullptr;
            }
            auto slotCall = makeNode(ProjectOopHirNodeKind::InstanceCall, elem.valueSyntax, binding.cppElementTypeKey);
            slotCall->memberOrdinal = *elem.callMemberOrdinal;
            slotCall->referenceResult = true;
            slotCall->children.push_back(std::move(recv));
            slotCall->children.push_back(std::move(keyArg));
            slotCall->argumentParameterOrdinals = {0};
            slotCall->argumentTypeKeys = {method.parameters[0].typeKey};
            slotCall->argumentCount = 1;

            auto assignExpr = emitSlotAssign(std::move(slotCall), elem, hasOwnedTemp);
            if (assignExpr == nullptr)
            {
                return nullptr;
            }
            assignExpr = wrapFullExpressionCleanup(std::move(assignExpr), elem.valueSyntax, hasOwnedTemp);
            auto stmt = makeNode(ProjectOopHirNodeKind::ExpressionStatement, elem.valueSyntax, "builtin:void");
            stmt->children.push_back(std::move(assignExpr));
            block->children.push_back(std::move(stmt));
        }
        else if (binding.cppKind == CppBracedInitKind::SequenceInsert)
        {
            auto valArg = lowerCppArg(elem.valueSyntax, elem.valueConversion, method.parameters[0], hasOwnedTemp);
            if (valArg == nullptr)
            {
                return nullptr;
            }
            auto call = makeNode(ProjectOopHirNodeKind::InstanceCall, elem.valueSyntax, method.declaredTypeKey);
            call->memberOrdinal = *elem.callMemberOrdinal;
            call->children.push_back(std::move(recv));
            call->children.push_back(std::move(valArg));
            call->argumentParameterOrdinals = {0};
            call->argumentTypeKeys = {method.parameters[0].typeKey};
            call->argumentCount = 1;
            auto wrapped = wrapFullExpressionCleanup(std::move(call), elem.valueSyntax, hasOwnedTemp);
            auto stmt = makeNode(ProjectOopHirNodeKind::ExpressionStatement, elem.valueSyntax, "builtin:void");
            stmt->children.push_back(std::move(wrapped));
            block->children.push_back(std::move(stmt));
        }
    }

    auto resultVal = makeNode(ProjectOopHirNodeKind::LocalValue, expression, binding.targetTypeKey);
    resultVal->localOrdinal = tmpLocal;
    resultVal->stringValue = "$cpp_braced_init";
    block->children.push_back(std::move(resultVal));
    return block;
}

std::unique_ptr<ProjectOopHirNode> ProjectOopHirModel::lowerAggregateOrLayoutExpression(const ast::AstNode* expression,
                                                                                        std::size_t memberOrdinal,
                                                                                        std::string& error)
{
    switch (expression->kind())
    {
    case ast::AstNodeKind::AggregateInitializerExpression:
    {
        if (methodBodyModel_ != nullptr)
        {
            const MethodAggregateInitializerBinding* binding =
                methodBodyModel_->aggregateInitializerBinding(expression);
            if (binding != nullptr && binding->cppKind != CppBracedInitKind::None)
            {
                return lowerCppBracedInitializer(expression, *binding, memberOrdinal, error);
            }
        }
        error = "Stage 34 aggregate/tuple/with escaped iterative lowering";
        return nullptr;
    }
    case ast::AstNodeKind::TupleExpression:
    case ast::AstNodeKind::WithExpression:
    {
        (void)memberOrdinal;
        error = "Stage 34 aggregate/tuple/with escaped iterative lowering";
        return nullptr;
    }

    // CC1 fase 4A -- `sizeof`. Las dos formas llegan aqui como una CONSTANTE y nada mas: MIR y
    // LLVM no necesitan enterarse de que en el fuente habia un `sizeof`.
    //
    // El operando de `sizeof(expression)` NO se baja. Es lo que hace que un efecto secundario
    // escrito dentro de el no llegue a ejecutarse: no hay nodo que lo represente. El modelo
    // semantico ya se encargo de que tampoco altere el estado de flujo.
    //
    // El tamano se lo pregunta a `valueLayoutForTypeKey`, que es el MISMO servicio del que
    // salen el stride de un arreglo y el offset de un campo. Ni una tabla de tamanos nueva:
    // esa es toda la diferencia entre cerrar el hueco y crear una segunda regla de tamano que
    // pueda divergir de la primera.
    case ast::AstNodeKind::SizeofTypeExpression:
    case ast::AstNodeKind::SizeofExpression:
    case ast::AstNodeKind::AlignofTypeExpression:
    case ast::AstNodeKind::AlignofExpression:
    {
        const MethodCoreBinding* binding = coreBinding(expression);
        if (binding == nullptr || (binding->kind != MethodCoreOperationKind::SizeofConstant &&
                                   binding->kind != MethodCoreOperationKind::AlignofConstant))
        {
            error = "layout query reached OOP lowering without its resolved measured type";
            return nullptr;
        }
        if (binding->cppPhysicalLayoutQueryValue)
        {
            auto node = makeNode(ProjectOopHirNodeKind::IntegerConstant, expression, "builtin:nuint");
            node->integerValue = *binding->cppPhysicalLayoutQueryValue;
            return node;
        }
        if (objectLayoutModel_ == nullptr || nameLookup_ == nullptr)
        {
            error = "layout query requires the object layout model";
            return nullptr;
        }
        std::optional<std::pair<std::uint64_t, std::uint64_t>> layout =
            objectLayoutModel_->valueLayoutForTypeKey(*nameLookup_, binding->elementTypeKey);
        // NSC-NCSS-013: `decimal` has a 128-bit target layout, but valueLayoutForTypeKey does
        // not list it, so `sizeof(decimal)` and `alignof(decimal)` were rejected with "no value
        // layout" while decimal arrays, stackalloc and raw elements already measured it. The
        // same target layout those paths use is taken here, for exactly this type.
        if (!layout.has_value() && binding->elementTypeKey == "builtin:decimal")
        {
            const auto decimal = target::TargetDataLayout::WindowsX64().layoutOf(target::BuiltinLayoutKind::Decimal);
            layout = {{decimal.size, decimal.alignment}};
        }
        if (!layout.has_value())
        {
            error = (binding->kind == MethodCoreOperationKind::AlignofConstant ? "alignof" : "sizeof") +
                    std::string(" cannot measure '") + binding->elementTypeKey + "': it has no value layout";
            return nullptr;
        }
        auto node = makeNode(ProjectOopHirNodeKind::IntegerConstant, expression, "builtin:nuint");
        node->integerValue = binding->kind == MethodCoreOperationKind::AlignofConstant ? layout->second : layout->first;
        // EN: T19-002. The analysis treated a builtin's size as a constant for implicit conversions; it is the
        //     layout model's. / ES: T19-002. El analisis trato el tamano de un incorporado como constante para
        //     las conversiones implicitas; es el del modelo de layout.
        if (const MethodExpressionTypeBinding* type = expressionType(expression);
            type != nullptr && type->integerConstant && type->integerConstant->value != node->integerValue)
        {
            error = "sizeof constant of '" + binding->elementTypeKey + "' disagrees with the layout model";
            return nullptr;
        }
        return node;
    }

    case ast::AstNodeKind::OffsetofExpression:
    {
        const MethodCoreBinding* binding = coreBinding(expression);
        if (binding == nullptr || binding->kind != MethodCoreOperationKind::OffsetofConstant ||
            !binding->implicitFieldMemberOrdinal.has_value())
        {
            error = "offsetof reached OOP lowering without its resolved field";
            return nullptr;
        }
        if (objectLayoutModel_ == nullptr)
        {
            error = "offsetof requires the object layout model";
            return nullptr;
        }
        const ObjectFieldLayout* field = objectLayoutModel_->fieldLayoutForMember(*binding->implicitFieldMemberOrdinal);
        if (field == nullptr)
        {
            error = "offsetof cannot find the canonical layout for field '" + expression->text() + "'";
            return nullptr;
        }
        if (field->bitWidth.has_value())
        {
            error = "offsetof cannot be applied to a bit-field";
            return nullptr;
        }
        auto node = makeNode(ProjectOopHirNodeKind::IntegerConstant, expression, "builtin:nuint");
        node->integerValue = field->offset;
        return node;
    }
    default:
        error = "non-aggregate/layout expression reached HIR aggregate lowering";
        return nullptr;
    }
}
} // namespace nativesharp::frontend
