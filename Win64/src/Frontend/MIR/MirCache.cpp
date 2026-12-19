#include "nativesharp/Compilation/TypeIdentity.h"
#include "nativesharp/Driver/CompilationWorkerPool.h"
#include "nativesharp/Frontend/ProjectOopMirModel.h"

#include "MirConstantEvaluator.h"
#include "HirCacheIdentity.h"
#include "../Cache/CachePayloadReader.h"
#include "../Cache/CachePayloadWriter.h"
#include "../Cache/FunctionProducts.h"
#include "../Cache/DetachedArchive.h"
#include "MirVerifier.h"

#include "nativesharp/Basic/Sha256.h"
#include "nativesharp/Basic/Version.h"
#include "nativesharp/Interop/CppVariadicAbiCodec.h"
#include "nativesharp/Language/CoroutineSemantics.h"
#include "nativesharp/Frontend/ProjectDestructionModelDumper.h"
#include "nativesharp/Frontend/ProjectInterfaceModelDumper.h"
#include "nativesharp/Frontend/ProjectMemberModelDumper.h"
#include "nativesharp/Frontend/ProjectNameLookupDumper.h"
#include "nativesharp/Frontend/ProjectObjectLayoutModelDumper.h"
#include "nativesharp/Frontend/ProjectOopHirModelDumper.h"
#include "nativesharp/Frontend/ProjectVirtualDispatchModelDumper.h"
#include "nativesharp/Target/TargetInfo.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <limits>
#include <sstream>
#include <string_view>
#include <span>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace nativesharp::frontend
{
namespace
{
// NSC305-C04. Normalized stream of a MIR node tree (the implementation fingerprint input): the
// observable identity (kind + key strings + topology), not the full layout. Iterative (no hot
// recursion); a private body change moves the hash.
std::string normalizeMirNodeStream(const ProjectOopMirNode* node)
{
    std::string out;
    std::vector<const ProjectOopMirNode*> work;
    if (node != nullptr)
    {
        work.push_back(node);
    }
    while (!work.empty())
    {
        const ProjectOopMirNode* current = work.back();
        work.pop_back();
        out += std::to_string(static_cast<std::uint32_t>(current->kind));
        out.push_back('|');
        out += current->typeKey;
        out.push_back('|');
        out += current->stringValue;
        out.push_back('|');
        out += current->calleeName;
        out.push_back(';');
        for (const std::unique_ptr<ProjectOopMirNode>& child : current->children)
        {
            work.push_back(child.get());
        }
    }
    return out;
}

[[maybe_unused]] std::string mirImplementationFingerprint(const ProjectOopMirNode* body)
{
    const std::string material = "mir\n" + normalizeMirNodeStream(body);
    const std::span<const std::uint8_t> bytes{reinterpret_cast<const std::uint8_t*>(material.data()), material.size()};
    return basic::sha256Hex(basic::sha256(bytes));
}

std::string digestCacheIdentity(std::string_view material)
{
    const std::span<const std::uint8_t> bytes{reinterpret_cast<const std::uint8_t*>(material.data()), material.size()};
    return basic::sha256Hex(basic::sha256(bytes));
}

void appendObjectFieldIdentity(std::string& out, const ObjectFieldLayout& field)
{
    internal::CachePayloadWriter::u64(out, field.memberOrdinal);
    internal::CachePayloadWriter::u64(out, field.offset);
    internal::CachePayloadWriter::u64(out, field.size);
    internal::CachePayloadWriter::u64(out, field.alignment);
    internal::CachePayloadWriter::string(out, field.typeKey);
    internal::CachePayloadWriter::byte(out, field.bitOffset.has_value() ? 1U : 0U);
    internal::CachePayloadWriter::u64(out, field.bitOffset.value_or(0U));
    internal::CachePayloadWriter::byte(out, field.bitWidth.has_value() ? 1U : 0U);
    internal::CachePayloadWriter::u64(out, field.bitWidth.value_or(0U));
    internal::CachePayloadWriter::u64(out, field.volatileUnitByteOffset.value_or(~std::uint64_t{0}));
    internal::CachePayloadWriter::u64(out, field.volatileUnitBitOffset.value_or(0U));
    internal::CachePayloadWriter::u64(out, field.volatileUnitBytes.value_or(0U));
}

void appendPhysicalLayoutIdentity(std::string& out, std::span<const ProjectOopMirStructLayout> structLayouts,
                                  std::span<const ProjectOopMirClassLayout> classLayouts)
{
    internal::CachePayloadWriter::u64(out, structLayouts.size());
    for (const ProjectOopMirStructLayout& layout : structLayouts)
    {
        internal::CachePayloadWriter::u64(out, layout.typeOrdinal);
        internal::CachePayloadWriter::string(out, layout.typeKey);
        internal::CachePayloadWriter::u64(out, layout.size);
        internal::CachePayloadWriter::u64(out, layout.alignment);
        internal::CachePayloadWriter::byte(out, layout.isUnion ? 1U : 0U);
        internal::CachePayloadWriter::u64(out, layout.pack);
        internal::CachePayloadWriter::u64(out, layout.minimumAlignment);
        internal::CachePayloadWriter::byte(out, layout.hasExplicitFieldOffsets ? 1U : 0U);
        internal::CachePayloadWriter::u32(out, static_cast<std::uint32_t>(layout.abiPassing));
        internal::CachePayloadWriter::byte(out, layout.isImported ? 1U : 0U);
        internal::CachePayloadWriter::byte(out, layout.requiresDrop ? 1U : 0U);
        internal::CachePayloadWriter::string(out, layout.dropGlueEntryName);
        internal::CachePayloadWriter::u64(out, layout.fields.size());
        for (const ObjectFieldLayout& field : layout.fields)
        {
            appendObjectFieldIdentity(out, field);
        }
    }
    internal::CachePayloadWriter::u64(out, classLayouts.size());
    for (const ProjectOopMirClassLayout& layout : classLayouts)
    {
        internal::CachePayloadWriter::u64(out, layout.typeOrdinal);
        internal::CachePayloadWriter::string(out, layout.typeKey);
        internal::CachePayloadWriter::u64(out, layout.size);
        internal::CachePayloadWriter::u64(out, layout.alignment);
        internal::CachePayloadWriter::u64(out, layout.headerSize);
        internal::CachePayloadWriter::byte(out, layout.baseTypeOrdinal.has_value() ? 1U : 0U);
        internal::CachePayloadWriter::u64(out, layout.baseTypeOrdinal.value_or(0U));
        internal::CachePayloadWriter::u64(out, layout.baseSubobjectSize);
        internal::CachePayloadWriter::u64(out, layout.referenceSize);
        internal::CachePayloadWriter::u64(out, layout.referenceAlignment);
        internal::CachePayloadWriter::u64(out, layout.fields.size());
        for (const ObjectFieldLayout& field : layout.fields)
        {
            appendObjectFieldIdentity(out, field);
        }
    }
}

void appendTargetIdentity(std::string& out)
{
    const target::TargetInfo target = target::TargetInfo::WindowsX64();
    internal::CachePayloadWriter::string(out, target.architectureName());
    internal::CachePayloadWriter::string(out, target.operatingSystemName());
    internal::CachePayloadWriter::string(out, target.objectFormatName());
    internal::CachePayloadWriter::string(out, target.llvmTriple());
    internal::CachePayloadWriter::string(out, target.abiName());
    internal::CachePayloadWriter::string(out, target.cpuBaselineName());
    internal::CachePayloadWriter::string(out, target.llvmCpuName());
    internal::CachePayloadWriter::string(out, target.llvmFeatureString());
}

std::string dumpMirSemanticIdentity(const ProjectNameLookup& nameLookup, const ProjectMemberModel& memberModel,
                                    const ProjectObjectLayoutModel& objectLayoutModel,
                                    const ProjectVirtualDispatchModel& virtualDispatchModel,
                                    const ProjectInterfaceModel& interfaceModel,
                                    const ProjectDestructionModel& destructionModel)
{
    std::ostringstream output;
    ProjectNameLookupDumper{}.dump(nameLookup, output);
    ProjectMemberModelDumper{}.dump(memberModel, nameLookup, output);
    ProjectObjectLayoutModelDumper{}.dump(objectLayoutModel, memberModel, nameLookup, output);
    ProjectVirtualDispatchModelDumper{}.dump(virtualDispatchModel, memberModel, nameLookup, output);
    ProjectInterfaceModelDumper::dump(interfaceModel, output);
    ProjectDestructionModelDumper::dump(destructionModel, nameLookup, memberModel, output);
    return output.str();
}

std::string preLowerMirCacheKey(std::string_view compilationIdentity, const ProjectOopHirFunction& function,
                                std::size_t functionOrdinal)
{
    std::string material;
    internal::CachePayloadWriter::string(material, "nsc-mir-prelower-key-v7");
    internal::CachePayloadWriter::string(material, compilationIdentity);
    internal::CachePayloadWriter::u64(material, functionOrdinal);
    internal::CachePayloadWriter::string(material, serializeHirCacheIdentity(function));
    return digestCacheIdentity(material);
}

// NSC305-C04. Relocatable codec for a MIR node tree (the C4 cache payload). The syntax pointer is
// re-linked on restore; all scalars, strings, optionals, vectors and children round-trip.
void appendMirSyntaxReference(std::string& out, const ProjectOopMirNode& node,
                              const std::unordered_map<const ast::AstNode*, std::size_t>& syntaxIndices)
{
    const auto found = syntaxIndices.find(node.syntax);
    internal::CachePayloadWriter::byte(out, found != syntaxIndices.end() ? 1U : 0U);
    if (found != syntaxIndices.end())
    {
        internal::CachePayloadWriter::u64(out, found->second);
    }
}

void appendMirNodeCoreFields(std::string& out, const ProjectOopMirNode& node,
                             const std::unordered_map<const ast::AstNode*, std::size_t>& syntaxIndices)
{
    appendMirSyntaxReference(out, node, syntaxIndices);
    internal::CachePayloadWriter::u32(out, static_cast<std::uint32_t>(node.kind));
    internal::CachePayloadWriter::string(out, node.typeKey);
    internal::CachePayloadWriter::string(out, node.elementTypeKey);
    internal::CachePayloadWriter::string(out, node.stringValue);
    internal::CachePayloadWriter::string(out, node.debugDisplayName);
    internal::CachePayloadWriter::u32(out, static_cast<std::uint32_t>(node.operation));
    internal::CachePayloadWriter::u64(out, node.immediate);
    internal::CachePayloadWriter::u64(out, node.secondaryImmediate);
    internal::CachePayloadWriter::u64(out, node.integerValue);
    internal::CachePayloadWriter::u64(out, node.bitStorageSize);
    internal::CachePayloadWriter::u64(out, node.alignment);
    internal::CachePayloadWriter::u64(out, node.resultSuccessTag);
    internal::CachePayloadWriter::u64(out, node.resultErrorTag);
    internal::CachePayloadWriter::u64(out, node.resultReturnErrorTag);
    internal::CachePayloadWriter::string(out, node.resultSourceCarrierTypeKey);
    internal::CachePayloadWriter::string(out, node.resultSourceErrorTypeKey);
    internal::CachePayloadWriter::string(out, node.resultReturnCarrierTypeKey);
    internal::CachePayloadWriter::string(out, node.resultReturnErrorTypeKey);
    internal::CachePayloadWriter::string(out, node.allocatorDeallocateCalleeName);
    internal::CachePayloadWriter::string(out, node.calleeName);
    internal::CachePayloadWriter::string(out, node.secondaryCalleeName);
    internal::CachePayloadWriter::string(out, node.resultSuccessTestCalleeName);
    internal::CachePayloadWriter::string(out, node.resultSuccessExtractorCalleeName);
    internal::CachePayloadWriter::string(out, node.resultErrorExtractorCalleeName);
    internal::CachePayloadWriter::string(out, node.resultErrorFactoryCalleeName);
    internal::CachePayloadWriter::string(out, node.resultErrorConversionCalleeName);
}

void appendMirNodeShapeFields(std::string& out, const ProjectOopMirNode& node)
{
    const std::uint64_t floatingBits = [&]()
    {
        std::uint64_t bits = 0;
        static_assert(sizeof(double) == sizeof(std::uint64_t));
        std::memcpy(&bits, &node.floatingValue, sizeof(bits));
        return bits;
    }();
    internal::CachePayloadWriter::u64(out, floatingBits);
    internal::CachePayloadWriter::u64(out, static_cast<std::uint64_t>(node.trailingLengthRelativeOffset));
    internal::CachePayloadWriter::u32(
        out, node.variableLengthArrayRank ? static_cast<std::uint32_t>(node.variableLengthArrayRank) : 0U);
    internal::CachePayloadWriter::u32(out,
                                      node.nativeArrayRank ? static_cast<std::uint32_t>(node.nativeArrayRank) : 0U);
    internal::CachePayloadWriter::u32(out, static_cast<std::uint32_t>(node.argumentCount));
    internal::CachePayloadWriter::stringVector(out, node.argumentTypeKeys);
    const auto plan = node.cppVariadicCallPlan
                          ? interop::abi_plan::encodeVariadicCallPlanForCache(*node.cppVariadicCallPlan)
                          : std::nullopt;
    internal::CachePayloadWriter::string(out, !node.cppVariadicCallPlan ? std::string_view{}
                                              : plan                    ? std::string_view(*plan)
                                                                        : std::string_view("\0", 1));
    const auto pointerPlan = node.cppFunctionPointerPlan
                                 ? interop::abi_plan::encodeFunctionPointerPlanForCache(*node.cppFunctionPointerPlan)
                                 : std::nullopt;
    internal::CachePayloadWriter::string(out, !node.cppFunctionPointerPlan ? std::string_view{}
                                              : pointerPlan                ? std::string_view(*pointerPlan)
                                                                           : std::string_view("\0", 1));
    internal::CachePayloadWriter::stringVector(out, node.catchMatchedErrorTypeKeys);
    internal::CachePayloadWriter::u32(out, static_cast<std::uint32_t>(node.ownership));
    internal::CachePayloadWriter::u32(out, static_cast<std::uint32_t>(node.objectLifetimeOwnership));
    internal::CachePayloadWriter::u32(out, static_cast<std::uint32_t>(node.storageOwnership));
    internal::CachePayloadWriter::u32(out, static_cast<std::uint32_t>(node.captureMode));
}

void appendMirNodeFlags(std::string& out, const ProjectOopMirNode& node)
{
    // Boolean flags.
    std::uint32_t flags = 0U;
    auto setFlag = [&flags](std::uint32_t bit, bool value)
    {
        if (value)
        {
            flags |= (1U << bit);
        }
    };
    setFlag(0, node.booleanValue);
    setFlag(1, node.switchHasDefault);
    setFlag(2, node.hasTrailingLengthBounds);
    setFlag(3, node.referenceLocal);
    setFlag(4, node.referenceMutable);
    setFlag(5, node.staticLocal);
    setFlag(6, node.pinnedStorage);
    setFlag(7, node.referenceResult);
    setFlag(8, node.governingReference);
    setFlag(9, node.nullConditionalCall);
    setFlag(10, node.returnsAssignedValue);
    setFlag(11, node.mustTailCall);
    setFlag(12, node.automaticDestruction);
    setFlag(13, node.variableLengthArray);
    setFlag(14, node.placementConstructed);
    setFlag(15, node.stackPromotedObject);
    setFlag(16, node.volatileAccess);
    setFlag(17, node.allocationFailureReturnsNull);
    setFlag(18, node.zeroInitialize);
    setFlag(19, node.baseReceiver);
    setFlag(20, node.targetIsInterface);
    setFlag(21, node.dynamicDestruction);
    setFlag(22, node.valueTypeNoOpDeletion);
    setFlag(23, node.catchAll);
    setFlag(24, node.catchHasFilter);
    setFlag(25, node.catchExhaustive);
    setFlag(26, node.interfaceCleanupDispatch);
    setFlag(27, node.inlineAssemblyHasSideEffects);
    setFlag(28, node.inlineAssemblyClobbersMemory);
    setFlag(29, node.inlineAssemblyClobbersFlags);
    setFlag(30, node.cppMicrosoftVolatileSemantics.has_value());
    setFlag(31, node.cppMicrosoftVolatileSemantics.value_or(false));
    internal::CachePayloadWriter::u32(out, flags);
}

void appendMirOptionalU64(std::string& out, const std::optional<std::size_t>& value)
{
    out.push_back(value.has_value() ? '\x01' : '\x00');
    if (value.has_value())
    {
        internal::CachePayloadWriter::u64(out, static_cast<std::uint64_t>(*value));
    }
}

template <typename T> void appendMirOptionalEnum(std::string& out, const std::optional<T>& value)
{
    out.push_back(value.has_value() ? '\x01' : '\x00');
    if (value.has_value())
    {
        internal::CachePayloadWriter::u32(out, static_cast<std::uint32_t>(*value));
    }
}

void appendMirNodeOptionals(std::string& out, const ProjectOopMirNode& node)
{
    // Optional ordinals / enum optionals (present byte + value).
    appendMirOptionalU64(out, node.memberOrdinal);
    appendMirOptionalU64(out, node.namespaceFunctionOrdinal);
    appendMirOptionalU64(out, node.namespaceStateOrdinal);
    appendMirOptionalU64(out, node.secondaryMemberOrdinal);
    appendMirOptionalU64(out, node.resultSuccessTestMemberOrdinal);
    appendMirOptionalU64(out, node.resultSuccessExtractorMemberOrdinal);
    appendMirOptionalU64(out, node.resultErrorExtractorMemberOrdinal);
    appendMirOptionalU64(out, node.resultErrorFactoryMemberOrdinal);
    appendMirOptionalU64(out, node.resultErrorConversionMemberOrdinal);
    appendMirOptionalU64(out, node.localOrdinal);
    appendMirOptionalU64(out, node.parameterOrdinal);
    appendMirOptionalU64(out, node.constructionOrdinal);
    appendMirOptionalU64(out, node.targetTypeOrdinal);
    appendMirOptionalU64(out, node.exceptionTypeOrdinal);
    appendMirOptionalU64(out, node.cleanupRegionOrdinal);
    appendMirOptionalU64(out, node.mirRegionOrdinal);
    appendMirOptionalU64(out, node.exceptionTargetRegionOrdinal);
    appendMirOptionalU64(out, node.targetScopeOrdinal);
    appendMirOptionalU64(out, node.disposeContractMemberOrdinal);
    appendMirOptionalU64(out, node.disposeImplementationMemberOrdinal);
    appendMirOptionalU64(out, node.virtualSlot);
    appendMirOptionalU64(out, node.interfaceSlot);
    appendMirOptionalU64(out, node.allocatorContextLocalOrdinal);
    appendMirOptionalU64(out, node.allocatorDeallocateMemberOrdinal);
    appendMirOptionalU64(out, node.allocatorTypeOrdinal);
    appendMirOptionalEnum(out, node.cleanupContinuationKind);
    appendMirOptionalEnum(out, node.borrowKind);
    appendMirOptionalEnum(out, node.localBorrowSourceKind);
    appendMirOptionalEnum(out, node.conversionKind);
    appendMirOptionalU64(out, node.bitOffset);
    appendMirOptionalU64(out, node.bitWidth);
    appendMirOptionalU64(out, node.replaySpillOffset);
    appendMirOptionalU64(out, node.cppAtomicAlignmentBytes);
    // EN: T08-D15: the 32 flag bits are taken; this flag travels as its own byte.
    // ES: T08-D15: los 32 bits de banderas estan ocupados; esta bandera viaja en su propio byte.
    internal::CachePayloadWriter::byte(out, node.cppRecordElementAlignmentGuaranteed ? 1U : 0U);
}

void appendMirNodeVectors(std::string& out, const ProjectOopMirNode& node)
{
    // Vectors.
    internal::CachePayloadWriter::sizeVector(out, node.cleanupRegionOrdinals);
    internal::CachePayloadWriter::int64Vector(out, node.switchLabels);
    {
        std::vector<std::uint32_t> segments;
        segments.reserve(node.collectionSegments.size());
        for (const ProjectCollectionSegmentKind segment : node.collectionSegments)
        {
            segments.push_back(static_cast<std::uint32_t>(segment));
        }
        internal::CachePayloadWriter::u32Vector(out, segments);
    }
    internal::CachePayloadWriter::sizeVector(out, node.argumentParameterOrdinals);
}

// Serializes one node's scalar/string/flag fields (children recurse iteratively below).
void appendMirNodeFields(std::string& out, const ProjectOopMirNode& node,
                         const std::unordered_map<const ast::AstNode*, std::size_t>& syntaxIndices)
{
    appendMirNodeCoreFields(out, node, syntaxIndices);
    appendMirNodeShapeFields(out, node);
    appendMirNodeFlags(out, node);
    internal::CachePayloadWriter::byte(out, (node.cppAtomicAccess ? 1U : 0U) | (node.cppCBoolStorage ? 2U : 0U) |
                                                (node.threadLocalStorage ? 4U : 0U)); // L-103
    appendMirNodeOptionals(out, node);
    appendMirNodeVectors(out, node);
}

std::string serializeMirNodeTree(const ProjectOopMirNode* body, std::span<const ast::AstNode* const> syntaxTable)
{
    std::string out;
    std::unordered_map<const ast::AstNode*, std::size_t> syntaxIndices;
    for (std::size_t index = 0; index < syntaxTable.size(); ++index)
    {
        syntaxIndices.emplace(syntaxTable[index], index);
    }
    // Iterative pre-order: each node writes its fields + a child-count marker; the marker's
    // sentinel distinguishes a node from a null child.
    std::vector<const ProjectOopMirNode*> work;
    if (body != nullptr)
    {
        work.push_back(body);
    }
    while (!work.empty())
    {
        const ProjectOopMirNode* node = work.back();
        work.pop_back();
        if (node == nullptr)
        {
            internal::CachePayloadWriter::u32(out, 0xFFFFFFFEu); // null child marker
            continue;
        }
        internal::CachePayloadWriter::u32(out, 0xFFFFFFFFu); // node marker
        appendMirNodeFields(out, *node, syntaxIndices);
        internal::CachePayloadWriter::u32(out, static_cast<std::uint32_t>(node->children.size()));
        for (auto it = node->children.rbegin(); it != node->children.rend(); ++it)
        {
            work.push_back(it->get());
        }
    }
    internal::CachePayloadWriter::u32(out, 0xFFFFFFFEu); // end marker
    return out;
}

[[maybe_unused]] std::string serializeMirNodeTree(const ProjectOopMirNode* body)
{
    return serializeMirNodeTree(body, {});
}

bool readMirSyntaxReference(internal::CachePayloadReader& reader, ProjectOopMirNode& node,
                            std::span<const ast::AstNode* const> syntaxTable)
{
    std::uint8_t present = 0;
    if (!reader.byte(present))
    {
        return false;
    }
    if (present == 0U)
    {
        node.syntax = nullptr;
        return true;
    }
    std::uint64_t index = 0;
    if (!reader.u64(index) || index >= syntaxTable.size())
    {
        return false;
    }
    node.syntax = syntaxTable[static_cast<std::size_t>(index)];
    return node.syntax != nullptr;
}

bool readMirNodeCoreFields(internal::CachePayloadReader& reader, ProjectOopMirNode& node,
                           std::span<const ast::AstNode* const> syntaxTable)
{
    std::uint32_t u32 = 0;
    if (!readMirSyntaxReference(reader, node, syntaxTable))
    {
        return false;
    }
    if (!reader.u32(u32))
    {
        return false;
    }
    node.kind = static_cast<ProjectOopMirNodeKind>(u32);
    if (!reader.string(node.typeKey) || !reader.string(node.elementTypeKey) || !reader.string(node.stringValue) ||
        !reader.string(node.debugDisplayName))
    {
        return false;
    }
    if (!reader.u32(u32))
    {
        return false;
    }
    node.operation = static_cast<lexer::TokenKind>(u32);
    if (!reader.u64(node.immediate) || !reader.u64(node.secondaryImmediate) || !reader.u64(node.integerValue) ||
        !reader.u64(node.bitStorageSize) || !reader.u64(node.alignment))
    {
        return false;
    }
    if (!reader.u64(node.resultSuccessTag) || !reader.u64(node.resultErrorTag) ||
        !reader.u64(node.resultReturnErrorTag))
    {
        return false;
    }
    if (!reader.string(node.resultSourceCarrierTypeKey) || !reader.string(node.resultSourceErrorTypeKey) ||
        !reader.string(node.resultReturnCarrierTypeKey) || !reader.string(node.resultReturnErrorTypeKey))
    {
        return false;
    }
    if (!reader.string(node.allocatorDeallocateCalleeName) || !reader.string(node.calleeName) ||
        !reader.string(node.secondaryCalleeName) || !reader.string(node.resultSuccessTestCalleeName) ||
        !reader.string(node.resultSuccessExtractorCalleeName) || !reader.string(node.resultErrorExtractorCalleeName) ||
        !reader.string(node.resultErrorFactoryCalleeName) || !reader.string(node.resultErrorConversionCalleeName))
    {
        return false;
    }
    return true;
}

bool readMirNodeShapeFields(internal::CachePayloadReader& reader, ProjectOopMirNode& node)
{
    std::uint32_t u32 = 0;
    std::uint64_t u64 = 0;
    if (!reader.u64(u64))
    {
        return false;
    }
    std::memcpy(&node.floatingValue, &u64, sizeof(u64));
    if (!reader.u64(u64))
    {
        return false;
    }
    node.trailingLengthRelativeOffset = static_cast<std::int64_t>(u64);
    if (!reader.u32(u32))
    {
        return false;
    }
    node.variableLengthArrayRank = u32;
    if (!reader.u32(u32))
    {
        return false;
    }
    node.nativeArrayRank = u32;
    if (!reader.u32(u32))
    {
        return false;
    }
    node.argumentCount = u32;
    std::string variadicPlan, pointerPlan;
    if (!reader.stringVector(node.argumentTypeKeys) || !reader.string(variadicPlan) || !reader.string(pointerPlan) ||
        !reader.stringVector(node.catchMatchedErrorTypeKeys))
    {
        return false;
    }
    if (!variadicPlan.empty())
    {
        auto decoded = interop::abi_plan::decodeVariadicCallPlanFromCache(variadicPlan);
        if (!decoded)
        {
            return false;
        }
        node.cppVariadicCallPlan = std::make_shared<const interop::abi_plan::VariadicCallPlan>(std::move(*decoded));
    }
    if (!pointerPlan.empty())
    {
        auto decoded = interop::abi_plan::decodeFunctionPointerPlanFromCache(pointerPlan);
        if (!decoded)
        {
            return false;
        }
        node.cppFunctionPointerPlan = std::make_shared<const interop::abi_plan::Plan>(std::move(*decoded));
    }
    if (!reader.u32(u32))
    {
        return false;
    }
    node.ownership = static_cast<sema::OwnershipKind>(u32);
    if (!reader.u32(u32))
    {
        return false;
    }
    node.objectLifetimeOwnership = static_cast<sema::OwnershipKind>(u32);
    if (!reader.u32(u32))
    {
        return false;
    }
    node.storageOwnership = static_cast<sema::OwnershipKind>(u32);
    if (!reader.u32(u32))
    {
        return false;
    }
    node.captureMode = static_cast<language::CaptureMode>(u32);
    return true;
}

void applyMirNodeFlags(std::uint32_t flags, ProjectOopMirNode& node)
{
    const auto flag = [&](std::uint32_t bit)
    {
        return (flags & (1U << bit)) != 0U;
    };
    node.booleanValue = flag(0);
    node.switchHasDefault = flag(1);
    node.hasTrailingLengthBounds = flag(2);
    node.referenceLocal = flag(3);
    node.referenceMutable = flag(4);
    node.staticLocal = flag(5);
    node.pinnedStorage = flag(6);
    node.referenceResult = flag(7);
    node.governingReference = flag(8);
    node.nullConditionalCall = flag(9);
    node.returnsAssignedValue = flag(10);
    node.mustTailCall = flag(11);
    node.automaticDestruction = flag(12);
    node.variableLengthArray = flag(13);
    node.placementConstructed = flag(14);
    node.stackPromotedObject = flag(15);
    node.volatileAccess = flag(16);
    node.allocationFailureReturnsNull = flag(17);
    node.zeroInitialize = flag(18);
    node.baseReceiver = flag(19);
    node.targetIsInterface = flag(20);
    node.dynamicDestruction = flag(21);
    node.valueTypeNoOpDeletion = flag(22);
    node.catchAll = flag(23);
    node.catchHasFilter = flag(24);
    node.catchExhaustive = flag(25);
    node.interfaceCleanupDispatch = flag(26);
    node.inlineAssemblyHasSideEffects = flag(27);
    node.inlineAssemblyClobbersMemory = flag(28);
    node.inlineAssemblyClobbersFlags = flag(29);
    node.cppMicrosoftVolatileSemantics = flag(30) ? std::optional<bool>{flag(31)} : std::nullopt;
}

bool readMirOptionalU64(internal::CachePayloadReader& reader, std::optional<std::size_t>& value)
{
    std::uint8_t present = 0;
    if (!reader.byte(present))
    {
        return false;
    }
    if (!present)
    {
        value.reset();
        return true;
    }
    std::uint64_t u64 = 0;
    if (!reader.u64(u64))
    {
        return false;
    }
    value = static_cast<std::size_t>(u64);
    return true;
}

template <typename T> bool readMirOptionalEnum(internal::CachePayloadReader& reader, std::optional<T>& value)
{
    std::uint8_t present = 0;
    if (!reader.byte(present))
    {
        return false;
    }
    if (!present)
    {
        value.reset();
        return true;
    }
    std::uint32_t u32 = 0;
    if (!reader.u32(u32))
    {
        return false;
    }
    value = static_cast<T>(u32);
    return true;
}

bool readMirNodeOptionals(internal::CachePayloadReader& reader, ProjectOopMirNode& node)
{
    if (!readMirOptionalU64(reader, node.memberOrdinal) || !readMirOptionalU64(reader, node.namespaceFunctionOrdinal) ||
        !readMirOptionalU64(reader, node.namespaceStateOrdinal) ||
        !readMirOptionalU64(reader, node.secondaryMemberOrdinal) ||
        !readMirOptionalU64(reader, node.resultSuccessTestMemberOrdinal) ||
        !readMirOptionalU64(reader, node.resultSuccessExtractorMemberOrdinal) ||
        !readMirOptionalU64(reader, node.resultErrorExtractorMemberOrdinal) ||
        !readMirOptionalU64(reader, node.resultErrorFactoryMemberOrdinal) ||
        !readMirOptionalU64(reader, node.resultErrorConversionMemberOrdinal) ||
        !readMirOptionalU64(reader, node.localOrdinal) || !readMirOptionalU64(reader, node.parameterOrdinal) ||
        !readMirOptionalU64(reader, node.constructionOrdinal) || !readMirOptionalU64(reader, node.targetTypeOrdinal) ||
        !readMirOptionalU64(reader, node.exceptionTypeOrdinal) ||
        !readMirOptionalU64(reader, node.cleanupRegionOrdinal) || !readMirOptionalU64(reader, node.mirRegionOrdinal) ||
        !readMirOptionalU64(reader, node.exceptionTargetRegionOrdinal) ||
        !readMirOptionalU64(reader, node.targetScopeOrdinal) ||
        !readMirOptionalU64(reader, node.disposeContractMemberOrdinal) ||
        !readMirOptionalU64(reader, node.disposeImplementationMemberOrdinal) ||
        !readMirOptionalU64(reader, node.virtualSlot) || !readMirOptionalU64(reader, node.interfaceSlot) ||
        !readMirOptionalU64(reader, node.allocatorContextLocalOrdinal) ||
        !readMirOptionalU64(reader, node.allocatorDeallocateMemberOrdinal) ||
        !readMirOptionalU64(reader, node.allocatorTypeOrdinal) ||
        !readMirOptionalEnum(reader, node.cleanupContinuationKind) || !readMirOptionalEnum(reader, node.borrowKind) ||
        !readMirOptionalEnum(reader, node.localBorrowSourceKind) || !readMirOptionalEnum(reader, node.conversionKind) ||
        !readMirOptionalU64(reader, node.bitOffset) || !readMirOptionalU64(reader, node.bitWidth) ||
        !readMirOptionalU64(reader, node.replaySpillOffset) ||
        !readMirOptionalU64(reader, node.cppAtomicAlignmentBytes))
    {
        return false;
    }
    std::uint8_t recordElementAlignment = 0;
    if (!reader.byte(recordElementAlignment) || recordElementAlignment > 1)
    {
        return false;
    }
    node.cppRecordElementAlignmentGuaranteed = recordElementAlignment != 0;
    return true;
}

bool readMirSizeVector(internal::CachePayloadReader& reader, std::vector<std::size_t>& values)
{
    std::uint32_t count = 0;
    if (!reader.u32(count))
    {
        return false;
    }
    values.clear();
    values.reserve(count);
    for (std::uint32_t index = 0; index < count; ++index)
    {
        std::uint64_t value = 0;
        if (!reader.u64(value))
        {
            return false;
        }
        values.push_back(static_cast<std::size_t>(value));
    }
    return true;
}

bool readMirInt64Vector(internal::CachePayloadReader& reader, std::vector<std::int64_t>& values)
{
    std::uint32_t count = 0;
    if (!reader.u32(count))
    {
        return false;
    }
    values.clear();
    values.reserve(count);
    for (std::uint32_t index = 0; index < count; ++index)
    {
        std::uint64_t value = 0;
        if (!reader.u64(value))
        {
            return false;
        }
        values.push_back(static_cast<std::int64_t>(value));
    }
    return true;
}

bool readMirNodeVectors(internal::CachePayloadReader& reader, ProjectOopMirNode& node)
{
    if (!readMirSizeVector(reader, node.cleanupRegionOrdinals) || !readMirInt64Vector(reader, node.switchLabels))
    {
        return false;
    }
    {
        std::uint32_t count = 0;
        if (!reader.u32(count))
        {
            return false;
        }
        node.collectionSegments.clear();
        node.collectionSegments.reserve(count);
        for (std::uint32_t index = 0; index < count; ++index)
        {
            std::uint32_t segment = 0;
            if (!reader.u32(segment))
            {
                return false;
            }
            node.collectionSegments.push_back(static_cast<ProjectCollectionSegmentKind>(segment));
        }
    }
    return readMirSizeVector(reader, node.argumentParameterOrdinals);
}

// Reads one node's scalar/string/flag/optional/vector fields (symmetric to appendMirNodeFields).
bool readMirNodeFields(internal::CachePayloadReader& reader, ProjectOopMirNode& node,
                       std::span<const ast::AstNode* const> syntaxTable)
{
    if (!readMirNodeCoreFields(reader, node, syntaxTable) || !readMirNodeShapeFields(reader, node))
    {
        return false;
    }
    std::uint32_t flags = 0;
    if (!reader.u32(flags))
    {
        return false;
    }
    applyMirNodeFlags(flags, node);
    std::uint8_t atomicAccess = 0;
    if (!reader.byte(atomicAccess) || atomicAccess > 7)
    {
        return false;
    }
    node.cppAtomicAccess = (atomicAccess & 1U) != 0;
    node.cppCBoolStorage = (atomicAccess & 2U) != 0;
    node.threadLocalStorage = (atomicAccess & 4U) != 0; // L-103
    if (!readMirNodeOptionals(reader, node))
    {
        return false;
    }
    return readMirNodeVectors(reader, node);
}

bool readMirNodeRecord(internal::CachePayloadReader& reader, std::unique_ptr<ProjectOopMirNode>& out,
                       std::span<const ast::AstNode* const> syntaxTable)
{
    std::uint32_t marker = 0;
    if (!reader.u32(marker))
    {
        return false;
    }
    if (marker == 0xFFFFFFFEu)
    {
        out.reset();
        return true;
    }
    if (marker != 0xFFFFFFFFu)
    {
        return false;
    }
    auto node = std::make_unique<ProjectOopMirNode>();
    if (!readMirNodeFields(reader, *node, syntaxTable))
    {
        return false;
    }
    std::uint32_t childCount = 0;
    if (!reader.u32(childCount))
    {
        return false;
    }
    node->children.resize(childCount);
    out = std::move(node);
    return true;
}

void discardMirNodeTree(std::unique_ptr<ProjectOopMirNode>& root)
{
    std::vector<std::unique_ptr<ProjectOopMirNode>> work;
    if (root != nullptr)
    {
        work.push_back(std::move(root));
    }
    while (!work.empty())
    {
        std::unique_ptr<ProjectOopMirNode> node = std::move(work.back());
        work.pop_back();
        for (std::unique_ptr<ProjectOopMirNode>& child : node->children)
        {
            if (child != nullptr)
            {
                work.push_back(std::move(child));
            }
        }
        node->children.clear();
    }
}

bool readMirNode(internal::CachePayloadReader& reader, std::unique_ptr<ProjectOopMirNode>& out,
                 std::span<const ast::AstNode* const> syntaxTable)
{
    std::unique_ptr<ProjectOopMirNode> root;
    if (!readMirNodeRecord(reader, root, syntaxTable))
    {
        return false;
    }
    if (root == nullptr)
    {
        out.reset();
        return true;
    }
    std::vector<std::pair<ProjectOopMirNode*, std::size_t>> work;
    work.emplace_back(root.get(), 0U);
    while (!work.empty())
    {
        auto& [node, childIndex] = work.back();
        if (childIndex == node->children.size())
        {
            work.pop_back();
            continue;
        }
        std::unique_ptr<ProjectOopMirNode>& child = node->children[childIndex++];
        if (!readMirNodeRecord(reader, child, syntaxTable))
        {
            discardMirNodeTree(root);
            return false;
        }
        if (child != nullptr)
        {
            work.emplace_back(child.get(), 0U);
        }
    }
    out = std::move(root);
    return true;
}

bool restoreMirNodeTree(std::string_view bytes, std::unique_ptr<ProjectOopMirNode>& body,
                        std::span<const ast::AstNode* const> syntaxTable)
{
    internal::CachePayloadReader reader(bytes);
    if (!readMirNode(reader, body, syntaxTable))
    {
        return false;
    }
    if (body == nullptr)
    {
        return reader.remaining().empty();
    }
    std::uint32_t endMarker = 0;
    return reader.u32(endMarker) && endMarker == 0xFFFFFFFEu && reader.remaining().empty();
}

[[maybe_unused]] bool restoreMirNodeTree(std::string_view bytes, std::unique_ptr<ProjectOopMirNode>& body)
{
    return restoreMirNodeTree(bytes, body, {});
}

// NSC305-C04. Pre-order index of a node inside a MIR body (SIZE_MAX when absent); the C4 payload
// stores node pointers as these indices so they can be re-linked after the restore.
std::size_t nodePreorderIndex(const ProjectOopMirNode* body, const ProjectOopMirNode* target)
{
    if (body == nullptr || target == nullptr)
    {
        return std::numeric_limits<std::size_t>::max();
    }
    std::size_t index = 0;
    std::vector<const ProjectOopMirNode*> work;
    work.push_back(body);
    while (!work.empty())
    {
        const ProjectOopMirNode* node = work.back();
        work.pop_back();
        if (node == target)
        {
            return index;
        }
        ++index;
        // LKF-389: a null child is not a node; both walks skip it, so their numbering agrees.
        // LKF-389: un hijo nulo no es un nodo; ambos recorridos lo omiten, así su numeración coincide.
        for (auto it = node->children.rbegin(); it != node->children.rend(); ++it)
        {
            if (*it != nullptr)
            {
                work.push_back(it->get());
            }
        }
    }
    return std::numeric_limits<std::size_t>::max();
}

ProjectOopMirNode* nodeByPreorderIndex(ProjectOopMirNode* body, std::size_t targetIndex)
{
    if (body == nullptr)
    {
        return nullptr;
    }
    std::size_t index = 0;
    std::vector<ProjectOopMirNode*> work;
    work.push_back(body);
    while (!work.empty())
    {
        ProjectOopMirNode* node = work.back();
        work.pop_back();
        if (index == targetIndex)
        {
            return node;
        }
        ++index;
        for (auto it = node->children.rbegin(); it != node->children.rend(); ++it)
        {
            if (*it != nullptr)
            {
                work.push_back(it->get());
            }
        }
    }
    return nullptr;
}

// NSC305-C04. The MIR function's cache payload: the observable identity + the body node tree. The
// remaining function fields (ABI/effects/closure/exception flow) are the next serialization layer.
void appendMirFunctionIdentity(std::string& out, const ProjectOopMirFunction& function)
{
    internal::CachePayloadWriter::string(out, function.mangledName);
    internal::CachePayloadWriter::string(out, function.genericSpecializationKey);
    internal::CachePayloadWriter::string(out, function.returnTypeKey);
    internal::CachePayloadWriter::string(out, function.errorTypeKey);
    internal::CachePayloadWriter::stringVector(out, function.parameterTypeKeys);
    internal::CachePayloadWriter::stringVector(out, function.parameterNames);
    internal::CachePayloadWriter::stringVector(out, function.captureTypeKeys);
    internal::CachePayloadWriter::stringVector(out, function.captureNames);
    internal::CachePayloadWriter::stringVector(out, function.generatorParameterTypeKeys);
    internal::CachePayloadWriter::string(out, function.importDllName);
    internal::CachePayloadWriter::string(out, function.cAbiName);
    internal::CachePayloadWriter::string(out, function.cppMirrorSymbols); // MM1
    internal::CachePayloadWriter::string(out, function.debugDisplayName);
    internal::CachePayloadWriter::u64(out,
                                      function.memberOrdinal ? static_cast<std::uint64_t>(function.memberOrdinal) : 0U);
    internal::CachePayloadWriter::byte(out, function.namespaceFunctionOrdinal.has_value() ? 1U : 0U);
    if (function.namespaceFunctionOrdinal.has_value())
    {
        internal::CachePayloadWriter::u64(out, *function.namespaceFunctionOrdinal);
    }
    internal::CachePayloadWriter::u64(out, function.declaringTypeOrdinal);
    internal::CachePayloadWriter::u64(out, function.closureLayoutSize);
    internal::CachePayloadWriter::u64(out, function.closureLayoutAlignment);
    internal::CachePayloadWriter::u64(out, function.asyncFrameSize);
    internal::CachePayloadWriter::u32(out, static_cast<std::uint32_t>(function.inliningPolicy));
    internal::CachePayloadWriter::u32(out, static_cast<std::uint32_t>(function.callableTrait));
    internal::CachePayloadWriter::u32(out, static_cast<std::uint32_t>(function.frameStorage));
    internal::CachePayloadWriter::u32(out, static_cast<std::uint32_t>(function.memoryContracts.size()));
    for (const MemoryContractInfo& contract : function.memoryContracts)
    {
        internal::CachePayloadWriter::u32(out, static_cast<std::uint32_t>(contract.kind));
        internal::CachePayloadWriter::u32(out, static_cast<std::uint32_t>(contract.flags));
        internal::CachePayloadWriter::u32(out, contract.maxAllocCount);
        internal::CachePayloadWriter::u64(out, contract.maxBytes);
    }
    internal::CachePayloadWriter::u32(out, static_cast<std::uint32_t>(function.returnOwnership));
    out.push_back(function.lambdaOrdinal.has_value() ? '\x01' : '\x00');
    if (function.lambdaOrdinal.has_value())
    {
        internal::CachePayloadWriter::u64(out, static_cast<std::uint64_t>(*function.lambdaOrdinal));
    }
}

void appendMirFunctionFlags(std::string& out, const ProjectOopMirFunction& function)
{
    std::uint32_t flags = 0U;
    auto setFlag = [&flags](std::uint32_t bit, bool value)
    {
        if (value)
        {
            flags |= (1U << bit);
        }
    };
    setFlag(0, function.constructor);
    setFlag(1, function.destructor);
    setFlag(2, function.isStatic);
    setFlag(3, function.referenceReturn);
    setFlag(4, function.isNoHeap);
    setFlag(5, function.isExportedC);
    setFlag(6, function.isImportedC);
    setFlag(7, function.isVariadic);
    setFlag(8, function.isImportedNative);
    setFlag(9, function.isSyntheticImplicitConstructor);
    setFlag(10, function.importRequiresRuntimeBinding);
    setFlag(11, function.isLambda);
    setFlag(12, function.hasClosureEnvironment);
    setFlag(13, function.capturesThisCell);
    setFlag(14, function.isGeneratorConstructor);
    setFlag(15, function.isTransportedInlineBody);
    setFlag(16, function.cppDllImport);
    setFlag(17, function.isCppExternal);
    setFlag(18, function.cppVectorCall);
    setFlag(19, function.cppRegCall);
    setFlag(20, function.cppPreserveMost);
    setFlag(21, function.cppPreserveAll);
    setFlag(22, function.cppPreserveNone);
    internal::CachePayloadWriter::u32(out, flags);
}

void appendMirFunctionAbi(std::string& out, const ProjectOopMirFunction& function)
{
    internal::CachePayloadWriter::u32(out, function.effects.bits());
    internal::CachePayloadWriter::u32(out, static_cast<std::uint32_t>(function.abi.returnPassing));
    out.push_back(function.abi.hiddenReturnParameterOrdinal.has_value() ? '\x01' : '\x00');
    if (function.abi.hiddenReturnParameterOrdinal.has_value())
    {
        internal::CachePayloadWriter::u64(out, static_cast<std::uint64_t>(*function.abi.hiddenReturnParameterOrdinal));
    }
    {
        std::vector<std::uint32_t> passing;
        passing.reserve(function.abi.parameterPassing.size());
        for (const ProjectOopMirAbiPassing p : function.abi.parameterPassing)
        {
            passing.push_back(static_cast<std::uint32_t>(p));
        }
        internal::CachePayloadWriter::u32Vector(out, passing);
    }
    internal::CachePayloadWriter::sizeVector(out, function.abi.parameterPhysicalOrdinals);
    internal::CachePayloadWriter::u32(out, static_cast<std::uint32_t>(function.abi.physicalParameterCount));
    std::vector<std::uint32_t> passKinds;
    passKinds.reserve(function.parameterPassKinds.size());
    for (const ParameterPassKind kind : function.parameterPassKinds)
    {
        passKinds.push_back(static_cast<std::uint32_t>(kind));
    }
    internal::CachePayloadWriter::u32Vector(out, passKinds);
    std::vector<std::uint32_t> ownerships;
    ownerships.reserve(function.parameterOwnerships.size());
    for (const sema::OwnershipKind ownership : function.parameterOwnerships)
    {
        ownerships.push_back(static_cast<std::uint32_t>(ownership));
    }
    internal::CachePayloadWriter::u32Vector(out, ownerships);
    std::vector<std::uint32_t> objectSizeModes(function.cppObjectSizeModes.begin(), function.cppObjectSizeModes.end());
    internal::CachePayloadWriter::u32Vector(out, objectSizeModes);
    std::vector<std::uint32_t> bitIntWidths(function.cppBitIntWidths.begin(), function.cppBitIntWidths.end());
    internal::CachePayloadWriter::u32Vector(out, bitIntWidths);
}

template <typename Tuples> void appendMirAsyncTuples(std::string& out, const Tuples& tuples)
{
    internal::CachePayloadWriter::u32(out, static_cast<std::uint32_t>(tuples.size()));
    for (const auto& [ordinal, offset, typeKey] : tuples)
    {
        internal::CachePayloadWriter::u64(out, static_cast<std::uint64_t>(ordinal));
        internal::CachePayloadWriter::u64(out, offset);
        internal::CachePayloadWriter::string(out, typeKey);
    }
}

void appendMirFunctionCaptures(std::string& out, const ProjectOopMirFunction& function)
{
    appendMirAsyncTuples(out, function.asyncFrameLocals);
    appendMirAsyncTuples(out, function.asyncFrameParameters);
    appendMirAsyncTuples(out, function.asyncFrameObjects);
    {
        std::vector<std::uint32_t> kinds;
        kinds.reserve(function.captureSourceKinds.size());
        for (const MethodLambdaCaptureSourceKind kind : function.captureSourceKinds)
        {
            kinds.push_back(static_cast<std::uint32_t>(kind));
        }
        internal::CachePayloadWriter::u32Vector(out, kinds);
    }
    {
        std::vector<std::uint32_t> modes;
        modes.reserve(function.captureModes.size());
        for (const language::CaptureMode mode : function.captureModes)
        {
            modes.push_back(static_cast<std::uint32_t>(mode));
        }
        internal::CachePayloadWriter::u32Vector(out, modes);
    }
    internal::CachePayloadWriter::u32(out, static_cast<std::uint32_t>(function.captureOwnsValues.size()));
    for (const bool owns : function.captureOwnsValues)
    {
        out.push_back(owns ? '\x01' : '\x00');
    }
    internal::CachePayloadWriter::sizeVector(out, function.capturedLocalOrdinals);
    internal::CachePayloadWriter::sizeVector(out, function.capturedParameterOrdinals);
    internal::CachePayloadWriter::sizeVector(out, function.localOrdinals);
}

void appendMirFunctionCleanupRegions(std::string& out, const ProjectOopMirFunction& function)
{
    // Cleanup regions + exception flow (node pointers stored as pre-order indices).
    internal::CachePayloadWriter::u32(out, static_cast<std::uint32_t>(function.cleanupRegions.size()));
    for (const ProjectOopMirCleanupRegion& region : function.cleanupRegions)
    {
        internal::CachePayloadWriter::u64(out, static_cast<std::uint64_t>(region.ordinal));
        internal::CachePayloadWriter::u32(out, static_cast<std::uint32_t>(region.kind));
        internal::CachePayloadWriter::u64(
            out, static_cast<std::uint64_t>(nodePreorderIndex(function.body.get(), region.action)));
        out.push_back(region.localOrdinal.has_value() ? '\x01' : '\x00');
        if (region.localOrdinal.has_value())
        {
            internal::CachePayloadWriter::u64(out, *region.localOrdinal);
        }
        out.push_back(region.parameterOrdinal.has_value() ? '\x01' : '\x00');
        if (region.parameterOrdinal.has_value())
        {
            internal::CachePayloadWriter::u64(out, *region.parameterOrdinal);
        }
        internal::CachePayloadWriter::string(out, region.typeKey);
        internal::CachePayloadWriter::u32(out, static_cast<std::uint32_t>(region.ownership));
        out.push_back(region.automaticDestruction ? '\x01' : '\x00');
    }
}

void appendMirFunctionExceptionFlow(std::string& out, const ProjectOopMirFunction& function)
{
    out.push_back(function.exceptionFlow.requiresPersonality ? '\x01' : '\x00');
    internal::CachePayloadWriter::sizeVector(out, function.exceptionFlow.protectedRegionOrdinals);
    internal::CachePayloadWriter::u32(out, static_cast<std::uint32_t>(function.exceptionFlow.catchRegionCount));
    internal::CachePayloadWriter::u32(out, static_cast<std::uint32_t>(function.exceptionFlow.finallyRegionCount));
    internal::CachePayloadWriter::u32(out, static_cast<std::uint32_t>(function.exceptionFlow.nonlocalExits.size()));
    for (const ProjectOopMirNonlocalExit& exit : function.exceptionFlow.nonlocalExits)
    {
        internal::CachePayloadWriter::u32(out, static_cast<std::uint32_t>(exit.kind));
        internal::CachePayloadWriter::u64(
            out, static_cast<std::uint64_t>(nodePreorderIndex(function.body.get(), exit.node)));
        internal::CachePayloadWriter::sizeVector(out, exit.cleanupRegionOrdinals);
        out.push_back(exit.targetScopeOrdinal.has_value() ? '\x01' : '\x00');
        if (exit.targetScopeOrdinal.has_value())
        {
            internal::CachePayloadWriter::u64(out, *exit.targetScopeOrdinal);
        }
        out.push_back(exit.exceptionTargetRegionOrdinal.has_value() ? '\x01' : '\x00');
        if (exit.exceptionTargetRegionOrdinal.has_value())
        {
            internal::CachePayloadWriter::u64(out, *exit.exceptionTargetRegionOrdinal);
        }
        out.push_back(exit.cleanupContinuationKind.has_value() ? '\x01' : '\x00');
        if (exit.cleanupContinuationKind.has_value())
        {
            internal::CachePayloadWriter::u32(out, static_cast<std::uint32_t>(*exit.cleanupContinuationKind));
        }
    }
}

std::string serializeMirFunctionCore(const ProjectOopMirFunction& function, const ProjectOopHirFunction& source)
{
    std::string out;
    appendMirFunctionIdentity(out, function);
    appendMirFunctionFlags(out, function);
    appendMirFunctionAbi(out, function);
    appendMirFunctionCaptures(out, function);
    appendMirFunctionCleanupRegions(out, function);
    appendMirFunctionExceptionFlow(out, function);
    const std::vector<const ast::AstNode*> syntaxTable = collectHirSyntaxTable(source);
    out += serializeMirNodeTree(function.body.get(), syntaxTable);
    return out;
}

[[maybe_unused]] std::string serializeMirFunctionCore(const ProjectOopMirFunction& function)
{
    std::string out;
    appendMirFunctionIdentity(out, function);
    appendMirFunctionFlags(out, function);
    appendMirFunctionAbi(out, function);
    appendMirFunctionCaptures(out, function);
    appendMirFunctionCleanupRegions(out, function);
    appendMirFunctionExceptionFlow(out, function);
    out += serializeMirNodeTree(function.body.get());
    return out;
}

bool readMirFunctionIdentity(internal::CachePayloadReader& reader, ProjectOopMirFunction& function)
{
    std::uint32_t u32 = 0;
    std::uint64_t u64 = 0;
    if (!reader.string(function.mangledName) || !reader.string(function.genericSpecializationKey) ||
        !reader.string(function.returnTypeKey) || !reader.string(function.errorTypeKey) ||
        !reader.stringVector(function.parameterTypeKeys) || !reader.stringVector(function.parameterNames) ||
        !reader.stringVector(function.captureTypeKeys) || !reader.stringVector(function.captureNames) ||
        !reader.stringVector(function.generatorParameterTypeKeys) || !reader.string(function.importDllName) ||
        !reader.string(function.cAbiName) || !reader.string(function.cppMirrorSymbols) ||
        !reader.string(function.debugDisplayName) || !reader.u64(u64))
    {
        return false;
    }
    function.memberOrdinal = static_cast<std::size_t>(u64);
    std::uint8_t namespacePresent = 0;
    if (!reader.byte(namespacePresent))
    {
        return false;
    }
    if (namespacePresent != 0U)
    {
        if (!reader.u64(u64))
        {
            return false;
        }
        function.namespaceFunctionOrdinal = static_cast<std::size_t>(u64);
    }
    else
    {
        function.namespaceFunctionOrdinal.reset();
    }
    if (!reader.u64(function.declaringTypeOrdinal) || !reader.u64(function.closureLayoutSize) ||
        !reader.u64(function.closureLayoutAlignment) || !reader.u64(function.asyncFrameSize) || !reader.u32(u32))
    {
        return false;
    }
    function.inliningPolicy = static_cast<InliningPolicy>(u32);
    if (!reader.u32(u32))
    {
        return false;
    }
    function.callableTrait = static_cast<language::CallableTrait>(u32);
    if (!reader.u32(u32))
    {
        return false;
    }
    function.frameStorage = static_cast<language::FrameStorage>(u32);
    if (!reader.u32(u32))
    {
        return false;
    }
    function.memoryContracts.clear();
    function.memoryContracts.reserve(u32);
    for (std::uint32_t index = 0; index < u32; ++index)
    {
        std::uint32_t kind = 0;
        std::uint32_t flags = 0;
        std::uint32_t maxAllocCount = 0;
        std::uint64_t maxBytes = 0;
        if (!reader.u32(kind) || !reader.u32(flags) || !reader.u32(maxAllocCount) || !reader.u64(maxBytes))
        {
            return false;
        }
        function.memoryContracts.push_back(MemoryContractInfo{
            static_cast<MemoryContractKind>(kind), static_cast<std::uint16_t>(flags), maxAllocCount, maxBytes});
    }
    if (!reader.u32(u32))
    {
        return false;
    }
    function.returnOwnership = static_cast<sema::OwnershipKind>(u32);
    std::uint8_t lambdaPresent = 0;
    if (!reader.byte(lambdaPresent))
    {
        return false;
    }
    if (lambdaPresent)
    {
        if (!reader.u64(u64))
        {
            return false;
        }
        function.lambdaOrdinal = static_cast<std::size_t>(u64);
    }
    else
    {
        function.lambdaOrdinal.reset();
    }
    return true;
}

bool readMirFunctionFlags(internal::CachePayloadReader& reader, ProjectOopMirFunction& function)
{
    std::uint32_t flags = 0;
    if (!reader.u32(flags))
    {
        return false;
    }
    const auto flag = [&](std::uint32_t bit)
    {
        return (flags & (1U << bit)) != 0U;
    };
    function.constructor = flag(0);
    function.destructor = flag(1);
    function.isStatic = flag(2);
    function.referenceReturn = flag(3);
    function.isNoHeap = flag(4);
    function.isExportedC = flag(5);
    function.isImportedC = flag(6);
    function.isVariadic = flag(7);
    function.isImportedNative = flag(8);
    function.isSyntheticImplicitConstructor = flag(9);
    function.importRequiresRuntimeBinding = flag(10);
    function.isLambda = flag(11);
    function.hasClosureEnvironment = flag(12);
    function.capturesThisCell = flag(13);
    function.isGeneratorConstructor = flag(14);
    function.isTransportedInlineBody = flag(15);
    function.cppDllImport = flag(16);
    function.isCppExternal = flag(17);
    function.cppVectorCall = flag(18);
    function.cppRegCall = flag(19);
    function.cppPreserveMost = flag(20);
    function.cppPreserveAll = flag(21);
    function.cppPreserveNone = flag(22);
    return true;
}

bool readMirFunctionEffects(internal::CachePayloadReader& reader, ProjectOopMirFunction& function)
{
    std::uint32_t effectBits = 0;
    if (!reader.u32(effectBits))
    {
        return false;
    }
    function.effects = sema::EffectSet{};
    for (const sema::Effect effect : {sema::Effect::Unsafe, sema::Effect::Throws, sema::Effect::Async,
                                      sema::Effect::Comptime, sema::Effect::NoHeap, sema::Effect::Generator})
    {
        if ((effectBits & static_cast<std::uint32_t>(effect)) != 0U)
        {
            function.effects = function.effects.with(effect);
        }
    }
    return true;
}

template <typename Value> bool readMirEnumVector(internal::CachePayloadReader& reader, std::vector<Value>& values)
{
    std::uint32_t count = 0;
    if (!reader.u32(count))
    {
        return false;
    }
    values.clear();
    values.reserve(count);
    for (std::uint32_t index = 0; index < count; ++index)
    {
        std::uint32_t value = 0;
        if (!reader.u32(value))
        {
            return false;
        }
        values.push_back(static_cast<Value>(value));
    }
    return true;
}

bool readMirFunctionAbi(internal::CachePayloadReader& reader, ProjectOopMirFunction& function)
{
    std::uint32_t u32 = 0;
    std::uint64_t u64 = 0;
    if (!reader.u32(u32))
    {
        return false;
    }
    function.abi.returnPassing = static_cast<ProjectOopMirAbiPassing>(u32);
    std::uint8_t hiddenPresent = 0;
    if (!reader.byte(hiddenPresent))
    {
        return false;
    }
    if (hiddenPresent != 0U)
    {
        if (!reader.u64(u64))
        {
            return false;
        }
        function.abi.hiddenReturnParameterOrdinal = static_cast<std::size_t>(u64);
    }
    else
    {
        function.abi.hiddenReturnParameterOrdinal.reset();
    }
    if (!reader.u32(u32))
    {
        return false;
    }
    std::vector<std::uint32_t> passing;
    passing.reserve(u32);
    for (std::uint32_t index = 0; index < u32; ++index)
    {
        std::uint32_t value = 0;
        if (!reader.u32(value))
        {
            return false;
        }
        passing.push_back(value);
    }
    function.abi.parameterPassing.clear();
    function.abi.parameterPassing.reserve(passing.size());
    for (const std::uint32_t value : passing)
    {
        function.abi.parameterPassing.push_back(static_cast<ProjectOopMirAbiPassing>(value));
    }
    if (!readMirSizeVector(reader, function.abi.parameterPhysicalOrdinals))
    {
        return false;
    }
    if (!reader.u32(u32))
    {
        return false;
    }
    function.abi.physicalParameterCount = u32;
    return readMirEnumVector(reader, function.parameterPassKinds) &&
           readMirEnumVector(reader, function.parameterOwnerships) &&
           readMirEnumVector(reader, function.cppObjectSizeModes) &&
           readMirEnumVector(reader, function.cppBitIntWidths);
}

template <typename Tuples> bool readMirAsyncTuples(internal::CachePayloadReader& reader, Tuples& tuples)
{
    std::uint32_t count = 0;
    if (!reader.u32(count))
    {
        return false;
    }
    tuples.clear();
    tuples.reserve(count);
    for (std::uint32_t index = 0; index < count; ++index)
    {
        std::uint64_t ordinalValue = 0;
        std::uint64_t offset = 0;
        std::string typeKey;
        if (!reader.u64(ordinalValue))
        {
            return false;
        }
        const std::size_t ordinal = static_cast<std::size_t>(ordinalValue);
        if (!reader.u64(offset) || !reader.string(typeKey))
        {
            return false;
        }
        tuples.emplace_back(ordinal, offset, std::move(typeKey));
    }
    return true;
}

bool readMirFunctionCaptures(internal::CachePayloadReader& reader, ProjectOopMirFunction& function)
{
    if (!readMirAsyncTuples(reader, function.asyncFrameLocals) ||
        !readMirAsyncTuples(reader, function.asyncFrameParameters) ||
        !readMirAsyncTuples(reader, function.asyncFrameObjects))
    {
        return false;
    }
    std::uint32_t count = 0;
    if (!reader.u32(count))
    {
        return false;
    }
    function.captureSourceKinds.clear();
    function.captureSourceKinds.reserve(count);
    for (std::uint32_t index = 0; index < count; ++index)
    {
        std::uint32_t kind = 0;
        if (!reader.u32(kind))
        {
            return false;
        }
        function.captureSourceKinds.push_back(static_cast<MethodLambdaCaptureSourceKind>(kind));
    }
    if (!reader.u32(count))
    {
        return false;
    }
    function.captureModes.clear();
    function.captureModes.reserve(count);
    for (std::uint32_t index = 0; index < count; ++index)
    {
        std::uint32_t mode = 0;
        if (!reader.u32(mode))
        {
            return false;
        }
        function.captureModes.push_back(static_cast<language::CaptureMode>(mode));
    }
    if (!reader.u32(count))
    {
        return false;
    }
    function.captureOwnsValues.clear();
    function.captureOwnsValues.reserve(count);
    for (std::uint32_t index = 0; index < count; ++index)
    {
        std::uint8_t owns = 0;
        if (!reader.byte(owns))
        {
            return false;
        }
        function.captureOwnsValues.push_back(owns != 0U);
    }
    return readMirSizeVector(reader, function.capturedLocalOrdinals) &&
           readMirSizeVector(reader, function.capturedParameterOrdinals) &&
           readMirSizeVector(reader, function.localOrdinals);
}

bool readMirCleanupRegion(internal::CachePayloadReader& reader, ProjectOopMirCleanupRegion& region,
                          std::size_t& actionIndex)
{
    std::uint32_t u32 = 0;
    std::uint64_t u64 = 0;
    if (!reader.u64(u64))
    {
        return false;
    }
    region.ordinal = static_cast<std::size_t>(u64);
    if (!reader.u32(u32))
    {
        return false;
    }
    region.kind = static_cast<ProjectOopMirCleanupKind>(u32);
    if (!reader.u64(u64))
    {
        return false;
    }
    actionIndex = static_cast<std::size_t>(u64);
    std::uint8_t present = 0;
    if (!reader.byte(present))
    {
        return false;
    }
    if (present != 0U)
    {
        if (!reader.u64(u64))
        {
            return false;
        }
        region.localOrdinal = static_cast<std::size_t>(u64);
    }
    if (!reader.byte(present))
    {
        return false;
    }
    if (present != 0U)
    {
        if (!reader.u64(u64))
        {
            return false;
        }
        region.parameterOrdinal = static_cast<std::size_t>(u64);
    }
    if (!reader.string(region.typeKey))
    {
        return false;
    }
    if (!reader.u32(u32))
    {
        return false;
    }
    region.ownership = static_cast<sema::OwnershipKind>(u32);
    if (!reader.byte(present))
    {
        return false;
    }
    region.automaticDestruction = present != 0U;
    return true;
}

bool readMirFunctionCleanupRegions(internal::CachePayloadReader& reader, ProjectOopMirFunction& function,
                                   std::vector<std::size_t>& regionActionIndices)
{
    // Cleanup regions + exception flow (node pointers as pre-order indices, re-linked after body).
    std::uint32_t count = 0;
    if (!reader.u32(count))
    {
        return false;
    }
    function.cleanupRegions.clear();
    function.cleanupRegions.reserve(count);
    regionActionIndices.reserve(count);
    for (std::uint32_t index = 0; index < count; ++index)
    {
        ProjectOopMirCleanupRegion region;
        std::size_t actionIndex = 0;
        if (!readMirCleanupRegion(reader, region, actionIndex))
        {
            return false;
        }
        regionActionIndices.push_back(actionIndex);
        function.cleanupRegions.push_back(std::move(region));
    }
    return true;
}

bool readMirNonlocalExit(internal::CachePayloadReader& reader, ProjectOopMirNonlocalExit& exit, std::size_t& nodeIndex)
{
    std::uint32_t u32 = 0;
    std::uint64_t u64 = 0;
    if (!reader.u32(u32))
    {
        return false;
    }
    exit.kind = static_cast<ProjectOopMirNonlocalExitKind>(u32);
    if (!reader.u64(u64))
    {
        return false;
    }
    nodeIndex = static_cast<std::size_t>(u64);
    if (!readMirSizeVector(reader, exit.cleanupRegionOrdinals))
    {
        return false;
    }
    std::uint8_t present = 0;
    if (!reader.byte(present))
    {
        return false;
    }
    if (present != 0U)
    {
        if (!reader.u64(u64))
        {
            return false;
        }
        exit.targetScopeOrdinal = static_cast<std::size_t>(u64);
    }
    if (!reader.byte(present))
    {
        return false;
    }
    if (present != 0U)
    {
        if (!reader.u64(u64))
        {
            return false;
        }
        exit.exceptionTargetRegionOrdinal = static_cast<std::size_t>(u64);
    }
    if (!reader.byte(present))
    {
        return false;
    }
    if (present != 0U)
    {
        if (!reader.u32(u32))
        {
            return false;
        }
        exit.cleanupContinuationKind = static_cast<MethodCleanupContinuationKind>(u32);
    }
    return true;
}

bool readMirFunctionExceptionFlow(internal::CachePayloadReader& reader, ProjectOopMirFunction& function,
                                  std::vector<std::size_t>& exitNodeIndices)
{
    std::uint8_t requiresPersonality = 0;
    if (!reader.byte(requiresPersonality))
    {
        return false;
    }
    function.exceptionFlow.requiresPersonality = requiresPersonality != 0U;
    if (!readMirSizeVector(reader, function.exceptionFlow.protectedRegionOrdinals))
    {
        return false;
    }
    std::uint32_t u32 = 0;
    if (!reader.u32(u32))
    {
        return false;
    }
    function.exceptionFlow.catchRegionCount = u32;
    if (!reader.u32(u32))
    {
        return false;
    }
    function.exceptionFlow.finallyRegionCount = u32;
    if (!reader.u32(u32))
    {
        return false;
    }
    function.exceptionFlow.nonlocalExits.clear();
    function.exceptionFlow.nonlocalExits.reserve(u32);
    exitNodeIndices.reserve(u32);
    for (std::uint32_t index = 0; index < u32; ++index)
    {
        ProjectOopMirNonlocalExit exit;
        std::size_t nodeIndex = 0;
        if (!readMirNonlocalExit(reader, exit, nodeIndex))
        {
            return false;
        }
        exitNodeIndices.push_back(nodeIndex);
        function.exceptionFlow.nonlocalExits.push_back(std::move(exit));
    }
    return true;
}

bool restoreMirFunctionCoreWithSyntax(std::string_view bytes, ProjectOopMirFunction& function,
                                      std::span<const ast::AstNode* const> syntaxTable)
{
    internal::CachePayloadReader reader(bytes);
    if (!readMirFunctionIdentity(reader, function) || !readMirFunctionFlags(reader, function) ||
        !readMirFunctionEffects(reader, function) || !readMirFunctionAbi(reader, function) ||
        !readMirFunctionCaptures(reader, function))
    {
        return false;
    }

    std::vector<std::size_t> regionActionIndices;
    std::vector<std::size_t> exitNodeIndices;
    if (!readMirFunctionCleanupRegions(reader, function, regionActionIndices) ||
        !readMirFunctionExceptionFlow(reader, function, exitNodeIndices))
    {
        return false;
    }
    if (!restoreMirNodeTree(reader.remaining(), function.body, syntaxTable))
    {
        return false;
    }
    for (std::size_t i = 0; i < function.cleanupRegions.size(); ++i)
    {
        function.cleanupRegions[i].action = nodeByPreorderIndex(function.body.get(), regionActionIndices[i]);
        if (regionActionIndices[i] != std::numeric_limits<std::size_t>::max() &&
            function.cleanupRegions[i].action == nullptr)
        {
            return false;
        }
    }
    for (std::size_t i = 0; i < function.exceptionFlow.nonlocalExits.size(); ++i)
    {
        function.exceptionFlow.nonlocalExits[i].node = nodeByPreorderIndex(function.body.get(), exitNodeIndices[i]);
        if (exitNodeIndices[i] != std::numeric_limits<std::size_t>::max() &&
            function.exceptionFlow.nonlocalExits[i].node == nullptr)
        {
            return false;
        }
    }
    return true;
}

bool restoreMirFunctionCore(std::string_view bytes, ProjectOopMirFunction& function,
                            const ProjectOopHirFunction& source)
{
    const std::vector<const ast::AstNode*> syntaxTable = collectHirSyntaxTable(source);
    if (!restoreMirFunctionCoreWithSyntax(bytes, function, syntaxTable))
    {
        return false;
    }
    // The plan belongs to the current HIR declaration, not to cached syntax.
    function.cppVariadicBasePlan = source.cppVariadicBasePlan;
    // X2-05: so do the C++ construction contracts. / Tambien los contratos de construccion C++.
    function.cppFactoryConstruction = source.cppFactoryConstruction;
    function.cppConstructedResult = source.cppConstructedResult;
    function.cppCalleeDestroyedParameters = source.cppCalleeDestroyedParameters;
    return true;
}

[[maybe_unused]] bool restoreMirFunctionCore(std::string_view bytes, ProjectOopMirFunction& function)
{
    return restoreMirFunctionCoreWithSyntax(bytes, function, {});
}

bool matchesHirFunctionCore(const ProjectOopMirFunction& function, const ProjectOopHirFunction& source)
{
    return function.memberOrdinal == source.memberOrdinal &&
           function.namespaceFunctionOrdinal == source.namespaceFunctionOrdinal &&
           function.declaringTypeOrdinal == source.declaringTypeOrdinal &&
           function.genericSpecializationKey == source.genericSpecializationKey &&
           function.mangledName == source.mangledName && function.debugDisplayName == source.debugDisplayName &&
           function.returnTypeKey == source.returnTypeKey && function.errorTypeKey == source.errorTypeKey &&
           function.frameStorage == source.frameStorage && function.memoryContracts == source.memoryContracts &&
           function.returnOwnership == source.returnOwnership && function.inliningPolicy == source.inliningPolicy &&
           function.effects.bits() == source.effects.bits();
}

bool matchesHirFunctionFlags(const ProjectOopMirFunction& function, const ProjectOopHirFunction& source)
{
    return function.constructor == source.constructor && function.destructor == source.destructor &&
           function.isStatic == source.isStatic && function.referenceReturn == source.referenceReturn &&
           function.isNoHeap == source.isNoHeap && function.isExportedC == source.isExportedC &&
           function.isImportedC == source.isImportedC && function.cppDllImport == source.cppDllImport &&
           function.isVariadic == source.isVariadic && function.isImportedNative == source.isImportedNative &&
           function.isCppExternal == source.isCppExternal && function.cppVectorCall == source.cppVectorCall &&
           function.cppRegCall == source.cppRegCall && function.cppPreserveMost == source.cppPreserveMost &&
           function.cppPreserveNone == source.cppPreserveNone && function.cppPreserveAll == source.cppPreserveAll &&
           function.isTransportedInlineBody == source.isTransportedInlineBody &&
           function.isSyntheticImplicitConstructor == source.isSyntheticImplicitConstructor &&
           function.importRequiresRuntimeBinding == source.importRequiresRuntimeBinding &&
           function.isLambda == source.isLambda && function.hasClosureEnvironment == source.hasClosureEnvironment &&
           function.capturesThisCell == source.capturesThisCell &&
           function.isGeneratorConstructor == source.isGeneratorConstructor;
}

bool matchesHirFunctionNames(const ProjectOopMirFunction& function, const ProjectOopHirFunction& source)
{
    return function.importDllName == source.importDllName && function.cAbiName == source.cAbiName &&
           function.cppMirrorSymbols == source.cppMirrorSymbols && function.lambdaOrdinal == source.lambdaOrdinal &&
           function.captureTypeKeys == source.captureTypeKeys && function.captureNames == source.captureNames &&
           function.parameterNames == source.parameterNames && function.parameterTypeKeys == source.parameterTypeKeys &&
           function.cppObjectSizeModes == source.cppObjectSizeModes &&
           function.cppBitIntWidths == source.cppBitIntWidths &&
           function.generatorParameterTypeKeys == source.generatorParameterTypeKeys;
}

bool matchesHirFunctionCaptures(const ProjectOopMirFunction& function, const ProjectOopHirFunction& source)
{
    return function.captureSourceKinds == source.captureSourceKinds && function.captureModes == source.captureModes &&
           function.captureOwnsValues == source.captureOwnsValues && function.callableTrait == source.callableTrait &&
           function.closureLayoutSize == source.closureLayoutSize &&
           function.closureLayoutAlignment == source.closureLayoutAlignment &&
           function.capturedLocalOrdinals == source.capturedLocalOrdinals &&
           function.capturedParameterOrdinals == source.capturedParameterOrdinals &&
           function.parameterPassKinds == source.parameterPassKinds &&
           function.parameterOwnerships == source.parameterOwnerships && function.localOrdinals == source.localOrdinals;
}

bool matchesHirFunctionIdentity(const ProjectOopMirFunction& function, const ProjectOopHirFunction& source)
{
    return matchesHirFunctionCore(function, source) && matchesHirFunctionFlags(function, source) &&
           matchesHirFunctionNames(function, source) && matchesHirFunctionCaptures(function, source);
}

// The fast path is deliberately limited to scalar signatures and the HIR
// subset already checked by FunctionProducts. A cleanup still depends on
// nonlocal facts not represented in this record and stays on the normal path.
bool localMirCandidate(const ProjectOopMirFunction& f)
{
    return f.body && f.cleanupRegions.empty() && !f.exceptionFlow.requiresPersonality &&
           f.exceptionFlow.protectedRegionOrdinals.empty() && !f.cppAbiPlan && !f.cppVariadicBasePlan &&
           !f.exceptionFlow.catchRegionCount && !f.exceptionFlow.finallyRegionCount && f.localOrdinals.empty() &&
           !f.namespaceFunctionOrdinal && !f.isLambda && !f.isSyntheticImplicitConstructor && !f.isImportedC &&
           !f.isImportedNative;
}

using LocalSlot = internal::FunctionProducts::Slot;

bool restoreLocalMir(const LocalSlot& slot, const ProjectOopHirFunction& source, ProjectOopMirFunction& restored)
{
    if (!slot.reused || slot.mir.empty())
    {
        return false;
    }
    std::vector<std::size_t> calls, scopes;
    std::string key, payload;
    internal::DetachedArchive<true> read(slot.mir);
    if (!read(key) || key != slot.mirKey || !read(calls, scopes, payload) || !read.exhausted() ||
        calls.size() != slot.callees.size() || scopes.size() != slot.scopes.size() ||
        !restoreMirFunctionCore(payload, restored, source) || !localMirCandidate(restored))
    {
        return false;
    }

    restored.memberOrdinal = source.memberOrdinal;
    restored.declaringTypeOrdinal = source.declaringTypeOrdinal;
    if (!matchesHirFunctionIdentity(restored, source))
    {
        return false;
    }
    std::unordered_map<std::size_t, std::size_t> callMap;
    callMap.reserve(calls.size());
    for (std::size_t i = 0; i < calls.size(); ++i)
    {
        callMap.try_emplace(calls[i], slot.callees[i]);
    }
    std::unordered_map<std::size_t, std::size_t> scopeMap;
    scopeMap.reserve(scopes.size());
    for (std::size_t i = 0; i < scopes.size(); ++i)
    {
        scopeMap.try_emplace(scopes[i], slot.scopes[i]);
    }
    const auto relocate =
        [](std::optional<std::size_t>& ordinal, const std::unordered_map<std::size_t, std::size_t>& map)
    {
        if (!ordinal)
        {
            return true;
        }
        const auto it = map.find(*ordinal);
        if (it == map.end())
        {
            return false;
        }
        ordinal = it->second;
        return true;
    };
    for (auto& exit : restored.exceptionFlow.nonlocalExits)
    {
        if (!exit.node || !exit.cleanupRegionOrdinals.empty() || exit.exceptionTargetRegionOrdinal ||
            !relocate(exit.targetScopeOrdinal, scopeMap))
        {
            return false;
        }
    }
    std::vector<ProjectOopMirNode*> nodes{restored.body.get()};
    while (!nodes.empty())
    {
        auto* node = nodes.back();
        nodes.pop_back();
        if (!node || !relocate(node->memberOrdinal, callMap) || !relocate(node->targetScopeOrdinal, scopeMap) ||
            node->secondaryMemberOrdinal || node->targetTypeOrdinal || node->namespaceFunctionOrdinal ||
            node->namespaceStateOrdinal || node->localOrdinal || node->constructionOrdinal ||
            node->exceptionTypeOrdinal || node->cleanupRegionOrdinal || !node->cleanupRegionOrdinals.empty() ||
            node->disposeContractMemberOrdinal || node->disposeImplementationMemberOrdinal ||
            node->allocatorContextLocalOrdinal || node->allocatorDeallocateMemberOrdinal ||
            node->allocatorTypeOrdinal ||
            (node->parameterOrdinal && *node->parameterOrdinal >= source.parameterTypeKeys.size()))
        {
            return false;
        }
        for (auto& child : node->children)
        {
            nodes.push_back(child.get());
        }
    }
    return true;
}

// NSC-LIMIT-009. Solo se llama sobre claves de identidad, de modo que delega en el codificador
// que conserva el `+`. Antes aplastaba `+` y `.` al mismo `_` y el descriptor, la vtable y el mapa
// de interfaces de `N.Outer+Item` chocaban con los de `N.Outer.Item`.
} // namespace

// NSC305-C04. MIR cache consumer: persist/validate the built functions by implementation fingerprint.
void ProjectOopMirModel::setMirCacheRoot(std::filesystem::path root)
{
    mirCache_.setRoot(std::move(root));
}

// Calculates one stable slot key while HIR is still the input and before any callable is lowered.
// The global digest covers compiler, target, options and semantic/ABI models; the per-slot digest
// adds the exhaustive HIR function identity. T2.4 may therefore consume only pre-lowering inputs.
void ProjectOopMirModel::calculateMirCacheKeys(const ProjectOopHirModel& hirModel)
{
    mirCacheKeys_.clear();
    if (!mirCache_.enabled())
    {
        return;
    }
    std::string compilationIdentity;
    internal::CachePayloadWriter::string(compilationIdentity, "nsc-mir-compilation-identity-v1");
    internal::CachePayloadWriter::string(compilationIdentity, kCompilerBuildId);
    appendTargetIdentity(compilationIdentity);
    internal::CachePayloadWriter::u32(compilationIdentity, static_cast<std::uint32_t>(panicProfile_));
    internal::CachePayloadWriter::string(compilationIdentity, panicHandler_);
    internal::CachePayloadWriter::string(compilationIdentity, ProjectOopHirModelDumper::dump(hirModel));
    if (nameLookup_ != nullptr && memberModel_ != nullptr && objectLayoutModel_ != nullptr &&
        virtualDispatchModel_ != nullptr && interfaceModel_ != nullptr && destructionModel_ != nullptr)
    {
        internal::CachePayloadWriter::string(
            compilationIdentity, dumpMirSemanticIdentity(*nameLookup_, *memberModel_, *objectLayoutModel_,
                                                         *virtualDispatchModel_, *interfaceModel_, *destructionModel_));
    }
    appendPhysicalLayoutIdentity(compilationIdentity, structLayouts_, classLayouts_);
    const std::string compilationDigest = digestCacheIdentity(compilationIdentity);
    const std::span<const ProjectOopHirFunction> hirFunctions = hirModel.functions();
    mirCacheKeys_.reserve(hirFunctions.size());
    for (std::size_t index = 0; index < hirFunctions.size(); ++index)
    {
        mirCacheKeys_.push_back(preLowerMirCacheKey(compilationDigest, hirFunctions[index], index));
    }
}

void ProjectOopMirModel::lookupMirCachePayloads()
{
    mirCachePayloads_.clear();
    mirCachePayloads_.resize(mirCacheKeys_.size());
    for (std::size_t index = 0; index < mirCacheKeys_.size(); ++index)
    {
        std::string payload;
        bool hit = false;
        TemplateParseCacheLookupReason reason = TemplateParseCacheLookupReason::Cold;
        std::string error;
        if (mirCache_.restore(mirCacheKeys_[index], payload, hit, reason, error) && hit)
        {
            mirCachePayloads_[index] = std::move(payload);
        }
    }
}

void ProjectOopMirModel::installRestoredMirFunctions(
    std::vector<std::optional<ProjectOopMirFunction>>& loweredFunctions)
{
    if (hirModel_ == nullptr)
    {
        return;
    }
    const std::span<const ProjectOopHirFunction> hirFunctions = hirModel_->functions();
    if (auto* products = internal::FunctionProducts::forMir(hirModel_); products && !mirCache_.enabled())
    {
        std::string context;
        appendTargetIdentity(context);
        internal::CachePayloadWriter::u32(context, static_cast<std::uint32_t>(panicProfile_));
        internal::CachePayloadWriter::string(context, panicHandler_);
        for (std::size_t i = 0; i < hirFunctions.size(); ++i)
        {
            const auto& source = hirFunctions[i];
            if (source.namespaceFunctionOrdinal || source.isLambda || source.isSyntheticImplicitConstructor)
            {
                continue;
            }
            auto* slot = products->find(source.memberOrdinal);
            if (!slot)
            {
                continue;
            }
            std::string local = context;
            internal::CachePayloadWriter::string(local, slot->key);
            internal::CachePayloadWriter::string(local, source.mangledName);
            internal::CachePayloadWriter::string(local, source.returnTypeKey);
            internal::CachePayloadWriter::stringVector(local, source.parameterTypeKeys);
            slot->mirKey = digestCacheIdentity(local);
            ProjectOopMirFunction result;
            if (restoreLocalMir(*slot, source, result))
            {
                loweredFunctions[i] = std::move(result);
                slot->mirReused = true;
            }
        }
        return;
    }
    const std::size_t count = std::min(std::min(loweredFunctions.size(), mirCachePayloads_.size()),
                                       std::min(hirFunctions.size(), mirCacheKeys_.size()));
    for (std::size_t index = 0; index < count; ++index)
    {
        if (!mirCachePayloads_[index].has_value())
        {
            continue;
        }
        ProjectOopMirFunction restored;
        const std::string& payload = *mirCachePayloads_[index];
        if (!restoreMirFunctionCore(payload, restored, hirFunctions[index]) ||
            !matchesHirFunctionIdentity(restored, hirFunctions[index]))
        {
            mirCache_.quarantine(mirCacheKeys_[index]);
            mirCachePayloads_[index].reset();
            continue;
        }
        loweredFunctions[index] = std::move(restored);
    }
}

void ProjectOopMirModel::storeMirFunctions()
{
    if (auto* products = internal::FunctionProducts::forMir(hirModel_); products && !mirCache_.enabled())
    {
        const auto hir = hirModel_->functions();
        for (std::size_t i = 0; i < std::min(functions_.size(), hir.size()); ++i)
        {
            const auto& function = functions_[i];
            if (!localMirCandidate(function))
            {
                continue;
            }
            auto* slot = products->find(function.memberOrdinal);
            if (!slot || slot->mirKey.empty() || slot->mirReused || !matchesHirFunctionIdentity(function, hir[i]))
            {
                continue;
            }
            slot->mir.clear();
            internal::DetachedArchive<false> write(slot->mir);
            const auto record = serializeMirFunctionCore(function, hir[i]);
            if (!write(slot->mirKey, slot->callees, slot->scopes, record))
            {
                slot->mir.clear();
            }
        }
        return;
    }
    if (!mirCache_.enabled() || hirModel_ == nullptr)
    {
        return;
    }
    const std::span<const ProjectOopHirFunction> hirFunctions = hirModel_->functions();
    const std::size_t count = std::min(std::min(functions_.size(), hirFunctions.size()), mirCacheKeys_.size());
    for (std::size_t index = 0; index < count; ++index)
    {
        if (index < mirCachePayloads_.size() && mirCachePayloads_[index].has_value())
        {
            continue;
        }
        const std::string payload = serializeMirFunctionCore(functions_[index], hirFunctions[index]);
        std::string error;
        (void)mirCache_.store(mirCacheKeys_[index], payload, error);
    }
}

void ProjectOopMirModel::restoreMirFunctions()
{
    if (!mirCache_.enabled() || hirModel_ == nullptr)
    {
        return;
    }
    const std::span<const ProjectOopHirFunction> hirFunctions = hirModel_->functions();
    const std::size_t count = std::min(std::min(functions_.size(), hirFunctions.size()), mirCacheKeys_.size());
    for (std::size_t index = 0; index < count; ++index)
    {
        std::string payload;
        bool hit = false;
        std::string error;
        if (!mirCache_.restore(mirCacheKeys_[index], payload, hit, error) || !hit)
        {
            continue;
        }
        ProjectOopMirFunction restored;
        if (restoreMirFunctionCore(payload, restored, hirFunctions[index]) &&
            matchesHirFunctionIdentity(restored, hirFunctions[index]))
        {
            functions_[index] = std::move(restored);
            continue;
        }
        mirCache_.quarantine(mirCacheKeys_[index]);
    }
}

std::string ProjectOopMirModel::serializeMirNodeTreeForTesting(const ProjectOopMirNode* root)
{
    return serializeMirNodeTree(root);
}

bool ProjectOopMirModel::restoreMirNodeTreeForTesting(std::string_view bytes, std::unique_ptr<ProjectOopMirNode>& root)
{
    return restoreMirNodeTree(bytes, root);
}

} // namespace nativesharp::frontend
