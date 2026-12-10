#include "../Internal/OopLlvmImplementation.h"
#include "../Internal/DropCase.h"
#include "../Internal/LlvmExpressionFrame.h"
#include "../Internal/MatchValuePop.h"
#include "OopLlvmSupport.h"

namespace nativesharp::llvm_backend
{
using namespace llvm_api;

std::optional<StaticLocalGuard> OopLlvmImplementation::beginStaticLocalInitialization(
        const frontend::ProjectOopMirNode* node,
        std::string& error)
{
        StaticLocalStorage* storage = findStaticLocalStorage(node, error);
        if (storage == nullptr) return std::nullopt;

        LLVMTypeRef i8 = LLVMInt8TypeInContext(context_);
        LLVMTypeRef i32 = LLVMInt32TypeInContext(context_);
        LLVMValueRef zero = LLVMConstInt(i8, 0, 0);
        LLVMValueRef one = LLVMConstInt(i8, 1, 0);
        LLVMValueRef two = LLVMConstInt(i8, 2, 0);
        LLVMValueRef three = LLVMConstInt(i8, 3, 0);
        LLVMBasicBlockRef fastFailure = appendBlock("static.local.fast_failure");
        LLVMBasicBlockRef casAttempt = appendBlock("static.local.cas");
        LLVMBasicBlockRef casTerminal = appendBlock("static.local.cas_terminal");
        LLVMBasicBlockRef recursion = appendBlock("static.local.recursion");
        LLVMBasicBlockRef spin = appendBlock("static.local.spin");
        LLVMBasicBlockRef spinTerminal = appendBlock("static.local.spin_terminal");
        LLVMBasicBlockRef initialize = appendBlock("static.local.initialize");
        LLVMBasicBlockRef done = appendBlock("static.local.done");
        LLVMBasicBlockRef failed = appendBlock("static.local.failed");
        LLVMBasicBlockRef failureUnwind = appendBlock("static.local.failure_unwind");

        emitStaticLocalFastState(
            *storage, i8, two, three, done, fastFailure, failed, casAttempt);

        enterBlock(casAttempt);
        LLVMValueRef threadId = buildNoUnwindCall(
            getCurrentThreadIdFunctionType_, getCurrentThreadIdFunction_, nullptr, 0,
            "static.local.current_tid");
        LLVMValueRef cas = LLVMBuildAtomicCmpXchg(
            builder_, storage->state, zero, one,
            LLVMAtomicOrderingSequentiallyConsistent,
            LLVMAtomicOrderingSequentiallyConsistent, 0);
        LLVMValueRef observed = LLVMBuildExtractValue(builder_, cas, 0, "static.local.observed");
        LLVMValueRef won = LLVMBuildExtractValue(builder_, cas, 1, "static.local.won");
        LLVMBuildCondBr(builder_, won, initialize, casTerminal);

        enterBlock(casTerminal);
        LLVMValueRef observedDone = LLVMBuildICmp(builder_, LLVMIntEQ, observed, two, "static.local.cas_done");
        LLVMBasicBlockRef casFailure = appendBlock("static.local.cas_failure");
        LLVMBuildCondBr(builder_, observedDone, done, casFailure);
        enterBlock(casFailure);
        LLVMValueRef observedFailed = LLVMBuildICmp(builder_, LLVMIntEQ, observed, three, "static.local.cas_failed");
        LLVMBuildCondBr(builder_, observedFailed, failed, recursion);

        enterBlock(recursion);
        LLVMValueRef owner = LLVMBuildLoad2(builder_, i32, storage->owner, "static.local.owner_tid");
        LLVMSetOrdering(owner, LLVMAtomicOrderingSequentiallyConsistent);
        LLVMValueRef sameThread = LLVMBuildICmp(builder_, LLVMIntEQ, owner, threadId, "static.local.is_self");
        LLVMBuildCondBr(builder_, sameThread, done, spin);

        enterBlock(spin);
        // EN: LKF-448: the wait for another thread's initializer is a busy loop of atomic loads. A
        //     pause hint lets the sibling hyperthread run and saves power while waiting, as the
        //     MSVC and libc++ guards do.
        // ES: LKF-448: la espera del inicializador de otro hilo es un bucle de cargas atómicas. Una
        //     pausa deja correr al hilo hermano y ahorra energía durante la espera, como hacen las
        //     guardas de MSVC y libc++.
        {
            static constexpr std::string_view pauseName = "llvm.x86.sse2.pause";
            LLVMValueRef pause = LLVMGetIntrinsicDeclaration(
                module_, LLVMLookupIntrinsicID(pauseName.data(), pauseName.size()), nullptr, 0U);
            LLVMBuildCall2(builder_, LLVMGlobalGetValueType(pause), pause, nullptr, 0U, "");
        }
        LLVMValueRef spinState = LLVMBuildLoad2(builder_, i8, storage->state, "static.local.state.spin");
        LLVMSetOrdering(spinState, LLVMAtomicOrderingSequentiallyConsistent);
        LLVMValueRef pending = LLVMBuildICmp(builder_, LLVMIntEQ, spinState, one, "static.local.pending");
        LLVMBuildCondBr(builder_, pending, spin, spinTerminal);
        enterBlock(spinTerminal);
        LLVMValueRef spinDone = LLVMBuildICmp(builder_, LLVMIntEQ, spinState, two, "static.local.spin_done");
        LLVMBuildCondBr(builder_, spinDone, done, failed);

        enterBlock(initialize);
        LLVMValueRef ownerStore = LLVMBuildStore(builder_, threadId, storage->owner);
        LLVMSetOrdering(ownerStore, LLVMAtomicOrderingSequentiallyConsistent);
        LLVMSetPersonalityFn(currentFunction_, sehPersonalityFunction_);
        staticInitializationFailureUnwindBlock_ = failureUnwind;
        return StaticLocalGuard{storage->state, done, failed, failureUnwind, *node->localOrdinal};
    }

StaticLocalStorage* OopLlvmImplementation::findStaticLocalStorage(
        const frontend::ProjectOopMirNode* node,
        std::string& error)
{
        if (node == nullptr || !node->localOrdinal.has_value())
        {
            fail(error, "T01-F06 static local guard lost declaration identity");
            return nullptr;
        }
        const auto found = staticLocalStorage_.find(*node->localOrdinal);
        if (found == staticLocalStorage_.end())
        {
            fail(error, "T01-F06 static local guard cannot find module storage");
            return nullptr;
        }
        return &found->second;
    }

void OopLlvmImplementation::emitStaticLocalFastState(
        const StaticLocalStorage& storage,
        LLVMTypeRef i8,
        LLVMValueRef two,
        LLVMValueRef three,
        LLVMBasicBlockRef done,
        LLVMBasicBlockRef fastFailure,
        LLVMBasicBlockRef failed,
        LLVMBasicBlockRef casAttempt)
{
        LLVMValueRef state = LLVMBuildLoad2(builder_, i8, storage.state, "static.local.state.fast");
        LLVMSetOrdering(state, LLVMAtomicOrderingSequentiallyConsistent);
        LLVMValueRef initialized = LLVMBuildICmp(builder_, LLVMIntEQ, state, two, "static.local.fast_done");
        LLVMBuildCondBr(builder_, initialized, done, fastFailure);

        enterBlock(fastFailure);
        LLVMValueRef isFailed = LLVMBuildICmp(builder_, LLVMIntEQ, state, three, "static.local.fast_failed");
        LLVMBuildCondBr(builder_, isFailed, failed, casAttempt);
    }

bool OopLlvmImplementation::finishStaticLocalInitialization(const StaticLocalGuard& guard, std::string& error)
{
        staticInitializationFailureUnwindBlock_ = nullptr;
        LLVMTypeRef i8 = LLVMInt8TypeInContext(context_);
        if (!terminated())
        {
            // SL1: the destructor is registered before the value is published, so every thread that sees it
            //     initialized also sees its destruction scheduled.
            if (!emitStaticLocalExitRegistration(guard.ordinal, error)) return false;
            LLVMValueRef publish = LLVMBuildStore(builder_, LLVMConstInt(i8, 2, 0), guard.state);
            LLVMSetOrdering(publish, LLVMAtomicOrderingSequentiallyConsistent);
            LLVMBuildBr(builder_, guard.done);
        }

        enterBlock(guard.failed);
        LLVMTypeRef i32 = LLVMInt32TypeInContext(context_);
        if (mirModel_.panicProfile() == language::PanicProfile::Abort)
        {
            LLVMValueRef reason = LLVMConstInt(i32, static_cast<std::uint64_t>(LlvmTrapReason::Panic), 0);
            LLVMValueRef arguments[] = {reason};
            buildNoUnwindCall(trapFunctionType_, trapFunction_, arguments, 1, "");
        }
        else
        {
            LLVMTypeRef ptr = LLVMPointerTypeInContext(context_, 0);
            LLVMValueRef arguments[] = {
                LLVMConstInt(i32, kNativeSharpPanicExceptionCode, 0),
                LLVMConstInt(i32, 1, 0), LLVMConstInt(i32, 0, 0), LLVMConstNull(ptr)};
            buildNoUnwindCall(raiseExceptionFunctionType_, raiseExceptionFunction_, arguments, 4, "");
        }
        LLVMBuildUnreachable(builder_);

        enterBlock(guard.failureUnwind);
        LLVMValueRef pad = LLVMBuildCleanupPad(builder_, nullptr, nullptr, 0, "static.local.failure.pad");
        if (pad == nullptr) return fail(error, "T01-F06 failed to create static-local failure cleanuppad");
        LLVMValueRef failed = LLVMBuildStore(builder_, LLVMConstInt(i8, 3, 0), guard.state);
        LLVMSetOrdering(failed, LLVMAtomicOrderingSequentiallyConsistent);
        LLVMBuildCleanupRet(builder_, pad, nullptr);
        enterBlock(guard.done);
        return true;
    }

bool OopLlvmImplementation::emitStaticLocalDestruction(
        const frontend::ProjectOopMirNode* node,
        LLVMValueRef storage,
        std::string& error)
{
        if (node == nullptr || storage == nullptr)
            return fail(error, "T01-F06 static-local destructor lost its declaration storage");
        // SL2: a C++ record is stored in place; its C++ destructor runs on that storage (none when it is trivial).
        const auto cppOrdinal = !node->referenceLocal && node->typeKey.starts_with("type:")
            ? nameLookup_.typeOrdinalForIdentity(std::string_view(node->typeKey).substr(5)) : std::nullopt;
        const auto* cppType = cppOrdinal ? nameLookup_.cppImportedType(*cppOrdinal) : nullptr;
        if (cppType != nullptr && cppType->origin == frontend::CppImportedTypeOrigin::CppRecord)
            return emitValueDropAddress(storage, node->typeKey, "static.local.value", error);
        if (memberModel_ != nullptr && memberModel_->typeRequiresValueDrop(node->typeKey))
            return emitValueDropAddress(storage, node->typeKey, "static.local.value", error);
        if (!node->automaticDestruction) return true;

        LLVMTypeRef ptr = LLVMPointerTypeInContext(context_, 0);
        LLVMValueRef value = LLVMBuildLoad2(builder_, ptr, storage, "static.local.owner");
        if (frontend::ProjectTypeConversion::isNativeArray(node->typeKey))
        {
            return emitNativeArrayDestroy(
                value, node->typeKey, "static.local.array",
                node->ownership != sema::OwnershipKind::Borrowed, error);
        }
        return emitOwnedPointerDestroy(value, node->typeKey, "static.local.owner", error);
    }

// SL1: the private destructor thunk of a static local, declared on first use and defined with the module.
LLVMValueRef OopLlvmImplementation::staticLocalDestructor(std::size_t ordinal)
{
        const std::string name = "__nsc_static_local_destroy_" + std::to_string(ordinal);
        LLVMValueRef function = LLVMGetNamedFunction(module_, name.c_str());
        if (function != nullptr) return function;
        LLVMTypeRef functionType = LLVMFunctionType(LLVMVoidTypeInContext(context_), nullptr, 0, 0);
        function = LLVMAddFunction(module_, name.c_str(), functionType);
        LLVMSetLinkage(function, LLVMPrivateLinkage);
        return function;
    }

// EN: SL1. A static local that needs destruction registers its destructor thunk with the image's exit handlers
//     (`__nativesharp_at_exit`) once its initialization completes. Only a value that was constructed is
//     registered, at most once (the initialization guard runs this code once), and the handlers run in reverse
//     order of registration at normal termination. The node the runtime links is a private global of the module,
//     so registration needs no allocation.
//     L-103: a thread_local static local registers instead with `__nativesharp_thread_at_exit`, because that
//     object has one instance per thread. That registry keeps one list per thread, in the image's thread-local
//     storage, and runs it in the thread's own exit callback; for the thread the image was attached on it hands
//     the node to `__nativesharp_at_exit` instead, so the objects of that thread are destroyed in the one order
//     termination runs. Both registries take the same node shape and run in reverse order of registration.
bool OopLlvmImplementation::emitStaticLocalExitRegistration(std::size_t ordinal, std::string& error)
{
        const auto found = staticLocalStorage_.find(ordinal);
        if (found == staticLocalStorage_.end())
            return fail(error, "SL1 static local registration cannot find module storage");
        if (found->second.declaration == nullptr || !found->second.declaration->automaticDestruction) return true;
        // EN: L-103. A per-thread object must be destroyed when its own thread ends, so a thread_local static local
        //     registers with the image's thread exit registry (`__nativesharp_thread_at_exit`) and not with the
        //     process one. The node is per thread as well: each thread links the destructor of its own instance
        //     into its own list, and the thunk reads the thread-local state of the thread it runs on. A thread
        //     that constructs nothing registers nothing, and a construction that fails leaves the state at 3, so
        //     the thunk destroys only what this thread actually constructed.
        // ES: L-103. Un objeto por hilo debe destruirse al terminar su propio hilo, asi que un local estatico
        //     thread_local se registra en el registro de salida de hilo de la imagen (`__nativesharp_thread_at_exit`)
        //     y no en el del proceso. El nodo tambien es por hilo: cada hilo enlaza el destructor de su propia
        //     instancia en su propia lista, y el thunk lee el estado por hilo del hilo en que corre. Un hilo que no
        //     construye nada no registra nada, y una construccion que falla deja el estado en 3, asi que el thunk
        //     destruye solo lo que este hilo construyo.
        const bool perThread = found->second.declaration->threadLocalStorage;
        LLVMTypeRef ptr = LLVMPointerTypeInContext(context_, 0);
        LLVMTypeRef fields[] = {ptr, ptr};
        LLVMTypeRef nodeType = LLVMStructTypeInContext(context_, fields, 2, 0);
        LLVMValueRef node = found->second.exitNode;
        if (node == nullptr)
        {
            const std::string nodeName = "__nsc_static_local_exit_" + std::to_string(ordinal);
            node = LLVMAddGlobal(module_, nodeType, nodeName.c_str());
            LLVMValueRef values[] = {LLVMConstNull(ptr), staticLocalDestructor(ordinal)};
            LLVMSetInitializer(node, LLVMConstNamedStruct(nodeType, values, 2));
            LLVMSetLinkage(node, LLVMPrivateLinkage);
            LLVMSetAlignment(node, 8U);
            if (perThread) LLVMSetThreadLocal(node, 1);
            found->second.exitNode = node;
        }
        LLVMTypeRef registerType = LLVMFunctionType(LLVMVoidTypeInContext(context_), &ptr, 1, 0);
        const char* const registrationName =
            perThread ? "__nativesharp_thread_at_exit" : "__nativesharp_at_exit";
        LLVMValueRef registration = LLVMGetNamedFunction(module_, registrationName);
        if (registration == nullptr) registration = LLVMAddFunction(module_, registrationName, registerType);
        LLVMValueRef arguments[] = {node};
        buildNoUnwindCall(registerType, registration, arguments, 1, "");
        return true;
    }

bool OopLlvmImplementation::defineStaticLocalDestructors(std::string& error)
{
        std::vector<std::size_t> ordinals;
        for (const auto& [ordinal, item] : staticLocalStorage_)
        {
            if (item.declaration != nullptr && item.declaration->automaticDestruction)
                ordinals.push_back(ordinal);
        }
        std::ranges::sort(ordinals);
        if (ordinals.empty()) return true;

        for (const std::size_t ordinal : ordinals)
        {
            StaticLocalStorage& item = staticLocalStorage_.at(ordinal);
            LLVMValueRef function = staticLocalDestructor(ordinal);
            if (!LLVMIsDeclaration(function))
                return fail(error, "SL1 static local destructor is defined twice");
            applyUwtableAttribute(function);
            currentFunction_ = function;
            currentMirFunction_ = nullptr;
            blockCounter_ = 0;
            localStorage_.clear();
            activeCleanupRegions_.clear();
            cleanupRegions_.clear();

            LLVMBasicBlockRef entry = appendBlock("static.local.destroy.entry");
            LLVMBasicBlockRef destroy = appendBlock("static.local.destroy.value");
            LLVMBasicBlockRef done = appendBlock("static.local.destroy.done");
            enterBlock(entry);
            LLVMTypeRef i8 = LLVMInt8TypeInContext(context_);
            LLVMValueRef state = LLVMBuildLoad2(builder_, i8, item.state, "static.local.destroy.state");
            LLVMSetOrdering(state, LLVMAtomicOrderingSequentiallyConsistent);
            LLVMValueRef initialized = LLVMBuildICmp(
                builder_, LLVMIntEQ, state, LLVMConstInt(i8, 2, 0), "static.local.destroy.live");
            LLVMBuildCondBr(builder_, initialized, destroy, done);

            enterBlock(destroy);
            LLVMValueRef claim = LLVMBuildStore(builder_, LLVMConstInt(i8, 3, 0), item.state);
            LLVMSetOrdering(claim, LLVMAtomicOrderingSequentiallyConsistent);
            if (!emitStaticLocalDestruction(item.declaration, item.storage, error)) return false;
            if (!terminated()) LLVMBuildBr(builder_, done);
            enterBlock(done);
            LLVMBuildRetVoid(builder_);
        }
        // SL1: the destructors are registered when each static local is initialized
        //     (emitStaticLocalExitRegistration), not listed in `llvm.global_dtors`: on Windows that table becomes a
        //     C runtime terminator section, which only a C runtime termination runs.
        currentFunction_ = nullptr;
        return true;
    }

}
