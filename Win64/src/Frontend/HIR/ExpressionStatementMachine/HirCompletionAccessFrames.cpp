#include "../HirLoweringSupport.h"
#include "HirExpressionStatementMachineTypes.h"
#include "CppVolatileAliasAlignment.h"

#include "nativesharp/Compilation/TypeIdentity.h"
#include "nativesharp/Frontend/EnumUnderlyingType.h"
#include "nativesharp/Frontend/ProjectGenericConstraintModel.h"
#include "nativesharp/Frontend/ProjectMetaprogrammingModel.h"
#include "nativesharp/Frontend/ProjectNamespaceFunctionModel.h"
#include "nativesharp/Frontend/ProjectOopHirModel.h"
#include "nativesharp/Language/CallableSemantics.h"
#include "nativesharp/Language/CoroutineSemantics.h"
#include "nativesharp/Language/ExpressionErgonomics.h"
#include "nativesharp/Lexer/TokenKind.h"

#include <algorithm>
#include <cstdint>
#include <functional>
#include <limits>
#include <optional>
#include <string>
#include <utility>

namespace nativesharp::frontend
{
using internal::AggregateCrossFramePhase;
using internal::AggregateCrossFrameState;
using internal::AggregateCrossSlot;
using internal::AggregateCrossStructuralFrame;
using internal::AllocatorConstructionFrameStage;
using internal::AllocatorConstructionFrameState;
using internal::AtomicCoreCallFrameStage;
using internal::AtomicCoreCallFrameState;
using internal::BoundCallFrameStage;
using internal::BoundCallFrameState;
using internal::ConsoleOutputCallFrameState;
using internal::CoreOperandCallFrameState;
using internal::CoroutineValueStatementFrameState;
using internal::DeconstructionDeclarationFrameStage;
using internal::DeconstructionDeclarationFrameState;
using internal::DelegateInvokeFrameStage;
using internal::DelegateInvokeFrameState;
using internal::EnumToStringCallFrameState;
using internal::EventInvokeFrameStage;
using internal::EventInvokeFrameState;
using internal::ExitValueStatementFrameState;
using internal::ForeachStatementFrameState;
using internal::ForStatementFrameState;
using internal::InlineAssemblyFrameState;
using internal::IterativeExpressionFrame;
using internal::IterativeExpressionKind;
using internal::IterativeInputKind;
using internal::LoopBlockAdvance;
using internal::MonitorCoreCallFrameStage;
using internal::MonitorCoreCallFrameState;
using internal::NamespaceCallFrameStage;
using internal::NamespaceCallFrameState;
using internal::OrdinaryCallFrameStage;
using internal::OrdinaryCallFrameState;
using internal::OrdinaryConstructionFrameStage;
using internal::OrdinaryConstructionFrameState;
using internal::ReceiverFrameState;
using internal::StructAggregateCallFrameStage;
using internal::StructAggregateCallFrameState;
using internal::SwitchStatementFrameState;
using internal::TryStatementFrameState;
using internal::UsingStatementFrameState;
using internal::VariableDeclarationFrameMode;
using internal::VariableDeclarationFrameState;

std::optional<LoopBlockAdvance> ProjectOopHirModel::completeScheduledAccessFrames(
    [[maybe_unused]] std::vector<IterativeExpressionFrame>& frames, [[maybe_unused]] const ast::AstNode*& current,
    [[maybe_unused]] std::size_t& currentMemberOrdinal, [[maybe_unused]] bool& currentAddressContext,
    [[maybe_unused]] IterativeInputKind& currentInputKind, [[maybe_unused]] std::unique_ptr<ProjectOopHirNode>& lowered,
    [[maybe_unused]] std::string& error, [[maybe_unused]] std::size_t rootCleanupDepth,
    [[maybe_unused]] std::size_t rootExceptionHandlerDepth)
{
    const IterativeExpressionKind kind = frames.back().kind;
    if (kind == IterativeExpressionKind::CoreMember)
    {
        return completeScheduledCoreMemberFrame(frames, current, currentMemberOrdinal, currentAddressContext,
                                                currentInputKind, lowered, error, rootCleanupDepth,
                                                rootExceptionHandlerDepth);
    }
    if (kind == IterativeExpressionKind::CoreIndex)
    {
        return completeScheduledCoreIndexFrame(frames, current, currentMemberOrdinal, currentAddressContext,
                                               currentInputKind, lowered, error, rootCleanupDepth,
                                               rootExceptionHandlerDepth);
    }
    if (kind == IterativeExpressionKind::RawIndex)
    {
        return completeScheduledRawIndexFrame(frames, current, currentMemberOrdinal, currentAddressContext,
                                              currentInputKind, lowered, error, rootCleanupDepth,
                                              rootExceptionHandlerDepth);
    }
    if (kind == IterativeExpressionKind::NamespaceCall)
    {
        return completeScheduledNamespaceCallFrame(frames, current, currentMemberOrdinal, currentAddressContext,
                                                   currentInputKind, lowered, error, rootCleanupDepth,
                                                   rootExceptionHandlerDepth);
    }
    if (kind == IterativeExpressionKind::EventInvoke)
    {
        return completeScheduledEventInvokeFrame(frames, current, currentMemberOrdinal, currentAddressContext,
                                                 currentInputKind, lowered, error, rootCleanupDepth,
                                                 rootExceptionHandlerDepth);
    }
    if (kind == IterativeExpressionKind::DelegateInvoke)
    {
        return completeScheduledDelegateInvokeFrame(frames, current, currentMemberOrdinal, currentAddressContext,
                                                    currentInputKind, lowered, error, rootCleanupDepth,
                                                    rootExceptionHandlerDepth);
    }
    return std::nullopt;
}

LoopBlockAdvance ProjectOopHirModel::completeScheduledCoreMemberFrame(
    [[maybe_unused]] std::vector<IterativeExpressionFrame>& frames, [[maybe_unused]] const ast::AstNode*& current,
    [[maybe_unused]] std::size_t& currentMemberOrdinal, [[maybe_unused]] bool& currentAddressContext,
    [[maybe_unused]] IterativeInputKind& currentInputKind, [[maybe_unused]] std::unique_ptr<ProjectOopHirNode>& lowered,
    [[maybe_unused]] std::string& error, [[maybe_unused]] std::size_t rootCleanupDepth,
    [[maybe_unused]] std::size_t rootExceptionHandlerDepth)
{
    bool descend = false;
    while (!frames.empty() && frames.back().kind == IterativeExpressionKind::CoreMember)
    {
        IterativeExpressionFrame& frame = frames.back();
        const MethodCoreBinding& core = *coreBinding(frame.syntax);
        ProjectOopHirNodeKind nodeKind = ProjectOopHirNodeKind::IteratorCurrent;
        if (core.kind == MethodCoreOperationKind::ArrayLength)
        {
            nodeKind = ProjectOopHirNodeKind::ArrayLength;
        }
        else if (core.kind == MethodCoreOperationKind::StringLength)
        {
            nodeKind = ProjectOopHirNodeKind::StringLength;
        }
        auto member = makeNode(nodeKind, frame.syntax, core.resultTypeKey);
        member->elementTypeKey = core.elementTypeKey;
        member->children.push_back(std::move(lowered));
        lowered = std::move(member);
        frames.pop_back();
        continue;
    }
    if (lowered == nullptr && !error.empty())
    {
        return LoopBlockAdvance::Error;
    }
    return descend ? LoopBlockAdvance::Descend : LoopBlockAdvance::Complete;
}

LoopBlockAdvance ProjectOopHirModel::completeScheduledCoreIndexFrame(
    [[maybe_unused]] std::vector<IterativeExpressionFrame>& frames, [[maybe_unused]] const ast::AstNode*& current,
    [[maybe_unused]] std::size_t& currentMemberOrdinal, [[maybe_unused]] bool& currentAddressContext,
    [[maybe_unused]] IterativeInputKind& currentInputKind, [[maybe_unused]] std::unique_ptr<ProjectOopHirNode>& lowered,
    [[maybe_unused]] std::string& error, [[maybe_unused]] std::size_t rootCleanupDepth,
    [[maybe_unused]] std::size_t rootExceptionHandlerDepth)
{
    bool descend = false;
    while (!frames.empty() && frames.back().kind == IterativeExpressionKind::CoreIndex)
    {
        IterativeExpressionFrame& frame = frames.back();
        if (scheduleNextCoreIndexOperand(frame, current, currentMemberOrdinal, currentAddressContext, lowered))
        {
            descend = true;
            break;
        }
        finishCoreIndexFrame(frame, lowered);
        frames.pop_back();
        continue;
    }
    if (lowered == nullptr && !error.empty())
    {
        return LoopBlockAdvance::Error;
    }
    return descend ? LoopBlockAdvance::Descend : LoopBlockAdvance::Complete;
}

// ES: Conserva la secuencia del receptor y los índices y programa exactamente el siguiente operando.
// EN: Preserves receiver/index sequencing and schedules exactly the next operand.
// Parámetros / Parameters: frame mantiene el estado; current y lowered transportan el siguiente paso.
// Retorno / Return: true si queda un operando; muta sólo el estado de la misma trama; O(1).
bool ProjectOopHirModel::scheduleNextCoreIndexOperand(IterativeExpressionFrame& frame, const ast::AstNode*& current,
                                                      std::size_t& currentMemberOrdinal, bool& currentAddressContext,
                                                      std::unique_ptr<ProjectOopHirNode>& lowered)
{
    if (frame.stage == 0U)
    {
        frame.first = std::move(lowered);
        frame.stage = 1U;
    }
    else
    {
        frame.operands.push_back(std::move(lowered));
    }
    if (frame.operands.size() >= frame.operandSyntaxes.size())
    {
        return false;
    }
    const ast::AstNode* syntax = frame.operandSyntaxes[frame.operands.size()];
    current = syntax->kind() == ast::AstNodeKind::FromEndExpression ? syntax->first() : syntax;
    currentMemberOrdinal = frame.memberOrdinal;
    currentAddressContext = false;
    return true;
}

// ES: Construye el nodo de índice con los operandos ya completados, sin alterar el orden de hijos.
// EN: Builds the index node from completed operands without changing child order.
// Parámetros / Parameters: frame aporta binding y operandos; lowered recibe el nodo final.
// Retorno / Return: no aplica; consume los mismos valores; O(rango del índice).
void ProjectOopHirModel::finishCoreIndexFrame(IterativeExpressionFrame& frame,
                                              std::unique_ptr<ProjectOopHirNode>& lowered)
{
    const MethodCoreBinding& core = *frame.core;
    if (core.kind == MethodCoreOperationKind::NullConditionalArrayElement)
    {
        auto element = makeNode(ProjectOopHirNodeKind::NullConditionalArrayLoad, frame.syntax, core.resultTypeKey);
        element->elementTypeKey = core.elementTypeKey;
        element->children.push_back(std::move(frame.first));
        element->children.push_back(std::move(frame.operands.front()));
        lowered = std::move(element);
        return;
    }
    ProjectOopHirNodeKind nodeKind = ProjectOopHirNodeKind::StringElementValue;
    if (core.kind == MethodCoreOperationKind::SimdMaskElement)
    {
        nodeKind = ProjectOopHirNodeKind::SimdMaskElementValue;
    }
    else if (core.kind == MethodCoreOperationKind::ArrayElement)
    {
        nodeKind = frame.addressContext ? ProjectOopHirNodeKind::ArrayElementAddress
                                        : ProjectOopHirNodeKind::ArrayElementValue;
    }
    else if (core.kind == MethodCoreOperationKind::RangeArrayElement)
    {
        nodeKind = frame.addressContext ? ProjectOopHirNodeKind::RangeArrayElementAddress
                                        : ProjectOopHirNodeKind::RangeArrayElementValue;
    }
    auto element = makeNode(nodeKind, frame.syntax, core.resultTypeKey);
    element->elementTypeKey = core.elementTypeKey;
    element->nativeArrayRank =
        core.kind == MethodCoreOperationKind::RangeArrayElement ? frame.operandSyntaxes.size() : 1U;
    element->children.push_back(std::move(frame.first));
    for (std::size_t dimension = 0; dimension < frame.operandSyntaxes.size(); ++dimension)
    {
        const bool fromEnd = frame.operandSyntaxes[dimension]->kind() == ast::AstNodeKind::FromEndExpression;
        if (dimension == 0U)
        {
            element->booleanValue = fromEnd;
        }
        if (fromEnd && dimension < 64U)
        {
            element->integerValue |= (std::uint64_t{1} << dimension);
        }
        element->children.push_back(std::move(frame.operands[dimension]));
    }
    lowered = std::move(element);
}

LoopBlockAdvance ProjectOopHirModel::completeScheduledRawIndexFrame(
    [[maybe_unused]] std::vector<IterativeExpressionFrame>& frames, [[maybe_unused]] const ast::AstNode*& current,
    [[maybe_unused]] std::size_t& currentMemberOrdinal, [[maybe_unused]] bool& currentAddressContext,
    [[maybe_unused]] IterativeInputKind& currentInputKind, [[maybe_unused]] std::unique_ptr<ProjectOopHirNode>& lowered,
    [[maybe_unused]] std::string& error, [[maybe_unused]] std::size_t rootCleanupDepth,
    [[maybe_unused]] std::size_t rootExceptionHandlerDepth)
{
    bool descend = false;
    while (!frames.empty() && frames.back().kind == IterativeExpressionKind::RawIndex)
    {
        IterativeExpressionFrame& frame = frames.back();
        if (scheduleNextRawIndexChild(frame, current, currentMemberOrdinal, currentAddressContext, lowered))
        {
            descend = true;
            break;
        }
        if (frame.variableArrayIndex != nullptr)
        {
            finishVariableRawIndex(frame, lowered);
            frames.pop_back();
            continue;
        }
        finishArrayRawIndex(frame, lowered);
        frames.pop_back();
        continue;
    }
    if (lowered == nullptr && !error.empty())
    {
        return LoopBlockAdvance::Error;
    }
    return descend ? LoopBlockAdvance::Descend : LoopBlockAdvance::Complete;
}

bool ProjectOopHirModel::scheduleNextRawIndexChild([[maybe_unused]] IterativeExpressionFrame& frame,
                                                   [[maybe_unused]] const ast::AstNode*& current,
                                                   [[maybe_unused]] std::size_t& currentMemberOrdinal,
                                                   [[maybe_unused]] bool& currentAddressContext,
                                                   [[maybe_unused]] std::unique_ptr<ProjectOopHirNode>& lowered)
{
    if (frame.stage == 0U)
    {
        frame.first = std::move(lowered);
        frame.stage = 1U;
        current = frame.operandSyntaxes.front();
        currentMemberOrdinal = frame.memberOrdinal;
        currentAddressContext = false;
        return true;
    }
    frame.operands.push_back(std::move(lowered));
    if (frame.operands.size() >= frame.operandSyntaxes.size())
    {
        return false;
    }
    current = frame.operandSyntaxes[frame.operands.size()];
    currentMemberOrdinal = frame.memberOrdinal;
    currentAddressContext = false;
    return true;
}

void ProjectOopHirModel::finishVariableRawIndex([[maybe_unused]] IterativeExpressionFrame& frame,
                                                [[maybe_unused]] std::unique_ptr<ProjectOopHirNode>& lowered)
{
    const MethodCoreBinding& core = *frame.core;
    std::unique_ptr<ProjectOopHirNode> linearIndex;
    for (std::size_t dimension = 0; dimension < frame.operands.size(); ++dimension)
    {
        auto index = std::move(frame.operands[dimension]);
        if (index->typeKey != "builtin:nuint")
        {
            auto converted =
                makeNode(ProjectOopHirNodeKind::Conversion, frame.operandSyntaxes[dimension], "builtin:nuint");
            converted->children.push_back(std::move(index));
            index = std::move(converted);
        }
        if (linearIndex == nullptr)
        {
            linearIndex = std::move(index);
            continue;
        }
        const std::size_t extentOrdinal = frame.variableArrayIndex->extentLocalOrdinals[dimension];
        auto extent = makeNode(ProjectOopHirNodeKind::LocalValue, frame.syntax,
                               methodBodyModel_->locals()[extentOrdinal].typeKey);
        extent->localOrdinal = extentOrdinal;
        if (extent->typeKey != "builtin:nuint")
        {
            auto convertedExtent = makeNode(ProjectOopHirNodeKind::Conversion, frame.syntax, "builtin:nuint");
            convertedExtent->children.push_back(std::move(extent));
            extent = std::move(convertedExtent);
        }
        auto rowOffset = makeNode(ProjectOopHirNodeKind::Binary, frame.syntax, "builtin:nuint");
        rowOffset->operation = lexer::TokenKind::Star;
        rowOffset->children.push_back(std::move(linearIndex));
        rowOffset->children.push_back(std::move(extent));
        auto sum = makeNode(ProjectOopHirNodeKind::Binary, frame.syntax, "builtin:nuint");
        sum->operation = lexer::TokenKind::Plus;
        sum->children.push_back(std::move(rowOffset));
        sum->children.push_back(std::move(index));
        linearIndex = std::move(sum);
    }
    auto address = makeNode(ProjectOopHirNodeKind::RawElementAddress, frame.syntax, core.elementTypeKey);
    address->elementTypeKey = core.elementTypeKey;
    address->children.push_back(std::move(frame.first));
    address->children.push_back(std::move(linearIndex));
    lowered = loadRawIndexAddress(frame, std::move(address));
}

std::unique_ptr<ProjectOopHirNode>
ProjectOopHirModel::loadRawIndexAddress(const IterativeExpressionFrame& frame,
                                        [[maybe_unused]] std::unique_ptr<ProjectOopHirNode> address)
{
    if (frame.addressContext)
    {
        return address;
    }
    auto value = makeNode(ProjectOopHirNodeKind::PointerLoad, frame.syntax, frame.core->resultTypeKey);
    value->volatileAccess = address->volatileAccess;
    value->cppMicrosoftVolatileSemantics = address->cppMicrosoftVolatileSemantics;
    value->cppAtomicAlignmentBytes = address->cppAtomicAlignmentBytes;
    // T19-002: an element of C atomic storage is read atomically. / Un elemento de almacenamiento C atomico se
    //     lee atomicamente.
    value->cppAtomicAccess = address->cppAtomicAccess;
    value->children.push_back(std::move(address));
    return value;
}

void ProjectOopHirModel::finishArrayRawIndex([[maybe_unused]] IterativeExpressionFrame& frame,
                                             [[maybe_unused]] std::unique_ptr<ProjectOopHirNode>& lowered)
{
    const MethodExpressionTypeBinding* baseType = expressionType(frame.syntax->first());
    std::string indexedType = baseType != nullptr ? baseType->typeKey : std::string();
    std::unique_ptr<ProjectOopHirNode> base = std::move(frame.first);
    for (std::size_t dimension = 0; dimension < frame.operands.size(); ++dimension)
    {
        const std::optional<std::string> fixedElement = frame.baseIsFixedArray
                                                            ? ProjectMemberModel::fixedArrayElementTypeKey(indexedType)
                                                            : std::optional<std::string>();
        const std::optional<std::string> flexibleElement =
            frame.baseIsFlexibleArray ? ProjectMemberModel::flexibleArrayElementTypeKey(indexedType)
                                      : std::optional<std::string>();
        const std::string elementType = fixedElement.has_value()      ? *fixedElement
                                        : flexibleElement.has_value() ? *flexibleElement
                                                                      : frame.core->elementTypeKey;
        auto address = makeNode(ProjectOopHirNodeKind::RawElementAddress, frame.syntax, elementType);
        address->elementTypeKey = elementType;
        address->volatileAccess =
            ((frame.baseIsFixedArray || frame.baseIsFlexibleArray) && base && base->volatileAccess) ||
            (dimension == 0 && !frame.baseIsFixedArray && !frame.baseIsFlexibleArray && baseType &&
             baseType->pointerPointeeVolatile);
        // EN: T08-D13. Indexing a C alias follows the volatile mode of the C origin.
        // ES: T08-D13. Indexar un alias C sigue el modo volatile del origen C.
        if (dimension == 0 && !frame.baseIsFixedArray && !frame.baseIsFlexibleArray && address->volatileAccess)
        {
            if (const auto alias = internal::cVolatileAliasAccess(
                    baseType,
                    methodBodyModel_ ? internal::cAliasLocal(methodBodyModel_->locals(), base.get()) : nullptr,
                    elementType))
            {
                address->cppMicrosoftVolatileSemantics = alias->microsoft;
                address->cppAtomicAlignmentBytes = alias->atomicWidth;
            }
        }
        // EN: T19-002. Indexing a pointer to C atomic storage accesses an atomic element, as `*(p + i)` does.
        // ES: T19-002. Indexar un puntero a almacenamiento C atomico accede a un elemento atomico, como `*(p + i)`.
        if (dimension == 0 && !frame.baseIsFixedArray && !frame.baseIsFlexibleArray && baseType &&
            baseType->cppPointerPointeeAtomic)
        {
            address->cppAtomicAccess = true;
            address->cppAtomicAlignmentBytes = internal::cAtomicPointeeWidth(nameLookup_, elementType);
        }
        const ProjectOopHirNode* provenance = base.get();
        bool indexedCGlobal = false;
        if (provenance && provenance->kind == ProjectOopHirNodeKind::PointerLoad &&
            provenance->typeKey == elementType + "*" && provenance->children.size() == 1)
        {
            provenance = provenance->children.front().get();
            unsigned depth = 0;
            while (provenance && provenance->kind == ProjectOopHirNodeKind::RawElementAddress &&
                   provenance->children.size() == 2 && ++depth <= 64)
            {
                provenance = provenance->children.front().get();
            }
            indexedCGlobal = depth > 0 && depth <= 64 && provenance &&
                             provenance->kind == ProjectOopHirNodeKind::NamespaceStateAddress;
        }
        if (dimension == 0 && !frame.baseIsFixedArray && !frame.baseIsFlexibleArray &&
            (elementType == "builtin:bool" || elementType == "builtin:sbyte" || elementType == "builtin:byte" ||
             elementType == "builtin:int" || elementType == "builtin:uint" || elementType == "builtin:short" ||
             elementType == "builtin:ushort" || elementType == "builtin:long" || elementType == "builtin:ulong" ||
             elementType == "builtin:double" || elementType == "builtin:float") &&
            address->volatileAccess && provenance &&
            (provenance->kind == ProjectOopHirNodeKind::NamespaceStateValue || indexedCGlobal) &&
            provenance->namespaceStateOrdinal && namespaceFunctionModel_ &&
            *provenance->namespaceStateOrdinal < namespaceFunctionModel_->states().size())
        {
            const auto& state = namespaceFunctionModel_->states()[*provenance->namespaceStateOrdinal];
            if (state.isCppExternal && state.cppCGlobal &&
                ((indexedCGlobal && state.declaredTypeKey.starts_with(elementType + "*[")) ||
                 (!indexedCGlobal && state.declaredTypeKey == elementType + "*")) &&
                state.cppPointerPointeeVolatile && state.cppMicrosoftVolatileSemantics.has_value())
            {
                address->cppMicrosoftVolatileSemantics = state.cppMicrosoftVolatileSemantics;
                address->cppAtomicAlignmentBytes =
                    (elementType == "builtin:bool" || elementType == "builtin:sbyte" || elementType == "builtin:byte")
                        ? 1
                    : (elementType == "builtin:short" || elementType == "builtin:ushort") ? 2
                    : (elementType == "builtin:long" || elementType == "builtin:ulong" ||
                       elementType == "builtin:double")
                        ? 8
                        : 4;
            }
        }
        // EN: Indexing a C record field that points to volatile scalars follows the record's volatile mode.
        // ES: Indexar un campo de record C que apunta a escalares volatile sigue el modo volatile del record.
        if (dimension == 0 && !frame.baseIsFixedArray && !frame.baseIsFlexibleArray && address->volatileAccess &&
            base && base->kind == ProjectOopHirNodeKind::FieldValue)
        {
            if (const auto mode = internal::cFieldVolatilePointeeMode(memberModel_, *base, elementType))
            {
                address->cppMicrosoftVolatileSemantics = mode;
                address->cppAtomicAlignmentBytes = internal::cVolatileScalarWidth(elementType);
            }
        }
        if ((frame.baseIsFixedArray || frame.baseIsFlexibleArray) && base &&
            (base->kind == ProjectOopHirNodeKind::FieldAddress ||
             base->kind == ProjectOopHirNodeKind::RawElementAddress))
        {
            address->cppMicrosoftVolatileSemantics = base->cppMicrosoftVolatileSemantics;
        }
        applyRawIndexTrailingBounds(*address, frame);
        address->children.push_back(std::move(base));
        address->children.push_back(std::move(frame.operands[dimension]));
        base = std::move(address);
        indexedType = elementType;
    }
    lowered = loadRawIndexAddress(frame, std::move(base));
}

void ProjectOopHirModel::applyRawIndexTrailingBounds(ProjectOopHirNode& address, const IterativeExpressionFrame& frame)
{
    const ast::AstNode* baseSyntax = frame.syntax->first();
    if (!frame.baseIsFlexibleArray || metaprogrammingModel_ == nullptr || baseSyntax == nullptr ||
        baseSyntax->first() == nullptr || inheritanceModel_ == nullptr || memberModel_ == nullptr ||
        objectLayoutModel_ == nullptr)
    {
        return;
    }
    const MethodExpressionTypeBinding* receiverType = expressionType(baseSyntax->first());
    if (receiverType == nullptr)
    {
        return;
    }
    const std::optional<std::size_t> structOrdinal = inheritanceModel_->typeOrdinalForTypeKey(receiverType->typeKey);
    if (!structOrdinal.has_value())
    {
        return;
    }
    for (const StaticAttributeInfo& attribute : metaprogrammingModel_->attributes())
    {
        if (attribute.identity != "TrailingStorage" || attribute.constantArguments.empty() ||
            !attribute.typeOrdinal.has_value() || attribute.typeOrdinal != structOrdinal)
        {
            continue;
        }
        const std::span<const std::size_t> lengthMembers =
            memberModel_->findMembers(*structOrdinal, attribute.constantArguments[0]);
        if (!lengthMembers.empty() && attribute.memberOrdinal.has_value())
        {
            const ObjectFieldLayout* lengthLayout = objectLayoutModel_->fieldLayoutForMember(lengthMembers.front());
            const ObjectFieldLayout* dataLayout = objectLayoutModel_->fieldLayoutForMember(*attribute.memberOrdinal);
            if (lengthLayout != nullptr && dataLayout != nullptr)
            {
                address.hasTrailingLengthBounds = true;
                address.trailingLengthRelativeOffset =
                    static_cast<std::int64_t>(lengthLayout->offset) - static_cast<std::int64_t>(dataLayout->offset);
            }
        }
        break;
    }
}

LoopBlockAdvance ProjectOopHirModel::completeScheduledNamespaceCallFrame(
    [[maybe_unused]] std::vector<IterativeExpressionFrame>& frames, [[maybe_unused]] const ast::AstNode*& current,
    [[maybe_unused]] std::size_t& currentMemberOrdinal, [[maybe_unused]] bool& currentAddressContext,
    [[maybe_unused]] IterativeInputKind& currentInputKind, [[maybe_unused]] std::unique_ptr<ProjectOopHirNode>& lowered,
    [[maybe_unused]] std::string& error, [[maybe_unused]] std::size_t rootCleanupDepth,
    [[maybe_unused]] std::size_t rootExceptionHandlerDepth)
{
    bool descend = false;
    while (!frames.empty() && frames.back().kind == IterativeExpressionKind::NamespaceCall)
    {
        IterativeExpressionFrame& frame = frames.back();
        NamespaceCallFrameState& namespaceCall = *frame.namespaceCall;
        if (!acceptNamespaceCallChild(namespaceCall, std::move(lowered), error))
        {
            if (!lastErrorRange_.isValid())
            {
                lastErrorRange_ = frame.syntax->range();
            }
            lowered.reset();
            frames.clear();
            break;
        }
        const ast::AstNode* childSyntax = nullptr;
        bool childAddressContext = false;
        if (nextNamespaceCallChild(namespaceCall, childSyntax, childAddressContext))
        {
            current = childSyntax;
            currentMemberOrdinal = frame.memberOrdinal;
            currentAddressContext = childAddressContext;
            descend = true;
            break;
        }
        lowered = finishNamespaceCall(frame.syntax, frame.addressContext && !frame.cppResultTemporary, error,
                                      *namespaceCall.binding, *namespaceCall.target, std::move(namespaceCall.node),
                                      namespaceCall.hasOwnedTemporary);
        if (lowered != nullptr && frame.cppResultTemporary)
        {
            lowered = cppResultTemporary(std::move(lowered), frame.syntax);
        }
        if (lowered == nullptr)
        {
            if (!lastErrorRange_.isValid())
            {
                lastErrorRange_ = frame.syntax->range();
            }
            frames.clear();
            break;
        }
        frames.pop_back();
        continue;
    }
    if (lowered == nullptr && !error.empty())
    {
        return LoopBlockAdvance::Error;
    }
    return descend ? LoopBlockAdvance::Descend : LoopBlockAdvance::Complete;
}

LoopBlockAdvance ProjectOopHirModel::completeScheduledEventInvokeFrame(
    [[maybe_unused]] std::vector<IterativeExpressionFrame>& frames, [[maybe_unused]] const ast::AstNode*& current,
    [[maybe_unused]] std::size_t& currentMemberOrdinal, [[maybe_unused]] bool& currentAddressContext,
    [[maybe_unused]] IterativeInputKind& currentInputKind, [[maybe_unused]] std::unique_ptr<ProjectOopHirNode>& lowered,
    [[maybe_unused]] std::string& error, [[maybe_unused]] std::size_t rootCleanupDepth,
    [[maybe_unused]] std::size_t rootExceptionHandlerDepth)
{
    bool descend = false;
    while (!frames.empty() && frames.back().kind == IterativeExpressionKind::EventInvoke)
    {
        IterativeExpressionFrame& frame = frames.back();
        if (!acceptEventInvokeChild(frame, std::move(lowered), error))
        {
            if (!lastErrorRange_.isValid())
            {
                lastErrorRange_ = frame.syntax->range();
            }
            lowered.reset();
            frames.clear();
            break;
        }
        EventInvokeFrameState& eventInvoke = *frame.eventInvoke;
        const ast::AstNode* childSyntax = nullptr;
        bool childAddressContext = false;
        if (nextEventInvokeChild(eventInvoke, childSyntax, childAddressContext))
        {
            current = childSyntax;
            currentMemberOrdinal = frame.memberOrdinal;
            currentAddressContext = childAddressContext;
            descend = true;
            break;
        }
        eventInvoke.node->argumentCount = frame.syntax->children().size();
        lowered = std::move(eventInvoke.node);
        frames.pop_back();
        continue;
    }
    if (lowered == nullptr && !error.empty())
    {
        return LoopBlockAdvance::Error;
    }
    return descend ? LoopBlockAdvance::Descend : LoopBlockAdvance::Complete;
}

LoopBlockAdvance ProjectOopHirModel::completeScheduledDelegateInvokeFrame(
    [[maybe_unused]] std::vector<IterativeExpressionFrame>& frames, [[maybe_unused]] const ast::AstNode*& current,
    [[maybe_unused]] std::size_t& currentMemberOrdinal, [[maybe_unused]] bool& currentAddressContext,
    [[maybe_unused]] IterativeInputKind& currentInputKind, [[maybe_unused]] std::unique_ptr<ProjectOopHirNode>& lowered,
    [[maybe_unused]] std::string& error, [[maybe_unused]] std::size_t rootCleanupDepth,
    [[maybe_unused]] std::size_t rootExceptionHandlerDepth)
{
    bool descend = false;
    while (!frames.empty() && frames.back().kind == IterativeExpressionKind::DelegateInvoke)
    {
        IterativeExpressionFrame& frame = frames.back();
        acceptDelegateInvokeChild(frame, std::move(lowered));
        DelegateInvokeFrameState& delegateInvoke = *frame.delegateInvoke;
        const ast::AstNode* childSyntax = nullptr;
        if (nextDelegateInvokeChild(frame, childSyntax))
        {
            current = childSyntax;
            currentMemberOrdinal = frame.memberOrdinal;
            currentAddressContext = false;
            descend = true;
            break;
        }
        lowered = finishDelegateInvoke(frame.syntax, error, *delegateInvoke.binding, std::move(delegateInvoke.node));
        if (lowered != nullptr)
        {
            lowered = wrapFullExpressionCleanup(std::move(lowered), frame.syntax, delegateInvoke.hasOwnedTemporary);
        }
        if (lowered == nullptr)
        {
            if (!lastErrorRange_.isValid())
            {
                lastErrorRange_ = frame.syntax->range();
            }
            frames.clear();
            break;
        }
        frames.pop_back();
        continue;
    }
    if (lowered == nullptr && !error.empty())
    {
        return LoopBlockAdvance::Error;
    }
    return descend ? LoopBlockAdvance::Descend : LoopBlockAdvance::Complete;
}

} // namespace nativesharp::frontend
