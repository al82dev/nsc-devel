#include "../Internal/OopLlvmImplementation.h"
#include "../Internal/DropCase.h"
#include "../Internal/LlvmExpressionFrame.h"
#include "../Internal/MatchValuePop.h"
#include "OopLlvmSupport.h"
#include "nativesharp/Language/CoroutineSemantics.h"

namespace nativesharp::llvm_backend
{
using namespace llvm_api;

namespace
{
// Narrow experimental subset: plain local-owner destruction and simple
// finally statements. Unknown node kinds keep the existing unwind path.
bool supportsAsyncCallCleanup(const frontend::ProjectOopMirNode* cleanup)
{
    using K = frontend::ProjectOopMirNodeKind;
    if (cleanup == nullptr) return false;
    if (cleanup->kind == K::LocalDeclaration && cleanup->cleanupRegionOrdinal.has_value()) return true;
    if (cleanup->kind != K::FinallyRegion || cleanup->children.empty() || cleanup->children.size() > 2 ||
        !cleanup->children.front() ||
        (cleanup->children.size() == 2 && (!cleanup->children[1] ||
          cleanup->children[1]->kind != K::CleanupContinuation)))
        return false;
    std::vector<const frontend::ProjectOopMirNode*> work{cleanup->children.front().get()};
    while (!work.empty())
    {
        const auto* node = work.back(); work.pop_back();
        if (!node) return false;
        switch (node->kind)
        {
        case K::LocalDeclaration:
            if (node->typeKey != "builtin:int" || node->cleanupRegionOrdinal.has_value() ||
                node->objectLifetimeOwnership != sema::OwnershipKind::None ||
                node->storageOwnership != sema::OwnershipKind::None) return false;
            break;
        case K::LocalValue:
            if (node->typeKey != "builtin:int") return false;
            break;
        case K::AwaitFuture:
            if (!language::futureInnerTypeKey(node->elementTypeKey).has_value() ||
                language::futureErrorTypeKey(node->elementTypeKey).has_value()) return false;
            break;
        case K::AsyncYieldValue:
            if (node->children.size() != 1 || !node->children.front() ||
                node->children.front()->kind != K::IntegerConstant ||
                node->children.front()->typeKey != "builtin:int") return false;
            break;
        case K::Block: case K::ExpressionStatement: case K::Store:
        case K::StaticFieldAddress: case K::StaticFieldLoad: case K::IntegerConstant:
        case K::Binary: case K::DirectStaticCall: case K::CleanupContinuation:
            break;
        default: return false;
        }
        for (const auto& child : node->children) work.push_back(child.get());
    }
    return true;
}

bool supportsMovedValueFinally(const frontend::ProjectOopMirNode* cleanup,
                               const frontend::ProjectMemberModel* members,
                               const OopLlvmCoroutineState& state)
{
    using K = frontend::ProjectOopMirNodeKind;
    if (cleanup == nullptr || members == nullptr || cleanup->kind != K::FinallyRegion ||
        cleanup->children.empty() || cleanup->children.size() > 2U || cleanup->children[0] == nullptr ||
        (cleanup->children.size() == 2U && (cleanup->children[1] == nullptr ||
         cleanup->children[1]->kind != K::CleanupContinuation))) return false;
    std::unordered_map<std::size_t, std::string> locals;
    using Entry = std::pair<const frontend::ProjectOopMirNode*, const frontend::ProjectOopMirNode*>;
    std::vector<Entry> nodes{{cleanup->children[0].get(), cleanup}};
    for (std::size_t i = 0; i < nodes.size(); ++i)
    {
        const auto* node = nodes[i].first;
        if (node == nullptr) return false;
        if (node->kind == K::LocalDeclaration)
        {
            if (!node->localOrdinal.has_value() || !node->cleanupRegionOrdinal.has_value() ||
                !members->typeRequiresValueDrop(node->typeKey) || node->children.size() != 1U ||
                node->children[0] == nullptr || node->children[0]->kind != K::ValueConstruct ||
                node->children[0]->memberOrdinal.has_value() || !node->children[0]->children.empty() ||
                !locals.emplace(*node->localOrdinal, node->typeKey).second) return false;
        }
        for (const auto& child : node->children) nodes.emplace_back(child.get(), node);
    }
    bool moved = false;
    for (const auto& [node, parent] : nodes)
    {
        switch (node->kind)
        {
        case K::AsyncYieldValue:
            if (node->children.size() != 1U || node->children[0] == nullptr ||
                node->children[0]->kind != K::MoveValue || !state.yieldDiscardPlans.contains(node)) return false;
            moved = true;
            break;
        case K::MoveValue:
            if (parent == nullptr || parent->kind != K::AsyncYieldValue || !node->children.empty() ||
                !node->localOrdinal.has_value() || !locals.contains(*node->localOrdinal) ||
                locals.at(*node->localOrdinal) != node->typeKey) return false;
            break;
        case K::LocalAddress:
            if (parent == nullptr || parent->kind != K::FieldAddress || !node->children.empty() ||
                !node->localOrdinal.has_value() || !locals.contains(*node->localOrdinal)) return false;
            break;
        case K::AllocateAndConstruct:
            if (parent == nullptr || parent->kind != K::Store || parent->children.size() != 2U ||
                parent->children[1].get() != node || !node->children.empty() || !node->memberOrdinal.has_value() ||
                node->objectLifetimeOwnership != sema::OwnershipKind::Owned ||
                node->storageOwnership != sema::OwnershipKind::Owned) return false;
            break;
        case K::ValueConstruct:
            if (parent == nullptr || parent->kind != K::LocalDeclaration || node->typeKey != parent->typeKey)
                return false;
            break;
        case K::FieldAddress:
            if (parent == nullptr || parent->kind != K::Store || parent->children.size() != 2U ||
                parent->children[0].get() != node || node->children.size() != 1U ||
                node->children[0] == nullptr || node->children[0]->kind != K::LocalAddress ||
                !node->memberOrdinal.has_value() || *node->memberOrdinal >= members->members().size() ||
                members->members()[*node->memberOrdinal].declaredOwnership != sema::OwnershipKind::Owned)
                return false;
            break;
        case K::Store:
            if (node->children.size() != 2U || node->children[0] == nullptr || node->children[1] == nullptr ||
                (node->children[0]->kind != K::StaticFieldAddress &&
                 (node->children[0]->kind != K::FieldAddress ||
                  node->children[1]->kind != K::AllocateAndConstruct))) return false;
            break;
        case K::LocalDeclaration: case K::Block: case K::ExpressionStatement:
        case K::StaticFieldAddress: case K::StaticFieldLoad: case K::IntegerConstant:
        case K::Binary: break;
        default: return false;
        }
    }
    return moved;
}
}

void OopLlvmImplementation::emitCleanupGuardBranch(
        LLVMValueRef ownerStorage,
        LLVMValueRef ownerValue,
        LLVMBasicBlockRef destroyBlock,
        LLVMBasicBlockRef doneBlock,
        const char* namePrefix)
{
        LLVMTypeRef ptr = LLVMPointerTypeInContext(context_, 0);
        LLVMValueRef skip = LLVMBuildICmp(
            builder_, LLVMIntEQ, ownerValue, LLVMConstNull(ptr),
            (std::string(namePrefix) + ".isnull").c_str());
        LLVMBuildCondBr(builder_, skip, doneBlock, destroyBlock);

        enterBlock(destroyBlock);
        // Cleared BEFORE the destructor runs: that is what makes a cleanup entered twice destroy
        // only once, and it keeps the slot from holding a dangling pointer afterwards on any path
        // that legitimately survives the cleanup.
        LLVMBuildStore(builder_, LLVMConstNull(ptr), ownerStorage);
    }

std::optional<std::size_t> OopLlvmImplementation::activeCleanupIndex(
        std::size_t ordinal,
        const std::vector<std::size_t>& active) const noexcept
{
        const auto found = std::find(active.begin(), active.end(), ordinal);
        if (found == active.end()) return std::nullopt;
        return static_cast<std::size_t>(found - active.begin());
    }

LLVMValueRef OopLlvmImplementation::activeFuncletPad() const noexcept
{
        return funcletStack_.empty() ? nullptr : funcletStack_.back().pad;
    }

LLVMValueRef OopLlvmImplementation::buildNoUnwindCall(
        LLVMTypeRef functionType,
        LLVMValueRef function,
        LLVMValueRef* arguments,
        unsigned argumentCount,
        const char* name)
{
        LLVMValueRef pad = activeFuncletPad();
        if (pad == nullptr)
        {
            return LLVMBuildCall2(
                builder_, functionType, function, arguments, argumentCount, name);
        }
        LLVMValueRef bundleArguments[] = {pad};
        LLVMOperandBundleRef bundle = LLVMCreateOperandBundle(
            "funclet", 7, bundleArguments, 1);
        LLVMOperandBundleRef bundles[] = {bundle};
        LLVMValueRef call = LLVMBuildCallWithOperandBundles(
            builder_, functionType, function, arguments, argumentCount,
            bundles, 1, name);
        LLVMDisposeOperandBundle(bundle);
        return call;
    }

LLVMValueRef OopLlvmImplementation::buildInvokeInCurrentFunclet(
        LLVMTypeRef functionType,
        LLVMValueRef function,
        LLVMValueRef* arguments,
        unsigned argumentCount,
        LLVMBasicBlockRef normalBlock,
        LLVMBasicBlockRef unwindBlock,
        const char* name)
{
        // NSC-NEW-013: every invoke needs the function's personality; see emitExceptionalCleanupChain.
        // NSC-NEW-013: todo invoke necesita la personalidad de la función; ver
        // emitExceptionalCleanupChain.
        if (currentFunction_ != nullptr && sehPersonalityFunction_ != nullptr)
            LLVMSetPersonalityFn(currentFunction_, currentExceptionPersonality());
        LLVMValueRef pad = activeFuncletPad();
        if (pad == nullptr)
        {
            return LLVMBuildInvoke2(
                builder_, functionType, function, arguments, argumentCount,
                normalBlock, unwindBlock, name);
        }
        LLVMValueRef bundleArguments[] = {pad};
        LLVMOperandBundleRef bundle = LLVMCreateOperandBundle(
            "funclet", 7, bundleArguments, 1);
        LLVMOperandBundleRef bundles[] = {bundle};
        LLVMValueRef invoke = LLVMBuildInvokeWithOperandBundles(
            builder_, functionType, function, arguments, argumentCount,
            normalBlock, unwindBlock, bundles, 1, name);
        LLVMDisposeOperandBundle(bundle);
        return invoke;
    }

LLVMBasicBlockRef OopLlvmImplementation::emitExceptionalCleanupChain(
        const std::vector<std::size_t>& cleanupPath,
        LLVMBasicBlockRef finalUnwindTarget,
        std::string& error)
{
        if (cleanupPath.empty()) return finalUnwindTarget;
        // EN: NSC-NEW-013: a cleanup chain can be the first exceptional construct of a function (the
        //     previous element of an array of shared owners is released on overwrite). Its
        //     cleanuppads were built in a function without a personality, which the LLVM verifier
        //     rejects. The chain sets the SEH personality itself.
        // ES: NSC-NEW-013: una cadena de limpieza puede ser la primera construcción excepcional de una
        //     función (el elemento anterior de un arreglo de dueños compartidos se libera al
        //     sobrescribirlo). Sus cleanuppads se construían en una función sin personalidad, que el
        //     verificador LLVM rechaza. La cadena fija ella misma la personalidad SEH.
        if (currentFunction_ != nullptr && sehPersonalityFunction_ != nullptr)
            LLVMSetPersonalityFn(currentFunction_, currentExceptionPersonality());
        LLVMBasicBlockRef sourceBlock = LLVMGetInsertBlock(builder_);
        if (sourceBlock == nullptr)
        {
            error = "Stage 45.10 cannot emit an exceptional cleanup chain without an insertion block";
            return nullptr;
        }

        const std::vector<std::size_t> savedActive = activeCleanupRegions_;
        const std::vector<FuncletContext> savedFunclets = funcletStack_;

        // Pass 1: resolve each ordinal's active-region index and funclet parent. Both are
        // properties of the CALL SITE that started this chain (fixed for the whole chain, the
        // same for every ordinal in it) -- nothing here depends on blocks built later in pass 2,
        // which is exactly what the old single-pass version got wrong: it computed `parentPad`
        // by scanning `savedFunclets` (the state from BEFORE this chain started) even for
        // ordinals later in the path, so an outer ordinal's cleanuppad never actually saw the
        // cleanuppad this same call just built for an inner ordinal as its parent.
        std::vector<std::size_t> regionIndices(cleanupPath.size());
        std::vector<LLVMValueRef> parentPads(cleanupPath.size());
        std::vector<std::size_t> parentPrefixes(cleanupPath.size());
        if (!resolveExceptionalCleanupPath(
                cleanupPath, savedActive, savedFunclets, sourceBlock,
                regionIndices, parentPads, parentPrefixes, error)) return nullptr;

        // Pass 2: build/reuse blocks from OUTERMOST to INNERMOST, so each ordinal's unwind
        // target ("next") is already resolved -- either a previously-cached cleanuppad or a
        // freshly built one -- by the time it is needed. Reusing a cached ordinal here is what
        // gives a cleanup region reached by several unwind chains (a RAII local's own scope-exit,
        // reached both from a try/catch's "no handler matched" edge and, independently, from a
        // sibling try/finally further down the same method) exactly ONE cleanuppad instead of
        // one independent "within none" cleanuppad per chain -- see CachedCleanup's comment and
        // BUGS_ENCONTRADOS/bug_try_catch_reuso_objeto_tras_catch.md for the crash the duplicate
        // lowering used to produce.
        LLVMBasicBlockRef next = finalUnwindTarget;
        for (std::size_t reverseIndex = 0; reverseIndex < cleanupPath.size(); ++reverseIndex)
        {
            const std::size_t pathIndex = cleanupPath.size() - 1 - reverseIndex;
            const std::size_t ordinal = cleanupPath[pathIndex];
            const std::size_t regionIndex = regionIndices[pathIndex];
            const LLVMValueRef parentPad = parentPads[pathIndex];
            const std::size_t parentPrefix = parentPrefixes[pathIndex];

            const auto cached = cleanupChainCache_.find(ordinal);
            if (cached != cleanupChainCache_.end() && cached->second.parentPad == parentPad &&
                cached->second.next == next)
            {
                next = cached->second.block;
                continue;
            }

            LLVMBasicBlockRef block = appendBlock("eh.cleanup." + std::to_string(ordinal));
            funcletStack_.clear();
            for (std::size_t index = 0; index < parentPrefix; ++index)
            {
                funcletStack_.push_back(savedFunclets[index]);
            }
            activeCleanupRegions_.clear();
            for (std::size_t index = 0; index < regionIndex; ++index)
            {
                activeCleanupRegions_.push_back(savedActive[index]);
            }
            enterBlock(block);
            LLVMValueRef cleanupPad = LLVMBuildCleanupPad(
                builder_, parentPad, nullptr, 0, "eh.cleanuppad");
            if (cleanupPad == nullptr)
            {
                activeCleanupRegions_ = savedActive;
                funcletStack_ = savedFunclets;
                enterBlock(sourceBlock);
                error = "Stage 45.10 failed to create cleanuppad";
                return nullptr;
            }
            funcletStack_.push_back(FuncletContext{
                cleanupPad, FuncletKind::Cleanup, regionIndex, nullptr, next});

            const auto actionNode = cleanupRegions_.find(ordinal);
            const bool synchronousYieldCleanup = coroutine_.asyncGenerator &&
                actionNode != cleanupRegions_.end() &&
                supportsMovedValueFinally(actionNode->second, memberModel_, coroutine_);
            const bool savedCancellationCleanup = coroutine_.emittingCancellationCleanup;
            const bool savedSynchronousCleanup = coroutine_.synchronousFuncletCleanup;
            if (synchronousYieldCleanup)
            {
                coroutine_.emittingCancellationCleanup = true;
                coroutine_.synchronousFuncletCleanup = true;
            }
            // NSC-NEW-005: the same condition as catchFinally below. / NSC-NEW-005: la misma condición
            // que catchFinally más abajo.
            const bool foreignFinallyOnly = !coroutine_.active && parentPad == nullptr &&
                actionNode != cleanupRegions_.end() && actionNode->second != nullptr &&
                actionNode->second->kind == frontend::ProjectOopMirNodeKind::FinallyRegion;
            const bool savedForeignFallback = foreignFinallyFallback_;
            if (foreignFinallyOnly) foreignFinallyFallback_ = true;
            const bool cleaned = emitCleanupAction(ordinal, error);
            foreignFinallyFallback_ = savedForeignFallback;
            coroutine_.emittingCancellationCleanup = savedCancellationCleanup;
            coroutine_.synchronousFuncletCleanup = savedSynchronousCleanup;
            if (!cleaned)
            {
                activeCleanupRegions_ = savedActive;
                funcletStack_ = savedFunclets;
                enterBlock(sourceBlock);
                return nullptr;
            }
            if (!terminated())
            {
                LLVMBuildCleanupRet(builder_, cleanupPad, next);
            }

            // A NativeSharp exception can be caught outside the native cleanup funclet,
            // giving a synchronous finally explicit ownership until it completes or replaces it.
            // Foreign exceptions retain the original native cleanup as the fallback.
            const auto action = cleanupRegions_.find(ordinal);
            const bool catchFinally = !coroutine_.active && parentPad == nullptr &&
                action != cleanupRegions_.end() && action->second != nullptr &&
                action->second->kind == frontend::ProjectOopMirNodeKind::FinallyRegion;
            if (catchFinally)
            {
                funcletStack_.clear();
                activeCleanupRegions_.clear();
                for (std::size_t index = 0; index < regionIndex; ++index)
                    activeCleanupRegions_.push_back(savedActive[index]);
                LLVMBasicBlockRef dispatch = appendBlock("eh.finally.catch");
                LLVMBasicBlockRef handler = appendBlock("eh.finally.catch.pad");
                LLVMBasicBlockRef body = appendBlock("eh.finally.catch.body");
                enterBlock(dispatch);
                LLVMValueRef catches = LLVMBuildCatchSwitch(builder_, nullptr, block, 1, "eh.finally.switch");
                LLVMAddHandler(catches, handler);
                enterBlock(handler);
                LLVMValueRef filter[] = {ehFilterFunction_};
                LLVMValueRef pad = LLVMBuildCatchPad(builder_, catches, filter, 1, "eh.finally.pad");
                LLVMBuildCatchRet(builder_, pad, body);
                enterBlock(body);
                LLVMTypeRef ptr = LLVMPointerTypeInContext(context_, 0);
                LLVMValueRef owner = entryBlockAlloca(ptr, 8U, "eh.finally.owner");
                LLVMValueRef caught = buildNoUnwindCall(
                    exceptionCurrentFunctionType_, exceptionCurrentFunction_, nullptr, 0,
                    "eh.finally.exception");
                LLVMBuildStore(builder_, caught, owner);
                LLVMBasicBlockRef replacementDispatch = appendBlock("eh.finally.replacement.dispatch");
                exceptionHandlerStack_.push_back(ExceptionHandlerContext{
                    0, replacementDispatch, activeCleanupRegions_.size(), funcletStack_.size()});
                activeCatchExceptions_.push_back(ActiveCatchBody{
                    caught, loopStack_.size(), owner, exceptionHandlerStack_.size(),
                    activeCleanupRegions_.size()});
                const bool completed = emitCleanupAction(ordinal, error);
                activeCatchExceptions_.pop_back();
                exceptionHandlerStack_.pop_back();
                if (!completed)
                {
                    activeCleanupRegions_ = savedActive;
                    funcletStack_ = savedFunclets;
                    enterBlock(sourceBlock);
                    return nullptr;
                }
                if (!terminated())
                {
                    LLVMValueRef pending = LLVMBuildLoad2(builder_, ptr, owner, "eh.finally.pending");
                    LLVMBuildStore(builder_, LLVMConstNull(ptr), owner);
                    LLVMValueRef arguments[] = {pending};
                    if (next == nullptr)
                        buildNoUnwindCall(nativeThrowFunctionType_, nativeThrowFunction_, arguments, 1, "");
                    else
                    {
                        LLVMBasicBlockRef unreachable = appendBlock("eh.finally.throw.unreachable");
                        buildInvokeInCurrentFunclet(nativeThrowFunctionType_, nativeThrowFunction_,
                            arguments, 1, unreachable, next, "");
                        enterBlock(unreachable);
                    }
                    emitThrowReturnedTrap();
                }
                enterBlock(replacementDispatch);
                LLVMBasicBlockRef foreignCleanup = appendBlock("eh.finally.foreign.release");
                LLVMValueRef replacementSwitch = LLVMBuildCatchSwitch(
                    builder_, nullptr, foreignCleanup, 1, "eh.finally.replacement.switch");
                LLVMBasicBlockRef replacementPadBlock = appendBlock("eh.finally.replacement.pad");
                LLVMBasicBlockRef replacementBody = appendBlock("eh.finally.replacement.body");
                LLVMAddHandler(replacementSwitch, replacementPadBlock);
                enterBlock(replacementPadBlock);
                LLVMValueRef replacementFilter[] = {ehFilterFunction_};
                LLVMValueRef replacementPad = LLVMBuildCatchPad(
                    builder_, replacementSwitch, replacementFilter, 1, "eh.finally.replacement.catch");
                LLVMBuildCatchRet(builder_, replacementPad, replacementBody);
                enterBlock(replacementBody);
                LLVMValueRef replacement = buildNoUnwindCall(
                    exceptionCurrentFunctionType_, exceptionCurrentFunction_, nullptr, 0,
                    "eh.finally.replacement.exception");
                if (!emitCaughtExceptionRelease(owner, error))
                {
                    activeCleanupRegions_ = savedActive;
                    funcletStack_ = savedFunclets;
                    enterBlock(sourceBlock);
                    return nullptr;
                }
                if (!terminated())
                {
                    LLVMValueRef arguments[] = {replacement};
                    if (next == nullptr)
                        buildNoUnwindCall(nativeThrowFunctionType_, nativeThrowFunction_, arguments, 1, "");
                    else
                    {
                        LLVMBasicBlockRef unreachable = appendBlock("eh.finally.replacement.unreachable");
                        buildInvokeInCurrentFunclet(nativeThrowFunctionType_, nativeThrowFunction_,
                            arguments, 1, unreachable, next, "");
                        enterBlock(unreachable);
                    }
                    emitThrowReturnedTrap();
                }
                // A foreign replacement is not accepted by the NativeSharp filter. Release
                // the original exception while preserving the foreign unwind destination.
                enterBlock(foreignCleanup);
                LLVMValueRef foreignPad = LLVMBuildCleanupPad(
                    builder_, nullptr, nullptr, 0, "eh.finally.foreign.pad");
                if (foreignPad == nullptr)
                {
                    activeCleanupRegions_ = savedActive;
                    funcletStack_ = savedFunclets;
                    enterBlock(sourceBlock);
                    error = "Stage 45.10 failed to create foreign finally cleanup";
                    return nullptr;
                }
                funcletStack_.push_back(FuncletContext{
                    foreignPad, FuncletKind::Cleanup, activeCleanupRegions_.size(), nullptr, next});
                buildNoUnwindCall(exceptionClearFunctionType_, exceptionClearFunction_, nullptr, 0, "");
                const bool foreignReleased = emitCaughtExceptionRelease(owner, error);
                funcletStack_.pop_back();
                if (!foreignReleased)
                {
                    activeCleanupRegions_ = savedActive;
                    funcletStack_ = savedFunclets;
                    enterBlock(sourceBlock);
                    return nullptr;
                }
                if (!terminated()) LLVMBuildCleanupRet(builder_, foreignPad, next);
                block = dispatch;
            }

            cleanupChainCache_[ordinal] = CachedCleanup{parentPad, next, block};
            next = block;
        }

        activeCleanupRegions_ = savedActive;
        funcletStack_ = savedFunclets;
        enterBlock(sourceBlock);
        return next;
    }

bool OopLlvmImplementation::resolveExceptionalCleanupPath(
        const std::vector<std::size_t>& cleanupPath,
        const std::vector<std::size_t>& savedActive,
        const std::vector<FuncletContext>& savedFunclets,
        LLVMBasicBlockRef sourceBlock,
        std::vector<std::size_t>& regionIndices,
        std::vector<LLVMValueRef>& parentPads,
        std::vector<std::size_t>& parentPrefixes,
        std::string& error)
{
        for (std::size_t pathIndex = 0; pathIndex < cleanupPath.size(); ++pathIndex)
        {
            const std::size_t ordinal = cleanupPath[pathIndex];
            const auto cleanupFound = cleanupRegions_.find(ordinal);
            const std::optional<std::size_t> regionIndex = activeCleanupIndex(ordinal, savedActive);
            if (cleanupFound == cleanupRegions_.end() || cleanupFound->second == nullptr ||
                !regionIndex.has_value())
            {
                enterBlock(sourceBlock);
                error = "Stage 45.10 exceptional cleanup path references an inactive MIR cleanup region";
                return false;
            }
            regionIndices[pathIndex] = *regionIndex;

            LLVMValueRef parentPad = nullptr;
            std::size_t parentPrefix = 0;
            for (std::size_t index = 0; index < savedFunclets.size(); ++index)
            {
                if (*regionIndex >= savedFunclets[index].cleanupDepthAtEntry)
                {
                    parentPad = savedFunclets[index].pad;
                    parentPrefix = index + 1;
                }
            }
            parentPads[pathIndex] = parentPad;
            parentPrefixes[pathIndex] = parentPrefix;
        }
        return true;
    }

LLVMBasicBlockRef OopLlvmImplementation::buildCurrentUnwindDestination(
        std::string& error, const frontend::ProjectOopMirNode* callSite)
{
        std::size_t retainedDepth = 0;
        LLVMBasicBlockRef finalTarget = nullptr;

        // A snapshot is present only for an explicitly identified async call.
        // A present but empty path is distinct from an unannotated call.
        std::optional<std::vector<std::size_t>> asyncCallCleanup;
        if (coroutine_.active && callSite != nullptr)
            asyncCallCleanup.emplace(activeCleanupRegions_.rbegin(), activeCleanupRegions_.rend());

        const bool hasLocalHandler = !exceptionHandlerStack_.empty() &&
            exceptionHandlerStack_.back().funcletDepthAtEntry == funcletStack_.size();
        if (hasLocalHandler)
        {
            retainedDepth = std::min(
                exceptionHandlerStack_.back().retainedCleanupDepth,
                activeCleanupRegions_.size());
            finalTarget = exceptionHandlerStack_.back().dispatchBlock;
        }
        else if (!funcletStack_.empty())
        {
            retainedDepth = std::min(
                funcletStack_.back().cleanupDepthAtEntry,
                activeCleanupRegions_.size());
            finalTarget = funcletStack_.back().unwindDestination;
        }
        else if (staticInitializationFailureUnwindBlock_ != nullptr)
        {
            finalTarget = staticInitializationFailureUnwindBlock_;
        }
        if (asyncCallCleanup.has_value() && retainedDepth > 0)
            asyncCallCleanup->resize(activeCleanupRegions_.size() - retainedDepth);

        // Experimental catch-before-cleanup route. A foreign or incompatible
        // exception enters the unchanged native cleanup chain instead.
        constexpr std::size_t maxExperimentalCleanupRegions = 8;
        bool supportedPath = asyncCallCleanup.has_value() && !asyncCallCleanup->empty() &&
            asyncCallCleanup->size() <= maxExperimentalCleanupRegions &&
            (hasLocalHandler || finalTarget == nullptr) && funcletStack_.empty() &&
            (hasLocalHandler || exceptionHandlerStack_.empty()) && activeCatchExceptions_.empty() && ownedCaptureCells_.empty() &&
            coroutine_.future != nullptr && currentMirFunction_ != nullptr &&
            !currentMirFunction_->parameterTypeKeys.empty();
        LLVMValueRef suspendedOwnerSlot = nullptr;
        bool hasMovedFinally = false;
        if (supportedPath)
            for (const auto ordinal : *asyncCallCleanup)
            {
                const auto found = cleanupRegions_.find(ordinal);
                if (found == cleanupRegions_.end() ||
                    (!supportsAsyncCallCleanup(found->second) &&
                     !supportsMovedValueFinally(found->second, memberModel_, coroutine_)))
                { supportedPath = false; break; }
                const auto* cleanup = found->second;
                hasMovedFinally = hasMovedFinally || supportsMovedValueFinally(cleanup, memberModel_, coroutine_);
                if (coroutine_.subtreeIds.contains(cleanup))
                {
                    const auto slot = coroutine_.finallyOwnerSlots.find(cleanup);
                    if (suspendedOwnerSlot != nullptr || slot == coroutine_.finallyOwnerSlots.end())
                    { supportedPath = false; break; }
                    suspendedOwnerSlot = slot->second;
                }
                if (cleanup->kind == frontend::ProjectOopMirNodeKind::LocalDeclaration)
                {
                    const bool value = cleanup->localOrdinal.has_value() && memberModel_ != nullptr &&
                        memberModel_->typeRequiresValueDrop(cleanup->typeKey) &&
                        localStorage_.contains(*cleanup->localOrdinal);
                    const bool object = cleanup->localOrdinal.has_value() && memberModel_ != nullptr &&
                        isClassReferenceType(nameLookup_, cleanup->typeKey) &&
                        requiresOwnedDestruction(cleanup->typeKey) &&
                        !isDelegateReferenceType(nameLookup_, cleanup->typeKey) &&
                        !frontend::ProjectTypeConversion::isNativeArray(cleanup->typeKey) &&
                        cleanup->typeKey != "builtin:string" &&
                        !memberModel_->typeRequiresValueDrop(cleanup->typeKey);
                    if (!value && !object) { supportedPath = false; break; }
                }
            }
        if (hasLocalHandler && !hasMovedFinally) supportedPath = false;
        if (supportedPath)
        {
            std::string key = currentMirFunction_->parameterTypeKeys.front();
            if (key.ends_with('*')) key.pop_back();
            const auto errorKey = language::futureErrorTypeKey(key);
            const std::uint64_t offset = errorKey ? futureFieldOffset(key, 4) : 0;
            LLVMValueRef matchingFilter = nullptr;
            if (errorKey && memberModel_ != nullptr && isClassReferenceType(nameLookup_, std::string(*errorKey)))
            {
                const auto type = memberModel_->typeOrdinalForTypeKey(*errorKey);
                if (type.has_value())
                {
                    const auto filter = typedCatchFilters_.find(*type);
                    if (filter != typedCatchFilters_.end()) matchingFilter = filter->second;
                }
            }
            if (matchingFilter != nullptr && offset != 0 && ehFilterFunction_ != nullptr &&
                sehPersonalityFunction_ != nullptr)
            {
                LLVMBasicBlockRef source = LLVMGetInsertBlock(builder_);
                if (source == nullptr) { error = "async cleanup bridge has no insertion block"; return nullptr; }
                const auto savedActive = activeCleanupRegions_;
                const auto savedFunclets = funcletStack_;
                LLVMBasicBlockRef fallback = emitExceptionalCleanupChain(*asyncCallCleanup, finalTarget, error);
                if (!error.empty()) return nullptr;
                LLVMSetPersonalityFn(currentFunction_, currentExceptionPersonality());
                LLVMBasicBlockRef dispatch = appendBlock("coro.cleanup.bridge.dispatch");
                LLVMBasicBlockRef padBlock = appendBlock("coro.cleanup.bridge.pad");
                LLVMBasicBlockRef body = appendBlock("coro.cleanup.bridge.body");
                enterBlock(dispatch);
                LLVMValueRef catches = LLVMBuildCatchSwitch(builder_, nullptr, fallback, 1, "coro.cleanup.bridge.switch");
                LLVMAddHandler(catches, padBlock);
                enterBlock(padBlock);
                LLVMValueRef filters[] = {matchingFilter};
                LLVMValueRef pad = LLVMBuildCatchPad(builder_, catches, filters, 1, "coro.cleanup.bridge.catch");
                LLVMBuildCatchRet(builder_, pad, body);
                enterBlock(body);
                LLVMValueRef ownerSlot = suspendedOwnerSlot != nullptr ? suspendedOwnerSlot :
                    byteOffset(coroutine_.future, offset, "coro.cleanup.bridge.owner");
                LLVMValueRef caught = buildNoUnwindCall(exceptionCurrentFunctionType_, exceptionCurrentFunction_,
                    nullptr, 0, "coro.cleanup.bridge.exception");
                LLVMBuildStore(builder_, caught, ownerSlot);
                buildNoUnwindCall(exceptionClearFunctionType_, exceptionClearFunction_, nullptr, 0, "");
                for (std::size_t index = 0; index < asyncCallCleanup->size(); ++index)
                {
                    std::vector<std::size_t> remaining(asyncCallCleanup->begin() + index + 1, asyncCallCleanup->end());
                    LLVMBasicBlockRef outer = emitExceptionalCleanupChain(remaining, finalTarget, error);
                    if (!error.empty() || !emitAsyncCleanupReplacementCandidate(
                            (*asyncCallCleanup)[index], ownerSlot, matchingFilter, outer, error))
                    {
                        activeCleanupRegions_ = savedActive; funcletStack_ = savedFunclets;
                        enterBlock(source); return nullptr;
                    }
                    const auto region = activeCleanupIndex((*asyncCallCleanup)[index], activeCleanupRegions_);
                    if (!region.has_value())
                    {
                        activeCleanupRegions_ = savedActive; funcletStack_ = savedFunclets;
                        enterBlock(source); error = "async cleanup bridge lost its active region"; return nullptr;
                    }
                    activeCleanupRegions_.resize(*region);
                    if (terminated()) break;
                }
                if (!terminated())
                {
                    if (hasLocalHandler)
                    {
                        LLVMTypeRef ptr = LLVMPointerTypeInContext(context_, 0);
                        LLVMValueRef pending = LLVMBuildLoad2(builder_, ptr, ownerSlot, "coro.cleanup.bridge.pending.local");
                        LLVMBuildStore(builder_, LLVMConstNull(ptr), ownerSlot);
                        LLVMValueRef arguments[] = {pending};
                        LLVMBasicBlockRef impossible = appendBlock("coro.cleanup.bridge.throw.returned");
                        if (buildInvokeInCurrentFunclet(nativeThrowFunctionType_, nativeThrowFunction_, arguments, 1,
                                                        impossible, finalTarget, "") == nullptr)
                        {
                            error = "async cleanup could not restore local exception";
                            return nullptr;
                        }
                        enterBlock(impossible);
                        emitThrowReturnedTrap();
                    }
                    else
                    {
                        if (suspendedOwnerSlot != nullptr)
                        {
                            LLVMTypeRef ptr = LLVMPointerTypeInContext(context_, 0);
                            LLVMValueRef pending = LLVMBuildLoad2(builder_, ptr, ownerSlot, "coro.cleanup.bridge.pending");
                            LLVMBuildStore(builder_, pending,
                                byteOffset(coroutine_.future, offset, "coro.cleanup.bridge.error"));
                            LLVMBuildStore(builder_, LLVMConstNull(ptr), ownerSlot);
                        }
                        if (coroutine_.asyncGenerator && !markCoroutineFinished(error))
                        {
                            activeCleanupRegions_ = savedActive; funcletStack_ = savedFunclets;
                            enterBlock(source); return nullptr;
                        }
                        LLVMBuildStore(builder_, LLVMConstInt(LLVMInt32TypeInContext(context_),
                            static_cast<unsigned long long>(-2), 1), coroutine_.future);
                        LLVMBuildRetVoid(builder_);
                    }
                }
                activeCleanupRegions_ = savedActive; funcletStack_ = savedFunclets;
                enterBlock(source);
                return dispatch;
            }
        }

        // ISOLATED EXPERIMENT: only a poll with no active handler, cleanup,
        // caught owner or capture cells. Broader EH remains the existing path.
        if (!hasLocalHandler && finalTarget == nullptr && coroutine_.active &&
            coroutine_.future != nullptr && currentMirFunction_ != nullptr &&
            !currentMirFunction_->parameterTypeKeys.empty() && activeCleanupRegions_.empty() &&
            exceptionHandlerStack_.empty() && funcletStack_.empty() && activeCatchExceptions_.empty() &&
            ownedCaptureCells_.empty())
        {
            std::string key = currentMirFunction_->parameterTypeKeys.front();
            if (key.ends_with('*')) key.pop_back();
            const auto errorKey = language::futureErrorTypeKey(key);
            const std::uint64_t errorOffset = errorKey ? futureFieldOffset(key, 4) : 0;
            LLVMValueRef matchingFilter = nullptr;
            if (errorKey && memberModel_ != nullptr &&
                isClassReferenceType(nameLookup_, std::string(*errorKey)))
            {
                const auto typeOrdinal = memberModel_->typeOrdinalForTypeKey(*errorKey);
                if (typeOrdinal.has_value())
                {
                    const auto filter = typedCatchFilters_.find(*typeOrdinal);
                    if (filter != typedCatchFilters_.end()) matchingFilter = filter->second;
                }
            }
            // A missing typed filter leaves the existing unwind path untouched.
            if (matchingFilter != nullptr && errorOffset != 0)
            {
                LLVMBasicBlockRef source = LLVMGetInsertBlock(builder_);
                if (source == nullptr || ehFilterFunction_ == nullptr || sehPersonalityFunction_ == nullptr)
                {
                    error = "experimental coroutine exception bridge is missing EH state";
                    return nullptr;
                }
                LLVMSetPersonalityFn(currentFunction_, currentExceptionPersonality());
                LLVMBasicBlockRef dispatch = appendBlock("coro.call.exception.dispatch");
                LLVMBasicBlockRef padBlock = appendBlock("coro.call.exception.pad");
                LLVMBasicBlockRef handler = appendBlock("coro.call.exception.handler");
                enterBlock(dispatch);
                LLVMValueRef catches = LLVMBuildCatchSwitch(builder_, nullptr, nullptr, 1, "coro.call.switch");
                LLVMAddHandler(catches, padBlock);
                enterBlock(padBlock);
                LLVMValueRef filters[] = {matchingFilter};
                LLVMValueRef pad = LLVMBuildCatchPad(builder_, catches, filters, 1, "coro.call.pad");
                LLVMBuildCatchRet(builder_, pad, handler);
                enterBlock(handler);
                LLVMValueRef caught = buildNoUnwindCall(exceptionCurrentFunctionType_, exceptionCurrentFunction_,
                    nullptr, 0, "coro.call.exception");
                LLVMBuildStore(builder_, caught, byteOffset(coroutine_.future, errorOffset, "coro.call.error.addr"));
                buildNoUnwindCall(exceptionClearFunctionType_, exceptionClearFunction_, nullptr, 0, "");
                LLVMBuildStore(builder_, LLVMConstInt(LLVMInt32TypeInContext(context_),
                    static_cast<unsigned long long>(-2), 1), coroutine_.future);
                if (coroutine_.asyncGenerator && !markCoroutineFinished(error))
                {
                    enterBlock(source);
                    return nullptr;
                }
                LLVMBuildRetVoid(builder_);
                enterBlock(source);
                finalTarget = dispatch;
            }
        }

        // A captured local/parameter has one reference owned by the creating activation. If an
        // invoke leaves that activation, normal return lowering never runs, so put that reference
        // behind a function-level SEH cleanup. Local catches deliberately retain the cells: the
        // method is still alive and may continue using both the local and closures after catch.
        if (!hasLocalHandler && finalTarget == nullptr && !ownedCaptureCells_.empty())
        {
            finalTarget = captureCellExceptionalCleanup(error);
            if (finalTarget == nullptr) return nullptr;
        }

        std::vector<std::size_t> path;
        if (asyncCallCleanup.has_value() && retainedDepth == 0)
            path = *asyncCallCleanup;
        else for (std::size_t index = activeCleanupRegions_.size(); index > retainedDepth; --index)
        {
            path.push_back(activeCleanupRegions_[index - 1]);
        }
        return path.empty()
            ? finalTarget
            : emitExceptionalCleanupChain(path, finalTarget, error);
    }

LLVMValueRef OopLlvmImplementation::buildPotentiallyThrowingCall(
        LLVMTypeRef functionType,
        LLVMValueRef function,
        LLVMValueRef* arguments,
        unsigned argumentCount,
        const char* name,
        std::string& error, const frontend::ProjectOopMirNode* callSite)
{
        if (coroutine_.asyncGenerator && coroutine_.synchronousFuncletCleanup &&
            !funcletStack_.empty() && funcletStack_.back().kind == FuncletKind::Cleanup)
        {
            LLVMTypeRef ptr = LLVMPointerTypeInContext(context_, 0);
            LLVMTypeRef parameterTypes[] = {ptr};
            LLVMTypeRef expectedType = LLVMFunctionType(LLVMVoidTypeInContext(context_), parameterTypes, 1, 0);
            if (argumentCount != 1U || functionType != expectedType || LLVMTypeOf(arguments[0]) != ptr ||
                sehPersonalityFunction_ == nullptr || trapFunction_ == nullptr || trapFunctionType_ == nullptr)
                return failValue(error, "async unwind cleanup call cannot be guarded safely");
            std::size_t length = 0;
            const char* originalName = LLVMGetValueName2(function, &length);
            if (originalName == nullptr || length == 0U ||
                !std::string_view(originalName, length).starts_with("__nsc_ctor_") ||
                LLVMGetNamedFunction(module_, std::string(originalName, length).c_str()) != function)
                return failValue(error, "async unwind cleanup requires a direct constructor call");
            const std::string guardName = std::string(originalName, length) + ".async.unwind.guard";
            LLVMValueRef guard = LLVMGetNamedFunction(module_, guardName.c_str());
            if (guard == nullptr)
            {
                LLVMTypeRef ptr = LLVMPointerTypeInContext(context_, 0);
                LLVMBuilderRef helper = LLVMCreateBuilderInContext(context_);
                LLVMValueRef filter = LLVMGetNamedFunction(module_, "__nsc_cleanup_accept_any");
                if (filter == nullptr)
                {
                    LLVMTypeRef parameters[] = {ptr, ptr};
                    LLVMTypeRef type = LLVMFunctionType(LLVMInt32TypeInContext(context_), parameters, 2, 0);
                    filter = LLVMAddFunction(module_, "__nsc_cleanup_accept_any", type);
                    LLVMSetLinkage(filter, LLVMInternalLinkage);
                    LLVMPositionBuilderAtEnd(helper, LLVMAppendBasicBlockInContext(context_, filter, "entry"));
                    LLVMBuildRet(helper, LLVMConstInt(LLVMInt32TypeInContext(context_), 1, 0));
                }
                guard = LLVMAddFunction(module_, guardName.c_str(), functionType);
                LLVMSetLinkage(guard, LLVMInternalLinkage);
                LLVMSetPersonalityFn(guard, sehPersonalityFunction_);
                auto entry = LLVMAppendBasicBlockInContext(context_, guard, "entry");
                auto done = LLVMAppendBasicBlockInContext(context_, guard, "done");
                auto dispatch = LLVMAppendBasicBlockInContext(context_, guard, "dispatch");
                auto handler = LLVMAppendBasicBlockInContext(context_, guard, "handler");
                LLVMPositionBuilderAtEnd(helper, entry);
                LLVMValueRef args[] = {LLVMGetParam(guard, 0)};
                LLVMBuildInvoke2(helper, functionType, function, args, 1, done, dispatch, "");
                LLVMPositionBuilderAtEnd(helper, done);
                LLVMBuildRetVoid(helper);
                LLVMPositionBuilderAtEnd(helper, dispatch);
                LLVMValueRef catches = LLVMBuildCatchSwitch(helper, nullptr, nullptr, 1, "async.guard.switch");
                LLVMAddHandler(catches, handler);
                LLVMPositionBuilderAtEnd(helper, handler);
                LLVMValueRef filters[] = {filter};
                LLVMValueRef pad = LLVMBuildCatchPad(helper, catches, filters, 1, "async.guard.pad");
                LLVMValueRef trapArgs[] = {LLVMConstInt(LLVMInt32TypeInContext(context_), 20, 0)};
                LLVMValueRef bundleArgs[] = {pad};
                LLVMOperandBundleRef bundle = LLVMCreateOperandBundle("funclet", 7, bundleArgs, 1);
                LLVMOperandBundleRef bundles[] = {bundle};
                LLVMBuildCallWithOperandBundles(helper, trapFunctionType_, trapFunction_, trapArgs, 1, bundles, 1, "");
                LLVMDisposeOperandBundle(bundle);
                LLVMBuildUnreachable(helper);
                LLVMDisposeBuilder(helper);
            }
            return buildNoUnwindCall(functionType, guard, arguments, argumentCount, name);
        }
        // NSC-NEW-005: see foreignFinallyFallback_. / NSC-NEW-005: ver foreignFinallyFallback_.
        if (foreignFinallyFallback_)
            return buildNoUnwindCall(functionType, function, arguments, argumentCount, name);
        LLVMBasicBlockRef unwindBlock = buildCurrentUnwindDestination(error, callSite);
        if (!error.empty()) return nullptr;
        if (unwindBlock == nullptr)
        {
            return buildNoUnwindCall(
                functionType, function, arguments, argumentCount, name);
        }
        LLVMBasicBlockRef normalBlock = appendBlock("eh.invoke.cont");
        LLVMValueRef invoke = buildInvokeInCurrentFunclet(
            functionType, function, arguments, argumentCount,
            normalBlock, unwindBlock, name);
        if (invoke == nullptr)
        {
            error = "Stage 45.10 failed to emit invoke for a potentially throwing call";
            return nullptr;
        }
        enterBlock(normalBlock);
        return invoke;
    }

bool OopLlvmImplementation::findInterfaceCleanupTarget(
        std::size_t contractMemberOrdinal,
        std::uint64_t& stableInterfaceId,
        std::size_t& slot) const noexcept
{
        return mirModel_.interfaceSlotForMember(
            contractMemberOrdinal, stableInterfaceId, slot);
    }

bool OopLlvmImplementation::emitInterfaceDispose(
        LLVMValueRef receiver,
        std::size_t contractMemberOrdinal,
        std::string& error)
{
        if (descriptorType_ == nullptr || interfaceMapType_ == nullptr ||
            interfaceMapEntryType_ == nullptr)
        {
            return fail(error, "Stage 45.10 interface Dispose has no interface-map ABI metadata");
        }
        std::uint64_t interfaceId = 0;
        std::size_t slot = 0;
        if (!findInterfaceCleanupTarget(contractMemberOrdinal, interfaceId, slot))
        {
            return fail(error, "Stage 45.10 cannot resolve IDisposable.Dispose interface slot");
        }

        LLVMTypeRef ptr = LLVMPointerTypeInContext(context_, 0);
        LLVMValueRef descriptor = LLVMBuildLoad2(builder_, ptr, receiver, "dispose.interface.descriptor");
        LLVMValueRef mapAddress = LLVMBuildStructGEP2(
            builder_, descriptorType_, descriptor, 4, "dispose.interface.map.addr");
        LLVMValueRef map = LLVMBuildLoad2(builder_, ptr, mapAddress, "dispose.interface.map");
        return emitInterfaceDisposeSearch(receiver, map, interfaceId, slot, error);
    }

bool OopLlvmImplementation::emitInterfaceDisposeSearch(
        LLVMValueRef receiver,
        LLVMValueRef map,
        std::uint64_t interfaceId,
        std::size_t slot,
        std::string& error)
{
        LLVMTypeRef ptr = LLVMPointerTypeInContext(context_, 0);
        LLVMTypeRef i64 = LLVMInt64TypeInContext(context_);
        LLVMBasicBlockRef mapBlock = appendBlock("dispose.interface.map.ok");
        LLVMBasicBlockRef searchBlock = appendBlock("dispose.interface.search");
        LLVMBasicBlockRef probeBlock = appendBlock("dispose.interface.probe");
        LLVMBasicBlockRef nextBlock = appendBlock("dispose.interface.next");
        LLVMBasicBlockRef foundBlock = appendBlock("dispose.interface.found");
        LLVMBasicBlockRef missingBlock = appendBlock("dispose.interface.missing");
        LLVMBasicBlockRef doneBlock = appendBlock("dispose.interface.done");

        LLVMValueRef hasMap = LLVMBuildICmp(
            builder_, LLVMIntNE, map, LLVMConstNull(ptr), "dispose.interface.map.nonnull");
        LLVMBuildCondBr(builder_, hasMap, mapBlock, missingBlock);

        enterBlock(mapBlock);
        LLVMValueRef countAddress = LLVMBuildStructGEP2(
            builder_, interfaceMapType_, map, 0, "dispose.interface.map.count.addr");
        LLVMValueRef count = LLVMBuildLoad2(builder_, i64, countAddress, "dispose.interface.map.count");
        LLVMValueRef entriesAddress = LLVMBuildStructGEP2(
            builder_, interfaceMapType_, map, 1, "dispose.interface.map.entries.addr");
        LLVMValueRef entries = LLVMBuildLoad2(builder_, ptr, entriesAddress, "dispose.interface.map.entries");
        LLVMBuildBr(builder_, searchBlock);

        enterBlock(searchBlock);
        LLVMValueRef index = LLVMBuildPhi(builder_, i64, "dispose.interface.map.index");
        LLVMValueRef zero = LLVMConstInt(i64, 0, 0);
        LLVMValueRef initialValues[] = {zero};
        LLVMBasicBlockRef initialBlocks[] = {mapBlock};
        LLVMAddIncoming(index, initialValues, initialBlocks, 1);
        LLVMValueRef inRange = LLVMBuildICmp(
            builder_, LLVMIntULT, index, count, "dispose.interface.map.inrange");
        LLVMBuildCondBr(builder_, inRange, probeBlock, missingBlock);

        enterBlock(probeBlock);
        LLVMValueRef entryIndices[] = {index};
        LLVMValueRef entry = LLVMBuildGEP2(
            builder_, interfaceMapEntryType_, entries, entryIndices, 1, "dispose.interface.entry");
        LLVMValueRef idAddress = LLVMBuildStructGEP2(
            builder_, interfaceMapEntryType_, entry, 0, "dispose.interface.entry.id.addr");
        LLVMValueRef id = LLVMBuildLoad2(builder_, i64, idAddress, "dispose.interface.entry.id");
        LLVMValueRef wanted = LLVMConstInt(i64, interfaceId, 0);
        LLVMValueRef matches = LLVMBuildICmp(
            builder_, LLVMIntEQ, id, wanted, "dispose.interface.entry.matches");
        LLVMBuildCondBr(builder_, matches, foundBlock, nextBlock);

        enterBlock(nextBlock);
        LLVMValueRef one = LLVMConstInt(i64, 1, 0);
        LLVMValueRef nextIndex = LLVMBuildAdd(builder_, index, one, "dispose.interface.map.next");
        LLVMBuildBr(builder_, searchBlock);
        LLVMValueRef nextValues[] = {nextIndex};
        LLVMBasicBlockRef nextBlocks[] = {nextBlock};
        LLVMAddIncoming(index, nextValues, nextBlocks, 1);

        enterBlock(missingBlock);
        LLVMValueRef reason = LLVMConstInt(
            LLVMInt32TypeInContext(context_),
            static_cast<std::uint64_t>(LlvmTrapReason::InterfaceDispatchFailure), 0);
        LLVMValueRef trapArguments[] = {reason};
        buildNoUnwindCall(trapFunctionType_, trapFunction_, trapArguments, 1, "");
        LLVMBuildUnreachable(builder_);

        enterBlock(foundBlock);
        return emitInterfaceDisposeTarget(receiver, entry, slot, doneBlock, error);
    }

bool OopLlvmImplementation::emitInterfaceDisposeTarget(
        LLVMValueRef receiver,
        LLVMValueRef entry,
        std::size_t slot,
        LLVMBasicBlockRef doneBlock,
        std::string& error)
{
        LLVMTypeRef ptr = LLVMPointerTypeInContext(context_, 0);
        LLVMTypeRef i64 = LLVMInt64TypeInContext(context_);
        LLVMValueRef tableAddress = LLVMBuildStructGEP2(
            builder_, interfaceMapEntryType_, entry, 1, "dispose.interface.entry.table.addr");
        LLVMValueRef methodTable = LLVMBuildLoad2(builder_, ptr, tableAddress, "dispose.interface.method.table");
        LLVMValueRef slotIndex = LLVMConstInt(i64, slot, 0);
        LLVMValueRef slotIndices[] = {slotIndex};
        LLVMValueRef slotAddress = LLVMBuildGEP2(
            builder_, ptr, methodTable, slotIndices, 1, "dispose.interface.slot.addr");
        LLVMValueRef target = LLVMBuildLoad2(builder_, ptr, slotAddress, "dispose.interface.target");
        LLVMTypeRef parameterTypes[] = {ptr};
        LLVMTypeRef disposeType = LLVMFunctionType(
            LLVMVoidTypeInContext(context_), parameterTypes, 1, 0);
        LLVMValueRef arguments[] = {receiver};
        if (buildPotentiallyThrowingCall(
                disposeType, target, arguments, 1, "", error) == nullptr && !error.empty())
        {
            return false;
        }
        if (!terminated()) LLVMBuildBr(builder_, doneBlock);
        enterBlock(doneBlock);
        return true;
    }

bool OopLlvmImplementation::emitUsingDispose(const frontend::ProjectOopMirNode* node, std::string& error)
{
        if (node == nullptr || node->kind != frontend::ProjectOopMirNodeKind::UsingRegion ||
            !node->localOrdinal.has_value() || !node->disposeContractMemberOrdinal.has_value())
        {
            return fail(error, "Stage 45.10 using cleanup is missing frozen Dispose metadata");
        }
        const auto localFound = localStorage_.find(*node->localOrdinal);
        if (localFound == localStorage_.end() || localFound->second == nullptr)
        {
            return fail(error, "Stage 45.10 using cleanup cannot find its resource local");
        }
        LLVMTypeRef resourceType = llvmType(node->elementTypeKey, error);
        if (resourceType == nullptr) return false;
        LLVMValueRef resource = LLVMBuildLoad2(
            builder_, resourceType, localFound->second, "using.resource.cleanup");
        LLVMTypeRef ptr = LLVMPointerTypeInContext(context_, 0);
        LLVMValueRef isNull = LLVMBuildICmp(
            builder_, LLVMIntEQ, resource, LLVMConstNull(ptr), "using.resource.isnull");
        LLVMBasicBlockRef disposeBlock = appendBlock("using.dispose");
        LLVMBasicBlockRef doneBlock = appendBlock("using.dispose.done");
        LLVMBuildCondBr(builder_, isNull, doneBlock, disposeBlock);

        enterBlock(disposeBlock);
        if (node->interfaceCleanupDispatch)
        {
            if (!emitInterfaceDispose(resource, *node->disposeContractMemberOrdinal, error)) return false;
        }
        else
        {
            if (!node->disposeImplementationMemberOrdinal.has_value())
            {
                return fail(error, "Stage 45.10 direct using cleanup has no Dispose implementation");
            }
            const frontend::ProjectOopMirFunction* disposeFunction =
                mirModel_.functionForMember(*node->disposeImplementationMemberOrdinal);
            if (disposeFunction == nullptr)
            {
                return fail(error, "Stage 45.10 direct using cleanup cannot resolve Dispose MIR function");
            }
            const auto target = functions_.find(disposeFunction->mangledName);
            if (target == functions_.end())
            {
                return fail(error, "Stage 45.10 direct using cleanup cannot resolve Dispose LLVM function");
            }
            LLVMValueRef arguments[] = {resource};
            if (buildPotentiallyThrowingCall(
                    target->second.functionType, target->second.function,
                    arguments, 1, "", error) == nullptr && !error.empty())
            {
                return false;
            }
        }
        // EN: Freeze C-01: an owning using local (initialized by `new`) is destroyed right
        //     after Dispose. The slot is cleared before the release entry runs, the same guard
        //     emitRaiiDestroy uses, so a cleanup entered twice disposes and destroys once.
        // ES: Congelamiento C-01: un local de using dueno (inicializado con `new`) se destruye
        //     justo despues de Dispose. El slot se limpia antes de la entrada de liberacion, la
        //     misma guarda de emitRaiiDestroy, asi que un cleanup que entra dos veces lo hace una.
        if (node->automaticDestruction && !terminated())
        {
            if (descriptorType_ == nullptr || destructionEntryFunctionType_ == nullptr)
                return fail(error, "freeze owning using cleanup has no descriptor ABI");
            LLVMBasicBlockRef releaseBlock = appendBlock("using.release");
            emitCleanupGuardBranch(
                localFound->second, resource, releaseBlock, doneBlock, "using.owner");
            LLVMValueRef descriptor = LLVMBuildLoad2(builder_, ptr, resource, "using.descriptor");
            LLVMValueRef entryAddress = LLVMBuildStructGEP2(
                builder_, descriptorType_, descriptor, 5U, "using.release.entry.addr");
            LLVMValueRef releaseEntry = LLVMBuildLoad2(
                builder_, ptr, entryAddress, "using.release.entry");
            LLVMValueRef releaseArguments[] = {resource};
            if (buildPotentiallyThrowingCall(
                    destructionEntryFunctionType_, releaseEntry, releaseArguments, 1, "", error) ==
                    nullptr && !error.empty())
            {
                return false;
            }
        }
        if (!terminated()) LLVMBuildBr(builder_, doneBlock);
        enterBlock(doneBlock);
        return true;
    }

bool OopLlvmImplementation::emitNativeArrayDestroy(
        LLVMValueRef array,
        std::string_view arrayTypeKey,
        std::string_view stem,
        bool destroyElements,
        std::string& error)
{
        const std::optional<std::string> elementType =
            frontend::ProjectTypeConversion::nativeArrayElementType(arrayTypeKey);
        if (!elementType.has_value())
        {
            return fail(error, "NativeSharp array destruction lost its element type");
        }

        LLVMTypeRef ptr = LLVMPointerTypeInContext(context_, 0);
        const std::string prefix(stem);
        LLVMValueRef isNull = LLVMBuildICmp(
            builder_, LLVMIntEQ, array, LLVMConstNull(ptr), (prefix + ".isnull").c_str());
        LLVMBasicBlockRef destroyBlock = appendBlock(prefix + ".destroy");
        LLVMBasicBlockRef doneBlock = appendBlock(prefix + ".done");
        LLVMBuildCondBr(builder_, isNull, doneBlock, destroyBlock);
        enterBlock(destroyBlock);

        if (destroyElements && requiresOwnedDestruction(*elementType))
        {
            if (!emitNativeArrayElementDestruction(
                    array, arrayTypeKey, *elementType, prefix, destroyBlock, error)) return false;
        }
        else if (destroyElements && memberModel_ != nullptr &&
                 memberModel_->typeRequiresValueDrop(*elementType))
        {
            if (!emitNativeArrayValueElementDrop(array, arrayTypeKey, *elementType, prefix, error))
                return false;
        }

        LLVMValueRef arguments[] = {array};
        buildNoUnwindCall(deallocationFunctionType_, deallocationFunction_, arguments, 1, "");
        if (!terminated()) LLVMBuildBr(builder_, doneBlock);
        enterBlock(doneBlock);
        return true;
    }

// EN: Freeze C-12: an owning array of structs with a destructor or owned fields destroyed only
//     its buffer, so every element's resources leaked. The elements are dropped in place, last
//     to first, before the buffer is released; a moved-out element was left zeroed by its move.
//     Freeze DEC-11: only live elements are dropped (see the live bits after the data).
// ES: Congelamiento C-12: un arreglo dueno de structs con destructor o campos owned solo
//     liberaba su buffer, asi que los recursos de cada elemento se fugaban. Los elementos se
//     destruyen en su lugar, del ultimo al primero, antes de liberar el buffer; un elemento movido
//     quedo en cero por su move.
bool OopLlvmImplementation::emitNativeArrayValueElementDrop(
        LLVMValueRef array,
        std::string_view arrayTypeKey,
        std::string_view elementType,
        const std::string& prefix,
        std::string& error)
{
        const auto [elementSize, elementAlignment] = captureValueLayout(elementType, error);
        if (!error.empty()) return false;
        if (elementSize == 0 || elementAlignment == 0)
            return fail(error, "Freeze C-12 array element has no value layout");
        const std::size_t rank = frontend::ProjectTypeConversion::nativeArrayRank(arrayTypeKey);
        const std::uint64_t header = rank > 1 ? 8U * (1U + 2U * rank) : 8U;
        const std::uint64_t dataOffset = (header + elementAlignment - 1U) / elementAlignment * elementAlignment;
        LLVMTypeRef i64 = LLVMInt64TypeInContext(context_);
        LLVMValueRef length = LLVMBuildLoad2(builder_, i64, array, (prefix + ".values.length").c_str());
        const auto dropEntry = valueDropEntries_.find(std::string(elementType));
        const bool guarded = funcletStack_.empty() && dropEntry != valueDropEntries_.end();
        LLVMBasicBlockRef outerUnwind = nullptr;
        LLVMBasicBlockRef exceptionalCleanup = nullptr;
        LLVMValueRef guardedDrop = nullptr;
        if (guarded)
        {
            outerUnwind = buildCurrentUnwindDestination(error);
            if (!error.empty()) return false;
            LLVMSetPersonalityFn(currentFunction_, currentExceptionPersonality());
            exceptionalCleanup = appendBlock(prefix + ".values.exceptional");
            std::size_t nameLength = 0;
            const char* currentName = LLVMGetValueName2(currentFunction_, &nameLength);
            const std::string guardName = std::string(currentName, nameLength) + ".array.guard." +
                std::to_string(blockCounter_++);
            guardedDrop = LLVMAddFunction(module_, guardName.c_str(), dropEntry->second.functionType);
            LLVMSetLinkage(guardedDrop, LLVMInternalLinkage);
            LLVMSetPersonalityFn(guardedDrop, sehPersonalityFunction_);
            LLVMTypeRef ptr = LLVMPointerTypeInContext(context_, 0);
            LLVMValueRef filter = LLVMGetNamedFunction(module_, "__nsc_cleanup_accept_any");
            LLVMBuilderRef helper = LLVMCreateBuilderInContext(context_);
            if (filter == nullptr)
            {
                LLVMTypeRef filterParameters[] = {ptr, ptr};
                LLVMTypeRef filterType = LLVMFunctionType(LLVMInt32TypeInContext(context_), filterParameters, 2, 0);
                filter = LLVMAddFunction(module_, "__nsc_cleanup_accept_any", filterType);
                LLVMSetLinkage(filter, LLVMInternalLinkage);
                LLVMPositionBuilderAtEnd(helper, LLVMAppendBasicBlockInContext(context_, filter, "entry"));
                LLVMBuildRet(helper, LLVMConstInt(LLVMInt32TypeInContext(context_), 1, 0));
            }
            LLVMBasicBlockRef guardEntry = LLVMAppendBasicBlockInContext(context_, guardedDrop, "entry");
            LLVMBasicBlockRef guardDone = LLVMAppendBasicBlockInContext(context_, guardedDrop, "done");
            LLVMBasicBlockRef guardDispatch = LLVMAppendBasicBlockInContext(context_, guardedDrop, "dispatch");
            LLVMBasicBlockRef guardHandler = LLVMAppendBasicBlockInContext(context_, guardedDrop, "handler");
            LLVMPositionBuilderAtEnd(helper, guardEntry);
            LLVMValueRef guardArguments[] = {LLVMGetParam(guardedDrop, 0)};
            LLVMBuildInvoke2(helper, dropEntry->second.functionType, dropEntry->second.function,
                             guardArguments, 1, guardDone, guardDispatch, "");
            LLVMPositionBuilderAtEnd(helper, guardDone);
            LLVMBuildRetVoid(helper);
            LLVMPositionBuilderAtEnd(helper, guardDispatch);
            LLVMValueRef catches = LLVMBuildCatchSwitch(helper, nullptr, nullptr, 1, "array.guard.switch");
            LLVMAddHandler(catches, guardHandler);
            LLVMPositionBuilderAtEnd(helper, guardHandler);
            LLVMValueRef filterArguments[] = {filter};
            LLVMValueRef catchPad = LLVMBuildCatchPad(helper, catches, filterArguments, 1, "array.guard.pad");
            LLVMValueRef reason = LLVMConstInt(LLVMInt32TypeInContext(context_), 20, 0);
            LLVMValueRef trapArguments[] = {reason};
            LLVMValueRef bundleArguments[] = {catchPad};
            LLVMOperandBundleRef bundle = LLVMCreateOperandBundle("funclet", 7, bundleArguments, 1);
            LLVMOperandBundleRef bundles[] = {bundle};
            LLVMBuildCallWithOperandBundles(helper, trapFunctionType_, trapFunction_, trapArguments, 1,
                                            bundles, 1, "");
            LLVMDisposeOperandBundle(bundle);
            LLVMBuildUnreachable(helper);
            LLVMDisposeBuilder(helper);
        }
        LLVMBasicBlockRef entryBlock = LLVMGetInsertBlock(builder_);
        LLVMBasicBlockRef conditionBlock = appendBlock(prefix + ".values.cond");
        LLVMBasicBlockRef bodyBlock = appendBlock(prefix + ".values.body");
        LLVMBasicBlockRef doneBlock = appendBlock(prefix + ".values.done");
        LLVMBuildBr(builder_, conditionBlock);

        enterBlock(conditionBlock);
        LLVMValueRef remaining = LLVMBuildPhi(builder_, i64, (prefix + ".values.remaining").c_str());
        LLVMAddIncoming(remaining, &length, &entryBlock, 1);
        LLVMValueRef more = LLVMBuildICmp(
            builder_, LLVMIntNE, remaining, LLVMConstInt(i64, 0, 0), (prefix + ".values.more").c_str());
        LLVMBuildCondBr(builder_, more, bodyBlock, doneBlock);

        enterBlock(bodyBlock);
        LLVMValueRef index = LLVMBuildSub(
            builder_, remaining, LLVMConstInt(i64, 1, 0), (prefix + ".values.index").c_str());
        LLVMValueRef offset = LLVMBuildAdd(
            builder_,
            LLVMBuildMul(builder_, index, LLVMConstInt(i64, elementSize, 0), (prefix + ".values.scaled").c_str()),
            LLVMConstInt(i64, dataOffset, 0), (prefix + ".values.offset").c_str());
        LLVMValueRef indices[] = {offset};
        LLVMValueRef address = LLVMBuildGEP2(
            builder_, LLVMInt8TypeInContext(context_), array, indices, 1, (prefix + ".values.addr").c_str());
        // EN: Freeze DEC-11: only a live element is dropped; a never-written, moved-out or
        //     deleted one is skipped.
        // ES: Congelamiento DEC-11: solo se destruye un elemento vivo; uno nunca escrito, movido o
        //     borrado se salta.
        const OopLlvmArrayElementLiveness liveness =
            arrayElementLiveness(array, index, dataOffset, elementSize);
        LLVMBasicBlockRef dropBlock = appendBlock(prefix + ".values.drop");
        LLVMBasicBlockRef nextBlock = appendBlock(prefix + ".values.next");
        LLVMBuildCondBr(builder_, arrayElementIsAlive(liveness), dropBlock, nextBlock);
        enterBlock(dropBlock);
        setArrayElementAlive(liveness, false);
        if (guarded)
            exceptionHandlerStack_.push_back(ExceptionHandlerContext{
                0, exceptionalCleanup, activeCleanupRegions_.size(), funcletStack_.size()});
        const bool dropOk = emitValueDropAddress(address, elementType, prefix + ".value", error);
        if (guarded) exceptionHandlerStack_.pop_back();
        if (!dropOk) return false;
        if (!terminated()) LLVMBuildBr(builder_, nextBlock);
        enterBlock(nextBlock);
        LLVMBasicBlockRef latch = LLVMGetInsertBlock(builder_);
        LLVMBuildBr(builder_, conditionBlock);
        LLVMAddIncoming(remaining, &index, &latch, 1);
        if (guarded)
        {
            enterBlock(exceptionalCleanup);
            LLVMValueRef pad = LLVMBuildCleanupPad(builder_, nullptr, nullptr, 0, "array.values.cleanup.pad");
            funcletStack_.push_back(FuncletContext{pad, FuncletKind::Cleanup, 0, nullptr, outerUnwind});
            LLVMBasicBlockRef cleanupEntry = LLVMGetInsertBlock(builder_);
            LLVMBasicBlockRef cleanupCondition = appendBlock(prefix + ".values.cleanup.cond");
            LLVMBasicBlockRef cleanupBody = appendBlock(prefix + ".values.cleanup.body");
            LLVMBasicBlockRef cleanupDrop = appendBlock(prefix + ".values.cleanup.drop");
            LLVMBasicBlockRef cleanupNext = appendBlock(prefix + ".values.cleanup.next");
            LLVMBasicBlockRef cleanupDone = appendBlock(prefix + ".values.cleanup.done");
            LLVMBuildBr(builder_, cleanupCondition);
            enterBlock(cleanupCondition);
            LLVMValueRef cleanupRemaining = LLVMBuildPhi(builder_, i64, "array.values.cleanup.remaining");
            LLVMAddIncoming(cleanupRemaining, &index, &cleanupEntry, 1);
            LLVMValueRef cleanupMore = LLVMBuildICmp(builder_, LLVMIntNE, cleanupRemaining,
                LLVMConstInt(i64, 0, 0), "array.values.cleanup.more");
            LLVMBuildCondBr(builder_, cleanupMore, cleanupBody, cleanupDone);
            enterBlock(cleanupBody);
            LLVMValueRef cleanupIndex = LLVMBuildSub(builder_, cleanupRemaining,
                LLVMConstInt(i64, 1, 0), "array.values.cleanup.index");
            LLVMValueRef cleanupOffset = LLVMBuildAdd(builder_, LLVMBuildMul(builder_, cleanupIndex,
                LLVMConstInt(i64, elementSize, 0), "array.values.cleanup.scaled"),
                LLVMConstInt(i64, dataOffset, 0), "array.values.cleanup.offset");
            LLVMValueRef cleanupIndices[] = {cleanupOffset};
            LLVMValueRef cleanupAddress = LLVMBuildGEP2(builder_, LLVMInt8TypeInContext(context_),
                array, cleanupIndices, 1, "array.values.cleanup.address");
            const OopLlvmArrayElementLiveness cleanupLiveness =
                arrayElementLiveness(array, cleanupIndex, dataOffset, elementSize);
            LLVMBuildCondBr(builder_, arrayElementIsAlive(cleanupLiveness), cleanupDrop, cleanupNext);
            enterBlock(cleanupDrop);
            setArrayElementAlive(cleanupLiveness, false);
            LLVMValueRef arguments[] = {cleanupAddress};
            buildNoUnwindCall(dropEntry->second.functionType, guardedDrop, arguments, 1, "");
            LLVMBuildBr(builder_, cleanupNext);
            enterBlock(cleanupNext);
            LLVMBasicBlockRef cleanupLatch = LLVMGetInsertBlock(builder_);
            LLVMBuildBr(builder_, cleanupCondition);
            LLVMAddIncoming(cleanupRemaining, &cleanupIndex, &cleanupLatch, 1);
            enterBlock(cleanupDone);
            LLVMValueRef releaseArguments[] = {array};
            buildNoUnwindCall(deallocationFunctionType_, deallocationFunction_, releaseArguments, 1, "");
            funcletStack_.pop_back();
            LLVMBuildCleanupRet(builder_, pad, outerUnwind);
        }
        enterBlock(doneBlock);
        return true;
    }

// EN: Freeze C-12: `delete items[i]` of a struct element that needs a drop destroys the element
//     in place and zeroes its slot, so the slot holds the default value afterwards.
// ES: Congelamiento C-12: `delete items[i]` de un elemento struct que requiere drop destruye el
//     elemento en su lugar y pone su slot en cero, asi el slot queda con el valor por defecto.
// EN: Freeze DEC-11: with `liveness`, only a live element is dropped, zeroed and marked dead;
//     deleting a dead one does nothing.
// ES: Congelamiento DEC-11: con `liveness`, solo un elemento vivo se destruye, se pone en cero
//     y queda muerto; borrar uno muerto no hace nada.
bool OopLlvmImplementation::emitValueElementDelete(
        LLVMValueRef address,
        std::string_view elementType,
        const std::optional<OopLlvmArrayElementLiveness>& liveness,
        std::string& error)
{
        const auto [elementSize, elementAlignment] = captureValueLayout(elementType, error);
        if (!error.empty()) return false;
        if (elementSize == 0 || elementAlignment == 0 || memsetFunction_ == nullptr)
            return fail(error, "Freeze C-12 deleted element has no value layout");
        LLVMBasicBlockRef doneBlock = nullptr;
        if (liveness.has_value())
        {
            LLVMBasicBlockRef deleteBlock = appendBlock("delete.value.alive");
            doneBlock = appendBlock("delete.value.done");
            LLVMBuildCondBr(builder_, arrayElementIsAlive(*liveness), deleteBlock, doneBlock);
            enterBlock(deleteBlock);
        }
        if (!emitValueDropAddress(address, elementType, "delete.value", error)) return false;
        if (!terminated())
        {
            LLVMValueRef arguments[] = {
                address,
                LLVMConstInt(LLVMInt8TypeInContext(context_), 0, 0),
                LLVMConstInt(LLVMInt64TypeInContext(context_), elementSize, 0),
                LLVMConstInt(LLVMInt1TypeInContext(context_), 0, 0)};
            buildNoUnwindCall(memsetFunctionType_, memsetFunction_, arguments, 4, "");
            if (liveness.has_value()) setArrayElementAlive(*liveness, false);
        }
        if (doneBlock == nullptr) return true;
        if (!terminated()) LLVMBuildBr(builder_, doneBlock);
        enterBlock(doneBlock);
        return true;
    }

bool OopLlvmImplementation::emitNativeArrayElementDestruction(
        LLVMValueRef array,
        std::string_view arrayTypeKey,
        std::string_view elementType,
        const std::string& prefix,
        LLVMBasicBlockRef destroyBlock,
        std::string& error)
{
        LLVMTypeRef ptr = LLVMPointerTypeInContext(context_, 0);
        LLVMTypeRef i64 = LLVMInt64TypeInContext(context_);
        LLVMValueRef length = LLVMBuildLoad2(builder_, i64, array, (prefix + ".length").c_str());
        const bool guarded = funcletStack_.empty() && isClassReferenceType(nameLookup_, elementType);
        LLVMBasicBlockRef outerUnwind = nullptr;
        LLVMBasicBlockRef exceptionalCleanup = nullptr;
        LLVMValueRef guardedDrop = nullptr;
        LLVMTypeRef guardParameters[] = {ptr};
        LLVMTypeRef guardType = LLVMFunctionType(LLVMVoidTypeInContext(context_), guardParameters, 1, 0);
        if (guarded)
        {
            outerUnwind = buildCurrentUnwindDestination(error);
            if (!error.empty()) return false;
            LLVMSetPersonalityFn(currentFunction_, currentExceptionPersonality());
            exceptionalCleanup = appendBlock(prefix + ".elements.exceptional");
            LLVMValueRef outerFunction = currentFunction_;
            LLVMBasicBlockRef outerBlock = LLVMGetInsertBlock(builder_);
            const std::size_t outerCounter = blockCounter_;
            const auto outerFunclets = funcletStack_;
            const auto outerHandlers = exceptionHandlerStack_;
            const auto outerCleanups = activeCleanupRegions_;
            std::size_t nameLength = 0;
            const char* name = LLVMGetValueName2(outerFunction, &nameLength);
            const std::string guardName = std::string(name, nameLength) + ".array.ref.guard." +
                std::to_string(blockCounter_++);
            guardedDrop = LLVMAddFunction(module_, guardName.c_str(), guardType);
            LLVMSetLinkage(guardedDrop, LLVMInternalLinkage);
            LLVMSetPersonalityFn(guardedDrop, sehPersonalityFunction_);
            LLVMValueRef filter = LLVMGetNamedFunction(module_, "__nsc_cleanup_accept_any");
            if (filter == nullptr)
            {
                LLVMTypeRef filterParameters[] = {ptr, ptr};
                LLVMTypeRef filterType = LLVMFunctionType(LLVMInt32TypeInContext(context_), filterParameters, 2, 0);
                filter = LLVMAddFunction(module_, "__nsc_cleanup_accept_any", filterType);
                LLVMSetLinkage(filter, LLVMInternalLinkage);
                LLVMBuilderRef filterBuilder = LLVMCreateBuilderInContext(context_);
                LLVMPositionBuilderAtEnd(filterBuilder, LLVMAppendBasicBlockInContext(context_, filter, "entry"));
                LLVMBuildRet(filterBuilder, LLVMConstInt(LLVMInt32TypeInContext(context_), 1, 0));
                LLVMDisposeBuilder(filterBuilder);
            }
            currentFunction_ = guardedDrop;
            blockCounter_ = 0;
            funcletStack_.clear();
            exceptionHandlerStack_.clear();
            activeCleanupRegions_.clear();
            LLVMBasicBlockRef guardEntry = appendBlock("array.ref.guard.entry");
            LLVMBasicBlockRef guardDispatch = appendBlock("array.ref.guard.dispatch");
            enterBlock(guardEntry);
            exceptionHandlerStack_.push_back(ExceptionHandlerContext{0, guardDispatch, 0, 0});
            const bool guardOk = emitOwnedPointerDestroy(LLVMGetParam(guardedDrop, 0), elementType,
                                                         "array.ref.guard", error);
            exceptionHandlerStack_.pop_back();
            if (guardOk && !terminated()) LLVMBuildRetVoid(builder_);
            enterBlock(guardDispatch);
            LLVMValueRef catches = LLVMBuildCatchSwitch(builder_, nullptr, nullptr, 1, "array.ref.guard.switch");
            LLVMBasicBlockRef guardHandler = appendBlock("array.ref.guard.handler");
            LLVMAddHandler(catches, guardHandler);
            enterBlock(guardHandler);
            LLVMValueRef filterArguments[] = {filter};
            LLVMValueRef catchPad = LLVMBuildCatchPad(builder_, catches, filterArguments, 1, "array.ref.guard.pad");
            funcletStack_.push_back(FuncletContext{catchPad, FuncletKind::Catch, 0, nullptr, nullptr});
            LLVMValueRef reason = LLVMConstInt(LLVMInt32TypeInContext(context_), 20, 0);
            LLVMValueRef trapArguments[] = {reason};
            buildNoUnwindCall(trapFunctionType_, trapFunction_, trapArguments, 1, "");
            funcletStack_.pop_back();
            LLVMBuildUnreachable(builder_);
            currentFunction_ = outerFunction;
            blockCounter_ = outerCounter;
            funcletStack_ = outerFunclets;
            exceptionHandlerStack_ = outerHandlers;
            activeCleanupRegions_ = outerCleanups;
            enterBlock(outerBlock);
            if (!guardOk) return false;
        }
        LLVMBasicBlockRef conditionBlock = appendBlock(prefix + ".elements.cond");
        LLVMBasicBlockRef bodyBlock = appendBlock(prefix + ".elements.body");
        LLVMBasicBlockRef releaseBlock = appendBlock(prefix + ".release");
        LLVMBuildBr(builder_, conditionBlock);

        enterBlock(conditionBlock);
        LLVMValueRef index = LLVMBuildPhi(builder_, i64, (prefix + ".index").c_str());
        LLVMValueRef zero = LLVMConstInt(i64, 0, 0);
        LLVMAddIncoming(index, &zero, &destroyBlock, 1);
        LLVMValueRef inRange = LLVMBuildICmp(
            builder_, LLVMIntULT, index, length, (prefix + ".inrange").c_str());
        LLVMBuildCondBr(builder_, inRange, bodyBlock, releaseBlock);

        enterBlock(bodyBlock);
        LLVMValueRef scaled = LLVMBuildMul(
            builder_, index, LLVMConstInt(i64, 8, 0), (prefix + ".scaled").c_str());
        const std::size_t rank = frontend::ProjectTypeConversion::nativeArrayRank(arrayTypeKey);
        const std::uint64_t elementDataOffset = rank > 1 ? 8U * (1U + 2U * rank) : 8U;
        LLVMValueRef offset = LLVMBuildAdd(
            builder_, scaled, LLVMConstInt(i64, elementDataOffset, 0),
            (prefix + ".offset").c_str());
        LLVMValueRef indices[] = {offset};
        LLVMValueRef slot = LLVMBuildGEP2(
            builder_, LLVMInt8TypeInContext(context_), array, indices, 1,
            (prefix + ".slot").c_str());
        LLVMValueRef child = LLVMBuildLoad2(
            builder_, ptr, slot, (prefix + ".element").c_str());
        // Clear before any user destructor can transfer control through EH.
        LLVMBuildStore(builder_, LLVMConstNull(ptr), slot);
        if (guarded)
            exceptionHandlerStack_.push_back(ExceptionHandlerContext{
                0, exceptionalCleanup, activeCleanupRegions_.size(), funcletStack_.size()});
        const bool dropOk = emitOwnedPointerDestroy(child, elementType, prefix + ".element.destroy", error);
        if (guarded) exceptionHandlerStack_.pop_back();
        if (!dropOk) return false;
        LLVMBasicBlockRef incrementBlock = LLVMGetInsertBlock(builder_);
        if (!terminated())
        {
            LLVMValueRef next = LLVMBuildAdd(
                builder_, index, LLVMConstInt(i64, 1, 0), (prefix + ".next").c_str());
            LLVMBuildBr(builder_, conditionBlock);
            LLVMAddIncoming(index, &next, &incrementBlock, 1);
        }

        if (guarded)
        {
            enterBlock(exceptionalCleanup);
            LLVMValueRef pad = LLVMBuildCleanupPad(builder_, nullptr, nullptr, 0, "array.refs.cleanup.pad");
            funcletStack_.push_back(FuncletContext{pad, FuncletKind::Cleanup, 0, nullptr, outerUnwind});
            LLVMValueRef first = LLVMBuildAdd(builder_, index, LLVMConstInt(i64, 1, 0), "array.refs.cleanup.first");
            LLVMBasicBlockRef cleanupEntry = LLVMGetInsertBlock(builder_);
            LLVMBasicBlockRef cleanupCondition = appendBlock(prefix + ".refs.cleanup.cond");
            LLVMBasicBlockRef cleanupBody = appendBlock(prefix + ".refs.cleanup.body");
            LLVMBasicBlockRef cleanupDone = appendBlock(prefix + ".refs.cleanup.done");
            LLVMBuildBr(builder_, cleanupCondition);
            enterBlock(cleanupCondition);
            LLVMValueRef cleanupIndex = LLVMBuildPhi(builder_, i64, "array.refs.cleanup.index");
            LLVMAddIncoming(cleanupIndex, &first, &cleanupEntry, 1);
            LLVMValueRef more = LLVMBuildICmp(builder_, LLVMIntULT, cleanupIndex, length, "array.refs.cleanup.more");
            LLVMBuildCondBr(builder_, more, cleanupBody, cleanupDone);
            enterBlock(cleanupBody);
            LLVMValueRef cleanupOffset = LLVMBuildAdd(builder_, LLVMBuildMul(builder_, cleanupIndex,
                LLVMConstInt(i64, 8, 0), "array.refs.cleanup.scaled"),
                LLVMConstInt(i64, elementDataOffset, 0), "array.refs.cleanup.offset");
            LLVMValueRef cleanupIndices[] = {cleanupOffset};
            LLVMValueRef cleanupSlot = LLVMBuildGEP2(builder_, LLVMInt8TypeInContext(context_), array,
                cleanupIndices, 1, "array.refs.cleanup.slot");
            LLVMValueRef cleanupValue = LLVMBuildLoad2(builder_, ptr, cleanupSlot, "array.refs.cleanup.value");
            LLVMBuildStore(builder_, LLVMConstNull(ptr), cleanupSlot);
            LLVMValueRef arguments[] = {cleanupValue};
            buildNoUnwindCall(guardType, guardedDrop, arguments, 1, "");
            LLVMValueRef next = LLVMBuildAdd(builder_, cleanupIndex, LLVMConstInt(i64, 1, 0), "array.refs.cleanup.next");
            LLVMBasicBlockRef cleanupLatch = LLVMGetInsertBlock(builder_);
            LLVMBuildBr(builder_, cleanupCondition);
            LLVMAddIncoming(cleanupIndex, &next, &cleanupLatch, 1);
            enterBlock(cleanupDone);
            LLVMValueRef releaseArguments[] = {array};
            buildNoUnwindCall(deallocationFunctionType_, deallocationFunction_, releaseArguments, 1, "");
            funcletStack_.pop_back();
            LLVMBuildCleanupRet(builder_, pad, outerUnwind);
        }
        enterBlock(releaseBlock);
        return true;
    }

bool OopLlvmImplementation::emitOwnedPointerDestroy(
        LLVMValueRef value,
        std::string_view typeKey,
        std::string_view stem,
        std::string& error)
{
        if (frontend::ProjectTypeConversion::isNativeArray(typeKey))
            return emitNativeArrayDestroy(value, typeKey, stem, true, error);

        LLVMTypeRef ptr = LLVMPointerTypeInContext(context_, 0);
        const std::string prefix(stem);
        LLVMValueRef isNull = LLVMBuildICmp(
            builder_, LLVMIntEQ, value, LLVMConstNull(ptr), (prefix + ".isnull").c_str());
        LLVMBasicBlockRef destroyBlock = appendBlock(prefix + ".destroy");
        LLVMBasicBlockRef doneBlock = appendBlock(prefix + ".done");
        LLVMBuildCondBr(builder_, isNull, doneBlock, destroyBlock);
        enterBlock(destroyBlock);

        if (isDelegateReferenceType(nameLookup_, typeKey))
        {
            if (!emitDelegateDestroy(value, prefix + ".delegate", error)) return false;
        }
        else if (typeKey == "builtin:string")
        {
            LLVMValueRef arguments[] = {value};
            buildNoUnwindCall(deallocationFunctionType_, deallocationFunction_, arguments, 1, "");
        }
        else if (isClassReferenceType(nameLookup_, typeKey))
        {
            if (descriptorType_ == nullptr || destructionEntryFunctionType_ == nullptr)
                return fail(error, "NativeSharp array element cleanup has no class destruction ABI");
            LLVMValueRef descriptor = LLVMBuildLoad2(
                builder_, ptr, value, (prefix + ".descriptor").c_str());
            LLVMValueRef entryAddress = LLVMBuildStructGEP2(
                builder_, descriptorType_, descriptor, 5, (prefix + ".entry.addr").c_str());
            LLVMValueRef destructionEntry = LLVMBuildLoad2(
                builder_, ptr, entryAddress, (prefix + ".entry").c_str());
            LLVMValueRef arguments[] = {value};
            if (buildPotentiallyThrowingCall(
                    destructionEntryFunctionType_, destructionEntry, arguments, 1, "", error) == nullptr &&
                !error.empty())
                return false;
        }
        if (!terminated()) LLVMBuildBr(builder_, doneBlock);
        enterBlock(doneBlock);
        return true;
    }

void OopLlvmImplementation::collectVariantCaseIndices(
        const frontend::ProjectOopMirStructLayout& layout,
        std::unordered_map<std::string, std::uint64_t>& caseIndices) const
{
        constexpr std::string_view factoryPrefix = "variant-case-factory:";
        for (const std::size_t memberOrdinal : memberModel_->membersOfType(layout.typeOrdinal))
        {
            if (memberOrdinal >= memberModel_->members().size()) continue;
            const frontend::ClassMemberSymbol& member = memberModel_->members()[memberOrdinal];
            if (member.syntax == nullptr) continue;
            const std::string_view marker = member.syntax->auxiliaryText();
            if (!marker.starts_with(factoryPrefix)) continue;
            const std::size_t separator = marker.rfind(':');
            if (separator == std::string_view::npos || separator < factoryPrefix.size()) continue;
            std::uint64_t index = 0;
            bool valid = separator + 1U < marker.size();
            for (std::size_t position = separator + 1U; valid && position < marker.size(); ++position)
            {
                const char digit = marker[position];
                valid = digit >= '0' && digit <= '9';
                if (valid) index = index * 10U + static_cast<std::uint64_t>(digit - '0');
            }
            if (valid)
                caseIndices.emplace(
                    std::string(marker.substr(factoryPrefix.size(), separator - factoryPrefix.size())),
                    index);
        }
    }

bool OopLlvmImplementation::collectVariantDropCases(
        const frontend::ProjectOopMirStructLayout& payloadLayout,
        const std::unordered_map<std::string, std::uint64_t>& caseIndices,
        std::vector<DropCase>& dropCases,
        std::string& error) const
{
        constexpr std::string_view payloadPrefix = "variant-case-payload:";
        for (const frontend::ObjectFieldLayout& field : payloadLayout.fields)
        {
            if (field.memberOrdinal >= memberModel_->members().size()) continue;
            const frontend::ClassMemberSymbol& symbol = memberModel_->members()[field.memberOrdinal];
            if (symbol.syntax == nullptr) continue;
            const std::string_view marker = symbol.syntax->auxiliaryText();
            if (!marker.starts_with(payloadPrefix)) continue;
            const auto index = caseIndices.find(std::string(marker.substr(payloadPrefix.size())));
            if (index == caseIndices.end())
                return fail(error, "NativeSharp variant drop cannot map payload to case tag");
            const bool owned = symbol.declaredOwnership == sema::OwnershipKind::Owned &&
                (requiresOwnedDestruction(field.typeKey) ||
                 frontend::ProjectTypeConversion::isNativeArray(field.typeKey));
            if (owned || memberModel_->typeRequiresValueDrop(field.typeKey))
                dropCases.push_back(DropCase{index->second, &field, &symbol});
        }
        return true;
    }

bool OopLlvmImplementation::emitVariantDropCases(
        LLVMValueRef address,
        const frontend::ObjectFieldLayout& payloadField,
        LLVMTypeRef tagType,
        LLVMValueRef tag,
        const std::vector<DropCase>& dropCases,
        std::string_view stem,
        std::string& error)
{
        LLVMBasicBlockRef done = appendBlock(std::string(stem) + ".done");
        LLVMValueRef instruction = LLVMBuildSwitch(
            builder_, tag, done, static_cast<unsigned>(dropCases.size()));
        std::vector<LLVMBasicBlockRef> blocks;
        blocks.reserve(dropCases.size());
        for (const DropCase& item : dropCases)
        {
            LLVMBasicBlockRef block = appendBlock(std::string(stem) + ".case");
            LLVMAddCase(instruction, LLVMConstInt(tagType, item.index, 0), block);
            blocks.push_back(block);
        }
        for (std::size_t ordinal = 0; ordinal < dropCases.size(); ++ordinal)
        {
            const DropCase& item = dropCases[ordinal];
            enterBlock(blocks[ordinal]);
            LLVMValueRef payloadAddress = byteOffset(
                address, payloadField.offset + item.field->offset,
                (std::string(stem) + ".payload.addr").c_str());
            const bool owned = item.symbol->declaredOwnership == sema::OwnershipKind::Owned &&
                (requiresOwnedDestruction(item.field->typeKey) ||
                 frontend::ProjectTypeConversion::isNativeArray(item.field->typeKey));
            if (owned)
            {
                LLVMTypeRef pointer = LLVMPointerTypeInContext(context_, 0);
                LLVMValueRef value = LLVMBuildLoad2(
                    builder_, pointer, payloadAddress,
                    (std::string(stem) + ".payload").c_str());
                LLVMBuildStore(builder_, LLVMConstNull(pointer), payloadAddress);
                if (!emitOwnedPointerDestroy(
                        value, item.field->typeKey,
                        std::string(stem) + ".payload.destroy", error)) return false;
            }
            else if (!emitValueDropAddress(
                         payloadAddress, item.field->typeKey,
                         std::string(stem) + ".payload", error))
                return false;
            if (!terminated()) LLVMBuildBr(builder_, done);
        }
        enterBlock(done);
        return true;
    }

bool OopLlvmImplementation::emitVariantDropAddress(
        LLVMValueRef address,
        const frontend::ProjectOopMirStructLayout& layout,
        std::string_view stem,
        std::string& error)
{
        if (layout.typeOrdinal >= nameLookup_.namedTypes().size() || memberModel_ == nullptr)
            return fail(error, "NativeSharp variant drop has no nominal type model");
        const frontend::ObjectFieldLayout* tagField = nullptr;
        const frontend::ObjectFieldLayout* payloadField = nullptr;
        for (const frontend::ObjectFieldLayout& field : layout.fields)
        {
            if (field.memberOrdinal >= memberModel_->members().size()) continue;
            const frontend::ClassMemberSymbol& symbol = memberModel_->members()[field.memberOrdinal];
            if (symbol.name == "__nsc_variant_tag") tagField = &field;
            else if (symbol.name == "__nsc_variant_payload") payloadField = &field;
        }
        if (tagField == nullptr)
            return fail(error, "NativeSharp variant drop lost its active-case tag");
        if (payloadField == nullptr) return true;
        const frontend::ProjectOopMirStructLayout* payloadLayout =
            findStructLayout(mirModel_, payloadField->typeKey);
        if (payloadLayout == nullptr || !payloadLayout->isUnion)
            return fail(error, "NativeSharp variant drop lost its payload union layout");
        std::unordered_map<std::string, std::uint64_t> caseIndices;
        collectVariantCaseIndices(layout, caseIndices);
        std::vector<DropCase> dropCases;
        if (!collectVariantDropCases(*payloadLayout, caseIndices, dropCases, error)) return false;
        if (dropCases.empty()) return true;
        LLVMTypeRef tagType = llvmType(tagField->typeKey, error);
        if (tagType == nullptr || !error.empty()) return false;
        LLVMValueRef tagAddress = byteOffset(
            address, tagField->offset, (std::string(stem) + ".tag.addr").c_str());
        LLVMValueRef tag = LLVMBuildLoad2(
            builder_, tagType, tagAddress, (std::string(stem) + ".tag").c_str());
        return emitVariantDropCases(
            address, *payloadField, tagType, tag, dropCases, stem, error);
    }

bool OopLlvmImplementation::emitFixedArrayDropAddress(
        LLVMValueRef address,
        std::string_view typeKey,
        std::string_view stem,
        bool& handled,
        std::string& error)
{
        handled = false;
        if (const std::optional<std::string> element =
                frontend::ProjectMemberModel::fixedArrayElementTypeKey(typeKey))
        {
            handled = true;
            const std::optional<std::uint64_t> count =
                frontend::ProjectMemberModel::fixedArrayCount(typeKey);
            if (!count.has_value())
                return fail(error, "NativeSharp value drop lost fixed-array extent");
            const auto [elementSize, ignoredAlignment] = captureValueLayout(*element, error);
            (void)ignoredAlignment;
            if (!error.empty() || elementSize == 0) return false;
            if (funcletStack_.empty() && activeCleanupRegions_.empty())
            {
                frontend::ProjectOopMirDispatchTable plan;
                for (std::uint64_t index = *count; index-- > 0;)
                {
                    frontend::ProjectOopMirDispatchTable::DestructionStep step;
                    step.isValueFieldDrop = true;
                    step.valueFieldTypeKey = *element;
                    step.ownedField.offset = index * elementSize;
                    plan.destructionSteps.push_back(std::move(step));
                }
                return emitObjectDestructionSteps(plan, address, error);
            }
            for (std::uint64_t index = *count; index-- > 0;)
            {
                LLVMValueRef elementAddress = byteOffset(
                    address, index * elementSize,
                    (std::string(stem) + ".element.addr").c_str());
                if (!emitValueDropAddress(
                        elementAddress, *element,
                        std::string(stem) + ".element", error)) return false;
            }
            return true;
        }
        return true;
    }

bool OopLlvmImplementation::emitStructValueDropMembers(
        LLVMValueRef address,
        const frontend::ProjectOopMirStructLayout& layout,
        std::string_view stem,
        std::string& error)
{
        // Standalone value-drop entries can use the same exceptional suffix chain as
        // class destruction. Inline cleanup in an existing funclet keeps its caller's
        // established control flow instead of nesting an SEH cleanup pad.
        if (funcletStack_.empty() && activeCleanupRegions_.empty() && exceptionHandlerStack_.empty())
        {
            frontend::ProjectOopMirDispatchTable plan;
            for (const std::size_t memberOrdinal : memberModel_->membersOfType(layout.typeOrdinal))
            {
                if (memberOrdinal >= memberModel_->members().size() ||
                    memberModel_->members()[memberOrdinal].kind != frontend::ClassMemberKind::Destructor) continue;
                const frontend::ProjectOopMirFunction* destructor = mirModel_.functionForMember(memberOrdinal);
                if (destructor == nullptr)
                    return fail(error, "NativeSharp value destructor has no MIR function");
                frontend::ProjectOopMirDispatchTable::DestructionStep step;
                step.destructorCalleeName = destructor->mangledName;
                plan.destructionSteps.push_back(std::move(step));
                break;
            }
            for (auto iterator = layout.fields.rbegin(); iterator != layout.fields.rend(); ++iterator)
            {
                const frontend::ObjectFieldLayout& field = *iterator;
                if (field.memberOrdinal >= memberModel_->members().size()) continue;
                const frontend::ClassMemberSymbol& symbol = memberModel_->members()[field.memberOrdinal];
                if (symbol.kind != frontend::ClassMemberKind::Field || symbol.isStatic) continue;
                const bool owned = symbol.declaredOwnership == sema::OwnershipKind::Owned &&
                    (requiresOwnedDestruction(field.typeKey) ||
                     frontend::ProjectTypeConversion::isNativeArray(field.typeKey));
                const bool value = !owned && memberModel_->typeRequiresValueDrop(field.typeKey);
                if (!owned && !value) continue;
                frontend::ProjectOopMirDispatchTable::DestructionStep step;
                step.ownedField.memberOrdinal = field.memberOrdinal;
                step.ownedField.offset = field.offset;
                step.isFieldRelease = owned;
                step.isValueFieldDrop = value;
                if (value) step.valueFieldTypeKey = field.typeKey;
                else
                {
                    step.ownedField.isNativeString = field.typeKey == "builtin:string";
                    step.ownedField.isNativeArray = frontend::ProjectTypeConversion::isNativeArray(field.typeKey);
                    step.ownedField.arrayTypeKey = field.typeKey;
                }
                plan.destructionSteps.push_back(std::move(step));
            }
            return emitObjectDestructionSteps(plan, address, error);
        }
        for (const std::size_t memberOrdinal : memberModel_->membersOfType(layout.typeOrdinal))
        {
            if (memberOrdinal >= memberModel_->members().size()) continue;
            const frontend::ClassMemberSymbol& member = memberModel_->members()[memberOrdinal];
            if (member.kind != frontend::ClassMemberKind::Destructor) continue;
            const frontend::ProjectOopMirFunction* destructor = mirModel_.functionForMember(memberOrdinal);
            if (destructor == nullptr)
                return fail(error, "NativeSharp value destructor has no MIR function");
            const auto target = functions_.find(destructor->mangledName);
            if (target == functions_.end())
            {
                const auto mirFunctions = mirModel_.functions();
                const std::size_t destructorOrdinal = static_cast<std::size_t>(destructor - mirFunctions.data());
                if (!destructor->isImportedC && !destructor->isImportedNative &&
                    destructorOrdinal < reachableDefinitions_.size() &&
                    reachableDefinitions_[destructorOrdinal] == 0U)
                    break;
                return fail(error, "NativeSharp value destructor was not declared: " +
                    destructor->mangledName);
            }
            LLVMValueRef arguments[] = {address};
            buildNoUnwindCall(
                target->second.functionType, target->second.function, arguments, 1, "");
            break;
        }

        for (auto iterator = layout.fields.rbegin(); iterator != layout.fields.rend(); ++iterator)
        {
            const frontend::ObjectFieldLayout& field = *iterator;
            if (field.memberOrdinal >= memberModel_->members().size()) continue;
            const frontend::ClassMemberSymbol& symbol = memberModel_->members()[field.memberOrdinal];
            if (symbol.kind != frontend::ClassMemberKind::Field || symbol.isStatic) continue;
            LLVMValueRef fieldAddress = byteOffset(
                address, field.offset, (std::string(stem) + ".field.addr").c_str());
            const bool ownedPointer = symbol.declaredOwnership == sema::OwnershipKind::Owned &&
                (requiresOwnedDestruction(field.typeKey) ||
                 frontend::ProjectTypeConversion::isNativeArray(field.typeKey));
            if (ownedPointer)
            {
                LLVMTypeRef ptr = LLVMPointerTypeInContext(context_, 0);
                LLVMValueRef value = LLVMBuildLoad2(
                    builder_, ptr, fieldAddress,
                    (std::string(stem) + ".field.load").c_str());
                LLVMBuildStore(builder_, LLVMConstNull(ptr), fieldAddress);
                if (!emitOwnedPointerDestroy(
                        value, field.typeKey,
                        std::string(stem) + ".field.destroy", error)) return false;
            }
            else if (memberModel_->typeRequiresValueDrop(field.typeKey))
            {
                if (!emitValueDropAddress(
                        fieldAddress, field.typeKey,
                        std::string(stem) + ".field", error)) return false;
            }
        }
        return true;
    }

LLVMValueRef OopLlvmImplementation::cppUnwindDestructorBoundary(std::string& error)
{
        if (cppUnwindDestructorBoundary_ != nullptr) return cppUnwindDestructorBoundary_;
        LLVMTypeRef ptr = LLVMPointerTypeInContext(context_, 0);
        LLVMTypeRef voidType = LLVMVoidTypeInContext(context_);
        LLVMTypeRef args[] = {ptr, ptr};
        LLVMTypeRef boundaryType = LLVMFunctionType(voidType, args, 2, 0);
        constexpr const char* name = "__nsc_cpp_unwind_destructor_boundary";
        if (LLVMGetNamedFunction(module_, name) != nullptr)
            return failValue(error, "C++ unwind boundary symbol collides with an existing function");
        LLVMTypeRef personalityType = LLVMFunctionType(LLVMInt32TypeInContext(context_), nullptr, 0, 1);
        LLVMValueRef personality = LLVMGetNamedFunction(module_, "__CxxFrameHandler3");
        if (personality == nullptr) personality = LLVMAddFunction(module_, "__CxxFrameHandler3", personalityType);
        LLVMTypeRef terminateType = LLVMFunctionType(voidType, nullptr, 0, 0);
        LLVMValueRef terminate = LLVMGetNamedFunction(module_, "__std_terminate");
        if (terminate == nullptr) terminate = LLVMAddFunction(module_, "__std_terminate", terminateType);
        LLVMValueRef boundary = LLVMAddFunction(module_, name, boundaryType);
        if (personality == nullptr || terminate == nullptr || boundary == nullptr)
            return failValue(error, "C++ unwind boundary declarations are unavailable");
        if (LLVMGlobalGetValueType(personality) != personalityType ||
            LLVMGlobalGetValueType(terminate) != terminateType)
            return failValue(error, "C++ unwind boundary runtime declarations have incompatible types");
        LLVMSetLinkage(boundary, LLVMInternalLinkage);
        LLVMSetPersonalityFn(boundary, personality);
        applyFunctionAttribute(boundary, "nounwind");
        LLVMBuilderRef helper = LLVMCreateBuilderInContext(context_);
        LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context_, boundary, "entry");
        LLVMBasicBlockRef success = LLVMAppendBasicBlockInContext(context_, boundary, "success");
        LLVMBasicBlockRef failure = LLVMAppendBasicBlockInContext(context_, boundary, "failure");
        LLVMPositionBuilderAtEnd(helper, entry);
        LLVMTypeRef destructorType = LLVMFunctionType(voidType, &ptr, 1, 0);
        LLVMValueRef object = LLVMGetParam(boundary, 1);
        LLVMBuildInvoke2(helper, destructorType, LLVMGetParam(boundary, 0), &object, 1, success, failure, "");
        LLVMPositionBuilderAtEnd(helper, success);
        LLVMBuildRetVoid(helper);
        LLVMPositionBuilderAtEnd(helper, failure);
        LLVMValueRef pad = LLVMBuildCleanupPad(helper, nullptr, nullptr, 0, "cpp.terminate.pad");
        LLVMOperandBundleRef bundle = LLVMCreateOperandBundle("funclet", 7, &pad, 1);
        LLVMBuildCallWithOperandBundles(helper, terminateType, terminate, nullptr, 0, &bundle, 1, "");
        LLVMDisposeOperandBundle(bundle);
        LLVMBuildUnreachable(helper);
        LLVMDisposeBuilder(helper);
        cppUnwindDestructorBoundary_ = boundary;
        return boundary;
}

bool OopLlvmImplementation::emitValueDropAddress(
        LLVMValueRef address,
        std::string_view typeKey,
        std::string_view stem,
        std::string& error,
        bool allowNamedThunk )
{
        if (address == nullptr || memberModel_ == nullptr)
            return fail(error, "NativeSharp value drop has no address/member model");
        bool fixedArrayHandled = false;
        if (!emitFixedArrayDropAddress(
                address, typeKey, stem, fixedArrayHandled, error)) return false;
        if (fixedArrayHandled) return true;
        const auto cppOrdinal = typeKey.starts_with("type:")
            ? nameLookup_.typeOrdinalForIdentity(typeKey.substr(5)) : std::nullopt;
        if (cppOrdinal && nameLookup_.cppTrivialValueEligible(*cppOrdinal)) return true;
        if (cppOrdinal && nameLookup_.cppImportedType(*cppOrdinal))
        {
            const frontend::ProjectOopMirFunction* destructor = nullptr;
            for (const auto& function : mirModel_.functions())
            {
                if (!function.isCppExternal || !function.destructor ||
                    function.declaringTypeOrdinal != *cppOrdinal) continue;
                if (destructor != nullptr) return fail(error, "C++ local has ambiguous destructor");
                destructor = &function;
            }
            if (destructor == nullptr) return fail(error, "C++ local has no imported destructor");
            // X2-06: a module partition that only destroys the value (a C++ field of a class) declares the
            //     destructor itself, `void(T*)`. / Una particion que solo destruye el valor declara el destructor.
            const auto target = functions_.find(destructor->mangledName);
            LLVMTypeRef pointerType = LLVMPointerTypeInContext(context_, 0);
            LLVMTypeRef destructorType = LLVMFunctionType(LLVMVoidTypeInContext(context_), &pointerType, 1, 0);
            LLVMValueRef destructorFunction = nullptr;
            if (target != functions_.end())
            {
                destructorType = target->second.functionType;
                destructorFunction = target->second.function;
            }
            else if (!(destructorFunction = LLVMGetNamedFunction(module_, destructor->mangledName.c_str())))
                destructorFunction = LLVMAddFunction(module_, destructor->mangledName.c_str(), destructorType);
            if (destructor->memberOrdinal >= memberModel_->members().size())
                return fail(error, "C++ local destructor metadata is missing");
            // EN: T11-007. A trivial C++ destructor has no effect; Clang does not call it and a library need
            //     not define it (a destructor defaulted in the class).
            // ES: T11-007. Un destructor C++ trivial no tiene efecto; Clang no lo llama y una biblioteca no
            //     tiene por que definirlo (un destructor por defecto en la clase).
            if (memberModel_->members()[destructor->memberOrdinal].cppLifetimeTrivial) return true;
            LLVMValueRef arguments[] = {address};
            if (!funcletStack_.empty() && funcletStack_.back().kind == FuncletKind::Cleanup &&
                !memberModel_->members()[destructor->memberOrdinal].cppLifetimeNonThrowing)
            {
                LLVMValueRef boundary = cppUnwindDestructorBoundary(error);
                if (boundary == nullptr) return false;
                LLVMTypeRef ptr = LLVMPointerTypeInContext(context_, 0);
                LLVMTypeRef parameterTypes[] = {ptr, ptr};
                LLVMTypeRef boundaryType = LLVMFunctionType(LLVMVoidTypeInContext(context_), parameterTypes, 2, 0);
                LLVMValueRef boundaryArgs[] = {destructorFunction, address};
                return buildNoUnwindCall(boundaryType, boundary, boundaryArgs, 2, "") != nullptr;
            }
            return buildPotentiallyThrowingCall(destructorType, destructorFunction,
                arguments, 1, "", error) != nullptr || error.empty();
        }
        const frontend::ProjectOopMirStructLayout* layout = findStructLayout(mirModel_, typeKey);
        if (layout == nullptr) return true;
        if (const auto elements = frontend::ProjectTypeConversion::tupleElementTypeKeys(typeKey))
        {
            if (elements->size() != layout->fields.size())
                return fail(error, "NativeSharp tuple drop has an inconsistent layout");
            for (std::size_t index = elements->size(); index-- > 0;)
            {
                const std::string& elementType = (*elements)[index];
                if (!memberModel_->typeRequiresValueDrop(elementType)) continue;
                LLVMValueRef elementAddress = byteOffset(
                    address, layout->fields[index].offset,
                    (std::string(stem) + ".tuple.element.addr").c_str());
                if (!emitValueDropAddress(
                        elementAddress, elementType,
                        std::string(stem) + ".tuple.element", error)) return false;
            }
            return true;
        }
        if (allowNamedThunk && !layout->dropGlueEntryName.empty())
        {
            const auto entry = valueDropEntries_.find(layout->typeKey);
            if (entry == valueDropEntries_.end())
                return fail(error, "NativeSharp value drop glue was not declared: " +
                    layout->dropGlueEntryName);
            LLVMValueRef arguments[] = {address};
            if (!funcletStack_.empty() && funcletStack_.back().kind == FuncletKind::Cleanup)
            {
                const std::string guardName = layout->dropGlueEntryName + ".unwind.guard";
                LLVMValueRef guard = LLVMGetNamedFunction(module_, guardName.c_str());
                if (guard == nullptr)
                {
                    LLVMTypeRef ptr = LLVMPointerTypeInContext(context_, 0);
                    LLVMValueRef filter = LLVMGetNamedFunction(module_, "__nsc_cleanup_accept_any");
                    LLVMBuilderRef helper = LLVMCreateBuilderInContext(context_);
                    if (filter == nullptr)
                    {
                        LLVMTypeRef filterParameters[] = {ptr, ptr};
                        LLVMTypeRef filterType = LLVMFunctionType(
                            LLVMInt32TypeInContext(context_), filterParameters, 2, 0);
                        filter = LLVMAddFunction(module_, "__nsc_cleanup_accept_any", filterType);
                        LLVMSetLinkage(filter, LLVMInternalLinkage);
                        LLVMPositionBuilderAtEnd(helper,
                            LLVMAppendBasicBlockInContext(context_, filter, "entry"));
                        LLVMBuildRet(helper, LLVMConstInt(LLVMInt32TypeInContext(context_), 1, 0));
                    }
                    guard = LLVMAddFunction(module_, guardName.c_str(), entry->second.functionType);
                    LLVMSetLinkage(guard, LLVMInternalLinkage);
                    LLVMSetPersonalityFn(guard, sehPersonalityFunction_);
                    LLVMBasicBlockRef guardEntry = LLVMAppendBasicBlockInContext(context_, guard, "entry");
                    LLVMBasicBlockRef guardDone = LLVMAppendBasicBlockInContext(context_, guard, "done");
                    LLVMBasicBlockRef guardDispatch = LLVMAppendBasicBlockInContext(context_, guard, "dispatch");
                    LLVMBasicBlockRef guardHandler = LLVMAppendBasicBlockInContext(context_, guard, "handler");
                    LLVMPositionBuilderAtEnd(helper, guardEntry);
                    LLVMValueRef guardArguments[] = {LLVMGetParam(guard, 0)};
                    LLVMBuildInvoke2(helper, entry->second.functionType, entry->second.function,
                        guardArguments, 1, guardDone, guardDispatch, "");
                    LLVMPositionBuilderAtEnd(helper, guardDone);
                    LLVMBuildRetVoid(helper);
                    LLVMPositionBuilderAtEnd(helper, guardDispatch);
                    LLVMValueRef catches = LLVMBuildCatchSwitch(helper, nullptr, nullptr, 1, "drop.guard.switch");
                    LLVMAddHandler(catches, guardHandler);
                    LLVMPositionBuilderAtEnd(helper, guardHandler);
                    LLVMValueRef filterArguments[] = {filter};
                    LLVMValueRef pad = LLVMBuildCatchPad(helper, catches, filterArguments, 1, "drop.guard.pad");
                    LLVMValueRef reason = LLVMConstInt(LLVMInt32TypeInContext(context_), 20, 0);
                    LLVMValueRef trapArguments[] = {reason};
                    LLVMValueRef bundleArguments[] = {pad};
                    LLVMOperandBundleRef bundle = LLVMCreateOperandBundle("funclet", 7, bundleArguments, 1);
                    LLVMOperandBundleRef bundles[] = {bundle};
                    LLVMBuildCallWithOperandBundles(helper, trapFunctionType_, trapFunction_,
                        trapArguments, 1, bundles, 1, "");
                    LLVMDisposeOperandBundle(bundle);
                    LLVMBuildUnreachable(helper);
                    LLVMDisposeBuilder(helper);
                }
                buildNoUnwindCall(entry->second.functionType, guard, arguments, 1, "");
                return true;
            }
            if (buildPotentiallyThrowingCall(
                    entry->second.functionType, entry->second.function, arguments, 1, "", error) == nullptr &&
                !error.empty()) return false;
            return true;
        }
        if (!layout->isUnion)
        {
            bool variant = false;
            for (const frontend::ObjectFieldLayout& field : layout->fields)
            {
                if (field.memberOrdinal < memberModel_->members().size() &&
                    memberModel_->members()[field.memberOrdinal].name == "__nsc_variant_tag")
                {
                    variant = true;
                    break;
                }
            }
            if (variant) return emitVariantDropAddress(address, *layout, stem, error);
        }
        if (layout->isUnion)
            return fail(error, "NativeSharp value drop requires an active-member discriminator for union '" +
                std::string(typeKey) + "'");
        return emitStructValueDropMembers(address, *layout, stem, error);
    }

bool OopLlvmImplementation::emitValueDrop(
        const frontend::ProjectOopMirNode* node,
        LLVMValueRef storage,
        LLVMValueRef flag,
        std::string_view stem,
        std::string& error)
{
        if (node == nullptr || storage == nullptr)
            return fail(error, "NativeSharp value cleanup is missing storage");
        if (flag == nullptr)
            return emitValueDropAddress(storage, node->typeKey, stem, error);

        LLVMTypeRef flagType = LLVMInt1TypeInContext(context_);
        LLVMValueRef live = LLVMBuildLoad2(
            builder_, flagType, flag, (std::string(stem) + ".live").c_str());
        LLVMBasicBlockRef destroyBlock = appendBlock(std::string(stem) + ".destroy");
        LLVMBasicBlockRef doneBlock = appendBlock(std::string(stem) + ".done");
        LLVMBuildCondBr(builder_, live, destroyBlock, doneBlock);
        enterBlock(destroyBlock);
        LLVMBuildStore(builder_, LLVMConstInt(flagType, 0, 0), flag);
        if (!emitValueDropAddress(storage, node->typeKey, stem, error)) return false;
        if (!terminated()) LLVMBuildBr(builder_, doneBlock);
        enterBlock(doneBlock);
        return true;
    }

// EN: Freeze (plan item 135). Allocas are not zero-initialized and a branch region stays active after the
//     join, so a full expression whose borrow crosses a `?:` or `??` (booleanValue) clears every pointer owner
//     slot it holds before evaluating anything. emitRaiiDestroy already skips a null owner. A value-drop struct
//     has its own drop flag, and a lambda body belongs to another function, so neither is touched.
// ES: Congelamiento (elemento 135 del plan). Los allocas no se inicializan en cero y una region de rama sigue
//     activa despues de la union, asi que una expresion completa cuyo prestamo cruza un `?:` o `??`
//     (booleanValue) pone en null cada slot de dueno puntero que contiene antes de evaluar nada. emitRaiiDestroy
//     ya omite un dueno null. Un struct con drop tiene su propia bandera, y el cuerpo de una lambda pertenece a
//     otra funcion, asi que ninguno se toca.
void OopLlvmImplementation::clearTemporaryOwnerSlots(const frontend::ProjectOopMirNode& fullExpression)
{
    LLVMTypeRef ptr = LLVMPointerTypeInContext(context_, 0);
    std::vector<const frontend::ProjectOopMirNode*> pending{&fullExpression};
    while (!pending.empty())
    {
        const frontend::ProjectOopMirNode* node = pending.back();
        pending.pop_back();
        if (node == nullptr || node->kind == frontend::ProjectOopMirNodeKind::LambdaCreate) continue;
        for (const auto& child : node->children) pending.push_back(child.get());
        if (node->kind != frontend::ProjectOopMirNodeKind::OwnedTemporaryBorrow || !node->localOrdinal.has_value())
            continue;
        if (!requiresOwnedDestruction(node->typeKey)) continue;
        if (memberModel_ != nullptr && memberModel_->typeRequiresValueDrop(node->typeKey)) continue;
        const auto storage = localStorage_.find(*node->localOrdinal);
        if (storage == localStorage_.end() || storage->second == nullptr) continue;
        LLVMBuildStore(builder_, LLVMConstNull(ptr), storage->second);
    }
}

bool OopLlvmImplementation::emitRaiiDestroy(const frontend::ProjectOopMirNode* node, std::string& error)
{
        if (node == nullptr ||
            (node->kind != frontend::ProjectOopMirNodeKind::LocalDeclaration &&
             node->kind != frontend::ProjectOopMirNodeKind::OwnedTemporaryBorrow) ||
            !node->localOrdinal.has_value() || !node->cleanupRegionOrdinal.has_value())
        {
            return fail(error, "Stage 49 RAII cleanup is missing local/region identity");
        }
        const auto found = localStorage_.find(*node->localOrdinal);
        if (found == localStorage_.end() || found->second == nullptr)
        {
            return fail(error, "Stage 49 RAII cleanup cannot find owner local storage");
        }
        if (memberModel_ != nullptr && memberModel_->typeRequiresValueDrop(node->typeKey))
        {
            const auto flag = localValueDropFlags_.find(*node->localOrdinal);
            return emitValueDrop(
                node, found->second,
                flag != localValueDropFlags_.end() ? flag->second : nullptr,
                "value.local", error);
        }
        // Defense in depth (closure checklist P1 item 5/6): semantic analysis already restricts a
        // `raii` local to a class/interface reference or `builtin:string` (see
        // ProjectMethodBodyModel.cpp's "raii local requires a NativeSharp class/interface
        // reference type or native string" diagnostic), so `node->typeKey` reaching here as a
        // value type should never actually happen. But Bug A's own lesson was precisely that an
        // upstream invariant everyone was confident held ("owned parameters storage is always a
        // pointer") turned out not to, so this LLVM layer no longer assumes it silently here
        // either -- if a future MIR change ever let a value-typed cleanup node through, this
        // still degrades to a safe no-op instead of loading/storing an alloca as a pointer.
        if (!requiresOwnedDestruction(node->typeKey) && !node->typeKey.ends_with("[]"))
        {
            return true;
        }
        LLVMTypeRef ptr = LLVMPointerTypeInContext(context_, 0);
        LLVMValueRef value = LLVMBuildLoad2(builder_, ptr, found->second, "raii.owner.cleanup");
        LLVMBasicBlockRef destroyBlock = appendBlock("raii.destroy");
        LLVMBasicBlockRef doneBlock = appendBlock("raii.destroy.done");
        // Bug B-006 fix -- see emitCleanupGuardBranch()'s comment. `__C_specific_handler` really does
        // run an enclosing cleanup while unwinding to a catch in the same frame (verified against a
        // clang-built C SEH reference program under the same Wine, which double-runs the analogous
        // __finally identically -- this is the personality's documented behaviour, not a defect
        // unique to this compiler), so a raii object whose scope encloses a try that catches gets
        // its cleanup entered twice: once from the funclet during that unwind, once from the normal
        // scope exit. The volatile flag below is what turns "the cleanup may be entered twice" into
        // "the destructor runs exactly once".
        emitCleanupGuardBranch(found->second, value, destroyBlock, doneBlock, "raii.owner");
        bool handled = false;
        if (!emitRaiiSpecialDestroy(node, value, doneBlock, handled, error)) return false;
        if (handled) return true;
        if (descriptorType_ == nullptr || destructionEntryFunctionType_ == nullptr)
        {
            return fail(error, "Stage 49 RAII cleanup has no class-descriptor destruction ABI");
        }
        LLVMValueRef descriptor = LLVMBuildLoad2(builder_, ptr, value, "raii.descriptor");
        // Owned storage dispatches through field 5. For an ordinary heap object that is the
        // descriptor's normal destroy-and-free entry; for a custom allocator object its sidecar
        // replaces field 5 with the context-aware release wrapper. Borrowed raw placement and
        // stack-promoted storage dispatch through field 7 and therefore destroy in place only.
        const bool releasesStorage =
            node->kind == frontend::ProjectOopMirNodeKind::OwnedTemporaryBorrow ||
            node->storageOwnership == sema::OwnershipKind::Owned;
        LLVMValueRef entryAddress = LLVMBuildStructGEP2(
            builder_, descriptorType_, descriptor, releasesStorage ? 5U : 7U,
            releasesStorage ? "raii.release.entry.addr" : "raii.object.entry.addr");
        LLVMValueRef destructionEntry = LLVMBuildLoad2(
            builder_, ptr, entryAddress,
            releasesStorage ? "raii.release.entry" : "raii.object.entry");
        LLVMValueRef arguments[] = {value};
        if (buildPotentiallyThrowingCall(
                destructionEntryFunctionType_, destructionEntry, arguments, 1, "", error) == nullptr &&
            !error.empty())
        {
            return false;
        }
        if (terminated())
        {
            return true;
        }
        LLVMBuildBr(builder_, doneBlock);
        enterBlock(doneBlock);
        return true;
    }

bool OopLlvmImplementation::emitRaiiSpecialDestroy(
        const frontend::ProjectOopMirNode* node,
        LLVMValueRef value,
        LLVMBasicBlockRef doneBlock,
        bool& handled,
        std::string& error)
{
        handled = true;
        if (isDelegateReferenceType(nameLookup_, node->typeKey))
        {
            if (!emitDelegateDestroy(value, "raii.delegate", error)) return false;
        }
        else if (frontend::ProjectTypeConversion::isNativeArray(node->typeKey))
        {
            if (!emitNativeArrayDestroy(
                    value,
                    node->typeKey,
                    "raii.array",
                    node->ownership != sema::OwnershipKind::Borrowed,
                    error)) return false;
        }
        else if (node->typeKey == "builtin:string")
        {
            LLVMValueRef arguments[] = {value};
            buildNoUnwindCall(deallocationFunctionType_, deallocationFunction_, arguments, 1, "");
            LLVMBuildBr(builder_, doneBlock);
            enterBlock(doneBlock);
            return true;
        }
        else
        {
            handled = false;
            return true;
        }
        if (!terminated()) LLVMBuildBr(builder_, doneBlock);
        enterBlock(doneBlock);
        return true;
    }

// EN: Freeze C-14: the frame slot of a parameter a $poll/$moveNext captured, or null. The poll's
//     own parameter 0 is `self`; the original parameters live in the frame the constructor filled.
// ES: Congelamiento C-14: el slot del frame de un parametro capturado por un $poll/$moveNext, o
//     null. El parametro 0 del poll es `self`; los parametros originales viven en el frame que llenó
//     el constructor.
LLVMValueRef OopLlvmImplementation::capturedParameterSlot(
        std::size_t parameterOrdinal, std::string_view typeKey)
{
        if (currentMirFunction_ == nullptr || currentMirFunction_->asyncFrameParameters.empty() ||
            parameterStorage_.empty()) return nullptr;
        const auto* captured = mirModel_.asyncFrameParameter(
            *currentMirFunction_, parameterOrdinal, std::string(typeKey));
        if (captured == nullptr) return nullptr;
        const auto& [ordinal, offset, capturedType] = *captured;
        if (ordinal != parameterOrdinal || capturedType != typeKey) return nullptr;
        LLVMTypeRef ptr = LLVMPointerTypeInContext(context_, 0);
        LLVMValueRef self = LLVMBuildLoad2(builder_, ptr, parameterStorage_[0], "captured.self");
        if (currentMirFunction_->mangledName.ends_with("$moveNext$poll"))
            self = LLVMBuildLoad2(builder_, ptr, byteOffset(self, 8, "captured.iter.addr"), "captured.iter");
        LLVMValueRef frame = LLVMBuildLoad2(
            builder_, ptr, byteOffset(self, 8, "captured.frame.addr"), "captured.frame");
        return byteOffset(frame, offset, "captured.slot");
}

bool OopLlvmImplementation::destroyCapturedOwnedParameter(
        LLVMValueRef slot, std::string_view typeKey, std::string& error)
{
        if (memberModel_ != nullptr && memberModel_->typeRequiresValueDrop(typeKey))
            return emitValueDropAddress(slot, typeKey, "captured.value", error);
        if (!requiresOwnedDestruction(typeKey)) return true;
        LLVMTypeRef ptr = LLVMPointerTypeInContext(context_, 0);
        LLVMValueRef value = LLVMBuildLoad2(builder_, ptr, slot, "captured.owned");
        // Clear first: the slot never reaches a second destruction.
        LLVMBuildStore(builder_, LLVMConstNull(ptr), slot);
        return emitOwnedPointerDestroy(value, typeKey, "captured.owned.destroy", error);
}

bool OopLlvmImplementation::emitOwnedParameterDestroy(const frontend::ProjectOopMirNode* node, std::string& error)
{
        if (node == nullptr || node->kind != frontend::ProjectOopMirNodeKind::OwnedParameterCleanup ||
            !node->parameterOrdinal.has_value() || !node->cleanupRegionOrdinal.has_value())
        {
            return fail(error, "Stage 50.8 owned-parameter cleanup is missing parameter/region identity");
        }
        // EN: Freeze C-14: in a poll the owned parameter lives in the frame; reading parameter
        //     0 here destroyed the future itself as if it were the parameter (a crash).
        // ES: Congelamiento C-14: en un poll el parametro owned vive en el frame; leer el
        //     parametro 0 aqui destruia el future mismo como si fuera el parametro (un crash).
        if (LLVMValueRef captured = capturedParameterSlot(*node->parameterOrdinal, node->typeKey))
            return destroyCapturedOwnedParameter(captured, node->typeKey, error);
        const auto found = parameterStorage_.find(*node->parameterOrdinal);
        if (found == parameterStorage_.end() || found->second == nullptr)
        {
            return fail(error, "Stage 50.8 owned-parameter cleanup cannot find parameter storage");
        }
        if (memberModel_ != nullptr && memberModel_->typeRequiresValueDrop(node->typeKey))
        {
            const auto flag = parameterValueDropFlags_.find(*node->parameterOrdinal);
            return emitValueDrop(
                node, found->second,
                flag != parameterValueDropFlags_.end() ? flag->second : nullptr,
                "value.param", error);
        }
        // Foreach-driven regression find (52_x_nativesharp_foreach.md): an `owned` PARAMETER,
        // unlike a `raii` LOCAL, is legitimately allowed to be a value type (int, bool, a plain
        // struct, ...) -- "owned" is a harmless no-op for those (Stage 52 fix 1/2/3), which is
        // exactly what lets e.g. `List<T>.Add(owned T value)` compile and run for `T = int`. But
        // this function used to load/store through `found->second` UNCONDITIONALLY as an 8-byte
        // pointer, with no check at all -- correct for the reference-typed/string case this was
        // originally written for, but for an `owned int` parameter `found->second` is a 4-byte
        // `alloca i32`: the unconditional 8-byte load/store below read and wrote past the end of
        // that allocation, corrupting whatever stack memory happened to sit next to it (in
        // practice: silently truncating a caller's `count` field to 1 after any `owned`
        // value-type parameter method that also makes a nested call, e.g. exactly
        // `List<T>.Add`'s `EnsureCapacity(count + 1)` -- the bug foreach-over-List<T> testing
        // caught). This was ALSO the exact root cause identified (but, per
        // WORKLOG_CURRENT_STATE_52.md/WINE_EXECUTION_FINDINGS_STAGE52.md, never actually fixed in
        // source) by the Stage 52 closure's Wine execution finding.
        //
        // A value type owns no separate heap allocation for `owned` to release, so the correct
        // fix is not "load fewer bytes" but "there is nothing to destroy here at all": skip the
        // entire null-check/load/store/destructor-call sequence below whenever the parameter's
        // type does not require real destruction. Centralized in requiresOwnedDestruction() (P1
        // item 6 of the closure checklist) so this exact check can no longer silently diverge
        // from emitRaiiDestroy's and lowerDeallocation's own copies of it.
        if (!requiresOwnedDestruction(node->typeKey))
        {
            return true;
        }
        LLVMTypeRef ptr = LLVMPointerTypeInContext(context_, 0);
        LLVMValueRef value = LLVMBuildLoad2(builder_, ptr, found->second, "owned.param.cleanup");
        LLVMBasicBlockRef destroyBlock = appendBlock("owned.param.destroy");
        LLVMBasicBlockRef doneBlock = appendBlock("owned.param.destroy.done");
        // Bug B-006 fix -- identical guard, identical reason as emitRaiiDestroy above (an `owned`
        // parameter's cleanup region is reached from the very same exceptional cleanup chains a
        // `raii` local's is). Fixing only the `raii` side would leave `owned` parameters silently
        // double-destroyed in exactly the same shape.
        emitCleanupGuardBranch(found->second, value, destroyBlock, doneBlock, "owned.param");
        if (isDelegateReferenceType(nameLookup_, node->typeKey))
        {
            if (!emitDelegateDestroy(value, "owned.param.delegate", error)) return false;
            if (!terminated()) LLVMBuildBr(builder_, doneBlock);
            enterBlock(doneBlock);
            return true;
        }
        if (frontend::ProjectTypeConversion::isNativeArray(node->typeKey))
        {
            if (!emitNativeArrayDestroy(
                    value, node->typeKey, "owned.param.array", true, error)) return false;
            if (!terminated()) LLVMBuildBr(builder_, doneBlock);
            enterBlock(doneBlock);
            return true;
        }
        if (node->typeKey == "builtin:string")
        {
            LLVMValueRef arguments[] = {value};
            buildNoUnwindCall(deallocationFunctionType_, deallocationFunction_, arguments, 1, "");
            LLVMBuildBr(builder_, doneBlock);
            enterBlock(doneBlock);
            return true;
        }
        if (descriptorType_ == nullptr || destructionEntryFunctionType_ == nullptr)
        {
            return fail(error, "Stage 50.8 owned-parameter cleanup has no class-descriptor destruction ABI");
        }
        LLVMValueRef descriptor = LLVMBuildLoad2(builder_, ptr, value, "owned.param.descriptor");
        LLVMValueRef entryAddress = LLVMBuildStructGEP2(
            builder_, descriptorType_, descriptor, 5, "owned.param.entry.addr");
        LLVMValueRef destructionEntry = LLVMBuildLoad2(
            builder_, ptr, entryAddress, "owned.param.entry");
        LLVMValueRef arguments[] = {value};
        if (buildPotentiallyThrowingCall(
                destructionEntryFunctionType_, destructionEntry, arguments, 1, "", error) == nullptr &&
            !error.empty())
        {
            return false;
        }
        if (!terminated()) LLVMBuildBr(builder_, doneBlock);
        enterBlock(doneBlock);
        return true;
    }

bool OopLlvmImplementation::emitCleanupAction(std::size_t ordinal, std::string& error)
{
        const auto found = cleanupRegions_.find(ordinal);
        if (found == cleanupRegions_.end() || found->second == nullptr)
        {
            return fail(error, "Stage 45.10 cannot resolve MIR cleanup action");
        }
        const frontend::ProjectOopMirNode* cleanup = found->second;
        // X2-06: a C++ field built by an inline construction that did not complete. / Un campo C++ de una
        //     construccion en linea que no termino.
        // X3-01: the C++ base of a constructor that did not complete. / La base C++ de un constructor que no
        //     termino.
        if (cleanup->stringValue == "constructor.cpp.base.cleanup" ||
            cleanup->stringValue == "construction.cpp.base.cleanup")
        {
            const auto flag = localStorage_.find(ordinal);
            const auto slot = constructionCleanupObjects_.find(ordinal);
            const bool inlineConstruction = cleanup->stringValue == "construction.cpp.base.cleanup";
            if ((inlineConstruction ? slot == constructionCleanupObjects_.end() : thisValue_ == nullptr) ||
                flag == localStorage_.end())
                return fail(error, "constructor C++ base cleanup lost its state");
            LLVMTypeRef flagType = LLVMInt1TypeInContext(context_);
            LLVMValueRef alive = LLVMBuildLoad2(builder_, flagType, flag->second, "constructor.cpp.base.live");
            LLVMBasicBlockRef destroy = appendBlock("constructor.cpp.base.destroy");
            LLVMBasicBlockRef done = appendBlock("constructor.cpp.base.done");
            LLVMBuildCondBr(builder_, alive, destroy, done);
            enterBlock(destroy);
            LLVMBuildStore(builder_, LLVMConstInt(flagType, 0, 0), flag->second);
            LLVMTypeRef pointer = LLVMPointerTypeInContext(context_, 0);
            LLVMTypeRef destroyType = LLVMFunctionType(LLVMVoidTypeInContext(context_), &pointer, 1, 0);
            LLVMValueRef function = LLVMGetNamedFunction(module_, cleanup->calleeName.c_str());
            if (function == nullptr) function = LLVMAddFunction(module_, cleanup->calleeName.c_str(), destroyType);
            LLVMValueRef receiver = inlineConstruction
                ? LLVMBuildLoad2(builder_, pointer, slot->second, "construction.cpp.base.object") : thisValue_;
            LLVMValueRef arguments[] = {receiver};
            buildNoUnwindCall(destroyType, function, arguments, 1, "");
            if (!terminated()) LLVMBuildBr(builder_, done);
            enterBlock(done);
            return true;
        }
        if (cleanup->stringValue == "construction.cpp.field.cleanup")
        {
            const auto flag = localStorage_.find(ordinal);
            const auto object = constructionCleanupObjects_.find(ordinal);
            if (flag == localStorage_.end() || object == constructionCleanupObjects_.end())
                return fail(error, "construction C++ field cleanup lost its state");
            LLVMTypeRef flagType = LLVMInt1TypeInContext(context_);
            LLVMValueRef alive = LLVMBuildLoad2(builder_, flagType, flag->second, "construction.cpp.field.live");
            LLVMBasicBlockRef destroy = appendBlock("construction.cpp.field.destroy");
            LLVMBasicBlockRef done = appendBlock("construction.cpp.field.done");
            LLVMBuildCondBr(builder_, alive, destroy, done);
            enterBlock(destroy);
            LLVMBuildStore(builder_, LLVMConstInt(flagType, 0, 0), flag->second);
            LLVMValueRef base = LLVMBuildLoad2(builder_, LLVMPointerTypeInContext(context_, 0), object->second,
                "construction.cpp.field.object");
            LLVMValueRef address = byteOffset(base, cleanup->immediate, "construction.cpp.field.addr");
            if (!emitValueDropAddress(address, cleanup->typeKey, "construction.cpp.field", error)) return false;
            if (!terminated()) LLVMBuildBr(builder_, done);
            enterBlock(done);
            return true;
        }
        if (cleanup->stringValue == "constructor.owned.field.cleanup" ||
            cleanup->stringValue == "constructor.shared.field.cleanup")
        {
            if (thisValue_ == nullptr) return fail(error, "constructor field cleanup has no receiver");
            const auto flag = localStorage_.find(ordinal);
            if (flag == localStorage_.end()) return fail(error, "constructor field cleanup has no live flag");
            LLVMTypeRef flagType = LLVMInt1TypeInContext(context_);
            LLVMValueRef alive = LLVMBuildLoad2(builder_, flagType, flag->second, "constructor.field.live");
            LLVMBasicBlockRef destroy = appendBlock("constructor.field.destroy");
            LLVMBasicBlockRef done = appendBlock("constructor.field.done");
            LLVMBuildCondBr(builder_, alive, destroy, done);
            enterBlock(destroy);
            LLVMBuildStore(builder_, LLVMConstInt(flagType, 0, 0), flag->second);
            LLVMValueRef address = byteOffset(thisValue_, cleanup->immediate, "constructor.field.cleanup.addr");
            if (memberModel_ != nullptr && memberModel_->typeRequiresValueDrop(cleanup->typeKey))
            {
                if (!emitValueDropAddress(address, cleanup->typeKey, "constructor.field.cleanup", error)) return false;
            }
            else
            {
                LLVMTypeRef ptr = LLVMPointerTypeInContext(context_, 0);
                LLVMValueRef value = LLVMBuildLoad2(builder_, ptr, address, "constructor.field.cleanup.value");
                LLVMBuildStore(builder_, LLVMConstNull(ptr), address);
                if (!emitOwnedPointerDestroy(value, cleanup->typeKey, "constructor.field.cleanup", error)) return false;
            }
            if (!terminated()) LLVMBuildBr(builder_, done);
            enterBlock(done);
            return true;
        }
        if (cleanup->stringValue == "constructor.delegated.base.cleanup")
        {
            if (!cleanup->targetTypeOrdinal.has_value() || thisValue_ == nullptr)
                return fail(error, "delegated constructor base cleanup has no receiver");
            const auto flag = localStorage_.find(ordinal);
            const auto entry = objectDestructionFunctions_.find(*cleanup->targetTypeOrdinal);
            const auto accessor = descriptorAccessorFunctions_.find(*cleanup->targetTypeOrdinal);
            if (flag == localStorage_.end() ||
                (entry == objectDestructionFunctions_.end() &&
                 (accessor == descriptorAccessorFunctions_.end() || descriptorType_ == nullptr ||
                  destructionEntryFunctionType_ == nullptr)))
                return fail(error, "delegated constructor base cleanup is incomplete");
            LLVMTypeRef flagType = LLVMInt1TypeInContext(context_);
            LLVMValueRef alive = LLVMBuildLoad2(builder_, flagType, flag->second, "constructor.base.live");
            LLVMBasicBlockRef destroy = appendBlock("constructor.base.destroy");
            LLVMBasicBlockRef done = appendBlock("constructor.base.done");
            LLVMBuildCondBr(builder_, alive, destroy, done);
            enterBlock(destroy);
            LLVMBuildStore(builder_, LLVMConstInt(flagType, 0, 0), flag->second);
            LLVMValueRef arguments[] = {thisValue_};
            if (entry != objectDestructionFunctions_.end())
                buildNoUnwindCall(entry->second.functionType, entry->second.function, arguments, 1, "");
            else
            {
                LLVMValueRef descriptor = buildNoUnwindCall(
                    accessor->second.functionType, accessor->second.function, nullptr, 0,
                    "constructor.base.descriptor");
                LLVMValueRef address = LLVMBuildStructGEP2(
                    builder_, descriptorType_, descriptor, 7, "constructor.base.object.entry.addr");
                LLVMValueRef objectEntry = LLVMBuildLoad2(
                    builder_, LLVMPointerTypeInContext(context_, 0), address,
                    "constructor.base.object.entry");
                buildNoUnwindCall(destructionEntryFunctionType_, objectEntry, arguments, 1, "");
            }
            if (!terminated()) LLVMBuildBr(builder_, done);
            enterBlock(done);
            return true;
        }
        // X3-01: the completed base of an inline construction that did not complete. / La base completa de una
        //     construccion en linea que no termino.
        if (cleanup->stringValue == "construction.completed.base.cleanup")
        {
            const auto flag = localStorage_.find(ordinal);
            const auto slot = constructionCleanupObjects_.find(ordinal);
            const auto entry = cleanup->targetTypeOrdinal
                ? objectDestructionFunctions_.find(*cleanup->targetTypeOrdinal) : objectDestructionFunctions_.end();
            if (flag == localStorage_.end() || slot == constructionCleanupObjects_.end() ||
                entry == objectDestructionFunctions_.end())
                return fail(error, "construction base cleanup lost its state");
            LLVMTypeRef flagType = LLVMInt1TypeInContext(context_);
            LLVMValueRef alive = LLVMBuildLoad2(builder_, flagType, flag->second, "construction.base.live");
            LLVMBasicBlockRef destroy = appendBlock("construction.base.destroy");
            LLVMBasicBlockRef done = appendBlock("construction.base.done");
            LLVMBuildCondBr(builder_, alive, destroy, done);
            enterBlock(destroy);
            LLVMBuildStore(builder_, LLVMConstInt(flagType, 0, 0), flag->second);
            LLVMValueRef arguments[] = {LLVMBuildLoad2(builder_, LLVMPointerTypeInContext(context_, 0), slot->second,
                "construction.base.object")};
            buildNoUnwindCall(entry->second.functionType, entry->second.function, arguments, 1, "");
            if (!terminated()) LLVMBuildBr(builder_, done);
            enterBlock(done);
            return true;
        }
        if (cleanup->stringValue == "constructor.completed.base.cleanup")
        {
            if (!cleanup->targetTypeOrdinal.has_value() || thisValue_ == nullptr)
                return fail(error, "constructor base cleanup has no completed receiver");
            const auto entry = objectDestructionFunctions_.find(*cleanup->targetTypeOrdinal);
            if (entry == objectDestructionFunctions_.end())
                return fail(error, "constructor base cleanup has no object destruction entry");
            LLVMValueRef arguments[] = {thisValue_};
            buildNoUnwindCall(entry->second.functionType, entry->second.function, arguments, 1, "");
            return true;
        }
        if (cleanup->kind == frontend::ProjectOopMirNodeKind::UsingRegion)
        {
            return emitUsingDispose(cleanup, error);
        }
        if ((cleanup->kind == frontend::ProjectOopMirNodeKind::LocalDeclaration ||
             cleanup->kind == frontend::ProjectOopMirNodeKind::OwnedTemporaryBorrow) &&
            cleanup->cleanupRegionOrdinal.has_value())
        {
            return emitRaiiDestroy(cleanup, error);
        }
        if (cleanup->kind == frontend::ProjectOopMirNodeKind::OwnedParameterCleanup &&
            cleanup->cleanupRegionOrdinal.has_value())
        {
            return emitOwnedParameterDestroy(cleanup, error);
        }
        if (cleanup->kind == frontend::ProjectOopMirNodeKind::FinallyRegion)
        {
            if (cleanup->children.empty() || cleanup->children.front() == nullptr)
            {
                return fail(error, "Stage 45.10 finally cleanup has no body");
            }
            const auto* body = cleanup->children.front().get();
            const auto suspensions = coroutine_.subtreeIds.find(body);
            if (!coroutine_.active || !funcletStack_.empty() || suspensions == coroutine_.subtreeIds.end())
                return lowerStatement(body, error);
            std::unordered_map<std::int64_t, std::int64_t> ids;
            for (const std::int64_t id : suspensions->second)
                ids.emplace(id, coroutine_.nextSuspensionId++);
            coroutine_.cleanupSuspensionIds.push_back(std::move(ids));
            ++coroutine_.finallyDepth;
            const bool result = lowerStatement(body, error);
            --coroutine_.finallyDepth;
            coroutine_.cleanupSuspensionIds.pop_back();
            if (result && !terminated() && coroutine_.asyncGenerator &&
                !coroutine_.emittingCancellationCleanup)
            {
                LLVMTypeRef intType = LLVMInt32TypeInContext(context_);
                LLVMValueRef state = LLVMBuildLoad2(builder_, intType, coroutine_.self, "coro.finally.state");
                LLVMValueRef cancelling = LLVMBuildICmp(builder_, LLVMIntSLT, state,
                    LLVMConstInt(intType, static_cast<unsigned long long>(OopLlvmCoroutineState::kCancelStateBase), 1),
                    "coro.finally.cancelling");
                LLVMBasicBlockRef cancel = appendBlock("coro.finally.cancel");
                LLVMBasicBlockRef normal = appendBlock("coro.finally.normal");
                LLVMBuildCondBr(builder_, cancelling, cancel, normal);
                frontend::ProjectOopMirNode pending;
                pending.cleanupRegionOrdinals = activeCleanupRegions_;
                enterBlock(cancel);
                if (coroutine_.cancellationExceptionOwner != nullptr &&
                    !emitCaughtExceptionRelease(coroutine_.cancellationExceptionOwner, error)) return false;
                if (!emitCoroutineYieldCancel(&pending, LLVMGetInsertBlock(builder_), error)) return false;
                enterBlock(normal);
            }
            return result;
        }
        return fail(error, "Stage 50.8 cleanup ordinal does not refer to using/finally/RAII/owned-parameter MIR");
    }

bool OopLlvmImplementation::emitOneStructuredCleanup(std::size_t ordinal, std::string& error)
{
        const std::optional<std::size_t> index = activeCleanupIndex(
            ordinal, activeCleanupRegions_);
        if (!index.has_value())
        {
            return fail(error, "Stage 45.10 structured exit references an inactive cleanup region");
        }
        activeCleanupRegions_.resize(*index);
        return emitCleanupAction(ordinal, error);
    }

bool OopLlvmImplementation::structuredExitLeavesCatchBody(
        bool isReturn, std::size_t targetLoopIndex) const noexcept
{
        if (activeCatchExceptions_.empty()) return false;
        if (isReturn) return true;
        if (loopStack_.empty()) return false;
        return targetLoopIndex < activeCatchExceptions_.back().loopDepthAtEntry;
    }

bool OopLlvmImplementation::emitCatchBodyExceptionClear(
        bool isReturn, std::size_t targetLoopIndex, std::string& error)
{
        LLVMBasicBlockRef leaveBlock = appendBlock("eh.catch.leave");
        LLVMBuildBr(builder_, leaveBlock);
        enterBlock(leaveBlock);
        buildNoUnwindCall(exceptionClearFunctionType_, exceptionClearFunction_, nullptr, 0, "");
        // EN: Freeze C-01: every catch body this exit leaves releases its exception. The
        //     copy keeps the frames stable while the release calls are lowered.
        // ES: Congelamiento C-01: cada cuerpo de catch que esta salida abandona libera su
        //     excepcion. La copia mantiene estables los marcos mientras se bajan las liberaciones.
        const std::vector<ActiveCatchBody> frames = activeCatchExceptions_;
        for (auto frame = frames.rbegin(); frame != frames.rend(); ++frame)
        {
            if (!isReturn && targetLoopIndex >= frame->loopDepthAtEntry) break;
            if (frame->ownerSlot == nullptr) continue;
            if (!emitCaughtExceptionRelease(frame->ownerSlot, error)) return false;
            if (terminated()) return true;
        }
        return true;
    }

// Emit the ownership handover after a typed replacement has been caught.
// Unwired candidate for a non-suspending cleanup without direct exits.
bool OopLlvmImplementation::emitAsyncCleanupReplacementCandidate(
        std::size_t ordinal, LLVMValueRef ownerSlot, LLVMValueRef matchingFilter,
        LLVMBasicBlockRef outerUnwind, std::string& error)
{
        if (ownerSlot == nullptr || matchingFilter == nullptr || !funcletStack_.empty())
            return fail(error, "async cleanup replacement requires an owner and a typed filter");
        const auto regionIndex = activeCleanupIndex(ordinal, activeCleanupRegions_);
        if (!regionIndex.has_value()) return fail(error, "async cleanup replacement region is inactive");
        const auto savedActive = activeCleanupRegions_;
        activeCleanupRegions_.resize(*regionIndex);
        LLVMBasicBlockRef dispatch = appendBlock("coro.cleanup.replacement.dispatch");
        LLVMBasicBlockRef padBlock = appendBlock("coro.cleanup.replacement.pad");
        LLVMBasicBlockRef replacementBody = appendBlock("coro.cleanup.replacement.body");
        LLVMBasicBlockRef foreign = appendBlock("coro.cleanup.replacement.foreign");
        LLVMBasicBlockRef done = appendBlock("coro.cleanup.replacement.done");
        exceptionHandlerStack_.push_back(ExceptionHandlerContext{
            0, dispatch, activeCleanupRegions_.size(), funcletStack_.size()});
        LLVMValueRef savedCancellationOwner = coroutine_.cancellationExceptionOwner;
        const auto cleanup = cleanupRegions_.find(ordinal);
        if (coroutine_.asyncGenerator && cleanup != cleanupRegions_.end())
        {
            const auto slot = coroutine_.finallyOwnerSlots.find(cleanup->second);
            if (slot != coroutine_.finallyOwnerSlots.end() && slot->second == ownerSlot)
                coroutine_.cancellationExceptionOwner = ownerSlot;
        }
        const bool cleaned = emitCleanupAction(ordinal, error);
        coroutine_.cancellationExceptionOwner = savedCancellationOwner;
        exceptionHandlerStack_.pop_back();
        if (!cleaned) { activeCleanupRegions_ = savedActive; return false; }
        if (!terminated()) LLVMBuildBr(builder_, done);
        enterBlock(dispatch);
        LLVMValueRef catches = LLVMBuildCatchSwitch(builder_, nullptr, foreign, 1,
            "coro.cleanup.replacement.switch");
        LLVMAddHandler(catches, padBlock);
        enterBlock(padBlock);
        LLVMValueRef filters[] = {matchingFilter};
        LLVMValueRef pad = LLVMBuildCatchPad(builder_, catches, filters, 1, "coro.cleanup.replacement.catch");
        LLVMBuildCatchRet(builder_, pad, replacementBody);
        enterBlock(replacementBody);
        LLVMTypeRef ptr = LLVMPointerTypeInContext(context_, 0);
        LLVMValueRef replacement = buildNoUnwindCall(exceptionCurrentFunctionType_, exceptionCurrentFunction_,
            nullptr, 0, "coro.cleanup.replacement.exception");
        LLVMValueRef replacementSlot = entryBlockAlloca(ptr, 8U, "coro.cleanup.replacement.owner");
        LLVMBuildStore(builder_, replacement, replacementSlot);
        buildNoUnwindCall(exceptionClearFunctionType_, exceptionClearFunction_, nullptr, 0, "");
        if (!emitPendingExceptionReplacement(ownerSlot, replacementSlot, outerUnwind, error))
        { activeCleanupRegions_ = savedActive; return false; }
        if (!terminated()) LLVMBuildBr(builder_, done);
        enterBlock(foreign);
        LLVMValueRef foreignPad = LLVMBuildCleanupPad(builder_, nullptr, nullptr, 0,
            "coro.cleanup.replacement.foreign.pad");
        if (foreignPad == nullptr)
        { activeCleanupRegions_ = savedActive; return fail(error, "async cleanup foreign pad is missing"); }
        funcletStack_.push_back(FuncletContext{
            foreignPad, FuncletKind::Cleanup, activeCleanupRegions_.size(), nullptr, outerUnwind});
        buildNoUnwindCall(exceptionClearFunctionType_, exceptionClearFunction_, nullptr, 0, "");
        const bool released = emitCaughtExceptionReleaseDuringForeignUnwind(ownerSlot, error);
        funcletStack_.pop_back();
        if (!released) { activeCleanupRegions_ = savedActive; return false; }
        if (!terminated()) LLVMBuildCleanupRet(builder_, foreignPad, outerUnwind);
        enterBlock(done);
        activeCleanupRegions_ = savedActive;
        return true;
}

// Unwired WIP; caller guarantees disjoint slots and an owned replacement.
// A further exception during old-owner release traps.
bool OopLlvmImplementation::emitPendingExceptionReplacement(
        LLVMValueRef ownerSlot, LLVMValueRef replacementSlot,
        LLVMBasicBlockRef outerUnwind, std::string& error)
{
        if (ownerSlot == nullptr || replacementSlot == nullptr || ownerSlot == replacementSlot ||
            !funcletStack_.empty() || ehFilterFunction_ == nullptr || sehPersonalityFunction_ == nullptr ||
            trapFunction_ == nullptr || trapFunctionType_ == nullptr)
            return fail(error, "async exception replacement has no owner or replacement");
        LLVMSetPersonalityFn(currentFunction_, currentExceptionPersonality());
        LLVMTypeRef ptr = LLVMPointerTypeInContext(context_, 0);
        LLVMValueRef old = LLVMBuildLoad2(builder_, ptr, ownerSlot, "coro.pending.owner");
        LLVMValueRef replacement = LLVMBuildLoad2(builder_, ptr, replacementSlot, "coro.replacement.owner");
        LLVMValueRef same = LLVMBuildICmp(builder_, LLVMIntEQ, old, replacement, "coro.replacement.same");
        (void)outerUnwind;
        LLVMBasicBlockRef handover = appendBlock("coro.replacement.handover");
        LLVMBasicBlockRef release = appendBlock("coro.replacement.release");
        LLVMBasicBlockRef failure = appendBlock("coro.replacement.release.dispatch");
        LLVMBasicBlockRef trap = appendBlock("coro.replacement.release.trap");
        LLVMBuildCondBr(builder_, same, handover, release);
        enterBlock(release);
        exceptionHandlerStack_.push_back(ExceptionHandlerContext{
            0, failure, activeCleanupRegions_.size(), funcletStack_.size()});
        const bool released = emitCaughtExceptionRelease(ownerSlot, error);
        exceptionHandlerStack_.pop_back();
        if (!released) return false;
        if (!terminated()) LLVMBuildBr(builder_, handover);
        LLVMValueRef filter = LLVMGetNamedFunction(module_, "__nsc_cleanup_accept_any");
        if (filter == nullptr)
        {
            LLVMTypeRef parameters[] = {ptr, ptr};
            LLVMTypeRef filterType = LLVMFunctionType(LLVMInt32TypeInContext(context_), parameters, 2, 0);
            filter = LLVMAddFunction(module_, "__nsc_cleanup_accept_any", filterType);
            LLVMSetLinkage(filter, LLVMInternalLinkage);
            LLVMBuilderRef filterBuilder = LLVMCreateBuilderInContext(context_);
            LLVMPositionBuilderAtEnd(filterBuilder, LLVMAppendBasicBlockInContext(context_, filter, "entry"));
            LLVMBuildRet(filterBuilder, LLVMConstInt(LLVMInt32TypeInContext(context_), 1, 0));
            LLVMDisposeBuilder(filterBuilder);
        }
        enterBlock(failure);
        LLVMValueRef catches = LLVMBuildCatchSwitch(builder_, nullptr, nullptr, 1, "coro.replacement.switch");
        LLVMAddHandler(catches, trap);
        enterBlock(trap);
        LLVMValueRef filters[] = {filter};
        LLVMValueRef pad = LLVMBuildCatchPad(builder_, catches, filters, 1, "coro.replacement.pad");
        funcletStack_.push_back(FuncletContext{pad, FuncletKind::Catch, 0, nullptr, nullptr});
        LLVMValueRef reason = LLVMConstInt(LLVMInt32TypeInContext(context_), 20, 0);
        LLVMValueRef arguments[] = {reason};
        buildNoUnwindCall(trapFunctionType_, trapFunction_, arguments, 1, "");
        funcletStack_.pop_back();
        LLVMBuildUnreachable(builder_);
        enterBlock(handover);
        LLVMValueRef value = LLVMBuildLoad2(builder_, ptr, replacementSlot, "coro.replacement.value");
        LLVMBuildStore(builder_, LLVMConstNull(ptr), replacementSlot);
        LLVMBuildStore(builder_, value, ownerSlot);
        return true;
}

bool OopLlvmImplementation::emitCaughtExceptionReleaseDuringForeignUnwind(
        LLVMValueRef ownerSlot, std::string& error)
{
        if (ownerSlot == nullptr || currentFunction_ == nullptr || trapFunction_ == nullptr ||
            trapFunctionType_ == nullptr || sehPersonalityFunction_ == nullptr)
            return fail(error, "foreign unwind exception owner guard has incomplete state");
        LLVMTypeRef ptr = LLVMPointerTypeInContext(context_, 0);
        LLVMTypeRef parameters[] = {ptr};
        LLVMTypeRef guardType = LLVMFunctionType(LLVMVoidTypeInContext(context_), parameters, 1, 0);
        LLVMValueRef filter = LLVMGetNamedFunction(module_, "__nsc_cleanup_accept_any");
        if (filter == nullptr)
        {
            LLVMTypeRef filterParameters[] = {ptr, ptr};
            LLVMTypeRef filterType = LLVMFunctionType(LLVMInt32TypeInContext(context_), filterParameters, 2, 0);
            filter = LLVMAddFunction(module_, "__nsc_cleanup_accept_any", filterType);
            LLVMSetLinkage(filter, LLVMInternalLinkage);
            LLVMBuilderRef filterBuilder = LLVMCreateBuilderInContext(context_);
            LLVMPositionBuilderAtEnd(filterBuilder, LLVMAppendBasicBlockInContext(context_, filter, "entry"));
            LLVMBuildRet(filterBuilder, LLVMConstInt(LLVMInt32TypeInContext(context_), 1, 0));
            LLVMDisposeBuilder(filterBuilder);
        }
        LLVMValueRef outerFunction = currentFunction_;
        LLVMBasicBlockRef outerBlock = LLVMGetInsertBlock(builder_);
        if (outerBlock == nullptr) return fail(error, "foreign unwind exception owner guard has no block");
        const std::size_t outerCounter = blockCounter_;
        const auto outerFunclets = funcletStack_;
        const auto outerHandlers = exceptionHandlerStack_;
        const auto outerCleanups = activeCleanupRegions_;
        const auto outerCatches = activeCatchExceptions_;
        LLVMMetadataRef outerDebugLocation = LLVMGetCurrentDebugLocation2(builder_);
        LLVMMetadataRef outerDebugSubprogram = currentDebugSubprogram_;
        LLVMMetadataRef outerDebugScope = currentDebugScope_;
        const auto outerDebugFileKey = currentDebugFileKey_;
        std::size_t nameLength = 0;
        const char* name = LLVMGetValueName2(outerFunction, &nameLength);
        const std::string guardName = std::string(name, nameLength) +
            ".foreign.exception.owner.guard." + std::to_string(blockCounter_++);
        LLVMValueRef guard = LLVMAddFunction(module_, guardName.c_str(), guardType);
        LLVMSetLinkage(guard, LLVMInternalLinkage);
        LLVMSetPersonalityFn(guard, sehPersonalityFunction_);
        currentFunction_ = guard;
        LLVMSetCurrentDebugLocation2(builder_, nullptr);
        currentDebugSubprogram_ = nullptr;
        currentDebugScope_ = nullptr;
        currentDebugFileKey_ = 0;
        blockCounter_ = 0;
        funcletStack_.clear();
        exceptionHandlerStack_.clear();
        activeCleanupRegions_.clear();
        activeCatchExceptions_.clear();
        LLVMBasicBlockRef entry = appendBlock("foreign.owner.guard.entry");
        LLVMBasicBlockRef dispatch = appendBlock("foreign.owner.guard.dispatch");
        enterBlock(entry);
        exceptionHandlerStack_.push_back(ExceptionHandlerContext{0, dispatch, 0, 0});
        const bool ok = emitCaughtExceptionRelease(LLVMGetParam(guard, 0), error);
        exceptionHandlerStack_.pop_back();
        if (ok && !terminated()) LLVMBuildRetVoid(builder_);
        enterBlock(dispatch);
        LLVMValueRef catches = LLVMBuildCatchSwitch(builder_, nullptr, nullptr, 1, "foreign.owner.guard.switch");
        LLVMBasicBlockRef handler = appendBlock("foreign.owner.guard.handler");
        LLVMAddHandler(catches, handler);
        enterBlock(handler);
        LLVMValueRef filters[] = {filter};
        LLVMValueRef catchPad = LLVMBuildCatchPad(builder_, catches, filters, 1, "foreign.owner.guard.pad");
        funcletStack_.push_back(FuncletContext{catchPad, FuncletKind::Catch, 0, nullptr, nullptr});
        LLVMValueRef reason = LLVMConstInt(LLVMInt32TypeInContext(context_), 20, 0);
        LLVMValueRef trapArguments[] = {reason};
        buildNoUnwindCall(trapFunctionType_, trapFunction_, trapArguments, 1, "");
        funcletStack_.pop_back();
        LLVMBuildUnreachable(builder_);
        currentFunction_ = outerFunction;
        blockCounter_ = outerCounter + 1U;
        funcletStack_ = outerFunclets;
        exceptionHandlerStack_ = outerHandlers;
        activeCleanupRegions_ = outerCleanups;
        activeCatchExceptions_ = outerCatches;
        currentDebugSubprogram_ = outerDebugSubprogram;
        currentDebugScope_ = outerDebugScope;
        currentDebugFileKey_ = outerDebugFileKey;
        LLVMSetCurrentDebugLocation2(builder_, outerDebugLocation);
        enterBlock(outerBlock);
        if (!ok) return false;
        LLVMValueRef arguments[] = {ownerSlot};
        buildNoUnwindCall(guardType, guard, arguments, 1, "");
        return true;
}

bool OopLlvmImplementation::emitCaughtExceptionRelease(LLVMValueRef ownerSlot, std::string& error)
{
        if (descriptorType_ == nullptr || destructionEntryFunctionType_ == nullptr)
            return fail(error, "freeze catch ownership has no descriptor ABI");
        LLVMTypeRef ptr = LLVMPointerTypeInContext(context_, 0);
        LLVMValueRef owned = LLVMBuildLoad2(builder_, ptr, ownerSlot, "eh.catch.owned");
        LLVMBasicBlockRef releaseBlock = appendBlock("eh.catch.release");
        LLVMBasicBlockRef doneBlock = appendBlock("eh.catch.release.done");
        emitCleanupGuardBranch(ownerSlot, owned, releaseBlock, doneBlock, "eh.catch.owner");
        LLVMValueRef descriptor = LLVMBuildLoad2(builder_, ptr, owned, "eh.catch.descriptor");
        LLVMValueRef entryAddress = LLVMBuildStructGEP2(
            builder_, descriptorType_, descriptor, 5U, "eh.catch.release.entry.addr");
        LLVMValueRef releaseEntry = LLVMBuildLoad2(builder_, ptr, entryAddress, "eh.catch.release.entry");
        LLVMValueRef arguments[] = {owned};
        if (buildPotentiallyThrowingCall(
                destructionEntryFunctionType_, releaseEntry, arguments, 1, "", error) == nullptr &&
            !error.empty()) return false;
        if (!terminated()) LLVMBuildBr(builder_, doneBlock);
        enterBlock(doneBlock);
        return true;
    }

void OopLlvmImplementation::emitCatchOwnershipHandover(LLVMValueRef value, const ActiveCatchBody& frame)
{
        LLVMTypeRef ptr = LLVMPointerTypeInContext(context_, 0);
        LLVMValueRef owned = LLVMBuildLoad2(builder_, ptr, frame.ownerSlot, "eh.catch.owned");
        LLVMValueRef same = LLVMBuildICmp(builder_, LLVMIntEQ, owned, value, "eh.catch.rethrown");
        LLVMBasicBlockRef handOver = appendBlock("eh.catch.handover");
        LLVMBasicBlockRef next = appendBlock("eh.catch.handover.done");
        LLVMBuildCondBr(builder_, same, handOver, next);
        enterBlock(handOver);
        LLVMBuildStore(builder_, LLVMConstNull(ptr), frame.ownerSlot);
        LLVMBuildBr(builder_, next);
        enterBlock(next);
    }

bool OopLlvmImplementation::emitCatchOwnershipOnThrow(LLVMValueRef exception, std::string& error)
{
        const std::vector<ActiveCatchBody> frames = activeCatchExceptions_;
        for (auto frame = frames.rbegin(); frame != frames.rend(); ++frame)
        {
            if (frame->ownerSlot == nullptr) continue;
            // EN: Throwing the caught object itself (`throw;` or `throw e;`) hands it over.
            // ES: Lanzar el mismo objeto atrapado (`throw;` o `throw e;`) lo entrega.
            emitCatchOwnershipHandover(exception, *frame);
            // EN: A throw with no try of its own inside this body leaves it: the catch releases
            //     the exception it still owns before the new one propagates.
            // ES: Un throw sin un try propio dentro de este cuerpo sale de el: el catch libera la
            //     excepcion que todavia posee antes de que la nueva se propague.
            if (frame->handlerDepthAtEntry != exceptionHandlerStack_.size()) continue;
            if (!emitCaughtExceptionRelease(frame->ownerSlot, error)) return false;
            if (terminated()) return true;
        }
        return true;
    }

}
