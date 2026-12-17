#include "nativesharp/Frontend/ProjectCallableResultMerger.h"

#include "nativesharp/Frontend/ProjectCallableAnalysisResult.h"
#include "nativesharp/Frontend/ProjectMethodBodyModel.h"
#include "Bodies/Support/NameBindingContextConflicts.h"
#include "Bodies/Support/NameBindingCrossShardConflicts.h"
#include "Bodies/Support/FnOnceCreationCandidateStorage.h"

#include <algorithm>
#include <limits>
#include <optional>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

namespace nativesharp::frontend
{
namespace
{
void addBase(std::size_t& ordinal, std::size_t base) noexcept
{
    ordinal += base;
}

void addBase(std::optional<std::size_t>& ordinal, std::size_t base) noexcept
{
    if (ordinal.has_value())
    {
        *ordinal += base;
    }
}

void addBase(std::vector<std::size_t>& ordinals, std::size_t base) noexcept
{
    for (std::size_t& ordinal : ordinals)
    {
        ordinal += base;
    }
}

void remapEscapeOrigin(MethodEscapeOrigin& origin, std::size_t scopeBase, std::size_t localBase) noexcept
{
    addBase(origin.maximumValidScopeOrdinal, scopeBase);
    if (origin.kind == MethodEscapeOriginKind::CurrentFrameLocal ||
        origin.kind == MethodEscapeOriginKind::VariableLengthArray)
    {
        addBase(origin.ordinal, localBase);
    }
}

template <typename Item>
void remapCommon(Item& item, std::size_t scopeBase, std::size_t localBase, std::size_t cleanupBase,
                 std::size_t lambdaBase, std::size_t localBorrowBase)
{
    if constexpr (requires { item.scopeOrdinal; })
    {
        addBase(item.scopeOrdinal, scopeBase);
    }
    if constexpr (requires { item.parentScopeOrdinal; })
    {
        addBase(item.parentScopeOrdinal, scopeBase);
    }
    if constexpr (requires { item.ownerScopeOrdinal; })
    {
        addBase(item.ownerScopeOrdinal, scopeBase);
    }
    if constexpr (requires { item.creationScopeOrdinal; })
    {
        addBase(item.creationScopeOrdinal, scopeBase);
    }
    if constexpr (requires { item.maximumValidScopeOrdinal; })
    {
        addBase(item.maximumValidScopeOrdinal, scopeBase);
    }
    if constexpr (requires { item.sourceScopeOrdinal; })
    {
        addBase(item.sourceScopeOrdinal, scopeBase);
    }
    if constexpr (requires { item.targetScopeOrdinal; })
    {
        addBase(item.targetScopeOrdinal, scopeBase);
    }
    if constexpr (requires { item.referenceLifetimeScopeOrdinal; })
    {
        addBase(item.referenceLifetimeScopeOrdinal, scopeBase);
    }

    if constexpr (requires { item.localOrdinal; })
    {
        addBase(item.localOrdinal, localBase);
    }
    if constexpr (requires { item.localOrdinals; })
    {
        addBase(item.localOrdinals, localBase);
    }
    if constexpr (requires { item.sourceLocalOrdinal; })
    {
        addBase(item.sourceLocalOrdinal, localBase);
    }
    if constexpr (requires { item.sourceOwnerLocalOrdinal; })
    {
        addBase(item.sourceOwnerLocalOrdinal, localBase);
    }
    if constexpr (requires { item.partialSourceOwnerLocalOrdinal; })
    {
        addBase(item.partialSourceOwnerLocalOrdinal, localBase);
    }
    if constexpr (requires { item.resourceLocalOrdinal; })
    {
        addBase(item.resourceLocalOrdinal, localBase);
    }
    if constexpr (requires { item.receiverSourceLocalOrdinal; })
    {
        addBase(item.receiverSourceLocalOrdinal, localBase);
    }
    if constexpr (requires { item.ownershipSourceLocalOrdinal; })
    {
        addBase(item.ownershipSourceLocalOrdinal, localBase);
    }
    if constexpr (requires { item.moveSourceLocalOrdinal; })
    {
        addBase(item.moveSourceLocalOrdinal, localBase);
    }
    if constexpr (requires { item.variableLengthArrayExtentLocalOrdinals; })
    {
        addBase(item.variableLengthArrayExtentLocalOrdinals, localBase);
    }
    if constexpr (requires { item.variableLengthArrayRootLocalOrdinal; })
    {
        addBase(item.variableLengthArrayRootLocalOrdinal, localBase);
    }
    if constexpr (requires { item.referenceReborrowSourceLocalOrdinal; })
    {
        addBase(item.referenceReborrowSourceLocalOrdinal, localBase);
    }
    if constexpr (requires { item.extentLocalOrdinals; })
    {
        addBase(item.extentLocalOrdinals, localBase);
    }
    if constexpr (requires { item.possibleSourceOwnerLocalOrdinals; })
    {
        addBase(item.possibleSourceOwnerLocalOrdinals, localBase);
    }

    if constexpr (requires { item.parentCleanupRegionOrdinal; })
    {
        addBase(item.parentCleanupRegionOrdinal, cleanupBase);
    }
    if constexpr (requires { item.cleanupRegionOrdinal; })
    {
        addBase(item.cleanupRegionOrdinal, cleanupBase);
    }
    if constexpr (requires { item.nextCleanupRegionOrdinal; })
    {
        addBase(item.nextCleanupRegionOrdinal, cleanupBase);
    }
    if constexpr (requires { item.cleanupRegionOrdinals; })
    {
        addBase(item.cleanupRegionOrdinals, cleanupBase);
    }

    if constexpr (requires { item.lambdaOrdinal; })
    {
        addBase(item.lambdaOrdinal, lambdaBase);
    }
    if constexpr (requires { item.parentLambdaOrdinal; })
    {
        addBase(item.parentLambdaOrdinal, lambdaBase);
    }
    if constexpr (requires { item.localBorrowBindingOrdinal; })
    {
        addBase(item.localBorrowBindingOrdinal, localBorrowBase);
    }
}

void remapLocal(MethodLocalSymbol& local, std::size_t scopeBase, std::size_t localBase, std::size_t lambdaBase,
                std::size_t localBorrowBase)
{
    remapCommon(local, scopeBase, localBase, 0, lambdaBase, localBorrowBase);
    remapEscapeOrigin(local.referenceEscapeOrigin, scopeBase, localBase);
    remapEscapeOrigin(local.pointerValueOrigin, scopeBase, localBase);
    for (ViewSourceIdentity& source : local.viewSourceIdentities)
    {
        if (source.kind == ViewSourceIdentityKind::Local)
        {
            source.ordinal += localBase;
        }
    }
    for (ViewUnknownOrigin& origin : local.viewUnknownOrigins)
    {
        addBase(origin.producerScopeOrdinal, scopeBase);
        addBase(origin.observedLocalCount, localBase);
    }
}

void remapLambdaCapture(MethodLambdaCapture& capture, std::size_t localBase) noexcept
{
    addBase(capture.localOrdinal, localBase);
    if (capture.sourceKind == MethodLambdaCaptureSourceKind::OriginalLocal ||
        capture.sourceKind == MethodLambdaCaptureSourceKind::ParentLocal)
    {
        addBase(capture.sourceOrdinal, localBase);
    }
}

template <typename Item>
void remapNested(Item& item, std::size_t scopeBase, std::size_t localBase, std::size_t cleanupBase,
                 std::size_t lambdaBase, std::size_t localBorrowBase)
{
    if constexpr (std::is_same_v<Item, MethodLocalSymbol>)
    {
        remapLocal(item, scopeBase, localBase, lambdaBase, localBorrowBase);
    }
    else
    {
        remapCommon(item, scopeBase, localBase, cleanupBase, lambdaBase, localBorrowBase);
    }
    if constexpr (std::is_same_v<Item, ProjectConstructionSite>)
    {
        for (MethodExpressionTypeBinding& argument : item.argumentTypes)
        {
            remapCommon(argument, scopeBase, localBase, cleanupBase, lambdaBase, localBorrowBase);
        }
    }
    if constexpr (std::is_same_v<Item, MethodAggregateInitializerBinding>)
    {
        for (MethodAggregateInitializerEntryBinding& entry : item.entries)
        {
            remapCommon(entry, scopeBase, localBase, cleanupBase, lambdaBase, localBorrowBase);
        }
    }
    if constexpr (std::is_same_v<Item, MethodLambdaBinding>)
    {
        for (MethodLambdaCapture& capture : item.captures)
        {
            remapLambdaCapture(capture, localBase);
        }
    }
}

template <typename Item>
void appendRemapped(std::vector<Item>& destination, std::vector<Item>& source, std::size_t scopeBase,
                    std::size_t localBase, std::size_t cleanupBase, std::size_t lambdaBase, std::size_t localBorrowBase)
{
    for (Item& item : source)
    {
        remapNested(item, scopeBase, localBase, cleanupBase, lambdaBase, localBorrowBase);
        destination.push_back(std::move(item));
    }
}

void mergeOwnershipStatistics(ProjectOwnershipFlowStatistics& destination,
                              const ProjectOwnershipFlowStatistics& source) noexcept
{
    destination.snapshotsCaptured += source.snapshotsCaptured;
    destination.snapshotsRestored += source.snapshotsRestored;
    destination.joinsComputed += source.joinsComputed;
    destination.denseLocalSlotsCaptured += source.denseLocalSlotsCaptured;
    destination.denseStorageSlotsCaptured += source.denseStorageSlotsCaptured;
    destination.partialPlaceEntriesCopied += source.partialPlaceEntriesCopied;
    destination.legacyOrdinalHashEntriesCopied += source.legacyOrdinalHashEntriesCopied;
}

void mergeEscapeStatistics(ProjectEscapePropagationStatistics& destination,
                           const ProjectEscapePropagationStatistics& source) noexcept
{
    destination.argumentOriginsClassified += source.argumentOriginsClassified;
    destination.referenceOriginEvaluations += source.referenceOriginEvaluations;
    destination.referenceContinuationFrames += source.referenceContinuationFrames;
    destination.maximumReferenceContinuationDepth =
        std::max(destination.maximumReferenceContinuationDepth, source.maximumReferenceContinuationDepth);
    destination.legacyGlobalCallRescans += source.legacyGlobalCallRescans;
    destination.recursiveVariableArrayFallbacks += source.recursiveVariableArrayFallbacks;
    destination.recursiveReferenceOriginFallbacks += source.recursiveReferenceOriginFallbacks;
}
} // namespace

void ProjectCallableResultMerger::mergeScopeNames(ProjectMethodBodyModel& destination, ProjectMethodBodyModel& source,
                                                  std::size_t localBase)
{
    for (auto& names : source.scopeNames_)
    {
        for (auto& name : names)
        {
            if (name.kind == ProjectMethodBodyModel::ScopeNameKind::Local)
            {
                name.semanticOrdinal += localBase;
            }
        }
        destination.scopeNames_.push_back(std::move(names));
    }
}

void ProjectCallableResultMerger::appendShardCollections(ProjectMethodBodyModel& destination,
                                                         ProjectMethodBodyModel& source, std::size_t scopeBase,
                                                         std::size_t localBase, std::size_t cleanupBase,
                                                         std::size_t lambdaBase, std::size_t localBorrowBase)
{
#define NSC_APPEND(field)                                                                                              \
    appendRemapped(destination.field, source.field, scopeBase, localBase, cleanupBase, lambdaBase, localBorrowBase)
    NSC_APPEND(scopes_);
    NSC_APPEND(locals_);
    NSC_APPEND(nameBindings_);
    NSC_APPEND(fnOnceCreationCandidates_);
    NSC_APPEND(shadowingEvents_);
    NSC_APPEND(expressionTypes_);
    NSC_APPEND(constructionSites_);
    NSC_APPEND(aggregateInitializerBindings_);
    NSC_APPEND(deconstructionBindings_);
    NSC_APPEND(matchExpressionBindings_);
    NSC_APPEND(loopExpressionBindings_);
    NSC_APPEND(loopBreakBindings_);
    NSC_APPEND(runtimeTypeBindings_);
    NSC_APPEND(coreBindings_);
    NSC_APPEND(variableArrayIndexBindings_);
    NSC_APPEND(exceptionBindings_);
    NSC_APPEND(cleanupRegions_);
    NSC_APPEND(usingBindings_);
    NSC_APPEND(moveBindings_);
    NSC_APPEND(ownershipTransferBindings_);
    NSC_APPEND(borrowBindings_);
    NSC_APPEND(localBorrowBindings_);
    NSC_APPEND(borrowedParameterReassignmentBindings_);
    NSC_APPEND(switchBindings_);
    NSC_APPEND(structuredExits_);
    NSC_APPEND(cleanupContinuations_);
    NSC_APPEND(lambdaBindings_);
    NSC_APPEND(lambdaValueBindings_);
    NSC_APPEND(delegateBindings_);
    NSC_APPEND(eventBindings_);
    NSC_APPEND(optionalCarrierBindings_);
    NSC_APPEND(resultPropagationBindings_);
    NSC_APPEND(rangeSliceBindings_);
    NSC_APPEND(calls_);
    NSC_APPEND(namespaceFunctionCalls_);
#undef NSC_APPEND
}

void ProjectCallableResultMerger::mergeShardState(ProjectMethodBodyModel& destination, ProjectMethodBodyModel& source,
                                                  ProjectCallableAnalysisResult& result)
{
    detail::mergeFnOnceCandidateLimit(destination.fnOnceCreationCandidateLimitReached_,
                                      source.fnOnceCreationCandidateLimitReached_);
    for (auto& [syntax, value] : source.staticInterpolationValues_)
    {
        destination.staticInterpolationValues_.insert_or_assign(syntax, std::move(value));
    }
    destination.assignedOutParameters_.insert(source.assignedOutParameters_.begin(),
                                              source.assignedOutParameters_.end());
    destination.assignedRequiredFields_.insert(source.assignedRequiredFields_.begin(),
                                               source.assignedRequiredFields_.end());
    destination.constructorsWithNormalExit_.insert(source.constructorsWithNormalExit_.begin(),
                                                   source.constructorsWithNormalExit_.end());
    // EN: Freeze (owned arrays): the HIR reads which `delete[]` sites clear an owned field.
    // ES: Congelamiento (arreglos owned): el HIR lee que sitios `delete[]` vacian un campo owned.
    destination.arrayDeleteClearsOwnedField_.insert(source.arrayDeleteClearsOwnedField_.begin(),
                                                    source.arrayDeleteClearsOwnedField_.end());
    // EN: Freeze (item 121): the HIR reads which `delete p` sites consume an owned parameter.
    // ES: Congelamiento (elemento 121): el HIR lee que sitios `delete p` consumen un parametro owned.
    destination.deleteClearsOwnedParameter_.insert(source.deleteClearsOwnedParameter_.begin(),
                                                   source.deleteClearsOwnedParameter_.end());
    // EN: Freeze (item 130, F2): the HIR reads which `delete[]` sites keep the elements alive.
    // ES: Congelamiento (elemento 130, F2): el HIR lee que sitios `delete[]` no destruyen elementos.
    destination.arrayDeleteKeepsElements_.insert(source.arrayDeleteKeepsElements_.begin(),
                                                 source.arrayDeleteKeepsElements_.end());
    // EN: The HIR lowers these generic scalar deletes of arrays as `delete[]`.
    // ES: El HIR baja estos delete escalares genericos de arreglos como `delete[]`.
    destination.scalarDeleteReleasesArray_.insert(source.scalarDeleteReleasesArray_.begin(),
                                                  source.scalarDeleteReleasesArray_.end());
    destination.analyzedCallableMembers_.insert(result.callableOrdinal());
    // EN: Borrowed-view sites the shard deferred to finalizeStorageViewCalls.
    // ES: Sitios con vista prestada que el shard difirio a finalizeStorageViewCalls.
    destination.deferredStorageViewCalls_.insert(destination.deferredStorageViewCalls_.end(),
                                                 std::make_move_iterator(source.deferredStorageViewCalls_.begin()),
                                                 std::make_move_iterator(source.deferredStorageViewCalls_.end()));
    for (auto& edge : source.prototypeViewOutputEdges_)
    {
        // The shard owns observations for precisely this callable.
        if (edge.size() == 3 && edge[0] == result.callableOrdinal())
        {
            destination.prototypeViewOutputEdges_.push_back(std::move(edge));
        }
    }
    for (const auto callable : source.prototypeDirectViewProducerCandidates_)
    {
        if (callable == result.callableOrdinal())
        {
            destination.prototypeDirectViewProducerCandidates_.push_back(callable);
        }
    }
    if (source.callablesWithoutNormalExit_.contains(result.callableOrdinal()))
    {
        destination.callablesWithoutNormalExit_.insert(result.callableOrdinal());
    }
    else
    {
        destination.callablesWithoutNormalExit_.erase(result.callableOrdinal());
    }
    if (source.isolatedCallableOrdinal_.has_value() && *source.isolatedCallableOrdinal_ == result.callableOrdinal() &&
        result.callableOrdinal() < destination.parameterEscapeSummaries_.size())
    {
        destination.parameterEscapeSummaries_[result.callableOrdinal()] =
            std::move(source.isolatedParameterEscapeSummary_);
        destination.directArrayReferenceWrites_[result.callableOrdinal()] =
            std::move(source.isolatedDirectArrayReferenceWrites_);
        destination.directArrayReferenceWritesUnknown_[result.callableOrdinal()] =
            source.isolatedDirectArrayReferenceWritesUnknown_;
    }
    ++destination.callableAnalysisStatistics_.resultsMerged;
    destination.nextLambdaOrdinal_ += source.nextLambdaOrdinal_;
    mergeOwnershipStatistics(destination.ownershipFlowStatistics_, source.ownershipFlowStatistics_);
    mergeEscapeStatistics(destination.escapePropagationStatistics_, source.escapePropagationStatistics_);
}

void ProjectCallableResultMerger::indexMergedBindings(ProjectMethodBodyModel& destination, std::size_t nameBase,
                                                      std::size_t expressionBase, std::size_t constructionBase,
                                                      std::size_t callBase)
{
    for (std::size_t index = nameBase; index < destination.nameBindings_.size(); ++index)
    {
        const MethodNameBinding& binding = destination.nameBindings_[index];
        destination.nameBindingIndex_.record(binding.methodMemberOrdinal, binding.syntax, index);
    }
    for (std::size_t index = expressionBase; index < destination.expressionTypes_.size(); ++index)
    {
        const MethodExpressionTypeBinding& binding = destination.expressionTypes_[index];
        destination.expressionTypeBindingIndex_.record(binding.methodMemberOrdinal, binding.syntax, index);
    }
    for (std::size_t index = constructionBase; index < destination.constructionSites_.size(); ++index)
    {
        const ProjectConstructionSite& site = destination.constructionSites_[index];
        destination.constructionSiteIndex_.record(site.callableOrdinal, site.syntax, index);
        destination.nextConstructionSequenceByCallable_[site.callableOrdinal] = std::max(
            destination.nextConstructionSequenceByCallable_[site.callableOrdinal], site.sequenceWithinCallable + 1U);
    }
    for (std::size_t index = callBase; index < destination.calls_.size(); ++index)
    {
        const MethodCallBinding& binding = destination.calls_[index];
        destination.callBindingIndex_.record(binding.callerMethodMemberOrdinal, binding.syntax, index);
    }
}

void ProjectCallableResultMerger::indexMergedSyntaxBindings(ProjectMethodBodyModel& destination,
                                                            std::size_t aggregateBase, std::size_t deconstructionBase,
                                                            std::size_t matchBase, std::size_t loopExpressionBase,
                                                            std::size_t loopBreakBase, std::size_t namespaceCallBase)
{
#define NSC_INDEX_BY_SYNTAX(field, base, indexField)                                                                   \
    for (std::size_t index = base; index < destination.field.size(); ++index)                                          \
    destination.indexField.insert_or_assign(destination.field[index].syntax, index)
    NSC_INDEX_BY_SYNTAX(aggregateInitializerBindings_, aggregateBase, aggregateInitializerBindingBySyntax_);
    NSC_INDEX_BY_SYNTAX(deconstructionBindings_, deconstructionBase, deconstructionBindingBySyntax_);
    NSC_INDEX_BY_SYNTAX(matchExpressionBindings_, matchBase, matchExpressionBindingBySyntax_);
    NSC_INDEX_BY_SYNTAX(loopExpressionBindings_, loopExpressionBase, loopExpressionBindingBySyntax_);
    NSC_INDEX_BY_SYNTAX(loopBreakBindings_, loopBreakBase, loopBreakBindingBySyntax_);
    NSC_INDEX_BY_SYNTAX(namespaceFunctionCalls_, namespaceCallBase, namespaceFunctionCallBySyntax_);
#undef NSC_INDEX_BY_SYNTAX
}

void ProjectCallableResultMerger::merge(ProjectMethodBodyModel& destination, ProjectCallableAnalysisResult&& result)
{
    ProjectMethodBodyModel& source = result.shard();
    const std::size_t scopeBase = destination.scopes_.size();
    const std::size_t localBase = destination.locals_.size();
    const std::size_t cleanupBase = destination.cleanupRegions_.size();
    const std::size_t lambdaBase = destination.nextLambdaOrdinal_;
    const std::size_t localBorrowBase = destination.localBorrowBindings_.size();
    const std::size_t nameBase = destination.nameBindings_.size();
    const std::size_t expressionBase = destination.expressionTypes_.size();
    const std::size_t constructionBase = destination.constructionSites_.size();
    const std::size_t aggregateBase = destination.aggregateInitializerBindings_.size();
    const std::size_t deconstructionBase = destination.deconstructionBindings_.size();
    const std::size_t matchBase = destination.matchExpressionBindings_.size();
    const std::size_t loopExpressionBase = destination.loopExpressionBindings_.size();
    const std::size_t loopBreakBase = destination.loopBreakBindings_.size();
    const std::size_t callBase = destination.calls_.size();
    const std::size_t namespaceCallBase = destination.namespaceFunctionCalls_.size();

    bool crossShardDuplicate = false;
    for (const auto& binding : source.nameBindings_)
    {
        if (binding.syntax && destination.nameBindingIndex_.latest(binding.syntax, binding.methodMemberOrdinal))
        {
            crossShardDuplicate = true;
            break;
        }
    }
    if (crossShardDuplicate)
    {
        detail::invalidateCrossShardNameContexts(destination.nameBindings_, source.nameBindings_);
    }
    // Bindings are recorded before their enclosing lambda may have completed.
    // Validate in the completed shard before any collection is moved/remapped.
    std::unordered_map<std::size_t, std::size_t> lambdaCounts;
    std::unordered_map<std::size_t, std::size_t> lambdaOwners;
    for (const auto& lambda : source.lambdaBindings_)
    {
        ++lambdaCounts[lambda.lambdaOrdinal];
        lambdaOwners.insert_or_assign(lambda.lambdaOrdinal, lambda.ownerMemberOrdinal);
    }
    std::vector<unsigned char> eligible(source.nameBindings_.size(), 0);
    for (std::size_t i = 0; i < source.nameBindings_.size(); ++i)
    {
        const auto& binding = source.nameBindings_[i];
        if (!binding.analysisContextRecorded || !binding.syntax || result.diagnostics().hasErrors() ||
            binding.methodMemberOrdinal != result.callableOrdinal() || binding.scopeOrdinal >= source.scopes_.size() ||
            source.scopes_[binding.scopeOrdinal].methodMemberOrdinal != result.callableOrdinal())
        {
            continue;
        }
        if (binding.recordedLambdaOrdinal)
        {
            const auto ordinal = *binding.recordedLambdaOrdinal;
            const auto count = lambdaCounts.find(ordinal);
            if (count == lambdaCounts.end() || count->second != 1 ||
                lambdaOwners[ordinal] != result.callableOrdinal() || ordinal >= source.nextLambdaOrdinal_ ||
                ordinal > std::numeric_limits<std::size_t>::max() - lambdaBase)
            {
                continue;
            }
        }
        eligible[i] = 1;
    }
    const auto contextConflicts = detail::nameBindingContextConflicts(source.nameBindings_, eligible);
    for (std::size_t bindingIndex = 0; bindingIndex < source.nameBindings_.size(); ++bindingIndex)
    {
        auto& binding = source.nameBindings_[bindingIndex];
        binding.analysisContext = MethodNameBindingContext::Unknown;
        if (!eligible[bindingIndex] || contextConflicts[bindingIndex])
        {
            binding.recordedLambdaOrdinal.reset();
            continue;
        }
        if (!binding.recordedLambdaOrdinal)
        {
            binding.analysisContext = MethodNameBindingContext::TopLevel;
            continue;
        }
        binding.analysisContext = MethodNameBindingContext::Lambda;
        *binding.recordedLambdaOrdinal += lambdaBase;
    }

    mergeScopeNames(destination, source, localBase);
    appendShardCollections(destination, source, scopeBase, localBase, cleanupBase, lambdaBase, localBorrowBase);
    mergeShardState(destination, source, result);
    indexMergedBindings(destination, nameBase, expressionBase, constructionBase, callBase);
    indexMergedSyntaxBindings(destination, aggregateBase, deconstructionBase, matchBase, loopExpressionBase,
                              loopBreakBase, namespaceCallBase);
}
} // namespace nativesharp::frontend
