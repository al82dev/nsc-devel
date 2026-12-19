#include "../Internal/OopLlvmImplementation.h"
#include "OopLlvmSupport.h"

#include "nativesharp/Frontend/ProjectInterfaceModel.h"
#include "nativesharp/Frontend/ProjectTypeConversion.h"
#include "nativesharp/LLVM/GeneiSectionFormat.h"
#include "nativesharp/LLVM/LlvmTypeClassification.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace nativesharp::llvm_backend
{
using namespace llvm_api;

namespace
{
bool isPointerFieldTypeKey(const frontend::ProjectNameLookup& nameLookup, std::string_view typeKey) noexcept
{
    return typeKey == "builtin:null" || typeKey == "string-literal" || typeKey == "builtin:string" ||
           frontend::ProjectTypeConversion::isNativeArray(typeKey) || isPointerLikeType(typeKey) ||
           isClassReferenceType(nameLookup, typeKey) || isDelegateReferenceType(nameLookup, typeKey);
}

void collectPointerFieldOffsets(const frontend::ProjectNameLookup& nameLookup,
                                const frontend::ProjectOopMirModel& mirModel,
                                std::span<const frontend::ObjectFieldLayout> fields, std::uint64_t baseOffset,
                                unsigned depth, std::vector<std::uint32_t>& offsets)
{
    if (depth > 16U)
    {
        return;
    }
    for (const frontend::ObjectFieldLayout& field : fields)
    {
        const std::uint64_t fieldOffset = baseOffset + field.offset;
        if (fieldOffset > std::numeric_limits<std::uint32_t>::max())
        {
            continue;
        }
        if (isPointerFieldTypeKey(nameLookup, field.typeKey))
        {
            offsets.push_back(static_cast<std::uint32_t>(fieldOffset));
            continue;
        }
        if (const frontend::ProjectOopMirStructLayout* nested = mirModel.structLayoutForTypeKey(field.typeKey);
            nested != nullptr && !nested->isUnion)
        {
            collectPointerFieldOffsets(nameLookup, mirModel, nested->fields, fieldOffset, depth + 1U, offsets);
        }
    }
}

void appendUsedGlobals(LLVMContextRef context, LLVMModuleRef module, const std::vector<LLVMValueRef>& globals)
{
    if (globals.empty())
    {
        return;
    }
    LLVMTypeRef pointerType = LLVMPointerTypeInContext(context, 0);
    std::vector<LLVMValueRef> used;
    if (LLVMValueRef existing = LLVMGetNamedGlobal(module, "llvm.used"); existing != nullptr)
    {
        if (LLVMValueRef initializer = LLVMGetInitializer(existing); initializer != nullptr)
        {
            const unsigned count = LLVMGetNumOperands(initializer);
            used.reserve(count + globals.size());
            for (unsigned index = 0; index < count; ++index)
            {
                if (LLVMValueRef entry = LLVMGetOperand(initializer, index); entry != nullptr)
                {
                    used.push_back(entry);
                }
            }
        }
        LLVMDeleteGlobal(existing);
    }
    else
    {
        used.reserve(globals.size());
    }
    for (LLVMValueRef global : globals)
    {
        used.push_back(global);
    }
    if (LLVMValueRef list = LLVMAddGlobal(module, LLVMArrayType2(pointerType, used.size()), "llvm.used");
        list != nullptr)
    {
        LLVMSetInitializer(list, LLVMConstArray2(pointerType, used.data(), used.size()));
        LLVMSetLinkage(list, LLVMAppendingLinkage);
        LLVMSetSection(list, "llvm.metadata");
    }
}
} // namespace

void OopLlvmImplementation::recordGeneiProbe(std::uint16_t probeKind, std::uint64_t stableTypeId, SourceRange range,
                                             std::uint16_t flags)
{
    if (!geneiEnabled_)
    {
        return;
    }
    SourceRange effectiveRange = range;
    if (!effectiveRange.isValid() && currentMirFunction_ != nullptr)
    {
        if (memberModel_ != nullptr && currentMirFunction_->memberOrdinal < memberModel_->members().size())
        {
            effectiveRange = memberModel_->members()[currentMirFunction_->memberOrdinal].range;
        }
        if (!effectiveRange.isValid() && currentMirFunction_->body != nullptr &&
            currentMirFunction_->body->syntax != nullptr)
        {
            effectiveRange = currentMirFunction_->body->syntax->range();
        }
    }

    GeneiProbeRecord record;
    record.siteFunction = currentFunction_;
    record.stableTypeId = stableTypeId;
    record.probeKind = probeKind;
    record.flags = flags;
    if (sourceManager_ != nullptr && effectiveRange.isValid())
    {
        const source::SourcePosition position = sourceManager_->getPosition(effectiveRange.begin());
        record.line = position.line;
        record.file = std::string(sourceManager_->getPath(effectiveRange.begin()));
    }
    geneiProbes_.push_back(std::move(record));
}

bool OopLlvmImplementation::emitGeneiSection(std::string& error)
{
    if (!geneiEnabled_)
    {
        return true;
    }

    const bool ownsGlobalChunks = !partitioned_ || ownsModuleGlobals_;
    std::uint64_t buildId = 0;
    if (ownsGlobalChunks)
    {
        std::string identity = moduleName_;
        identity.push_back('\0');
        identity += geneiAppId_;
        buildId = genei::fnv1a64(identity);
    }

    LLVMTypeRef i8Type = LLVMInt8TypeInContext(context_);
    LLVMTypeRef ptrType = LLVMPointerTypeInContext(context_, 0);
    std::vector<LLVMValueRef> emittedGlobals;
    std::size_t chunkOrdinal = 0;

    const auto emitBytesChunk = [&](genei::ChunkKind kind, const std::vector<std::uint8_t>& payload,
                                    std::uint64_t chunkBuildId, std::uint32_t flags = 0) -> bool
    {
        std::vector<std::uint8_t> bytes =
            genei::buildChunkHeader(kind, static_cast<std::uint32_t>(payload.size()), chunkBuildId, flags);
        bytes.insert(bytes.end(), payload.begin(), payload.end());
        genei::appendPaddingToAlignment(bytes, genei::kChunkAlignment);

        LLVMValueRef initializer = LLVMConstStringInContext2(context_, reinterpret_cast<const char*>(bytes.data()),
                                                             bytes.size(), /*dontNullTerminate=*/1);
        LLVMTypeRef arrayType = LLVMArrayType2(i8Type, bytes.size());
        const std::string globalName = "__genei_chunk_" + std::to_string(chunkOrdinal++);
        LLVMValueRef global = LLVMAddGlobal(module_, arrayType, globalName.c_str());
        if (global == nullptr)
        {
            return fail(error, "failed to create .genei metadata global");
        }
        LLVMSetInitializer(global, initializer);
        LLVMSetGlobalConstant(global, 1);
        LLVMSetLinkage(global, LLVMInternalLinkage);
        LLVMSetSection(global, genei::kSectionName);
        LLVMSetAlignment(global, static_cast<unsigned>(genei::kChunkAlignment));
        emittedGlobals.push_back(global);
        return true;
    };

    const auto emitPointerPrefixedChunk = [&](genei::ChunkKind kind, LLVMValueRef relocatedAddress,
                                              const std::vector<std::uint8_t>& tailPayload, std::uint64_t chunkBuildId,
                                              std::uint32_t flags = 0) -> bool
    {
        const std::uint32_t payloadSize = static_cast<std::uint32_t>(8U + tailPayload.size());
        std::vector<std::uint8_t> headerBytes = genei::buildChunkHeader(kind, payloadSize, chunkBuildId, flags);
        std::vector<std::uint8_t> paddedTail = tailPayload;
        const std::size_t totalUnpadded = genei::kChunkHeaderSize + 8U + paddedTail.size();
        const std::size_t remainder = totalUnpadded % genei::kChunkAlignment;
        if (remainder != 0)
        {
            paddedTail.insert(paddedTail.end(), genei::kChunkAlignment - remainder, 0U);
        }

        LLVMTypeRef headerType = LLVMArrayType2(i8Type, headerBytes.size());
        LLVMTypeRef tailType = LLVMArrayType2(i8Type, paddedTail.size());
        LLVMTypeRef fieldTypes[3] = {headerType, ptrType, tailType};
        const std::string structName = "genei.chunk." + std::to_string(chunkOrdinal);
        LLVMTypeRef structType = LLVMStructCreateNamed(context_, structName.c_str());
        LLVMStructSetBody(structType, fieldTypes, 3U, /*packed=*/1);

        LLVMValueRef headerValue = LLVMConstStringInContext2(
            context_, reinterpret_cast<const char*>(headerBytes.data()), headerBytes.size(), /*dontNullTerminate=*/1);
        LLVMValueRef addressValue = relocatedAddress != nullptr ? relocatedAddress : LLVMConstNull(ptrType);
        LLVMValueRef tailValue = LLVMConstStringInContext2(context_, reinterpret_cast<const char*>(paddedTail.data()),
                                                           paddedTail.size(), /*dontNullTerminate=*/1);
        LLVMValueRef fieldValues[3] = {headerValue, addressValue, tailValue};
        LLVMValueRef initializer = LLVMConstNamedStruct(structType, fieldValues, 3U);

        const std::string globalName = "__genei_chunk_" + std::to_string(chunkOrdinal++);
        LLVMValueRef global = LLVMAddGlobal(module_, structType, globalName.c_str());
        if (global == nullptr)
        {
            return fail(error, "failed to create relocated .genei metadata global");
        }
        LLVMSetInitializer(global, initializer);
        LLVMSetGlobalConstant(global, 1);
        LLVMSetLinkage(global, LLVMInternalLinkage);
        LLVMSetSection(global, genei::kSectionName);
        LLVMSetAlignment(global, static_cast<unsigned>(genei::kChunkAlignment));
        emittedGlobals.push_back(global);
        return true;
    };

    if (ownsGlobalChunks)
    {
        // 1. ModuleInfo chunk (kind = 1).
        std::vector<std::uint8_t> modulePayload;
        modulePayload.reserve(8U + moduleName_.size() + geneiAppId_.size());
        genei::appendLe32(modulePayload, static_cast<std::uint32_t>(moduleName_.size()));
        genei::appendLe32(modulePayload, static_cast<std::uint32_t>(geneiAppId_.size()));
        genei::appendBytes(modulePayload, moduleName_);
        genei::appendBytes(modulePayload, geneiAppId_);
        if (!emitBytesChunk(genei::ChunkKind::ModuleInfo, modulePayload, buildId))
        {
            return false;
        }

        // 2. TypeLayout chunks (kind = 2) for classes and structs.
        std::unordered_set<std::string> emittedTypeKeys;
        for (const frontend::ProjectOopMirClassLayout& layout : mirModel_.classLayouts())
        {
            if (layout.typeKey.empty() || !emittedTypeKeys.insert(layout.typeKey).second)
            {
                continue;
            }
            std::vector<std::uint32_t> pointerOffsets;
            collectPointerFieldOffsets(nameLookup_, mirModel_, layout.fields, 0U, 0U, pointerOffsets);
            std::ranges::sort(pointerOffsets);
            pointerOffsets.erase(std::unique(pointerOffsets.begin(), pointerOffsets.end()), pointerOffsets.end());
            if (pointerOffsets.size() > std::numeric_limits<std::uint16_t>::max())
            {
                pointerOffsets.resize(std::numeric_limits<std::uint16_t>::max());
            }

            std::string typeName = layout.typeKey;
            if (layout.typeOrdinal < nameLookup_.namedTypes().size())
            {
                typeName = nameLookup_.namedTypes()[layout.typeOrdinal].identity.fullyQualifiedName();
            }

            const std::uint64_t stableTypeId = genei::fnv1a64(layout.typeKey);
            std::vector<std::uint8_t> payload;
            payload.reserve(24U + pointerOffsets.size() * 4U + typeName.size());
            genei::appendLe64(payload, stableTypeId);
            genei::appendLe32(payload, static_cast<std::uint32_t>(layout.size));
            genei::appendLe32(payload, static_cast<std::uint32_t>(layout.alignment));
            genei::appendLe16(payload, 0U);
            genei::appendLe16(payload, static_cast<std::uint16_t>(pointerOffsets.size()));
            genei::appendLe32(payload, static_cast<std::uint32_t>(typeName.size()));
            for (const std::uint32_t offset : pointerOffsets)
            {
                genei::appendLe32(payload, offset);
            }
            genei::appendBytes(payload, typeName);
            if (!emitBytesChunk(genei::ChunkKind::TypeLayout, payload, buildId))
            {
                return false;
            }
        }

        for (const frontend::ProjectOopMirStructLayout& layout : mirModel_.structLayouts())
        {
            if (layout.typeKey.empty() || !emittedTypeKeys.insert(layout.typeKey).second)
            {
                continue;
            }
            std::vector<std::uint32_t> pointerOffsets;
            if (!layout.isUnion)
            {
                collectPointerFieldOffsets(nameLookup_, mirModel_, layout.fields, 0U, 0U, pointerOffsets);
                std::ranges::sort(pointerOffsets);
                pointerOffsets.erase(std::unique(pointerOffsets.begin(), pointerOffsets.end()), pointerOffsets.end());
                if (pointerOffsets.size() > std::numeric_limits<std::uint16_t>::max())
                {
                    pointerOffsets.resize(std::numeric_limits<std::uint16_t>::max());
                }
            }

            std::string typeName = layout.typeKey;
            if (layout.typeOrdinal < nameLookup_.namedTypes().size() &&
                ("type:" + nameLookup_.namedTypes()[layout.typeOrdinal].identity.key()) == layout.typeKey)
            {
                typeName = nameLookup_.namedTypes()[layout.typeOrdinal].identity.fullyQualifiedName();
            }

            const std::uint64_t stableTypeId = genei::fnv1a64(layout.typeKey);
            std::vector<std::uint8_t> payload;
            payload.reserve(24U + pointerOffsets.size() * 4U + typeName.size());
            genei::appendLe64(payload, stableTypeId);
            genei::appendLe32(payload, static_cast<std::uint32_t>(layout.size));
            genei::appendLe32(payload, static_cast<std::uint32_t>(layout.alignment));
            genei::appendLe16(payload, 1U);
            genei::appendLe16(payload, static_cast<std::uint16_t>(pointerOffsets.size()));
            genei::appendLe32(payload, static_cast<std::uint32_t>(typeName.size()));
            for (const std::uint32_t offset : pointerOffsets)
            {
                genei::appendLe32(payload, offset);
            }
            genei::appendBytes(payload, typeName);
            if (!emitBytesChunk(genei::ChunkKind::TypeLayout, payload, buildId))
            {
                return false;
            }
        }
    }

    // 3. MemoryProbe chunks (kind = 3) for lowered alloc/free/custom-alloc/FFI sites in this unit.
    for (const GeneiProbeRecord& probe : geneiProbes_)
    {
        std::vector<std::uint8_t> tailPayload;
        tailPayload.reserve(20U + probe.file.size());
        genei::appendLe64(tailPayload, probe.stableTypeId);
        genei::appendLe16(tailPayload, probe.probeKind);
        genei::appendLe16(tailPayload, probe.flags);
        genei::appendLe32(tailPayload, probe.line);
        genei::appendLe32(tailPayload, static_cast<std::uint32_t>(probe.file.size()));
        genei::appendBytes(tailPayload, probe.file);
        if (!emitPointerPrefixedChunk(genei::ChunkKind::MemoryProbe, probe.siteFunction, tailPayload, buildId))
        {
            return false;
        }
    }

    // 4. MemoryContract chunks (kind = 4) for functions defined in this unit carrying memory contracts.
    for (std::size_t ordinal = 0; ordinal < mirModel_.functions().size(); ++ordinal)
    {
        if (partitioned_ && (ordinal >= functionDefinitions_.size() || !functionDefinitions_[ordinal]))
        {
            continue;
        }
        const frontend::ProjectOopMirFunction& function = mirModel_.functions()[ordinal];
        if (function.memoryContracts.empty())
        {
            continue;
        }
        LLVMValueRef targetFunction = nullptr;
        if (const auto found = functions_.find(function.mangledName); found != functions_.end())
        {
            targetFunction = found->second.function;
        }
        const std::string_view targetName = !function.debugDisplayName.empty()
                                                ? std::string_view(function.debugDisplayName)
                                                : std::string_view(function.mangledName);
        for (const frontend::MemoryContractInfo& contract : function.memoryContracts)
        {
            std::vector<std::uint8_t> tailPayload;
            tailPayload.reserve(20U + targetName.size());
            genei::appendLe16(tailPayload, static_cast<std::uint16_t>(contract.kind));
            genei::appendLe16(tailPayload, contract.flags);
            genei::appendLe32(tailPayload, contract.maxAllocCount);
            genei::appendLe64(tailPayload, contract.maxBytes);
            genei::appendLe32(tailPayload, static_cast<std::uint32_t>(targetName.size()));
            genei::appendBytes(tailPayload, targetName);
            if (!emitPointerPrefixedChunk(genei::ChunkKind::MemoryContract, targetFunction, tailPayload, buildId))
            {
                return false;
            }
        }
    }

    appendUsedGlobals(context_, module_, emittedGlobals);
    return true;
}
} // namespace nativesharp::llvm_backend
