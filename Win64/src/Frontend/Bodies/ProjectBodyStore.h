#pragma once

#include "ProjectBodyReplay.h"
#include "../Cache/DetachedArchive.h"
#include "nativesharp/Basic/Version.h"
#include "nativesharp/Frontend/TemplateParseCache.h"

namespace nativesharp::frontend::internal
{
template <> struct DetachedFields<MethodScope>
{
    template <class Archive, class T> static bool apply(Archive& io, T& v)
    {
        return io(v.kind, v.methodMemberOrdinal, v.parentScopeOrdinal, v.depth, v.localOrdinals);
    }
};

template <> struct DetachedFields<MethodNameBinding>
{
    template <class Archive, class T> static bool apply(Archive& io, T& v)
    {
        return io(v.kind, v.methodMemberOrdinal, v.scopeOrdinal, v.name, v.typeKey, v.localOrdinal, v.parameterOrdinal,
                  v.candidateMemberOrdinals, v.receiverTypeKey, v.receiverTypeOrdinal, v.baseReceiver,
                  v.analysisContext, v.recordedLambdaOrdinal, v.analysisContextRecorded);
    }
};

template <> struct DetachedFields<ProjectIntegerConstant>
{
    template <class Archive, class T> static bool apply(Archive& io, T& v)
    {
        return io(v.value, v.isUnsigned, v.isNegative);
    }
};

template <> struct DetachedFields<MethodExpressionTypeBinding>
{
    template <class Archive, class T> static bool apply(Archive& io, T& v)
    {
        return io(v.methodMemberOrdinal, v.scopeOrdinal, v.typeKey, v.valueCategory, v.integerConstant,
                  v.pointerPointeeReadonly, v.volatileStorage, v.cppAtomicStorage, v.ownership, v.ownershipTransfer,
                  v.ownershipFreshOwner, v.ownershipSourceLocalOrdinal, v.ownershipSourceParameterOrdinal,
                  v.ownsStorageDestination, v.objectLifetimeOwnership, v.storageOwnership, v.borrowedElementSlots,
                  v.flowProvenNonNull, v.flowIntegerExcludesZero, v.flowIntegerMinimum, v.flowIntegerMaximum,
                  v.flowActiveVariantCase, v.flowRuntimeCheckElided, v.pointerPointeeVolatile,
                  v.cppPointerPointeeAtomic, v.cppVolatilePointeeContract, v.cppVolatilePointeeMicrosoft,
                  v.cppVolatilePointeeAlignment, v.pointerKnownAlignment, v.cppForeignCallResult, v.cppCOrigin,
                  v.cppFlexibleArrayMember, v.cppFlexibleArrayDecaySafe, v.pointerLevelQualifiers, v.argumentPassKind);
    }
};

template <> struct DetachedFields<MethodStructuredExitBinding>
{
    template <class Archive, class T> static bool apply(Archive& io, T& v)
    {
        return io(v.kind, v.methodMemberOrdinal, v.sourceScopeOrdinal, v.targetScopeOrdinal, v.cleanupRegionOrdinals);
    }
};

template <> struct DetachedFields<ProjectOwnershipFlowStatistics>
{
    template <class Archive, class T> static bool apply(Archive& io, T& v)
    {
        return io(v.snapshotsCaptured, v.snapshotsRestored, v.joinsComputed, v.denseLocalSlotsCaptured,
                  v.denseStorageSlotsCaptured, v.partialPlaceEntriesCopied, v.legacyOrdinalHashEntriesCopied);
    }
};

template <> struct DetachedFields<ProjectEscapePropagationStatistics>
{
    template <class Archive, class T> static bool apply(Archive& io, T& v)
    {
        return io(v.cells, v.edges, v.argumentOriginsClassified, v.cellsEvaluated, v.edgeEvaluations, v.summaryUpdates,
                  v.referenceOriginEvaluations, v.referenceContinuationFrames, v.maximumReferenceContinuationDepth,
                  v.legacyGlobalCallRescans, v.recursiveVariableArrayFallbacks, v.recursiveReferenceOriginFallbacks);
    }
};

template <> struct DetachedFields<ProjectBodyCache::Entry>
{
    template <class Archive, class T> static bool apply(Archive& io, T& v)
    {
        return io(v.identity, v.scopes, v.names, v.expressions, v.exits, v.syntaxOrdinals, v.parameterEscapes,
                  v.ownership, v.escape);
    }
};

// Store a single generation per project. No separately published index can
// refer to fragments of a different generation. The store validates its digest
// and project identity before a detached record enters the wave scheduler.
class ProjectBodyStore final
{
public:
    ProjectBodyStore(const std::filesystem::path& root, const std::filesystem::path& project)
    {
        cache_.setRoot(root / "body-generations");
        const auto path = project.lexically_normal().generic_u8string();
        key_ = SemanticDependencies::digest(
            "scalar-body-v1" + SemanticDependencies::field(kCompilerBuildId) +
            SemanticDependencies::field({reinterpret_cast<const char*>(path.data()), path.size()}));
    }

    std::shared_ptr<const ProjectBodyCache> load()
    {
        bool hit = false;
        std::string error;
        if (!cache_.restore(key_, previous_, hit, error) || !hit)
        {
            return {};
        }
        DetachedArchive<true> read(previous_);
        auto snapshot = std::make_shared<ProjectBodyCache>();
        std::uint32_t size = 0;
        if (!read(snapshot->surfaces, size) || size > previous_.size() || size > 1048576U)
        {
            return {};
        }
        for (std::size_t i = 0; i < size; ++i)
        {
            bool present = false;
            if (!read(present))
            {
                return {};
            }
            if (!present)
            {
                snapshot->entries.emplace_back();
                continue;
            }
            auto entry = std::make_shared<ProjectBodyCache::Entry>();
            if (!read(*entry))
            {
                return {};
            }
            snapshot->entries.push_back(std::move(entry));
        }
        if (!read.exhausted())
        {
            return {};
        }
        snapshot->dependencies.complete = false; // No earlier live graph in a new process.
        return snapshot;
    }

    void publish(const ProjectBodyCache& snapshot)
    {
        if (!snapshot.dependencies.complete || snapshot.entries.size() > 1048576U)
        {
            return;
        }
        if (std::none_of(snapshot.entries.begin(), snapshot.entries.end(),
                         [](const auto& entry)
                         {
                             return bool(entry);
                         }))
        {
            return;
        }
        std::string payload, error;
        DetachedArchive<false> write(payload);
        const auto size = static_cast<std::uint32_t>(snapshot.entries.size());
        if (!write(snapshot.surfaces, size))
        {
            return;
        }
        for (const auto& entry : snapshot.entries)
        {
            const bool present = entry != nullptr;
            if (!write(present) || (present && !write(*entry)))
            {
                return;
            }
        }
        if (payload != previous_)
        {
            (void)cache_.store(key_, payload, error);
        }
    }

private:
    TemplateParseCache cache_;
    std::string key_;
    std::string previous_;
};
} // namespace nativesharp::frontend::internal
