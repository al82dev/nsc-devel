#include "nativesharp/Runtime/WindowsRuntimeBuilder.h"

#include "nativesharp/Runtime/RuntimeAbiContract.h"

#include "../LLVM/LlvmCApi.h"
#include "Internal/RuntimeModuleState.h"

#include "nativesharp/LLVM/LlvmModule.h"
#include "nativesharp/Target/TargetInfo.h"

#include <array>
#include <cstdint>
#include <initializer_list>
#include <memory>
#include <string>
#include <vector>

namespace nativesharp::runtime
{
namespace
{
#include <cstdio>
#include <cstdlib>

using namespace llvm_api;
using internal::RuntimeModuleState;

constexpr std::uint32_t kNativeSharpExceptionCode = 0xE04E5301U;
constexpr std::uint32_t kNativeSharpPanicExceptionCode = 0xE04E5302U;
constexpr std::uint32_t kTlsOutOfIndexes = 0xffffffffU;

// EL TOPE ERA 8 Y DEVOLVIA nullptr EN SILENCIO. Bloque 4, fase C: `CreateProcessA` tiene DIEZ
// parametros, asi que su tipo salia nulo, `LLVMAddFunction` lo recibia, y el compilador se caia
// con un SIGSEGV dentro de `llvm::PointerType::get` -- una pila que no menciona ni esta funcion ni
// el tope ni el nombre del import. El limite estaba puesto porque hasta entonces ninguna firma de
// Win32 usada aqui pasaba de ocho.
//
// SE SUBE A 16 Y SE DEJA DE DEVOLVER nullptr. Un tope superado ahora ABORTA con un mensaje, porque
// devolver nulo aqui no es un error que el llamador pueda manejar: nadie comprueba el resultado
// --son cincuenta declaraciones de imports seguidas-- y el sintoma aparece a treinta marcos de
// distancia. Entre un fallo ruidoso en el sitio y un puntero nulo que viaja, el ruidoso.
LLVMTypeRef functionType(LLVMTypeRef returnType, std::initializer_list<LLVMTypeRef> parameters)
{
    std::array<LLVMTypeRef, 16> storage{};
    if (parameters.size() > storage.size())
    {
        std::fprintf(stderr,
                     "nsc: internal error: functionType() recibio %zu parametros y el tope es %zu. "
                     "Sube el tamano de `storage`.\n",
                     parameters.size(), storage.size());
        std::abort();
    }

    unsigned index = 0;
    for (LLVMTypeRef parameter : parameters)
    {
        storage[index] = parameter;
        ++index;
    }
    return LLVMFunctionType(returnType, storage.data(), index, 0);
}

struct GeneiAllocHookGlobals final
{
    LLVMValueRef onAlloc = nullptr;
    LLVMValueRef onFree = nullptr;
    LLVMValueRef userData = nullptr;
};

bool buildGeneiAllocHookState(LLVMContextRef context, LLVMModuleRef module, GeneiAllocHookGlobals& hooks)
{
    LLVMTypeRef voidType = LLVMVoidTypeInContext(context);
    LLVMTypeRef pointerType = LLVMPointerTypeInContext(context, 0);
    hooks.onAlloc = LLVMAddGlobal(module, pointerType, "__genei_alloc_hook");
    hooks.onFree = LLVMAddGlobal(module, pointerType, "__genei_free_hook");
    hooks.userData = LLVMAddGlobal(module, pointerType, "__genei_hook_user_data");
    if (hooks.onAlloc == nullptr || hooks.onFree == nullptr || hooks.userData == nullptr)
    {
        return false;
    }
    for (LLVMValueRef global : {hooks.onAlloc, hooks.onFree, hooks.userData})
    {
        LLVMSetInitializer(global, LLVMConstNull(pointerType));
        LLVMSetLinkage(global, LLVMInternalLinkage);
        LLVMSetAlignment(global, 8U);
    }

    LLVMTypeRef setHooksType = functionType(voidType, {pointerType, pointerType, pointerType});
    LLVMValueRef setHooks = LLVMAddFunction(module, "__genei_set_alloc_hooks", setHooksType);
    if (setHooks == nullptr)
    {
        return false;
    }

    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, setHooks, "entry");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, entry);
    LLVMValueRef storeUserData = LLVMBuildStore(builder, LLVMGetParam(setHooks, 2), hooks.userData);
    LLVMSetOrdering(storeUserData, LLVMAtomicOrderingRelease);
    LLVMSetAlignment(storeUserData, 8U);
    LLVMValueRef storeAlloc = LLVMBuildStore(builder, LLVMGetParam(setHooks, 0), hooks.onAlloc);
    LLVMSetOrdering(storeAlloc, LLVMAtomicOrderingRelease);
    LLVMSetAlignment(storeAlloc, 8U);
    LLVMValueRef storeFree = LLVMBuildStore(builder, LLVMGetParam(setHooks, 1), hooks.onFree);
    LLVMSetOrdering(storeFree, LLVMAtomicOrderingRelease);
    LLVMSetAlignment(storeFree, 8U);
    LLVMBuildRetVoid(builder);
    LLVMDisposeBuilder(builder);
    return true;
}

bool buildAllocate(LLVMContextRef context, LLVMModuleRef module, LLVMValueRef getProcessHeap,
                   LLVMTypeRef getProcessHeapType, LLVMValueRef heapAlloc, LLVMTypeRef heapAllocType,
                   const GeneiAllocHookGlobals* geneiHooks)
{
    LLVMTypeRef voidType = LLVMVoidTypeInContext(context);
    LLVMTypeRef pointerType = LLVMPointerTypeInContext(context, 0);
    LLVMTypeRef i32Type = LLVMInt32TypeInContext(context);
    LLVMTypeRef i64Type = LLVMInt64TypeInContext(context);
    LLVMTypeRef type = functionType(pointerType, {i64Type});
    LLVMValueRef function = LLVMAddFunction(module, "__nativesharp_alloc", type);
    if (function == nullptr)
    {
        return false;
    }

    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, function, "entry");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, entry);

    LLVMValueRef size = LLVMGetParam(function, 0);
    LLVMValueRef heap = LLVMBuildCall2(builder, getProcessHeapType, getProcessHeap, nullptr, 0, "heap");
    LLVMValueRef arguments[3] = {heap, LLVMConstInt(i32Type, 0, 0), size};
    LLVMValueRef memory = LLVMBuildCall2(builder, heapAllocType, heapAlloc, arguments, 3, "memory");
    if (geneiHooks != nullptr)
    {
        LLVMBasicBlockRef invokeHook = LLVMAppendBasicBlockInContext(context, function, "genei_alloc_hook");
        LLVMBasicBlockRef done = LLVMAppendBasicBlockInContext(context, function, "done");
        LLVMValueRef hook = LLVMBuildLoad2(builder, pointerType, geneiHooks->onAlloc, "hook");
        LLVMSetOrdering(hook, LLVMAtomicOrderingAcquire);
        LLVMSetAlignment(hook, 8U);
        LLVMValueRef hasHook = LLVMBuildICmp(builder, LLVMIntNE, hook, LLVMConstNull(pointerType), "has_hook");
        LLVMBuildCondBr(builder, hasHook, invokeHook, done);

        LLVMPositionBuilderAtEnd(builder, invokeHook);
        LLVMValueRef userData = LLVMBuildLoad2(builder, pointerType, geneiHooks->userData, "user_data");
        LLVMSetOrdering(userData, LLVMAtomicOrderingAcquire);
        LLVMSetAlignment(userData, 8U);
        LLVMTypeRef hookType = functionType(voidType, {pointerType, pointerType, i64Type});
        LLVMValueRef hookArgs[3] = {userData, memory, size};
        LLVMBuildCall2(builder, hookType, hook, hookArgs, 3, "");
        LLVMBuildBr(builder, done);

        LLVMPositionBuilderAtEnd(builder, done);
    }
    LLVMBuildRet(builder, memory);
    LLVMDisposeBuilder(builder);
    return true;
}

bool buildFree(LLVMContextRef context, LLVMModuleRef module, LLVMValueRef getProcessHeap,
               LLVMTypeRef getProcessHeapType, LLVMValueRef heapFree, LLVMTypeRef heapFreeType,
               const GeneiAllocHookGlobals* geneiHooks)
{
    LLVMTypeRef voidType = LLVMVoidTypeInContext(context);
    LLVMTypeRef pointerType = LLVMPointerTypeInContext(context, 0);
    LLVMTypeRef i32Type = LLVMInt32TypeInContext(context);
    LLVMTypeRef type = functionType(voidType, {pointerType});
    LLVMValueRef function = LLVMAddFunction(module, "__nativesharp_free", type);
    if (function == nullptr)
    {
        return false;
    }

    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, function, "entry");
    LLVMBasicBlockRef release = LLVMAppendBasicBlockInContext(context, function, "release");
    LLVMBasicBlockRef done = LLVMAppendBasicBlockInContext(context, function, "done");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, entry);

    LLVMValueRef pointer = LLVMGetParam(function, 0);
    LLVMValueRef isNull = LLVMBuildICmp(builder, LLVMIntEQ, pointer, LLVMConstNull(pointerType), "is_null");
    LLVMBuildCondBr(builder, isNull, done, release);

    LLVMPositionBuilderAtEnd(builder, release);
    if (geneiHooks != nullptr)
    {
        LLVMBasicBlockRef invokeHook = LLVMAppendBasicBlockInContext(context, function, "genei_free_hook");
        LLVMBasicBlockRef doFree = LLVMAppendBasicBlockInContext(context, function, "do_free");
        LLVMValueRef hook = LLVMBuildLoad2(builder, pointerType, geneiHooks->onFree, "hook");
        LLVMSetOrdering(hook, LLVMAtomicOrderingAcquire);
        LLVMSetAlignment(hook, 8U);
        LLVMValueRef hasHook = LLVMBuildICmp(builder, LLVMIntNE, hook, LLVMConstNull(pointerType), "has_hook");
        LLVMBuildCondBr(builder, hasHook, invokeHook, doFree);

        LLVMPositionBuilderAtEnd(builder, invokeHook);
        LLVMValueRef userData = LLVMBuildLoad2(builder, pointerType, geneiHooks->userData, "user_data");
        LLVMSetOrdering(userData, LLVMAtomicOrderingAcquire);
        LLVMSetAlignment(userData, 8U);
        LLVMTypeRef hookType = functionType(voidType, {pointerType, pointerType});
        LLVMValueRef hookArgs[2] = {userData, pointer};
        LLVMBuildCall2(builder, hookType, hook, hookArgs, 2, "");
        LLVMBuildBr(builder, doFree);

        LLVMPositionBuilderAtEnd(builder, doFree);
    }
    LLVMValueRef heap = LLVMBuildCall2(builder, getProcessHeapType, getProcessHeap, nullptr, 0, "heap");
    LLVMValueRef arguments[3] = {heap, LLVMConstInt(i32Type, 0, 0), pointer};
    LLVMBuildCall2(builder, heapFreeType, heapFree, arguments, 3, "released");
    LLVMBuildBr(builder, done);

    LLVMPositionBuilderAtEnd(builder, done);
    LLVMBuildRetVoid(builder);
    LLVMDisposeBuilder(builder);
    return true;
}

bool buildTrap(LLVMContextRef context, LLVMModuleRef module, LLVMValueRef exitProcess, LLVMTypeRef exitProcessType)
{
    LLVMTypeRef voidType = LLVMVoidTypeInContext(context);
    LLVMTypeRef i32Type = LLVMInt32TypeInContext(context);
    LLVMTypeRef type = functionType(voidType, {i32Type});
    LLVMValueRef function = LLVMAddFunction(module, "__nativesharp_trap", type);
    if (function == nullptr)
    {
        return false;
    }

    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, function, "entry");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, entry);

    LLVMValueRef exitCode =
        LLVMBuildAdd(builder, LLVMGetParam(function, 0), LLVMConstInt(i32Type, 128, 0), "exit_code");
    LLVMValueRef arguments[1] = {exitCode};
    LLVMBuildCall2(builder, exitProcessType, exitProcess, arguments, 1, "");
    LLVMBuildUnreachable(builder);
    LLVMDisposeBuilder(builder);
    return true;
}

bool buildPanicEhFilter(LLVMContextRef context, LLVMModuleRef module)
{
    LLVMTypeRef i32Type = LLVMInt32TypeInContext(context);
    LLVMTypeRef pointerType = LLVMPointerTypeInContext(context, 0);
    LLVMTypeRef type = functionType(i32Type, {pointerType, pointerType});
    LLVMValueRef function = LLVMAddFunction(module, "__nativesharp_panic_eh_filter", type);
    if (function == nullptr)
    {
        return false;
    }

    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, function, "entry");
    LLVMBasicBlockRef loadRecord = LLVMAppendBasicBlockInContext(context, function, "load_record");
    LLVMBasicBlockRef checkCode = LLVMAppendBasicBlockInContext(context, function, "check_code");
    LLVMBasicBlockRef reject = LLVMAppendBasicBlockInContext(context, function, "reject");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, entry);

    LLVMValueRef exceptionPointers = LLVMGetParam(function, 0);
    LLVMValueRef pointersNull =
        LLVMBuildICmp(builder, LLVMIntEQ, exceptionPointers, LLVMConstNull(pointerType), "panic_pointers_null");
    LLVMBuildCondBr(builder, pointersNull, reject, loadRecord);

    LLVMPositionBuilderAtEnd(builder, loadRecord);
    LLVMValueRef exceptionRecord = LLVMBuildLoad2(builder, pointerType, exceptionPointers, "panic_exception_record");
    LLVMValueRef recordNull =
        LLVMBuildICmp(builder, LLVMIntEQ, exceptionRecord, LLVMConstNull(pointerType), "panic_record_null");
    LLVMBuildCondBr(builder, recordNull, reject, checkCode);

    LLVMPositionBuilderAtEnd(builder, checkCode);
    LLVMValueRef code = LLVMBuildLoad2(builder, i32Type, exceptionRecord, "panic_exception_code");
    LLVMValueRef matches = LLVMBuildICmp(
        builder, LLVMIntEQ, code, LLVMConstInt(i32Type, kNativeSharpPanicExceptionCode, 0), "is_nativesharp_panic");
    LLVMValueRef result = LLVMBuildZExt(builder, matches, i32Type, "panic_filter_result");
    LLVMBuildRet(builder, result);

    LLVMPositionBuilderAtEnd(builder, reject);
    LLVMBuildRet(builder, LLVMConstInt(i32Type, 0, 0));
    LLVMDisposeBuilder(builder);
    return true;
}

struct MainArgumentsState
{
    LLVMValueRef allocation = nullptr;
    LLVMValueRef snapshot = nullptr;
    LLVMValueRef count = nullptr;
    LLVMValueRef cleanup = nullptr;
    LLVMTypeRef cleanupType = nullptr;
    LLVMValueRef value = nullptr;
};

LLVMValueRef findOrDeclare(LLVMModuleRef module, const char* name, LLVMTypeRef type)
{
    LLVMValueRef function = LLVMGetNamedFunction(module, name);
    return function != nullptr ? function : LLVMAddFunction(module, name, type);
}

LLVMValueRef entryByteOffset(LLVMContextRef context, LLVMBuilderRef builder, LLVMValueRef address, LLVMValueRef offset,
                             const char* name)
{
    LLVMValueRef indices[] = {offset};
    return LLVMBuildGEP2(builder, LLVMInt8TypeInContext(context), address, indices, 1, name);
}

bool buildMainArgumentsCleanup(LLVMContextRef context, LLVMModuleRef module, MainArgumentsState& state)
{
    LLVMTypeRef ptr = LLVMPointerTypeInContext(context, 0);
    LLVMTypeRef i64 = LLVMInt64TypeInContext(context);
    LLVMTypeRef voidType = LLVMVoidTypeInContext(context);
    LLVMTypeRef freeType = functionType(voidType, {ptr});
    LLVMValueRef freeFunction = findOrDeclare(module, "__nativesharp_free", freeType);
    state.cleanupType = functionType(voidType, {ptr, ptr, i64});
    state.cleanup = LLVMAddFunction(module, "nsc_entry_release_arguments", state.cleanupType);
    if (freeFunction == nullptr || state.cleanup == nullptr)
    {
        return false;
    }
    LLVMSetLinkage(state.cleanup, LLVMInternalLinkage);
    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, state.cleanup, "entry");
    LLVMBasicBlockRef check = LLVMAppendBasicBlockInContext(context, state.cleanup, "check");
    LLVMBasicBlockRef body = LLVMAppendBasicBlockInContext(context, state.cleanup, "body");
    LLVMBasicBlockRef done = LLVMAppendBasicBlockInContext(context, state.cleanup, "done");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, entry);
    LLVMValueRef indexSlot = LLVMBuildAlloca(builder, i64, "index");
    LLVMBuildStore(builder, LLVMConstInt(i64, 0, 0), indexSlot);
    LLVMBuildBr(builder, check);
    LLVMPositionBuilderAtEnd(builder, check);
    LLVMValueRef index = LLVMBuildLoad2(builder, i64, indexSlot, "current");
    LLVMBuildCondBr(builder, LLVMBuildICmp(builder, LLVMIntULT, index, LLVMGetParam(state.cleanup, 2), "more"), body,
                    done);
    LLVMPositionBuilderAtEnd(builder, body);
    LLVMValueRef offset = LLVMBuildMul(builder, index, LLVMConstInt(i64, 8, 0), "offset");
    LLVMValueRef slot = entryByteOffset(context, builder, LLVMGetParam(state.cleanup, 1), offset, "slot");
    LLVMValueRef value = LLVMBuildLoad2(builder, ptr, slot, "value");
    LLVMValueRef args[] = {value};
    LLVMBuildCall2(builder, freeType, freeFunction, args, 1, "");
    LLVMBuildStore(builder, LLVMBuildAdd(builder, index, LLVMConstInt(i64, 1, 0), "next"), indexSlot);
    LLVMBuildBr(builder, check);
    LLVMPositionBuilderAtEnd(builder, done);
    LLVMValueRef block[] = {LLVMGetParam(state.cleanup, 0)};
    LLVMBuildCall2(builder, freeType, freeFunction, block, 1, "");
    LLVMBuildRetVoid(builder);
    LLVMDisposeBuilder(builder);
    return true;
}

bool buildMainArguments(LLVMContextRef context, LLVMModuleRef module, LLVMBuilderRef builder, LLVMValueRef start,
                        LLVMBasicBlockRef failure, MainArgumentsState& state)
{
    LLVMTypeRef ptr = LLVMPointerTypeInContext(context, 0);
    LLVMTypeRef i32 = LLVMInt32TypeInContext(context);
    LLVMTypeRef i64 = LLVMInt64TypeInContext(context);
    LLVMTypeRef countType = functionType(i32, {});
    LLVMTypeRef allocType = functionType(ptr, {i64});
    LLVMTypeRef fillType = functionType(i32, {ptr});
    LLVMValueRef getCount = findOrDeclare(module, "__nativesharp_environment_get_command_line_arg_count", countType);
    LLVMValueRef allocate = findOrDeclare(module, "__nativesharp_alloc", allocType);
    LLVMValueRef fill = findOrDeclare(module, "__nativesharp_environment_get_command_line_args", fillType);
    if (getCount == nullptr || allocate == nullptr || fill == nullptr ||
        !buildMainArgumentsCleanup(context, module, state))
    {
        return false;
    }
    LLVMBasicBlockRef allocateBlock = LLVMAppendBasicBlockInContext(context, start, "arguments_allocate");
    LLVMBasicBlockRef fillBlock = LLVMAppendBasicBlockInContext(context, start, "arguments_fill");
    LLVMBasicBlockRef partialFailure = LLVMAppendBasicBlockInContext(context, start, "arguments_partial_failure");
    LLVMBasicBlockRef copyCheck = LLVMAppendBasicBlockInContext(context, start, "arguments_copy_check");
    LLVMBasicBlockRef copyBody = LLVMAppendBasicBlockInContext(context, start, "arguments_copy_body");
    LLVMBasicBlockRef ready = LLVMAppendBasicBlockInContext(context, start, "arguments_ready");
    LLVMValueRef count32 = LLVMBuildCall2(builder, countType, getCount, nullptr, 0, "argument_count");
    LLVMBuildCondBr(builder, LLVMBuildICmp(builder, LLVMIntSGT, count32, LLVMConstInt(i32, 0, 0), "has_program_name"),
                    allocateBlock, failure);
    LLVMPositionBuilderAtEnd(builder, allocateBlock);
    state.count = LLVMBuildZExt(builder, count32, i64, "argument_count64");
    LLVMValueRef bytes =
        LLVMBuildAdd(builder, LLVMBuildMul(builder, state.count, LLVMConstInt(i64, 16, 0), "argument_bytes"),
                     LLVMConstInt(i64, 8, 0), "allocation_size");
    LLVMValueRef allocationArgs[] = {bytes};
    state.allocation = LLVMBuildCall2(builder, allocType, allocate, allocationArgs, 1, "arguments_allocation");
    LLVMBuildCondBr(builder, LLVMBuildICmp(builder, LLVMIntNE, state.allocation, LLVMConstNull(ptr), "allocation_ok"),
                    fillBlock, failure);
    LLVMPositionBuilderAtEnd(builder, fillBlock);
    LLVMBuildStore(builder, state.count, state.allocation);
    LLVMValueRef firstSlot = entryByteOffset(context, builder, state.allocation, LLVMConstInt(i64, 8, 0), "first_slot");
    LLVMValueRef snapshotOffset =
        LLVMBuildAdd(builder, LLVMConstInt(i64, 8, 0),
                     LLVMBuildMul(builder, state.count, LLVMConstInt(i64, 8, 0), "items_size"), "snapshot_offset");
    state.snapshot = entryByteOffset(context, builder, state.allocation, snapshotOffset, "snapshot");
    LLVMValueRef fillArgs[] = {state.allocation};
    LLVMValueRef filled32 = LLVMBuildCall2(builder, fillType, fill, fillArgs, 1, "filled_count");
    LLVMValueRef indexSlot = LLVMBuildAlloca(builder, i64, "copy_index");
    LLVMBuildStore(builder, LLVMConstInt(i64, 0, 0), indexSlot);
    LLVMBuildCondBr(builder, LLVMBuildICmp(builder, LLVMIntEQ, filled32, count32, "all_filled"), copyCheck,
                    partialFailure);
    LLVMPositionBuilderAtEnd(builder, partialFailure);
    LLVMValueRef partialCount = LLVMBuildZExt(builder, filled32, i64, "partial_count");
    LLVMValueRef partialArgs[] = {state.allocation, firstSlot, partialCount};
    LLVMBuildCall2(builder, state.cleanupType, state.cleanup, partialArgs, 3, "");
    LLVMBuildBr(builder, failure);
    LLVMPositionBuilderAtEnd(builder, copyCheck);
    LLVMValueRef index = LLVMBuildLoad2(builder, i64, indexSlot, "copy_index_value");
    LLVMBuildCondBr(builder, LLVMBuildICmp(builder, LLVMIntULT, index, state.count, "copy_more"), copyBody, ready);
    LLVMPositionBuilderAtEnd(builder, copyBody);
    LLVMValueRef offset = LLVMBuildMul(builder, index, LLVMConstInt(i64, 8, 0), "copy_offset");
    LLVMValueRef original = entryByteOffset(context, builder, firstSlot, offset, "original_slot");
    LLVMValueRef saved = entryByteOffset(context, builder, state.snapshot, offset, "saved_slot");
    LLVMBuildStore(builder, LLVMBuildLoad2(builder, ptr, original, "original"), saved);
    LLVMBuildStore(builder, LLVMBuildAdd(builder, index, LLVMConstInt(i64, 1, 0), "copy_next"), indexSlot);
    LLVMBuildBr(builder, copyCheck);
    LLVMPositionBuilderAtEnd(builder, ready);
    state.value = firstSlot;
    LLVMBuildStore(builder, LLVMBuildSub(builder, state.count, LLVMConstInt(i64, 1, 0), "user_count"), state.value);
    return true;
}

bool buildStartFailurePaths(LLVMContextRef context, LLVMBuilderRef builder, LLVMValueRef start,
                            LLVMBasicBlockRef panicUnwind, LLVMBasicBlockRef initFailed, LLVMValueRef panicEhFilter,
                            LLVMValueRef exitProcess, LLVMTypeRef exitProcessType, LLVMTypeRef i32Type,
                            const MainArgumentsState& mainArguments)
{
    LLVMPositionBuilderAtEnd(builder, panicUnwind);
    LLVMValueRef catchSwitch = LLVMBuildCatchSwitch(builder, nullptr, nullptr, 1, "panic.catchswitch");
    LLVMBasicBlockRef panicPadBlock = LLVMAppendBasicBlockInContext(context, start, "panic.catchpad");
    LLVMAddHandler(catchSwitch, panicPadBlock);
    LLVMPositionBuilderAtEnd(builder, panicPadBlock);
    LLVMValueRef catchArguments[] = {panicEhFilter};
    LLVMValueRef catchPad = LLVMBuildCatchPad(builder, catchSwitch, catchArguments, 1, "panic.catch");
    if (catchSwitch == nullptr || catchPad == nullptr)
    {
        return false;
    }
    LLVMValueRef panicExitArguments[] = {LLVMConstInt(i32Type, 142, 0)};
    LLVMValueRef bundleArguments[] = {catchPad};
    LLVMOperandBundleRef bundle = LLVMCreateOperandBundle("funclet", 7, bundleArguments, 1);
    LLVMOperandBundleRef bundles[] = {bundle};
    if (mainArguments.cleanup != nullptr)
    {
        LLVMValueRef cleanupArgs[] = {mainArguments.allocation, mainArguments.snapshot, mainArguments.count};
        LLVMBuildCallWithOperandBundles(builder, mainArguments.cleanupType, mainArguments.cleanup, cleanupArgs, 3,
                                        bundles, 1, "");
    }
    LLVMBuildCallWithOperandBundles(builder, exitProcessType, exitProcess, panicExitArguments, 1, bundles, 1, "");
    LLVMDisposeOperandBundle(bundle);
    LLVMBuildUnreachable(builder);

    LLVMPositionBuilderAtEnd(builder, initFailed);
    LLVMValueRef failureArguments[1] = {LLVMConstInt(i32Type, 253, 0)};
    LLVMBuildCall2(builder, exitProcessType, exitProcess, failureArguments, 1, "");
    LLVMBuildUnreachable(builder);
    return true;
}

// CR2: the process exit hook that an entry started by the C runtime installs. The first requested exit calls the
//     C runtime's `exit`, which runs the exit handlers, the C++ global destructors and the terminators once and then
//     ends the process. Once termination has begun (a first requested exit, or `main` returning to the C runtime),
//     a further request ends the process with ExitProcess, so no handler runs twice and `exit` is never re-entered.
LLVMValueRef buildCrtProcessExit(LLVMContextRef context, LLVMModuleRef module, LLVMValueRef exitProcess,
                                 LLVMTypeRef exitProcessType, LLVMValueRef& terminating)
{
    LLVMTypeRef voidType = LLVMVoidTypeInContext(context);
    LLVMTypeRef i8Type = LLVMInt8TypeInContext(context);
    LLVMTypeRef i32Type = LLVMInt32TypeInContext(context);
    LLVMTypeRef exitType = functionType(voidType, {i32Type});
    LLVMValueRef crtExit = findOrDeclare(module, "exit", exitType);
    terminating = LLVMAddGlobal(module, i8Type, "nsc_crt_terminating");
    LLVMValueRef function = LLVMAddFunction(module, "nsc_crt_process_exit", exitType);
    if (crtExit == nullptr || terminating == nullptr || function == nullptr)
    {
        return nullptr;
    }
    LLVMSetInitializer(terminating, LLVMConstInt(i8Type, 0, 0));
    LLVMSetLinkage(terminating, LLVMInternalLinkage);
    LLVMSetLinkage(function, LLVMInternalLinkage);
    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, function, "entry");
    LLVMBasicBlockRef normal = LLVMAppendBasicBlockInContext(context, function, "normal");
    LLVMBasicBlockRef again = LLVMAppendBasicBlockInContext(context, function, "again");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, entry);
    LLVMValueRef state = LLVMBuildLoad2(builder, i8Type, terminating, "terminating");
    LLVMValueRef started = LLVMBuildICmp(builder, LLVMIntNE, state, LLVMConstInt(i8Type, 0, 0), "started");
    LLVMBuildCondBr(builder, started, again, normal);
    LLVMValueRef arguments[1] = {LLVMGetParam(function, 0)};
    LLVMPositionBuilderAtEnd(builder, normal);
    LLVMBuildStore(builder, LLVMConstInt(i8Type, 1, 0), terminating);
    LLVMBuildCall2(builder, exitType, crtExit, arguments, 1, "");
    LLVMBuildUnreachable(builder);
    LLVMPositionBuilderAtEnd(builder, again);
    LLVMBuildCall2(builder, exitProcessType, exitProcess, arguments, 1, "");
    LLVMBuildUnreachable(builder);
    LLVMDisposeBuilder(builder);
    return function;
}

// EN: T15. `startSymbol` is `__nativesharp_start` (the PE entry, which ends the process with the result) or
//     `main` (called by the C runtime startup, which returns the result so the C runtime runs the exit
//     handlers and the C++ global destructors). Panics and a failed EH initialization end the process in both.
// ES: T15. `startSymbol` es `__nativesharp_start` (la entrada del PE, que termina el proceso con el resultado) o
//     `main` (llamado por el arranque del runtime de C, que devuelve el resultado para que el runtime de C
//     ejecute los manejadores de salida y los destructores globales C++). Un panic o un fallo al inicializar
//     las excepciones terminan el proceso en ambos.
bool buildStart(LLVMContextRef context, LLVMModuleRef module, LLVMValueRef exitProcess, LLVMTypeRef exitProcessType,
                LLVMValueRef ehInit, LLVMTypeRef ehInitType, LLVMValueRef panicEhFilter, std::string_view mainSymbol,
                bool passArguments, std::string_view startSymbol = "__nativesharp_start", bool returnsResult = false)
{
    LLVMTypeRef voidType = LLVMVoidTypeInContext(context);
    LLVMTypeRef i32Type = LLVMInt32TypeInContext(context);
    LLVMTypeRef pointerType = LLVMPointerTypeInContext(context, 0);
    LLVMTypeRef mainType = passArguments ? functionType(i32Type, {pointerType}) : functionType(i32Type, {});
    LLVMValueRef mainFunction = LLVMGetNamedFunction(module, std::string(mainSymbol).c_str());
    if (mainFunction == nullptr)
    {
        mainFunction = LLVMAddFunction(module, std::string(mainSymbol).c_str(), mainType);
    }
    LLVMTypeRef startType = functionType(returnsResult ? i32Type : voidType, {});
    LLVMValueRef start = LLVMAddFunction(module, std::string(startSymbol).c_str(), startType);
    LLVMTypeRef personalityType = LLVMFunctionType(i32Type, nullptr, 0, 1);
    LLVMValueRef personality = LLVMGetNamedFunction(module, "__C_specific_handler");
    if (personality == nullptr)
    {
        personality = LLVMAddFunction(module, "__C_specific_handler", personalityType);
    }
    if (mainFunction == nullptr || start == nullptr || personality == nullptr || panicEhFilter == nullptr)
    {
        return false;
    }

    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, start, "entry");
    LLVMBasicBlockRef runMain = LLVMAppendBasicBlockInContext(context, start, "run_main");
    LLVMBasicBlockRef mainReturned = LLVMAppendBasicBlockInContext(context, start, "main_returned");
    LLVMBasicBlockRef panicUnwind = LLVMAppendBasicBlockInContext(context, start, "panic_unwind");
    LLVMBasicBlockRef initFailed = LLVMAppendBasicBlockInContext(context, start, "eh_init_failed");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, entry);

    LLVMValueRef initialized = LLVMBuildCall2(builder, ehInitType, ehInit, nullptr, 0, "eh_initialized");
    LLVMValueRef initOk = LLVMBuildICmp(builder, LLVMIntNE, initialized, LLVMConstInt(i32Type, 0, 0), "eh_init_ok");
    LLVMBuildCondBr(builder, initOk, runMain, initFailed);

    LLVMPositionBuilderAtEnd(builder, runMain);
    LLVMSetPersonalityFn(start, personality);
    // CR2: `main` called by the C runtime installs the C runtime's termination as the process exit hook.
    LLVMValueRef terminating = nullptr;
    if (returnsResult)
    {
        LLVMValueRef crtProcessExit = buildCrtProcessExit(context, module, exitProcess, exitProcessType, terminating);
        LLVMTypeRef installType = functionType(voidType, {pointerType});
        LLVMValueRef install = findOrDeclare(module, "__nativesharp_process_exit_install", installType);
        if (crtProcessExit == nullptr || install == nullptr)
        {
            LLVMDisposeBuilder(builder);
            return false;
        }
        LLVMValueRef installArguments[1] = {crtProcessExit};
        LLVMBuildCall2(builder, installType, install, installArguments, 1, "");
        // SL1: the exit handlers registered from here on go to the C runtime's `atexit`, so its `exit` runs them
        //     once together with the C++ library's static destructors.
        LLVMTypeRef atExitType = functionType(i32Type, {pointerType});
        LLVMValueRef crtAtExit = findOrDeclare(module, "atexit", atExitType);
        LLVMValueRef atExitInstall = findOrDeclare(module, "__nativesharp_at_exit_install", installType);
        if (crtAtExit == nullptr || atExitInstall == nullptr)
        {
            LLVMDisposeBuilder(builder);
            return false;
        }
        LLVMValueRef atExitArguments[1] = {crtAtExit};
        LLVMBuildCall2(builder, installType, atExitInstall, atExitArguments, 1, "");
    }
    MainArgumentsState mainArguments;
    if (passArguments && !buildMainArguments(context, module, builder, start, initFailed, mainArguments))
    {
        LLVMDisposeBuilder(builder);
        return false;
    }
    LLVMValueRef mainArgs[] = {mainArguments.value};
    LLVMValueRef result = LLVMBuildInvoke2(builder, mainType, mainFunction, passArguments ? mainArgs : nullptr,
                                           passArguments ? 1U : 0U, mainReturned, panicUnwind, "result");

    LLVMPositionBuilderAtEnd(builder, mainReturned);
    if (passArguments)
    {
        LLVMValueRef cleanupArgs[] = {mainArguments.allocation, mainArguments.snapshot, mainArguments.count};
        LLVMBuildCall2(builder, mainArguments.cleanupType, mainArguments.cleanup, cleanupArgs, 3, "");
    }
    // EN: L-103. Returning from `main` is a requested exit, and an exit destroys the objects with thread
    //     storage duration of the calling thread BEFORE any object with static storage duration
    //     ([support.start.term], [basic.start.term]). This is the only point that holds for both entry shapes:
    //     the result is about to be handed to the C runtime, whose termination runs the static destructors and
    //     the handlers of `atexit`, or to `__nativesharp_environment_exit`, which runs the image's own.
    // ES: L-103. Volver de `main` es una salida solicitada, y una salida destruye los objetos de duracion por
    //     hilo del hilo que la pide ANTES de cualquier objeto de duracion estatica. Este es el unico punto que
    //     vale para las dos formas de entrada: el resultado esta a punto de pasar al runtime de C, cuya
    //     terminacion ejecuta los destructores estaticos, o a `__nativesharp_environment_exit`.
    LLVMTypeRef runThreadType = functionType(voidType, {});
    LLVMValueRef runThreadAtExit = findOrDeclare(module, "__nativesharp_thread_at_exit_run", runThreadType);
    if (runThreadAtExit == nullptr)
    {
        LLVMDisposeBuilder(builder);
        return false;
    }
    LLVMBuildCall2(builder, runThreadType, runThreadAtExit, nullptr, 0, "");
    if (returnsResult)
    {
        // CR2: returning hands termination to the C runtime; a later requested exit must not start it again.
        LLVMBuildStore(builder, LLVMConstInt(LLVMInt8TypeInContext(context), 1, 0), terminating);
        LLVMBuildRet(builder, result);
    }
    else
    {
        // SL1: the result ends the process as a requested exit does, which runs the image's exit handlers.
        LLVMValueRef environmentExit = findOrDeclare(module, "__nativesharp_environment_exit", exitProcessType);
        if (environmentExit == nullptr)
        {
            LLVMDisposeBuilder(builder);
            return false;
        }
        LLVMValueRef arguments[1] = {result};
        LLVMBuildCall2(builder, exitProcessType, environmentExit, arguments, 1, "");
        LLVMBuildUnreachable(builder);
    }

    if (!buildStartFailurePaths(context, builder, start, panicUnwind, initFailed, panicEhFilter, exitProcess,
                                exitProcessType, i32Type, mainArguments))
    {
        LLVMDisposeBuilder(builder);
        return false;
    }

    LLVMDisposeBuilder(builder);
    return true;
}

// SHR-022 -- LA UNICA SALIDA DE CONSOLA, parametrizada.
//
// Antes era `__nativesharp_console_writeline(ptr)`: salida estandar siempre, salto de linea
// siempre. Console tenia UN metodo y un compilador sin stderr no puede emitir diagnosticos.
//
// Ahora toma una mascara de dos bits y cubre las cuatro combinaciones:
//
//     bit 0 = anadir "\r\n" al final
//     bit 1 = escribir por ERROR estandar (-12) en vez de por salida estandar (-11)
//
// POR QUE UNA FUNCION Y NO CUATRO. Las cuatro hacen exactamente lo mismo salvo el numero que le
// pasan a GetStdHandle y si escriben dos bytes mas. Cuatro copias de la misma llamada a WriteFile
// es la duplicacion que este arbol lleva una decada de commits quitando; y ademas la mascara la
// fija el NOMBRE DEL METODO en compilacion, asi que llega aqui como constante y el optimizador
// pliega las dos comparaciones sin dejar rama.
//
// EL HANDLE SE PIDE UNA SOLA VEZ. La version anterior llamaba a GetStdHandle dos veces --una para
// el texto y otra para el salto de linea-- y eran dos llamadas al sistema por cada WriteLine.
void buildConsoleWriteNewline(LLVMBuilderRef builder, LLVMBasicBlockRef newlineCheck, LLVMBasicBlockRef writeNewline,
                              LLVMBasicBlockRef done, LLVMValueRef mode, LLVMValueRef handle, LLVMValueRef writeFile,
                              LLVMTypeRef writeFileType, LLVMTypeRef i32Type, LLVMTypeRef pointerType)
{
    LLVMPositionBuilderAtEnd(builder, newlineCheck);
    LLVMValueRef newlineBit = LLVMBuildAnd(builder, mode, LLVMConstInt(i32Type, 1, 0), "newline_bit");
    LLVMValueRef wantNewline =
        LLVMBuildICmp(builder, LLVMIntNE, newlineBit, LLVMConstInt(i32Type, 0, 0), "want_newline");
    LLVMBuildCondBr(builder, wantNewline, writeNewline, done);

    LLVMPositionBuilderAtEnd(builder, writeNewline);
    LLVMValueRef newline = LLVMBuildGlobalStringPtr(builder, "\r\n", "core_newline");
    LLVMValueRef newlineWrittenSlot = LLVMBuildAlloca(builder, i32Type, "newline_written_slot");
    LLVMBuildStore(builder, LLVMConstInt(i32Type, 0, 0), newlineWrittenSlot);
    LLVMValueRef newlineArguments[5] = {handle, newline, LLVMConstInt(i32Type, 2, 0), newlineWrittenSlot,
                                        LLVMConstNull(pointerType)};
    LLVMBuildCall2(builder, writeFileType, writeFile, newlineArguments, 5, "");
    LLVMBuildBr(builder, done);

    LLVMPositionBuilderAtEnd(builder, done);
    LLVMBuildRetVoid(builder);
}

bool buildConsoleWrite(LLVMContextRef context, LLVMModuleRef module, LLVMValueRef getStdHandle,
                       LLVMTypeRef getStdHandleType, LLVMValueRef writeFile, LLVMTypeRef writeFileType)
{
    LLVMTypeRef voidType = LLVMVoidTypeInContext(context);
    LLVMTypeRef i8Type = LLVMInt8TypeInContext(context);
    LLVMTypeRef i32Type = LLVMInt32TypeInContext(context);
    LLVMTypeRef i64Type = LLVMInt64TypeInContext(context);
    LLVMTypeRef pointerType = LLVMPointerTypeInContext(context, 0);
    LLVMTypeRef type = functionType(voidType, {pointerType, i32Type});
    LLVMValueRef function = LLVMAddFunction(module, "__nativesharp_console_write", type);
    if (function == nullptr)
    {
        return false;
    }

    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, function, "entry");
    LLVMBasicBlockRef haveString = LLVMAppendBasicBlockInContext(context, function, "have_string");
    LLVMBasicBlockRef newlineCheck = LLVMAppendBasicBlockInContext(context, function, "newline_check");
    LLVMBasicBlockRef writeNewline = LLVMAppendBasicBlockInContext(context, function, "write_newline");
    LLVMBasicBlockRef done = LLVMAppendBasicBlockInContext(context, function, "done");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, entry);

    LLVMValueRef text = LLVMGetParam(function, 0);
    LLVMValueRef mode = LLVMGetParam(function, 1);

    // STD_OUTPUT_HANDLE = -11 (0xfffffff5), STD_ERROR_HANDLE = -12 (0xfffffff4).
    LLVMValueRef errorBit = LLVMBuildAnd(builder, mode, LLVMConstInt(i32Type, 2, 0), "error_bit");
    LLVMValueRef useError = LLVMBuildICmp(builder, LLVMIntNE, errorBit, LLVMConstInt(i32Type, 0, 0), "use_stderr");
    LLVMValueRef handleCode = LLVMBuildSelect(builder, useError, LLVMConstInt(i32Type, 0xfffffff4ULL, 0),
                                              LLVMConstInt(i32Type, 0xfffffff5ULL, 0), "std_handle_code");
    LLVMValueRef handleArguments[] = {handleCode};
    LLVMValueRef handle = LLVMBuildCall2(builder, getStdHandleType, getStdHandle, handleArguments, 1, "std_handle");

    // Un `string` nulo no es un error: escribe la linea vacia, igual que antes.
    LLVMValueRef isNull = LLVMBuildICmp(builder, LLVMIntEQ, text, LLVMConstNull(pointerType), "text_is_null");
    LLVMBuildCondBr(builder, isNull, newlineCheck, haveString);

    // El string nativo es longitud i64 en el offset 0 y los bytes justo detras, en el 8. WriteFile
    // toma un contador de bytes explicito, asi que no hace falta terminador nulo ni copia.
    LLVMPositionBuilderAtEnd(builder, haveString);
    LLVMValueRef length64 = LLVMBuildLoad2(builder, i64Type, text, "length64");
    LLVMValueRef length32 = LLVMBuildTrunc(builder, length64, i32Type, "length32");
    LLVMValueRef dataOffset = LLVMConstInt(i64Type, 8, 0);
    LLVMValueRef dataIndices[] = {dataOffset};
    LLVMValueRef data = LLVMBuildGEP2(builder, i8Type, text, dataIndices, 1, "string_data");
    LLVMValueRef writtenSlot = LLVMBuildAlloca(builder, i32Type, "written_slot");
    LLVMBuildStore(builder, LLVMConstInt(i32Type, 0, 0), writtenSlot);
    LLVMValueRef writeArguments[5] = {handle, data, length32, writtenSlot, LLVMConstNull(pointerType)};
    LLVMBuildCall2(builder, writeFileType, writeFile, writeArguments, 5, "");
    LLVMBuildBr(builder, newlineCheck);

    buildConsoleWriteNewline(builder, newlineCheck, writeNewline, done, mode, handle, writeFile, writeFileType, i32Type,
                             pointerType);
    LLVMDisposeBuilder(builder);
    return true;
}

// A blocking ReadLine must not hold up a replacement standard input. Only concurrent
// ReadLine calls on the same handle wait for one another. Each owner links a two-pointer
// node from its stack while the call is active. Nothing survives handle closure/reuse.
// Raw Win32 reads can be interleaved between calls, but require caller synchronization
// if issued concurrently (including reads through a duplicate of the same file handle).
LLVMValueRef buildConsoleInputGuard(RuntimeModuleState& state)
{
    const auto ptr = state.pointerType;
    const auto i64 = state.i64Type;
    const auto i32 = state.i32Type;
    const auto context = state.context;
    const auto lock = LLVMAddGlobal(state.module, i64, "nsc_console_lock");
    const auto changed = LLVMAddGlobal(state.module, i64, "nsc_console_changed");
    const auto head = LLVMAddGlobal(state.module, ptr, "nsc_console_readers");
    for (const auto global : {lock, changed, head})
    {
        LLVMSetLinkage(global, LLVMInternalLinkage);
        LLVMSetAlignment(global, 8U);
    }
    LLVMSetInitializer(lock, LLVMConstNull(i64));
    LLVMSetInitializer(changed, LLVMConstNull(i64));
    LLVMSetInitializer(head, LLVMConstNull(ptr));
    const auto type = functionType(state.voidType, {ptr, ptr, LLVMInt1TypeInContext(context)});
    const auto function = LLVMAddFunction(state.module, "nsc_console_guard", type);
    LLVMSetLinkage(function, LLVMInternalLinkage);
    const auto input = LLVMGetParam(function, 0);
    const auto node = LLVMGetParam(function, 1);
    const auto entering = LLVMGetParam(function, 2);
    const auto block = [&](const char* name)
    {
        return LLVMAppendBasicBlockInContext(context, function, name);
    };
    const auto entry = block("entry");
    const auto scan = block("scan");
    const auto compare = block("compare");
    const auto matched = block("matched");
    const auto wait = block("wait");
    const auto missing = block("missing");
    const auto insert = block("insert");
    const auto remove = block("remove");
    const auto done = block("done");
    const auto b = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(b, entry);
    LLVMValueRef guard[] = {lock};
    LLVMBuildCall2(b, state.acquireSRWLockExclusiveType, state.acquireSRWLockExclusive, guard, 1, "");
    LLVMBuildBr(b, scan);

    LLVMPositionBuilderAtEnd(b, scan);
    const auto link = LLVMBuildPhi(b, ptr, "link");
    const auto current = LLVMBuildLoad2(b, ptr, link, "current");
    LLVMBuildCondBr(b, LLVMBuildICmp(b, LLVMIntEQ, current, LLVMConstNull(ptr), "end"), missing, compare);
    LLVMPositionBuilderAtEnd(b, compare);
    const auto key = LLVMBuildLoad2(b, ptr, current, "key");
    const auto nextLink = entryByteOffset(context, b, current, LLVMConstInt(i64, 8, 0), "next_link");
    LLVMBuildCondBr(b, LLVMBuildICmp(b, LLVMIntEQ, key, input, "same_input"), matched, scan);
    LLVMPositionBuilderAtEnd(b, matched);
    LLVMBuildCondBr(b, entering, wait, remove);
    LLVMPositionBuilderAtEnd(b, wait);
    LLVMValueRef sleep[] = {changed, lock, LLVMConstInt(i32, 0xffffffffULL, 0), LLVMConstNull(i32)};
    LLVMBuildCall2(b, state.sleepConditionVariableSRWType, state.sleepConditionVariableSRW, sleep, 4, "");
    LLVMBuildBr(b, scan);
    LLVMValueRef links[] = {head, nextLink, head};
    LLVMBasicBlockRef from[] = {entry, compare, wait};
    LLVMAddIncoming(link, links, from, 3);

    LLVMPositionBuilderAtEnd(b, missing);
    LLVMBuildCondBr(b, entering, insert, done);
    LLVMPositionBuilderAtEnd(b, insert);
    LLVMBuildStore(b, input, node);
    LLVMBuildStore(b, LLVMConstNull(ptr), entryByteOffset(context, b, node, LLVMConstInt(i64, 8, 0), "next"));
    LLVMBuildStore(b, node, link);
    LLVMBuildBr(b, done);
    LLVMPositionBuilderAtEnd(b, remove);
    LLVMBuildStore(b, LLVMBuildLoad2(b, ptr, nextLink, "successor"), link);
    LLVMValueRef wake[] = {changed};
    LLVMBuildCall2(b, state.wakeAllConditionVariableType, state.wakeAllConditionVariable, wake, 1, "");
    LLVMBuildBr(b, done);
    LLVMPositionBuilderAtEnd(b, done);
    LLVMBuildCall2(b, state.releaseSRWLockExclusiveType, state.releaseSRWLockExclusive, guard, 1, "");
    LLVMBuildRetVoid(b);
    LLVMDisposeBuilder(b);
    return function;
}

// Find how many bytes can be consumed without hiding a following line from
// StandardInput.TryRead, an inherited handle or another raw Win32 reader. The scratch
// area is the unused tail of this line's buffer. Only the subsequent ReadFile on the
// borrowed input commits bytes. A failed/empty preview falls back to the original
// one-byte operation, which handles blocking, EOF and errors exactly as before.
LLVMValueRef buildConsoleReadLimit(RuntimeModuleState& state)
{
    const auto context = state.context;
    const auto ptr = state.pointerType;
    const auto i8 = LLVMInt8TypeInContext(context);
    const auto i32 = state.i32Type;
    const auto i64 = state.i64Type;
    const auto zero = LLVMConstNull(i32);
    const auto one = LLVMConstInt(i32, 1, 0);
    const auto null = LLVMConstNull(ptr);
    const auto peekType = functionType(i32, {ptr, ptr, i32, ptr, ptr, ptr});
    const auto peek = findOrDeclare(state.module, "PeekNamedPipe", peekType);
    const auto reopenType = functionType(ptr, {ptr, i32, i32, i32});
    const auto reopen = findOrDeclare(state.module, "ReOpenFile", reopenType);
    const auto seekType = functionType(i32, {ptr, i64, ptr, i32});
    const auto seek = findOrDeclare(state.module, "SetFilePointerEx", seekType);
    const auto type = functionType(i32, {ptr, i32, ptr, ptr, i64, i64});
    const auto function = LLVMAddFunction(state.module, "nsc_console_read_limit", type);
    LLVMSetLinkage(function, LLVMInternalLinkage);
    const auto input = LLVMGetParam(function, 0);
    const auto kind = LLVMGetParam(function, 1);
    const auto previewSlot = LLVMGetParam(function, 2);
    const auto buffer = LLVMGetParam(function, 3);
    const auto room = LLVMGetParam(function, 4);
    const auto count = LLVMGetParam(function, 5);
    const auto block = [&](const char* name)
    {
        return LLVMAppendBasicBlockInContext(context, function, name);
    };
    const auto entry = block("entry");
    const auto pipe = block("pipe");
    const auto disk = block("disk");
    const auto open = block("open");
    const auto opened = block("opened");
    const auto position = block("position");
    const auto align = block("align");
    const auto preview = block("preview");
    const auto available = block("available");
    const auto scan = block("scan");
    const auto found = block("found");
    const auto single = block("single");
    const auto b = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(b, entry);
    const auto seen = LLVMBuildAlloca(b, i32, "seen");
    const auto cursor = LLVMBuildAlloca(b, i64, "cursor");
    const auto limit = LLVMConstInt(i64, 4096, 0);
    const auto size = LLVMBuildTrunc(
        b, LLVMBuildSelect(b, LLVMBuildICmp(b, LLVMIntULT, room, limit, "short_buffer"), room, limit, "chunk"), i32,
        "size");
    const auto dispatch = LLVMBuildSwitch(b, kind, single, 2);
    LLVMAddCase(dispatch, LLVMConstInt(i32, 3, 0), pipe);
    LLVMAddCase(dispatch, one, disk);

    LLVMPositionBuilderAtEnd(b, pipe);
    LLVMValueRef peekArgs[] = {input, buffer, size, seen, null, null};
    const auto peeked = LLVMBuildCall2(b, peekType, peek, peekArgs, 6, "peeked");
    LLVMBuildCondBr(b, LLVMBuildICmp(b, LLVMIntNE, peeked, zero, "valid_peek"), available, single);

    // Avoid a second open on short lines. ReOpenFile gives a distinct file position
    // (DuplicateHandle would share it). A writer or incompatible sharing mode disables
    // lookahead. Never seek backwards on stdin, even if an I/O error occurs.
    LLVMPositionBuilderAtEnd(b, disk);
    LLVMBuildCondBr(b, LLVMBuildICmp(b, LLVMIntEQ, count, LLVMConstInt(i64, 16, 0), "open_once"), open, opened);
    LLVMPositionBuilderAtEnd(b, open);
    LLVMValueRef openArgs[] = {input, LLVMConstInt(i32, 0x80000000ULL, 0), LLVMConstInt(i32, 5, 0), zero};
    const auto handle = LLVMBuildCall2(b, reopenType, reopen, openArgs, 4, "independent");
    const auto invalid = LLVMBuildIntToPtr(b, LLVMConstInt(i64, ~std::uint64_t{0}, 0), ptr, "invalid");
    LLVMBuildStore(
        b, LLVMBuildSelect(b, LLVMBuildICmp(b, LLVMIntEQ, handle, invalid, "failed"), null, handle, "preview_handle"),
        previewSlot);
    LLVMBuildBr(b, opened);
    LLVMPositionBuilderAtEnd(b, opened);
    const auto file = LLVMBuildLoad2(b, ptr, previewSlot, "file");
    LLVMBuildCondBr(b, LLVMBuildICmp(b, LLVMIntNE, file, null, "can_preview"), position, single);
    LLVMPositionBuilderAtEnd(b, position);
    LLVMValueRef query[] = {input, LLVMConstNull(i64), cursor, one};
    const auto queried = LLVMBuildCall2(b, seekType, seek, query, 4, "queried");
    LLVMBuildCondBr(b, LLVMBuildICmp(b, LLVMIntNE, queried, zero, "has_position"), align, single);
    LLVMPositionBuilderAtEnd(b, align);
    LLVMValueRef move[] = {file, LLVMBuildLoad2(b, i64, cursor, "offset"), null, zero};
    const auto aligned = LLVMBuildCall2(b, seekType, seek, move, 4, "aligned");
    LLVMBuildCondBr(b, LLVMBuildICmp(b, LLVMIntNE, aligned, zero, "positioned"), preview, single);
    LLVMPositionBuilderAtEnd(b, preview);
    LLVMValueRef readArgs[] = {file, buffer, size, seen, null};
    const auto ok = LLVMBuildCall2(b, state.readFileType, state.readFile, readArgs, 5, "ok");
    LLVMBuildCondBr(b, LLVMBuildICmp(b, LLVMIntNE, ok, zero, "read_preview"), available, single);

    LLVMPositionBuilderAtEnd(b, available);
    const auto bytes = LLVMBuildLoad2(b, i32, seen, "bytes");
    LLVMBuildCondBr(b, LLVMBuildICmp(b, LLVMIntNE, bytes, zero, "nonempty"), scan, single);
    LLVMPositionBuilderAtEnd(b, scan);
    const auto index = LLVMBuildPhi(b, i32, "index");
    const auto address = entryByteOffset(context, b, buffer, index, "address");
    const auto value = LLVMBuildLoad2(b, i8, address, "byte");
    const auto lf = LLVMBuildICmp(b, LLVMIntEQ, value, LLVMConstInt(i8, 10, 0), "lf");
    const auto next = LLVMBuildAdd(b, index, one, "next");
    const auto end = LLVMBuildICmp(b, LLVMIntEQ, next, bytes, "end");
    LLVMBuildCondBr(b, LLVMBuildOr(b, lf, end, "stop"), found, scan);
    LLVMValueRef indices[] = {zero, next};
    LLVMBasicBlockRef predecessors[] = {available, scan};
    LLVMAddIncoming(index, indices, predecessors, 2);
    LLVMPositionBuilderAtEnd(b, found);
    LLVMBuildRet(b, next);
    LLVMPositionBuilderAtEnd(b, single);
    LLVMBuildRet(b, one);
    LLVMDisposeBuilder(b);
    return function;
}

void buildConsoleReadLineAllocation(LLVMBuilderRef builder, LLVMValueRef function, LLVMValueRef getProcessHeap,
                                    LLVMTypeRef getProcessHeapType, LLVMValueRef heapAlloc, LLVMTypeRef heapAllocType,
                                    LLVMTypeRef pointerType, LLVMTypeRef i32Type, LLVMTypeRef i64Type,
                                    LLVMBasicBlockRef allocated, LLVMBasicBlockRef loop, LLVMBasicBlockRef fail,
                                    LLVMValueRef& status, LLVMValueRef& bufferSlot, LLVMValueRef& capacitySlot,
                                    LLVMValueRef& countSlot, LLVMValueRef& bytesReadSlot, LLVMValueRef& heap)
{
    status = LLVMGetParam(function, 0);
    bufferSlot = LLVMBuildAlloca(builder, pointerType, "buffer_slot");
    capacitySlot = LLVMBuildAlloca(builder, i64Type, "capacity_slot");
    countSlot = LLVMBuildAlloca(builder, i64Type, "count_slot");
    bytesReadSlot = LLVMBuildAlloca(builder, i32Type, "bytes_read_slot");
    LLVMBuildStore(builder, LLVMConstNull(pointerType), bufferSlot);
    heap = LLVMBuildCall2(builder, getProcessHeapType, getProcessHeap, nullptr, 0, "heap");
    LLVMValueRef initialCapacity = LLVMConstInt(i64Type, 256, 0);
    LLVMValueRef allocationSize =
        LLVMBuildAdd(builder, initialCapacity, LLVMConstInt(i64Type, 8, 0), "allocation_size");
    LLVMValueRef allocationArguments[] = {heap, LLVMConstInt(i32Type, 0, 0), allocationSize};
    LLVMValueRef buffer = LLVMBuildCall2(builder, heapAllocType, heapAlloc, allocationArguments, 3, "buffer");
    LLVMValueRef allocationFailed =
        LLVMBuildICmp(builder, LLVMIntEQ, buffer, LLVMConstNull(pointerType), "allocation_failed");
    LLVMBuildCondBr(builder, allocationFailed, fail, allocated);

    LLVMPositionBuilderAtEnd(builder, allocated);
    LLVMBuildStore(builder, buffer, bufferSlot);
    LLVMBuildStore(builder, initialCapacity, capacitySlot);
    LLVMBuildStore(builder, LLVMConstInt(i64Type, 0, 0), countSlot);
    LLVMBuildBr(builder, loop);
}

void buildConsoleReadLineRead(LLVMBuilderRef builder, RuntimeModuleState& state, LLVMValueRef readLimit,
                              LLVMTypeRef pointerType, LLVMTypeRef i8Type, LLVMTypeRef i32Type, LLVMTypeRef i64Type,
                              LLVMValueRef bufferSlot, LLVMValueRef capacitySlot, LLVMValueRef countSlot,
                              LLVMValueRef bytesReadSlot, LLVMValueRef input, LLVMBasicBlockRef loop,
                              LLVMBasicBlockRef read, LLVMBasicBlockRef readOk, LLVMBasicBlockRef readFailed,
                              LLVMBasicBlockRef haveByte, LLVMBasicBlockRef eof, LLVMBasicBlockRef eofEmpty,
                              LLVMBasicBlockRef finalize, LLVMBasicBlockRef fail)
{
    LLVMPositionBuilderAtEnd(builder, read);
    LLVMValueRef activeBuffer = LLVMBuildLoad2(builder, pointerType, bufferSlot, "active_buffer");
    LLVMValueRef activeCount = LLVMBuildLoad2(builder, i64Type, countSlot, "active_count");
    LLVMValueRef byteOffset = LLVMBuildAdd(builder, activeCount, LLVMConstInt(i64Type, 8, 0), "byte_offset");
    LLVMValueRef byteIndices[] = {byteOffset};
    LLVMValueRef byteAddress = LLVMBuildGEP2(builder, i8Type, activeBuffer, byteIndices, 1, "byte_address");
    LLVMBuildStore(builder, LLVMConstInt(i32Type, 0, 0), bytesReadSlot);
    const auto function = LLVMGetBasicBlockParent(read);
    const auto capacity = LLVMBuildLoad2(builder, i64Type, capacitySlot, "available_capacity");
    const auto room = LLVMBuildSub(builder, capacity, activeCount, "room");
    LLVMValueRef limitArgs[] = {input,      LLVMGetParam(function, 2), LLVMGetParam(function, 3), byteAddress, room,
                                activeCount};
    const auto requested =
        LLVMBuildCall2(builder, LLVMGlobalGetValueType(readLimit), readLimit, limitArgs, 6, "requested");
    LLVMValueRef readArguments[] = {input, byteAddress, requested, bytesReadSlot, LLVMConstNull(pointerType)};
    LLVMValueRef readResult =
        LLVMBuildCall2(builder, state.readFileType, state.readFile, readArguments, 5, "read_result");
    LLVMValueRef readSucceeded =
        LLVMBuildICmp(builder, LLVMIntNE, readResult, LLVMConstInt(i32Type, 0, 0), "read_succeeded");
    LLVMBuildCondBr(builder, readSucceeded, readOk, readFailed);

    LLVMPositionBuilderAtEnd(builder, readFailed);
    LLVMValueRef lastError =
        LLVMBuildCall2(builder, state.getLastErrorType, state.getLastError, nullptr, 0, "last_error");
    LLVMValueRef brokenPipe =
        LLVMBuildICmp(builder, LLVMIntEQ, lastError, LLVMConstInt(i32Type, 109, 0), "broken_pipe");
    LLVMBuildCondBr(builder, brokenPipe, eof, fail);

    LLVMPositionBuilderAtEnd(builder, readOk);
    LLVMValueRef bytesRead = LLVMBuildLoad2(builder, i32Type, bytesReadSlot, "bytes_read");
    LLVMValueRef isEof = LLVMBuildICmp(builder, LLVMIntEQ, bytesRead, LLVMConstInt(i32Type, 0, 0), "is_eof");
    LLVMBuildCondBr(builder, isEof, eof, haveByte);

    LLVMPositionBuilderAtEnd(builder, haveByte);
    // A short transfer advances by its actual byte count. A subsequent preview starts
    // from the new cursor. The only possible LF is the last byte of a complete request.
    const auto actual = LLVMBuildZExt(builder, bytesRead, i64Type, "actual");
    const auto last = LLVMBuildSub(builder, actual, LLVMConstInt(i64Type, 1, 0), "last");
    const auto address = entryByteOffset(state.context, builder, byteAddress, last, "last_address");
    const auto byte = LLVMBuildLoad2(builder, i8Type, address, "byte");
    const auto isNewline = LLVMBuildICmp(builder, LLVMIntEQ, byte, LLVMConstInt(i8Type, 10, 0), "is_newline");
    const auto consumed = LLVMBuildSelect(builder, isNewline, last, actual, "consumed");
    LLVMBuildStore(builder, LLVMBuildAdd(builder, activeCount, consumed, "next_count"), countSlot);
    LLVMBuildCondBr(builder, isNewline, finalize, loop);

    LLVMPositionBuilderAtEnd(builder, eof);
    LLVMValueRef eofCount = LLVMBuildLoad2(builder, i64Type, countSlot, "eof_count");
    LLVMValueRef noData = LLVMBuildICmp(builder, LLVMIntEQ, eofCount, LLVMConstInt(i64Type, 0, 0), "no_data");
    LLVMBuildCondBr(builder, noData, eofEmpty, finalize);
}

void buildConsoleReadLineLoop(LLVMBuilderRef builder, LLVMValueRef heapReAlloc, LLVMTypeRef heapReAllocType,
                              RuntimeModuleState& state, LLVMValueRef readLimit, LLVMTypeRef pointerType,
                              LLVMTypeRef i8Type, LLVMTypeRef i32Type, LLVMTypeRef i64Type, LLVMValueRef bufferSlot,
                              LLVMValueRef capacitySlot, LLVMValueRef countSlot, LLVMValueRef bytesReadSlot,
                              LLVMValueRef heap, LLVMValueRef input, LLVMBasicBlockRef loop, LLVMBasicBlockRef grow,
                              LLVMBasicBlockRef grown, LLVMBasicBlockRef read, LLVMBasicBlockRef readOk,
                              LLVMBasicBlockRef readFailed, LLVMBasicBlockRef haveByte, LLVMBasicBlockRef eof,
                              LLVMBasicBlockRef eofEmpty, LLVMBasicBlockRef finalize, LLVMBasicBlockRef fail)
{
    LLVMPositionBuilderAtEnd(builder, loop);
    LLVMValueRef count = LLVMBuildLoad2(builder, i64Type, countSlot, "count");
    LLVMValueRef capacity = LLVMBuildLoad2(builder, i64Type, capacitySlot, "capacity");
    LLVMValueRef full = LLVMBuildICmp(builder, LLVMIntEQ, count, capacity, "full");
    LLVMBuildCondBr(builder, full, grow, read);

    LLVMPositionBuilderAtEnd(builder, grow);
    const auto resize = LLVMAppendBasicBlockInContext(state.context, LLVMGetBasicBlockParent(grow), "resize");
    const auto tooLarge =
        LLVMBuildICmp(builder, LLVMIntUGE, capacity, LLVMConstInt(i64Type, std::uint64_t{1} << 62, 0), "too_large");
    LLVMBuildCondBr(builder, tooLarge, fail, resize);
    LLVMPositionBuilderAtEnd(builder, resize);
    LLVMValueRef oldBuffer = LLVMBuildLoad2(builder, pointerType, bufferSlot, "old_buffer");
    LLVMValueRef newCapacity = LLVMBuildMul(builder, capacity, LLVMConstInt(i64Type, 2, 0), "new_capacity");
    LLVMValueRef newSize = LLVMBuildAdd(builder, newCapacity, LLVMConstInt(i64Type, 8, 0), "new_size");
    LLVMValueRef reallocationArguments[] = {heap, LLVMConstInt(i32Type, 0, 0), oldBuffer, newSize};
    LLVMValueRef newBuffer =
        LLVMBuildCall2(builder, heapReAllocType, heapReAlloc, reallocationArguments, 4, "new_buffer");
    LLVMValueRef growFailed = LLVMBuildICmp(builder, LLVMIntEQ, newBuffer, LLVMConstNull(pointerType), "grow_failed");
    LLVMBuildCondBr(builder, growFailed, fail, grown);

    LLVMPositionBuilderAtEnd(builder, grown);
    LLVMBuildStore(builder, newBuffer, bufferSlot);
    LLVMBuildStore(builder, newCapacity, capacitySlot);
    LLVMBuildBr(builder, read);

    buildConsoleReadLineRead(builder, state, readLimit, pointerType, i8Type, i32Type, i64Type, bufferSlot, capacitySlot,
                             countSlot, bytesReadSlot, input, loop, read, readOk, readFailed, haveByte, eof, eofEmpty,
                             finalize, fail);
}

void buildConsoleReadLineFinalization(LLVMContextRef context, LLVMBuilderRef builder, LLVMValueRef function,
                                      LLVMValueRef heapFree, LLVMTypeRef heapFreeType, LLVMTypeRef pointerType,
                                      LLVMTypeRef i8Type, LLVMTypeRef i32Type, LLVMTypeRef i64Type, LLVMValueRef status,
                                      LLVMValueRef bufferSlot, LLVMValueRef countSlot, LLVMValueRef heap,
                                      LLVMBasicBlockRef eofEmpty, LLVMBasicBlockRef finalize,
                                      LLVMBasicBlockRef finalizeNonEmpty, LLVMBasicBlockRef finish,
                                      LLVMBasicBlockRef fail)
{
    LLVMPositionBuilderAtEnd(builder, eofEmpty);
    LLVMValueRef eofBuffer = LLVMBuildLoad2(builder, pointerType, bufferSlot, "eof_buffer");
    LLVMValueRef eofFreeArguments[] = {heap, LLVMConstInt(i32Type, 0, 0), eofBuffer};
    LLVMBuildCall2(builder, heapFreeType, heapFree, eofFreeArguments, 3, "");
    LLVMBuildStore(builder, LLVMConstInt(i32Type, static_cast<std::uint64_t>(-1), 1), status);
    LLVMBuildRet(builder, LLVMConstNull(pointerType));

    LLVMPositionBuilderAtEnd(builder, finalize);
    LLVMValueRef finalCount = LLVMBuildLoad2(builder, i64Type, countSlot, "final_count");
    LLVMValueRef hasData = LLVMBuildICmp(builder, LLVMIntNE, finalCount, LLVMConstInt(i64Type, 0, 0), "has_data");
    LLVMBuildCondBr(builder, hasData, finalizeNonEmpty, finish);

    LLVMPositionBuilderAtEnd(builder, finalizeNonEmpty);
    LLVMValueRef finalBuffer = LLVMBuildLoad2(builder, pointerType, bufferSlot, "final_buffer");
    LLVMValueRef lastIndex = LLVMBuildSub(builder, finalCount, LLVMConstInt(i64Type, 1, 0), "last_index");
    LLVMValueRef lastOffset = LLVMBuildAdd(builder, lastIndex, LLVMConstInt(i64Type, 8, 0), "last_offset");
    LLVMValueRef lastIndices[] = {lastOffset};
    LLVMValueRef lastAddress = LLVMBuildGEP2(builder, i8Type, finalBuffer, lastIndices, 1, "last_address");
    LLVMValueRef lastByte = LLVMBuildLoad2(builder, i8Type, lastAddress, "last_byte");
    LLVMValueRef hasCr = LLVMBuildICmp(builder, LLVMIntEQ, lastByte, LLVMConstInt(i8Type, 13, 0), "has_cr");
    LLVMValueRef strippedCount =
        LLVMBuildSelect(builder, hasCr, LLVMBuildSub(builder, finalCount, LLVMConstInt(i64Type, 1, 0), "without_cr"),
                        finalCount, "stripped_count");
    LLVMBuildStore(builder, strippedCount, countSlot);
    LLVMBuildBr(builder, finish);

    LLVMPositionBuilderAtEnd(builder, finish);
    LLVMValueRef resultBuffer = LLVMBuildLoad2(builder, pointerType, bufferSlot, "result_buffer");
    LLVMValueRef resultCount = LLVMBuildLoad2(builder, i64Type, countSlot, "result_count");
    LLVMBuildStore(builder, resultCount, resultBuffer);
    LLVMBuildStore(builder, LLVMConstInt(i32Type, 0, 0), status);
    LLVMBuildRet(builder, resultBuffer);

    LLVMPositionBuilderAtEnd(builder, fail);
    LLVMValueRef failedBuffer = LLVMBuildLoad2(builder, pointerType, bufferSlot, "failed_buffer");
    LLVMValueRef hasFailedBuffer =
        LLVMBuildICmp(builder, LLVMIntNE, failedBuffer, LLVMConstNull(pointerType), "has_failed_buffer");
    LLVMBasicBlockRef freeFailed = LLVMAppendBasicBlockInContext(context, function, "free_failed");
    LLVMBasicBlockRef returnFailed = LLVMAppendBasicBlockInContext(context, function, "return_failed");
    LLVMBuildCondBr(builder, hasFailedBuffer, freeFailed, returnFailed);
    LLVMPositionBuilderAtEnd(builder, freeFailed);
    LLVMValueRef failureFreeArguments[] = {heap, LLVMConstInt(i32Type, 0, 0), failedBuffer};
    LLVMBuildCall2(builder, heapFreeType, heapFree, failureFreeArguments, 3, "");
    LLVMBuildBr(builder, returnFailed);
    LLVMPositionBuilderAtEnd(builder, returnFailed);
    LLVMBuildStore(builder, LLVMConstInt(i32Type, static_cast<std::uint64_t>(-3), 1), status);
    LLVMBuildRet(builder, LLVMConstNull(pointerType));
}

LLVMValueRef buildConsoleLineWorker(RuntimeModuleState& state, LLVMValueRef readLimit)
{
    const auto context = state.context;
    LLVMTypeRef pointerType = LLVMPointerTypeInContext(context, 0);
    LLVMTypeRef i8Type = LLVMInt8TypeInContext(context);
    LLVMTypeRef i32Type = LLVMInt32TypeInContext(context);
    LLVMTypeRef i64Type = LLVMInt64TypeInContext(context);
    LLVMTypeRef type = functionType(pointerType, {pointerType, pointerType, i32Type, pointerType});
    LLVMValueRef function = LLVMAddFunction(state.module, "nsc_console_line_worker", type);
    if (function == nullptr)
    {
        return nullptr;
    }
    LLVMSetLinkage(function, LLVMInternalLinkage);

    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, function, "entry");
    LLVMBasicBlockRef allocated = LLVMAppendBasicBlockInContext(context, function, "allocated");
    LLVMBasicBlockRef loop = LLVMAppendBasicBlockInContext(context, function, "loop");
    LLVMBasicBlockRef grow = LLVMAppendBasicBlockInContext(context, function, "grow");
    LLVMBasicBlockRef grown = LLVMAppendBasicBlockInContext(context, function, "grown");
    LLVMBasicBlockRef read = LLVMAppendBasicBlockInContext(context, function, "read");
    LLVMBasicBlockRef readOk = LLVMAppendBasicBlockInContext(context, function, "read_ok");
    LLVMBasicBlockRef readFailed = LLVMAppendBasicBlockInContext(context, function, "read_failed");
    LLVMBasicBlockRef haveByte = LLVMAppendBasicBlockInContext(context, function, "have_byte");
    LLVMBasicBlockRef eof = LLVMAppendBasicBlockInContext(context, function, "eof");
    LLVMBasicBlockRef eofEmpty = LLVMAppendBasicBlockInContext(context, function, "eof_empty");
    LLVMBasicBlockRef finalize = LLVMAppendBasicBlockInContext(context, function, "finalize");
    LLVMBasicBlockRef finalizeNonEmpty = LLVMAppendBasicBlockInContext(context, function, "finalize_nonempty");
    LLVMBasicBlockRef finish = LLVMAppendBasicBlockInContext(context, function, "finish");
    LLVMBasicBlockRef fail = LLVMAppendBasicBlockInContext(context, function, "fail");

    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, entry);
    LLVMValueRef status = nullptr;
    LLVMValueRef bufferSlot = nullptr;
    LLVMValueRef capacitySlot = nullptr;
    LLVMValueRef countSlot = nullptr;
    LLVMValueRef bytesReadSlot = nullptr;
    LLVMValueRef heap = nullptr;
    const auto input = LLVMGetParam(function, 1);
    buildConsoleReadLineAllocation(builder, function, state.getProcessHeap, state.getProcessHeapType, state.heapAlloc,
                                   state.heapAllocType, pointerType, i32Type, i64Type, allocated, loop, fail, status,
                                   bufferSlot, capacitySlot, countSlot, bytesReadSlot, heap);
    buildConsoleReadLineLoop(builder, state.heapReAlloc, state.heapReAllocType, state, readLimit, pointerType, i8Type,
                             i32Type, i64Type, bufferSlot, capacitySlot, countSlot, bytesReadSlot, heap, input, loop,
                             grow, grown, read, readOk, readFailed, haveByte, eof, eofEmpty, finalize, fail);
    buildConsoleReadLineFinalization(context, builder, function, state.heapFree, state.heapFreeType, pointerType,
                                     i8Type, i32Type, i64Type, status, bufferSlot, countSlot, heap, eofEmpty, finalize,
                                     finalizeNonEmpty, finish, fail);

    LLVMDisposeBuilder(builder);
    return function;
}

bool buildConsoleReadLine(RuntimeModuleState& state)
{
    const auto context = state.context;
    const auto ptr = state.pointerType;
    const auto i32 = state.i32Type;
    const auto zero = LLVMConstNull(i32);
    const auto null = LLVMConstNull(ptr);
    const auto boolean = LLVMInt1TypeInContext(context);
    const auto getType = functionType(i32, {ptr});
    const auto getFileType = findOrDeclare(state.module, "GetFileType", getType);
    const auto infoType = functionType(i32, {ptr, ptr, ptr, ptr, ptr});
    const auto getInfo = findOrDeclare(state.module, "GetNamedPipeInfo", infoType);
    const auto guard = buildConsoleInputGuard(state);
    const auto readLimit = buildConsoleReadLimit(state);
    const auto worker = buildConsoleLineWorker(state, readLimit);
    const auto function = LLVMAddFunction(state.module, "__nativesharp_console_readline", functionType(ptr, {ptr}));
    if (!worker || !function)
    {
        return false;
    }

    const auto block = [&](const char* name)
    {
        return LLVMAppendBasicBlockInContext(context, function, name);
    };
    const auto entry = block("entry");
    const auto pipe = block("pipe");
    const auto run = block("run");
    const auto close = block("close");
    const auto done = block("done");
    const auto b = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(b, entry);
    const auto previewSlot = LLVMBuildAlloca(b, ptr, "preview_slot");
    LLVMBuildStore(b, null, previewSlot);
    const auto flags = LLVMBuildAlloca(b, i32, "pipe_flags");
    LLVMBuildStore(b, zero, flags);
    const auto node = LLVMBuildAlloca(b, LLVMArrayType2(ptr, 2), "reader");
    LLVMValueRef code[] = {LLVMConstInt(i32, 0xfffffff6ULL, 0)};
    const auto input = LLVMBuildCall2(b, state.getStdHandleType, state.getStdHandle, code, 1, "stdin_handle");
    LLVMValueRef enter[] = {input, node, LLVMConstInt(boolean, 1, 0)};
    LLVMBuildCall2(b, LLVMGlobalGetValueType(guard), guard, enter, 3, "");
    LLVMValueRef arg[] = {input};
    const auto kind = LLVMBuildCall2(b, getType, getFileType, arg, 1, "kind");
    LLVMBuildCondBr(b, LLVMBuildICmp(b, LLVMIntEQ, kind, LLVMConstInt(i32, 3, 0), "is_pipe"), pipe, run);

    // A message pipe can report ERROR_MORE_DATA on a one-byte read. Keep the original
    // operation for that contract, as well as consoles, sockets and unknown devices.
    LLVMPositionBuilderAtEnd(b, pipe);
    LLVMValueRef infoArgs[] = {input, flags, null, null, null};
    const auto info = LLVMBuildCall2(b, infoType, getInfo, infoArgs, 5, "pipe_info");
    const auto bits = LLVMBuildLoad2(b, i32, flags, "flags");
    const auto message = LLVMBuildAnd(b, bits, LLVMConstInt(i32, 4, 0), "message");
    const auto bytePipe = LLVMBuildAnd(b, LLVMBuildICmp(b, LLVMIntNE, info, zero, "known"),
                                       LLVMBuildICmp(b, LLVMIntEQ, message, zero, "byte_stream"), "byte_pipe");
    const auto pipeKind = LLVMBuildSelect(b, bytePipe, kind, zero, "pipe_kind");
    LLVMBuildBr(b, run);

    LLVMPositionBuilderAtEnd(b, run);
    const auto mode = LLVMBuildPhi(b, i32, "mode");
    LLVMValueRef modes[] = {kind, pipeKind};
    LLVMBasicBlockRef origins[] = {entry, pipe};
    LLVMAddIncoming(mode, modes, origins, 2);
    LLVMValueRef args[] = {LLVMGetParam(function, 0), input, mode, previewSlot};
    const auto result = LLVMBuildCall2(b, LLVMGlobalGetValueType(worker), worker, args, 4, "line");
    const auto preview = LLVMBuildLoad2(b, ptr, previewSlot, "preview");
    LLVMBuildCondBr(b, LLVMBuildICmp(b, LLVMIntNE, preview, null, "has_preview"), close, done);
    LLVMPositionBuilderAtEnd(b, close);
    LLVMValueRef closeArgs[] = {preview};
    LLVMBuildCall2(b, state.closeHandleType, state.closeHandle, closeArgs, 1, "");
    LLVMBuildBr(b, done);
    LLVMPositionBuilderAtEnd(b, done);
    LLVMValueRef leave[] = {input, node, LLVMConstNull(boolean)};
    LLVMBuildCall2(b, LLVMGlobalGetValueType(guard), guard, leave, 3, "");
    LLVMBuildRet(b, result);
    LLVMDisposeBuilder(b);
    return true;
}

// Stage 53.1 "Time" -- three tiny wrappers, all sharing one shape: allocate 8 bytes on the
// stack, hand Win32 a pointer to them ("an out-parameter"), then load back a plain i64 and
// return it. This is the SAME "out-parameter via alloca" idiom QueryPerformanceCounter,
// QueryPerformanceFrequency and GetSystemTimeAsFileTime all use in the real Win32 API (none of
// the three returns its result directly in RAX -- each one WRITES it through a pointer the
// caller supplies). A single local helper avoids writing the same six lines three times.
LLVMValueRef buildOutParamI64Call(LLVMContextRef context, LLVMBuilderRef builder, LLVMValueRef win32Function,
                                  LLVMTypeRef win32FunctionType)
{
    LLVMTypeRef i64Type = LLVMInt64TypeInContext(context);
    LLVMValueRef slot = LLVMBuildAlloca(builder, i64Type, "out_param_slot");
    LLVMValueRef arguments[1] = {slot};
    // The three Win32 functions this backs differ in whether they return a BOOL success flag
    // (QueryPerformanceCounter/QueryPerformanceFrequency) or nothing at all
    // (GetSystemTimeAsFileTime) -- LLVMBuildCall2 does not require using a call's return value,
    // so the same call expression is valid either way; the possible BOOL is simply discarded.
    // This is deliberate, not an oversight: Microsoft's own documentation states
    // QueryPerformanceCounter/QueryPerformanceFrequency "will always succeed and will thus never
    // return zero" on Windows XP or later, which is the only Windows this compiler targets (see
    // the matching comment on NativeClock.ns's QueryCounterRaw/QueryFrequencyRaw). Checking a
    // failure branch that is documented to be unreachable on every supported target would add
    // dead code without adding real safety.
    LLVMBuildCall2(builder, win32FunctionType, win32Function, arguments, 1, "");
    return LLVMBuildLoad2(builder, i64Type, slot, "out_param_value");
}

bool buildClockQueryCounter(LLVMContextRef context, LLVMModuleRef module, LLVMValueRef queryPerformanceCounter,
                            LLVMTypeRef queryPerformanceCounterType)
{
    LLVMTypeRef i64Type = LLVMInt64TypeInContext(context);
    LLVMTypeRef type = functionType(i64Type, {});
    LLVMValueRef function = LLVMAddFunction(module, "__nativesharp_clock_query_counter", type);
    if (function == nullptr)
    {
        return false;
    }

    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, function, "entry");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, entry);
    LLVMValueRef result = buildOutParamI64Call(context, builder, queryPerformanceCounter, queryPerformanceCounterType);
    LLVMBuildRet(builder, result);
    LLVMDisposeBuilder(builder);
    return true;
}

bool buildClockQueryFrequency(LLVMContextRef context, LLVMModuleRef module, LLVMValueRef queryPerformanceFrequency,
                              LLVMTypeRef queryPerformanceFrequencyType)
{
    LLVMTypeRef i64Type = LLVMInt64TypeInContext(context);
    LLVMTypeRef type = functionType(i64Type, {});
    LLVMValueRef function = LLVMAddFunction(module, "__nativesharp_clock_query_frequency", type);
    if (function == nullptr)
    {
        return false;
    }

    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, function, "entry");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, entry);
    LLVMValueRef result =
        buildOutParamI64Call(context, builder, queryPerformanceFrequency, queryPerformanceFrequencyType);
    LLVMBuildRet(builder, result);
    LLVMDisposeBuilder(builder);
    return true;
}

bool buildClockSystemFileTime(LLVMContextRef context, LLVMModuleRef module, LLVMValueRef getSystemTimeAsFileTime,
                              LLVMTypeRef getSystemTimeAsFileTimeType)
{
    LLVMTypeRef i64Type = LLVMInt64TypeInContext(context);
    LLVMTypeRef type = functionType(i64Type, {});
    LLVMValueRef function = LLVMAddFunction(module, "__nativesharp_clock_query_system_filetime", type);
    if (function == nullptr)
    {
        return false;
    }

    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, function, "entry");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, entry);
    // GetSystemTimeAsFileTime fills a FILETIME { DWORD dwLowDateTime; DWORD dwHighDateTime; } --
    // two consecutive 32-bit words, low word first, with no padding between them (8 bytes
    // total). Reading those same 8 bytes back as one little-endian i64 (which is exactly what
    // x86-64 is) gives precisely dwLowDateTime in the low 32 bits and dwHighDateTime in the high
    // 32 bits -- the correct combined 64-bit FILETIME value, with no bit-shifting/OR-ing code
    // needed: buildOutParamI64Call's plain "alloca i64, call, load i64" already does the right
    // thing by construction.
    LLVMValueRef result = buildOutParamI64Call(context, builder, getSystemTimeAsFileTime, getSystemTimeAsFileTimeType);
    LLVMBuildRet(builder, result);
    LLVMDisposeBuilder(builder);
    return true;
}

// Stage 53.2 "Environment" -- three tiny wrappers, none sharing buildOutParamI64Call's shape
// this time: GetTickCount64 and GetActiveProcessorCount both return their result directly (no
// out-parameter indirection, unlike the Stage 53.1 trio), and Exit never returns at all.
bool buildEnvironmentTickCount64(LLVMContextRef context, LLVMModuleRef module, LLVMValueRef getTickCount64,
                                 LLVMTypeRef getTickCount64Type)
{
    LLVMTypeRef i64Type = LLVMInt64TypeInContext(context);
    LLVMTypeRef type = functionType(i64Type, {});
    LLVMValueRef function = LLVMAddFunction(module, "__nativesharp_environment_tick_count64", type);
    if (function == nullptr)
    {
        return false;
    }

    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, function, "entry");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, entry);
    // GetTickCount64 returns its ULONGLONG result directly in RAX -- a plain call+return, no
    // alloca/out-parameter needed here.
    LLVMValueRef result = LLVMBuildCall2(builder, getTickCount64Type, getTickCount64, nullptr, 0, "tick_count64");
    LLVMBuildRet(builder, result);
    LLVMDisposeBuilder(builder);
    return true;
}

bool buildEnvironmentProcessorCount(LLVMContextRef context, LLVMModuleRef module, LLVMValueRef getActiveProcessorCount,
                                    LLVMTypeRef getActiveProcessorCountType)
{
    LLVMTypeRef i32Type = LLVMInt32TypeInContext(context);
    LLVMTypeRef i16Type = LLVMInt16TypeInContext(context);
    LLVMTypeRef type = functionType(i32Type, {});
    LLVMValueRef function = LLVMAddFunction(module, "__nativesharp_environment_processor_count", type);
    if (function == nullptr)
    {
        return false;
    }

    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, function, "entry");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, entry);
    // GetActiveProcessorCount(WORD GroupNumber) -- passing the constant ALL_PROCESSOR_GROUPS
    // (0xFFFF) here, hardcoded, rather than exposing a "which processor group" parameter to
    // NativeSharp: Windows processor groups only matter above 64 logical processors on one
    // machine, which is out of scope for Stage 53.2 (it just answers "how many processors does
    // this machine have, in total").
    LLVMValueRef allProcessorGroups = LLVMConstInt(i16Type, 0xFFFF, 0);
    LLVMValueRef arguments[1] = {allProcessorGroups};
    LLVMValueRef result =
        LLVMBuildCall2(builder, getActiveProcessorCountType, getActiveProcessorCount, arguments, 1, "processor_count");
    LLVMBuildRet(builder, result);
    LLVMDisposeBuilder(builder);
    return true;
}

// EN: SL1. The exit handlers of the image: the destructors that run at normal termination, last registered
//     first. A registration is a node `{ ptr next; ptr handler }` the caller owns for the life of the process (the
//     compiler gives each static local its own), so registering never allocates and never fails.
//     - `__nativesharp_at_exit_install(ptr)` gives the C runtime's `atexit`. An entry started through the C runtime
//       installs it before the program runs; every later registration then goes to the C runtime's own list, which
//       its `exit` runs once, interleaved with the C++ library's static destructors in reverse order of
//       registration. The install also hands the image's list to that `atexit`, for the handlers registered before
//       it (a static local first reached from a C++ dynamic initializer).
//     - Without it (the NativeSharp entry, a NativeSharp DLL) the node is pushed on the image's list with an atomic
//       exchange, so threads may register concurrently.
//     - `nsc_run_at_exit` runs that list once: the first call claims termination and the later ones return at
//       once, so a handler that requests an exit does not run the handlers again. A handler registered while the
//       list runs (a static local first reached by a destructor) runs too.
//     The NativeSharp entry runs the list through `__nativesharp_environment_exit` when `main` returns, as a
//     requested exit does. A panic or another abnormal ending calls ExitProcess directly and runs no handler.
LLVMValueRef buildAtExitRegistry(LLVMContextRef context, LLVMModuleRef module)
{
    LLVMTypeRef voidType = LLVMVoidTypeInContext(context);
    LLVMTypeRef i8Type = LLVMInt8TypeInContext(context);
    LLVMTypeRef i32Type = LLVMInt32TypeInContext(context);
    LLVMTypeRef i64Type = LLVMInt64TypeInContext(context);
    LLVMTypeRef pointerType = LLVMPointerTypeInContext(context, 0);
    LLVMTypeRef registerType = functionType(voidType, {pointerType});
    LLVMTypeRef forwardType = functionType(i32Type, {pointerType});
    LLVMTypeRef handlerType = functionType(voidType, {});
    LLVMValueRef head = LLVMAddGlobal(module, pointerType, "nsc_at_exit_head");
    LLVMValueRef forward = LLVMAddGlobal(module, pointerType, "nsc_at_exit_forward");
    LLVMValueRef started = LLVMAddGlobal(module, i8Type, "nsc_at_exit_started");
    LLVMValueRef install = findOrDeclare(module, "__nativesharp_at_exit_install", registerType);
    LLVMValueRef registration = findOrDeclare(module, "__nativesharp_at_exit", registerType);
    LLVMValueRef run = findOrDeclare(module, "nsc_run_at_exit", handlerType);
    if (head == nullptr || forward == nullptr || started == nullptr || install == nullptr || registration == nullptr ||
        run == nullptr)
    {
        return nullptr;
    }
    LLVMSetInitializer(head, LLVMConstNull(pointerType));
    LLVMSetLinkage(head, LLVMInternalLinkage);
    LLVMSetInitializer(forward, LLVMConstNull(pointerType));
    LLVMSetLinkage(forward, LLVMInternalLinkage);
    LLVMSetInitializer(started, LLVMConstInt(i8Type, 0, 0));
    LLVMSetLinkage(started, LLVMInternalLinkage);
    LLVMSetLinkage(run, LLVMInternalLinkage);
    LLVMValueRef handlerOffset[] = {LLVMConstInt(i64Type, 8, 0)};
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);

    // The handlers registered before the install (a static local first reached from a C++ dynamic initializer)
    // are on the image's list; the list itself is handed to the installed `atexit`, so that termination runs them.
    LLVMPositionBuilderAtEnd(builder, LLVMAppendBasicBlockInContext(context, install, "entry"));
    LLVMValueRef installed = LLVMBuildStore(builder, LLVMGetParam(install, 0), forward);
    LLVMSetOrdering(installed, LLVMAtomicOrderingSequentiallyConsistent);
    LLVMValueRef listArguments[1] = {run};
    LLVMBuildCall2(builder, forwardType, LLVMGetParam(install, 0), listArguments, 1, "");
    LLVMBuildRetVoid(builder);

    LLVMBasicBlockRef registerEntry = LLVMAppendBasicBlockInContext(context, registration, "entry");
    LLVMBasicBlockRef forwarded = LLVMAppendBasicBlockInContext(context, registration, "forwarded");
    LLVMBasicBlockRef push = LLVMAppendBasicBlockInContext(context, registration, "push");
    LLVMBasicBlockRef pushed = LLVMAppendBasicBlockInContext(context, registration, "pushed");
    LLVMValueRef node = LLVMGetParam(registration, 0);
    LLVMPositionBuilderAtEnd(builder, registerEntry);
    LLVMValueRef target = LLVMBuildLoad2(builder, pointerType, forward, "forward");
    LLVMSetOrdering(target, LLVMAtomicOrderingSequentiallyConsistent);
    LLVMValueRef hasTarget = LLVMBuildICmp(builder, LLVMIntNE, target, LLVMConstNull(pointerType), "has_forward");
    LLVMBuildCondBr(builder, hasTarget, forwarded, push);
    LLVMPositionBuilderAtEnd(builder, forwarded);
    LLVMValueRef handlerSlot = LLVMBuildGEP2(builder, i8Type, node, handlerOffset, 1, "handler_slot");
    LLVMValueRef handler = LLVMBuildLoad2(builder, pointerType, handlerSlot, "handler");
    LLVMValueRef forwardArguments[1] = {handler};
    // EN: SL1. `atexit` returns non-zero when it did not take the handler (its table is full). Dropping the
    //     registration would leave a constructed object with no destructor scheduled and say nothing, so the
    //     node goes on the image's own list instead, which `nsc_run_at_exit` runs. The order of a handler that
    //     lands there is the image's list, not the C runtime's: it runs with the image's handlers rather than
    //     interleaved with the C++ static destructors. That is the cost of the fallback, and it only applies
    //     to the registrations the C runtime refused.
    // ES: SL1. `atexit` devuelve distinto de cero cuando no acepto el manejador (su tabla esta llena).
    //     Descartar el registro dejaria un objeto construido sin destructor programado y sin aviso, asi que el
    //     nodo pasa a la lista propia de la imagen, que ejecuta `nsc_run_at_exit`. Un manejador que acaba ahi
    //     corre con los de la imagen y no intercalado con los destructores estaticos de C++: ese es el costo
    //     del respaldo, y solo afecta a los registros que el runtime de C rechazo.
    LLVMValueRef accepted = LLVMBuildCall2(builder, forwardType, target, forwardArguments, 1, "accepted");
    LLVMValueRef taken = LLVMBuildICmp(builder, LLVMIntEQ, accepted, LLVMConstInt(i32Type, 0, 0), "forward_taken");
    LLVMBuildCondBr(builder, taken, pushed, push);
    LLVMPositionBuilderAtEnd(builder, push);
    LLVMValueRef current = LLVMBuildLoad2(builder, pointerType, head, "head");
    LLVMSetOrdering(current, LLVMAtomicOrderingSequentiallyConsistent);
    LLVMBuildStore(builder, current, node);
    LLVMValueRef exchange =
        LLVMBuildAtomicCmpXchg(builder, head, current, node, LLVMAtomicOrderingSequentiallyConsistent,
                               LLVMAtomicOrderingSequentiallyConsistent, 0);
    LLVMValueRef linked = LLVMBuildExtractValue(builder, exchange, 1, "linked");
    LLVMBuildCondBr(builder, linked, pushed, push);
    LLVMPositionBuilderAtEnd(builder, pushed);
    LLVMBuildRetVoid(builder);

    LLVMBasicBlockRef runEntry = LLVMAppendBasicBlockInContext(context, run, "entry");
    LLVMBasicBlockRef take = LLVMAppendBasicBlockInContext(context, run, "take");
    LLVMBasicBlockRef call = LLVMAppendBasicBlockInContext(context, run, "call");
    LLVMBasicBlockRef done = LLVMAppendBasicBlockInContext(context, run, "done");
    // L-103: the last net. The objects with thread storage duration of the calling thread are destroyed before
    // any of the process at the two points an ending passes through (the return from `main` and
    // `__nativesharp_environment_exit`), so by here the list is normally empty. It is drained again because
    // this list can also be reached from the C runtime's `atexit` without passing through either, and because a
    // static destructor running now may reach a per-thread static local for the first time.
    LLVMBasicBlockRef threadHandlers = LLVMAppendBasicBlockInContext(context, run, "thread_handlers");
    LLVMPositionBuilderAtEnd(builder, runEntry);
    LLVMValueRef previous = LLVMBuildAtomicRMW(builder, LLVMAtomicRMWBinOpXchg, started, LLVMConstInt(i8Type, 1, 0),
                                               LLVMAtomicOrderingSequentiallyConsistent, 0);
    LLVMValueRef claimed = LLVMBuildICmp(builder, LLVMIntEQ, previous, LLVMConstInt(i8Type, 0, 0), "claimed");
    LLVMBuildCondBr(builder, claimed, threadHandlers, done);
    LLVMPositionBuilderAtEnd(builder, threadHandlers);
    LLVMTypeRef runThreadType = functionType(voidType, {});
    LLVMValueRef runThread = findOrDeclare(module, "__nativesharp_thread_at_exit_run", runThreadType);
    if (runThread == nullptr)
    {
        LLVMDisposeBuilder(builder);
        return nullptr;
    }
    LLVMBuildCall2(builder, runThreadType, runThread, nullptr, 0, "");
    LLVMBuildBr(builder, take);
    // EN: SL1. The list is run POPPING ONE NODE AT A TIME, not by detaching it whole. Detaching it ran every
    //     node that was already there before any node registered while it ran, so an object constructed by a
    //     destructor -- a static local a destructor reaches for the first time -- was destroyed AFTER objects
    //     constructed before it, which reverses the order C++ asks for ([basic.start.term]: reverse order of
    //     the completion of construction, with a registration during termination running before the handlers
    //     registered earlier). Popping leaves such a node at the head and destroys it next.
    //     The pop is a compare-and-exchange because another thread may still be pushing: only one caller ever
    //     runs the list (the first claims termination), so nothing competes for the pop itself, and a node is
    //     never reused once popped. Reading the node's `next` before the exchange is safe for the same reason:
    //     a push writes the `next` of ITS own node, never of a node already on the list.
    // ES: SL1. La lista se ejecuta SACANDO UN NODO A LA VEZ, no separandola completa. Separarla ejecutaba todos
    //     los nodos ya presentes antes que cualquiera registrado durante la ejecucion, asi que un objeto
    //     construido por un destructor se destruia DESPUES de objetos construidos antes que el, al reves del
    //     orden que pide C++. Sacar de a uno lo deja en la cabeza y lo destruye a continuacion.
    //     El retiro es un compare-and-exchange porque otro hilo puede seguir empujando; solo un llamador
    //     ejecuta la lista, asi que nada compite por el retiro y un nodo no se reutiliza. Leer su `next` antes
    //     del intercambio es seguro: un empuje escribe el `next` de SU nodo, nunca de uno ya enlazado.
    LLVMBasicBlockRef claim = LLVMAppendBasicBlockInContext(context, run, "claim");
    LLVMPositionBuilderAtEnd(builder, take);
    LLVMValueRef entry = LLVMBuildLoad2(builder, pointerType, head, "entry");
    LLVMSetOrdering(entry, LLVMAtomicOrderingSequentiallyConsistent);
    LLVMValueRef empty = LLVMBuildICmp(builder, LLVMIntEQ, entry, LLVMConstNull(pointerType), "empty");
    LLVMBuildCondBr(builder, empty, done, claim);
    LLVMPositionBuilderAtEnd(builder, claim);
    LLVMValueRef next = LLVMBuildLoad2(builder, pointerType, entry, "next");
    LLVMValueRef popped = LLVMBuildAtomicCmpXchg(builder, head, entry, next, LLVMAtomicOrderingSequentiallyConsistent,
                                                 LLVMAtomicOrderingSequentiallyConsistent, 0);
    LLVMValueRef won = LLVMBuildExtractValue(builder, popped, 1, "popped");
    LLVMBuildCondBr(builder, won, call, take);
    LLVMPositionBuilderAtEnd(builder, call);
    LLVMValueRef entryHandlerSlot = LLVMBuildGEP2(builder, i8Type, entry, handlerOffset, 1, "handler_slot");
    LLVMValueRef entryHandler = LLVMBuildLoad2(builder, pointerType, entryHandlerSlot, "handler");
    LLVMBuildCall2(builder, handlerType, entryHandler, nullptr, 0, "");
    LLVMBuildBr(builder, take);
    LLVMPositionBuilderAtEnd(builder, done);
    LLVMBuildRetVoid(builder);
    LLVMDisposeBuilder(builder);
    return run;
}

// L-103: the thread exit registry of the image, the per-thread twin of buildAtExitRegistry above.
//
//     A `static thread_local` local whose type needs destruction has ONE INSTANCE PER THREAD, so every
//     constructed instance must be destroyed when ITS OWN thread ends. The storage, the state and the exit node
//     of such a local are thread-local globals of the image, which on Windows is the image's static TLS: one
//     copy per THREAD, shared by every fiber that runs on that thread, released by the loader when the thread
//     ends. The registry keeps that same unit: the list head is a TLS slot of the image, taken with `TlsAlloc`
//     on the first registration of the process, and its callback is a TLS callback of the image. A
//     `thread_local` global would have been the shorter spelling, but the MSVC ABI reaches one through
//     `_tls_index`, defined by the TLS support object of the C runtime, and this runtime is linked into images
//     that carry no C runtime.
//
//     Fiber local storage is NOT used, and the unit is why. An FLS value follows the FIBER: its callback also
//     runs when a fiber is deleted and when the slot is freed, and a thread that ends while running a fiber
//     other than the one that registered gets no callback for that list. Against objects whose lifetime is the
//     thread's that is premature destruction and lost registrations. The TLS callback directory is what a C
//     runtime itself uses for `thread_local` destructors, and the loader calls it with no C runtime startup: at
//     process attach and detach, and at every thread attach and detach.
//
//     Registration cannot fail and allocates nothing. The node belongs to the local (one per ordinal, in the
//     image's TLS template) and the list is private to the thread, so the push is a plain load and store, with
//     no atomics and no slot to reserve, for EVERY thread.
//
//     ORDER. Inside a thread the list runs newest registration first, and the run POPS ONE NODE AT A TIME, so
//     an object constructed by a destructor is destroyed before the ones registered before it: reverse order of
//     construction, including objects that appear while the list is already running.
//
//     Against the objects of the process the contract is not an interleaving. [support.start.term] says that a
//     call to `exit` first destroys the objects with thread storage duration associated with the CALLING
//     thread, and only then the objects with static storage duration and the functions registered with
//     `atexit`; [basic.start.term] states the same as a happens-before. So the list of the calling thread is
//     drained at the START of every ending, before any static destructor can run:
//       - when `main` returns, in the entry, before the result is handed to the C runtime or to
//         `__nativesharp_environment_exit` (buildStart above);
//       - on a requested exit, at the top of `__nativesharp_environment_exit`, before the C runtime's
//         termination hook and before the image's own exit handlers (buildEnvironmentExit below);
//       - as a last resort, at the start of `nsc_run_at_exit`, which also catches a per-thread object that a
//         static destructor reaches for the first time while termination is already running.
//     Each drain is idempotent: the list is empty once it has run.
//
//     A thread that ends on its own is drained by its detach callback, as soon as its objects can be destroyed,
//     and that detach destroys NOTHING of the process: the image's exit handlers are reached from the callback
//     only at process detach, because a thread ending in a program that keeps running must leave every static
//     object alive.
//     A thread killed with TerminateThread, and a thread that ends while the process is already terminating,
//     run nothing, as nothing else of them runs either.
//
//     DLL: the callback and the list live in the image. The loader stops calling it the moment the image is
//     unloaded, so no callback is left pointing at code that is gone and no process-wide slot is left behind.
//     The thread that unloads the image destroys its own objects in the process detach callback, whichever
//     thread that is -- it need not be the one that loaded it. The objects of threads that are still running
//     are NOT destroyed: the loader releases their TLS block for the unloaded module without calling anything,
//     and nothing in a process may reach another thread's thread-local storage. A C runtime has the same hole.
LLVMValueRef buildThreadExitRegistry(LLVMContextRef context, LLVMModuleRef module)
{
    LLVMTypeRef voidType = LLVMVoidTypeInContext(context);
    LLVMTypeRef i8Type = LLVMInt8TypeInContext(context);
    LLVMTypeRef i32Type = LLVMInt32TypeInContext(context);
    LLVMTypeRef i64Type = LLVMInt64TypeInContext(context);
    LLVMTypeRef pointerType = LLVMPointerTypeInContext(context, 0);
    LLVMTypeRef registerType = functionType(voidType, {pointerType});
    LLVMTypeRef handlerType = functionType(voidType, {});
    // The shape the loader calls: (image base, reason, reserved), the reasons of DllMain.
    LLVMTypeRef callbackType = functionType(voidType, {pointerType, i32Type, pointerType});
    // EN: L-103. The list head is a Win32 TLS SLOT, not a `thread_local` global. The MSVC ABI reaches a
    //     thread-local global through `_tls_index`, which the TLS support object of the C runtime defines, and
    //     this runtime is linked into images that carry no C runtime: the symbol would be unresolved in every
    //     one of them. `TlsAlloc`/`TlsGetValue`/`TlsSetValue` need nothing but KERNEL32, and the runtime
    //     already keeps the thread's current exception in a slot of its own the same way.
    // ES: L-103. La cabeza de la lista es una RANURA TLS de Win32, no un global `thread_local`. El ABI de MSVC
    //     llega a un global thread-local por `_tls_index`, que define el objeto de soporte TLS del runtime de
    //     C, y este runtime se enlaza en imagenes que no llevan runtime de C: el simbolo quedaria sin resolver
    //     en todas. `TlsAlloc`/`TlsGetValue`/`TlsSetValue` no necesitan mas que KERNEL32, y el runtime ya
    //     guarda asi la excepcion actual del hilo en una ranura propia.
    LLVMValueRef slot = LLVMAddGlobal(module, i32Type, "nsc_thread_exit_slot");
    LLVMTypeRef tlsAllocType = functionType(i32Type, {});
    LLVMTypeRef tlsFreeType = functionType(i32Type, {i32Type});
    LLVMTypeRef tlsGetValueType = functionType(pointerType, {i32Type});
    LLVMTypeRef tlsSetValueType = functionType(i32Type, {i32Type, pointerType});
    LLVMValueRef tlsAlloc = findOrDeclare(module, "TlsAlloc", tlsAllocType);
    LLVMValueRef tlsFree = findOrDeclare(module, "TlsFree", tlsFreeType);
    LLVMValueRef tlsGetValue = findOrDeclare(module, "TlsGetValue", tlsGetValueType);
    LLVMValueRef tlsSetValue = findOrDeclare(module, "TlsSetValue", tlsSetValueType);
    LLVMValueRef callback = LLVMAddFunction(module, "nsc_thread_exit_callback", callbackType);
    // EN: L-103. The run is a symbol of the runtime ABI, not an internal one: the image's entry calls it when
    //     `main` returns, and the entry is built on its own for an image whose runtime comes from the support
    //     library. `findOrDeclare` keeps the declaration the entry may already have made.
    // ES: L-103. La ejecucion es un simbolo del ABI del runtime, no interno: la entrada de la imagen lo llama
    //     al volver de `main`, y la entrada se construye sola para una imagen cuyo runtime viene de la
    //     biblioteca de soporte. `findOrDeclare` conserva la declaracion que la entrada ya pudo hacer.
    LLVMValueRef run = findOrDeclare(module, "__nativesharp_thread_at_exit_run", handlerType);
    LLVMValueRef registration = findOrDeclare(module, "__nativesharp_thread_at_exit", registerType);
    LLVMValueRef entryPointer = LLVMAddGlobal(module, pointerType, "__nsc_tls_callback_entry");
    if (slot == nullptr || callback == nullptr || run == nullptr || registration == nullptr ||
        entryPointer == nullptr || tlsAlloc == nullptr || tlsFree == nullptr || tlsGetValue == nullptr ||
        tlsSetValue == nullptr)
    {
        return nullptr;
    }
    LLVMValueRef outOfIndexes = LLVMConstInt(i32Type, kTlsOutOfIndexes, 0);
    LLVMSetInitializer(slot, outOfIndexes);
    LLVMSetLinkage(slot, LLVMInternalLinkage);
    LLVMSetLinkage(callback, LLVMInternalLinkage);
    LLVMValueRef handlerOffset[] = {LLVMConstInt(i64Type, 8, 0)};
    LLVMValueRef nullPointer = LLVMConstNull(pointerType);
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);

    // __nativesharp_thread_at_exit_run(): runs the calling thread's list, one node at a time. The node is
    // taken off the list BEFORE its handler runs, so a handler that registers another per-thread object leaves
    // it at the head and it is destroyed next, before the nodes registered before it, and no node runs twice.
    // The entry block of a function may have no predecessors, and the loop branches back to the block that
    // takes the next node, so the entry is a block of its own that only enters the loop.
    LLVMBasicBlockRef runEntry = LLVMAppendBasicBlockInContext(context, run, "entry");
    LLVMBasicBlockRef take = LLVMAppendBasicBlockInContext(context, run, "take");
    LLVMBasicBlockRef call = LLVMAppendBasicBlockInContext(context, run, "call");
    LLVMBasicBlockRef drained = LLVMAppendBasicBlockInContext(context, run, "done");
    LLVMPositionBuilderAtEnd(builder, runEntry);
    LLVMValueRef runSlot = LLVMBuildLoad2(builder, i32Type, slot, "slot");
    LLVMSetOrdering(runSlot, LLVMAtomicOrderingSequentiallyConsistent);
    LLVMValueRef neverUsed = LLVMBuildICmp(builder, LLVMIntEQ, runSlot, outOfIndexes, "never_used");
    LLVMBuildCondBr(builder, neverUsed, drained, take);
    LLVMPositionBuilderAtEnd(builder, take);
    LLVMValueRef takeArguments[] = {runSlot};
    LLVMValueRef node = LLVMBuildCall2(builder, tlsGetValueType, tlsGetValue, takeArguments, 1, "node");
    LLVMValueRef empty = LLVMBuildICmp(builder, LLVMIntEQ, node, nullPointer, "empty");
    LLVMBuildCondBr(builder, empty, drained, call);
    LLVMPositionBuilderAtEnd(builder, call);
    LLVMValueRef nodeNext = LLVMBuildLoad2(builder, pointerType, node, "next");
    LLVMValueRef popArguments[] = {runSlot, nodeNext};
    LLVMBuildCall2(builder, tlsSetValueType, tlsSetValue, popArguments, 2, "popped");
    LLVMValueRef nodeHandlerSlot = LLVMBuildGEP2(builder, i8Type, node, handlerOffset, 1, "handler_slot");
    LLVMValueRef nodeHandler = LLVMBuildLoad2(builder, pointerType, nodeHandlerSlot, "handler");
    LLVMBuildCall2(builder, handlerType, nodeHandler, nullptr, 0, "");
    LLVMBuildBr(builder, take);
    LLVMPositionBuilderAtEnd(builder, drained);
    LLVMBuildRetVoid(builder);

    // nsc_thread_exit_callback(image, reason, reserved): the TLS callback. Thread detach destroys that thread's
    // objects AND NOTHING ELSE: the process goes on living, so its static objects are not its business.
    // Process detach destroys the calling thread's objects, which is what a DLL unload needs and what catches
    // an exit that did not pass through the drains named above, and only then the image's exit handlers.
    // Process and thread attach have nothing to do.
    LLVMBasicBlockRef callbackEntry = LLVMAppendBasicBlockInContext(context, callback, "entry");
    LLVMBasicBlockRef callbackDetach = LLVMAppendBasicBlockInContext(context, callback, "detach");
    LLVMBasicBlockRef callbackProcessExit = LLVMAppendBasicBlockInContext(context, callback, "process_exit");
    LLVMBasicBlockRef callbackDone = LLVMAppendBasicBlockInContext(context, callback, "done");
    LLVMPositionBuilderAtEnd(builder, callbackEntry);
    LLVMValueRef reason = LLVMGetParam(callback, 1);
    LLVMValueRef isThreadDetach =
        LLVMBuildICmp(builder, LLVMIntEQ, reason, LLVMConstInt(i32Type, 3, 0), "thread_detach");
    LLVMValueRef isProcessDetach =
        LLVMBuildICmp(builder, LLVMIntEQ, reason, LLVMConstInt(i32Type, 0, 0), "process_detach");
    LLVMValueRef ending = LLVMBuildOr(builder, isThreadDetach, isProcessDetach, "ending");
    LLVMBuildCondBr(builder, ending, callbackDetach, callbackDone);
    LLVMPositionBuilderAtEnd(builder, callbackDetach);
    LLVMBuildCall2(builder, handlerType, run, nullptr, 0, "");
    LLVMBuildCondBr(builder, isProcessDetach, callbackProcessExit, callbackDone);

    // EN: SL1. The image's own exit handlers are run here ONLY when the image is going away, after the
    //     thread's objects. The list of the process belongs to the process: running it at the detach of a
    //     thread would destroy every static object of a program that keeps running, and the run claims
    //     termination once, so nothing would destroy them again at the real end. What this covers is the
    //     image whose list nothing else ran -- a C runtime that refused the registration of the runner, or a
    //     process that ended without passing through either exit path -- and when an ending already ran it,
    //     the claim makes this call do nothing.
    // ES: SL1. Los manejadores de salida de la imagen se ejecutan aqui SOLO cuando la imagen se va, despues
    //     de los objetos del hilo. La lista del proceso es del proceso: ejecutarla al desenganche de un hilo
    //     destruiria todos los objetos estaticos de un programa que sigue corriendo, y la ejecucion reclama
    //     la terminacion una sola vez, asi que nadie los volveria a destruir en el final de verdad. Lo que
    //     cubre es la imagen cuya lista no corrio nadie -- un runtime de C que rechazo el registro del
    //     ejecutor, o un proceso que termino sin pasar por ninguna de las dos rutas de salida -- y cuando una
    //     salida ya la corrio, la reclamacion deja esta llamada sin efecto.
    LLVMPositionBuilderAtEnd(builder, callbackProcessExit);
    if (LLVMValueRef processHandlers = LLVMGetNamedFunction(module, "nsc_run_at_exit"); processHandlers != nullptr)
    {
        LLVMBuildCall2(builder, handlerType, processHandlers, nullptr, 0, "");
    }
    LLVMBasicBlockRef freeThreadSlot = LLVMAppendBasicBlockInContext(context, callback, "free_thread_slot");
    LLVMBasicBlockRef checkEhSlot = LLVMAppendBasicBlockInContext(context, callback, "check_eh_slot");
    LLVMValueRef prevThreadSlot = LLVMBuildAtomicRMW(builder, LLVMAtomicRMWBinOpXchg, slot, outOfIndexes,
                                                     LLVMAtomicOrderingSequentiallyConsistent, 0);
    LLVMValueRef hasThreadSlot = LLVMBuildICmp(builder, LLVMIntNE, prevThreadSlot, outOfIndexes, "has_thread_slot");
    LLVMBuildCondBr(builder, hasThreadSlot, freeThreadSlot, checkEhSlot);
    LLVMPositionBuilderAtEnd(builder, freeThreadSlot);
    LLVMValueRef freeThreadArgs[] = {prevThreadSlot};
    LLVMBuildCall2(builder, tlsFreeType, tlsFree, freeThreadArgs, 1, "freed_thread_slot");
    LLVMBuildBr(builder, checkEhSlot);
    LLVMPositionBuilderAtEnd(builder, checkEhSlot);
    if (LLVMValueRef ehTlsIndex = LLVMGetNamedGlobal(module, "__nativesharp_exception_tls_index");
        ehTlsIndex != nullptr)
    {
        LLVMBasicBlockRef freeEhSlot = LLVMAppendBasicBlockInContext(context, callback, "free_eh_slot");
        LLVMValueRef prevEhSlot = LLVMBuildAtomicRMW(builder, LLVMAtomicRMWBinOpXchg, ehTlsIndex, outOfIndexes,
                                                     LLVMAtomicOrderingSequentiallyConsistent, 0);
        LLVMValueRef hasEhSlot = LLVMBuildICmp(builder, LLVMIntNE, prevEhSlot, outOfIndexes, "has_eh_slot");
        LLVMBuildCondBr(builder, hasEhSlot, freeEhSlot, callbackDone);
        LLVMPositionBuilderAtEnd(builder, freeEhSlot);
        LLVMValueRef freeEhArgs[] = {prevEhSlot};
        LLVMBuildCall2(builder, tlsFreeType, tlsFree, freeEhArgs, 1, "freed_eh_slot");
        LLVMBuildBr(builder, callbackDone);
    }
    else
    {
        LLVMBuildBr(builder, callbackDone);
    }
    LLVMPositionBuilderAtEnd(builder, callbackDone);
    LLVMBuildRetVoid(builder);

    // __nativesharp_thread_at_exit(node): what the lowering of a `static thread_local` local calls once per
    // thread, right after that thread's instance is constructed. Every thread pushes on its own list, the
    // thread that runs the entry included: its objects are not handed to the process registry, because they
    // must be destroyed BEFORE the first static destructor and not interleaved with them.
    //
    // The slot of the image is taken on the first registration of the whole process, with one exchange: the
    // thread that loses the race frees the slot it had just reserved and keeps the winner's, so no slot is
    // leaked and no registration is dropped. A `TlsAlloc` that fails leaves the registry unused -- there is
    // nothing else a runtime can do with no slot left -- and the objects of that thread are then destroyed
    // only by the drains of the exit paths, never twice.
    LLVMBasicBlockRef registerEntry = LLVMAppendBasicBlockInContext(context, registration, "entry");
    LLVMBasicBlockRef reserve = LLVMAppendBasicBlockInContext(context, registration, "reserve");
    LLVMBasicBlockRef claim = LLVMAppendBasicBlockInContext(context, registration, "claim");
    LLVMBasicBlockRef lost = LLVMAppendBasicBlockInContext(context, registration, "lost");
    LLVMBasicBlockRef push = LLVMAppendBasicBlockInContext(context, registration, "push");
    LLVMBasicBlockRef unavailable = LLVMAppendBasicBlockInContext(context, registration, "unavailable");
    LLVMPositionBuilderAtEnd(builder, registerEntry);
    LLVMValueRef knownSlot = LLVMBuildLoad2(builder, i32Type, slot, "known_slot");
    LLVMSetOrdering(knownSlot, LLVMAtomicOrderingSequentiallyConsistent);
    LLVMValueRef unclaimed = LLVMBuildICmp(builder, LLVMIntEQ, knownSlot, outOfIndexes, "unclaimed");
    LLVMBuildCondBr(builder, unclaimed, reserve, push);
    LLVMPositionBuilderAtEnd(builder, reserve);
    LLVMValueRef reserved = LLVMBuildCall2(builder, tlsAllocType, tlsAlloc, nullptr, 0, "reserved");
    LLVMValueRef reserveFailed = LLVMBuildICmp(builder, LLVMIntEQ, reserved, outOfIndexes, "reserve_failed");
    LLVMBuildCondBr(builder, reserveFailed, unavailable, claim);
    LLVMPositionBuilderAtEnd(builder, claim);
    LLVMValueRef exchange =
        LLVMBuildAtomicCmpXchg(builder, slot, outOfIndexes, reserved, LLVMAtomicOrderingSequentiallyConsistent,
                               LLVMAtomicOrderingSequentiallyConsistent, 0);
    LLVMValueRef claimed = LLVMBuildExtractValue(builder, exchange, 1, "claimed");
    LLVMValueRef winner = LLVMBuildExtractValue(builder, exchange, 0, "winner_slot");
    LLVMBuildCondBr(builder, claimed, push, lost);
    LLVMPositionBuilderAtEnd(builder, lost);
    LLVMValueRef freeArguments[] = {reserved};
    LLVMBuildCall2(builder, tlsFreeType, tlsFree, freeArguments, 1, "released");
    LLVMBuildBr(builder, push);
    LLVMPositionBuilderAtEnd(builder, push);
    LLVMValueRef activeSlot = LLVMBuildPhi(builder, i32Type, "active_slot");
    LLVMValueRef slotValues[] = {knownSlot, reserved, winner};
    LLVMBasicBlockRef slotBlocks[] = {registerEntry, claim, lost};
    LLVMAddIncoming(activeSlot, slotValues, slotBlocks, 3);
    LLVMValueRef headArguments[] = {activeSlot};
    LLVMValueRef currentHead = LLVMBuildCall2(builder, tlsGetValueType, tlsGetValue, headArguments, 1, "head");
    LLVMBuildStore(builder, currentHead, LLVMGetParam(registration, 0));
    LLVMValueRef pushArguments[] = {activeSlot, LLVMGetParam(registration, 0)};
    LLVMBuildCall2(builder, tlsSetValueType, tlsSetValue, pushArguments, 2, "pushed");
    LLVMBuildRetVoid(builder);
    LLVMPositionBuilderAtEnd(builder, unavailable);
    LLVMBuildRetVoid(builder);
    LLVMDisposeBuilder(builder);

    // The loader reads the callbacks of the image from the TLS directory, between the `A` and `Z` markers of
    // the `.CRT$XL*` group that the TLS support object of the C runtime defines along with that directory. A
    // pointer in `.CRT$XLB` is one of them. It is a definition nothing in the image refers to, so it is kept
    // visible and pinned in `llvm.used`: when the module already has such a list, the entry is appended to it
    // rather than left out. An image with no TLS directory ignores the pointer, and then only the drains of the
    // exit paths above destroy a thread's objects.
    LLVMSetInitializer(entryPointer, callback);
    LLVMSetSection(entryPointer, ".CRT$XLB");
    LLVMSetGlobalConstant(entryPointer, 1);
    LLVMSetAlignment(entryPointer, 8U);
    std::vector<LLVMValueRef> used;
    if (LLVMValueRef existing = LLVMGetNamedGlobal(module, "llvm.used"); existing != nullptr)
    {
        if (LLVMValueRef initializer = LLVMGetInitializer(existing); initializer != nullptr)
        {
            const unsigned count = LLVMGetNumOperands(initializer);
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
    used.push_back(entryPointer);
    if (LLVMValueRef list = LLVMAddGlobal(module, LLVMArrayType2(pointerType, used.size()), "llvm.used");
        list != nullptr)
    {
        LLVMSetInitializer(list, LLVMConstArray2(pointerType, used.data(), used.size()));
        LLVMSetLinkage(list, LLVMAppendingLinkage);
        LLVMSetSection(list, "llvm.metadata");
    }
    return run;
}

// AO1: destroys a NativeSharp object and releases its storage, given its address. It is what `delete` of a
//     class reference emits, as a function a C or C++ caller can call: the object's first word is its class
//     descriptor, and the descriptor's slot 5 is the destruction entry that destroys the object AND releases
//     its storage (slot 7 is the object-only one). The layout is the one emitted for every class descriptor
//     (base, vtable, slot count, stable type id, interface map, destruction, type name, object destruction),
//     eight pointer-sized slots, so slot 5 is at byte 40.
//
//     The C++ adapter of a class that implements a C++ interface calls it when a C++ API that was given the
//     object deletes it: the adapter's own `operator delete` cannot free a pointer into the middle of a
//     NativeSharp allocation, and the destruction of the object is the compiler's, not Clang's. A null address
//     does nothing, as `delete null` does.
LLVMValueRef buildReleaseObject(LLVMContextRef context, LLVMModuleRef module)
{
    LLVMTypeRef voidType = LLVMVoidTypeInContext(context);
    LLVMTypeRef i8Type = LLVMInt8TypeInContext(context);
    LLVMTypeRef i64Type = LLVMInt64TypeInContext(context);
    LLVMTypeRef pointerType = LLVMPointerTypeInContext(context, 0);
    LLVMTypeRef type = functionType(voidType, {pointerType});
    LLVMTypeRef entryType = functionType(voidType, {pointerType});
    LLVMValueRef function = findOrDeclare(module, "__nativesharp_release_object", type);
    if (function == nullptr || !LLVMIsDeclaration(function))
    {
        return nullptr;
    }
    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, function, "entry");
    LLVMBasicBlockRef release = LLVMAppendBasicBlockInContext(context, function, "release");
    LLVMBasicBlockRef done = LLVMAppendBasicBlockInContext(context, function, "done");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, entry);
    LLVMValueRef object = LLVMGetParam(function, 0);
    LLVMValueRef isNull = LLVMBuildICmp(builder, LLVMIntEQ, object, LLVMConstNull(pointerType), "object_is_null");
    LLVMBuildCondBr(builder, isNull, done, release);
    LLVMPositionBuilderAtEnd(builder, release);
    LLVMValueRef descriptor = LLVMBuildLoad2(builder, pointerType, object, "descriptor");
    LLVMValueRef slotOffset[] = {LLVMConstInt(i64Type, 40, 0)};
    LLVMValueRef slot = LLVMBuildGEP2(builder, i8Type, descriptor, slotOffset, 1, "destruction_slot");
    LLVMValueRef destruction = LLVMBuildLoad2(builder, pointerType, slot, "destruction_entry");
    LLVMValueRef arguments[] = {object};
    LLVMBuildCall2(builder, entryType, destruction, arguments, 1, "");
    LLVMBuildBr(builder, done);
    LLVMPositionBuilderAtEnd(builder, done);
    LLVMBuildRetVoid(builder);
    LLVMDisposeBuilder(builder);
    return function;
}

bool buildEnvironmentExit(LLVMContextRef context, LLVMModuleRef module, LLVMValueRef exitProcess,
                          LLVMTypeRef exitProcessType)
{
    LLVMTypeRef voidType = LLVMVoidTypeInContext(context);
    LLVMTypeRef i32Type = LLVMInt32TypeInContext(context);
    LLVMTypeRef type = functionType(voidType, {i32Type});
    // SL1: the NativeSharp entry may have declared it already, to end the process when `main` returns.
    LLVMValueRef function = findOrDeclare(module, "__nativesharp_environment_exit", type);
    if (function == nullptr || !LLVMIsDeclaration(function))
    {
        return false;
    }

    // CR2: the process exit hook of the image. An entry that starts through the C runtime installs the C runtime's
    //     normal termination here, so a requested exit runs the C runtime exit handlers and C++ global destructors
    //     once. Without a hook (the NativeSharp entry, a NativeSharp DLL) the process ends with ExitProcess, as
    //     before.
    LLVMTypeRef pointerType = LLVMPointerTypeInContext(context, 0);
    LLVMValueRef hook = LLVMAddGlobal(module, pointerType, "nsc_process_exit_hook");
    LLVMTypeRef installType = functionType(voidType, {pointerType});
    LLVMValueRef install = findOrDeclare(module, "__nativesharp_process_exit_install", installType);
    if (hook == nullptr || install == nullptr)
    {
        return false;
    }
    LLVMSetInitializer(hook, LLVMConstNull(pointerType));
    LLVMSetLinkage(hook, LLVMInternalLinkage);
    LLVMValueRef runAtExit = buildAtExitRegistry(context, module);
    if (runAtExit == nullptr)
    {
        return false;
    }
    // L-103: the per-thread registry is built after the process one, so its process detach callback sees the
    // runner of the image's list. Neither depends on the other's symbols being created first: both are reached
    // through `findOrDeclare`.
    if (buildThreadExitRegistry(context, module) == nullptr)
    {
        return false;
    }
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMBasicBlockRef installEntry = LLVMAppendBasicBlockInContext(context, install, "entry");
    LLVMPositionBuilderAtEnd(builder, installEntry);
    LLVMBuildStore(builder, LLVMGetParam(install, 0), hook);
    LLVMBuildRetVoid(builder);

    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, function, "entry");
    LLVMBasicBlockRef hooked = LLVMAppendBasicBlockInContext(context, function, "hooked");
    LLVMBasicBlockRef direct = LLVMAppendBasicBlockInContext(context, function, "direct");
    LLVMPositionBuilderAtEnd(builder, entry);
    // EN: L-103. First of all, the objects with thread storage duration of the calling thread
    //     ([support.start.term]): before the C runtime's termination, which runs the static destructors and the
    //     handlers of `atexit`, and before the image's own exit handlers in the branch without a hook. The
    //     drain is idempotent, so an exit reached after `main` returned finds the list empty.
    // ES: L-103. Primero los objetos de duracion por hilo del hilo que llama: antes de la terminacion del
    //     runtime de C, que ejecuta los destructores estaticos y los manejadores de `atexit`, y antes de los
    //     manejadores de salida de la imagen en la rama sin gancho. El drenaje es idempotente.
    LLVMTypeRef runThreadType = functionType(voidType, {});
    LLVMValueRef runThread = findOrDeclare(module, "__nativesharp_thread_at_exit_run", runThreadType);
    if (runThread == nullptr)
    {
        LLVMDisposeBuilder(builder);
        return false;
    }
    LLVMBuildCall2(builder, runThreadType, runThread, nullptr, 0, "");
    LLVMValueRef installed = LLVMBuildLoad2(builder, pointerType, hook, "exit_hook");
    LLVMValueRef hasHook = LLVMBuildICmp(builder, LLVMIntNE, installed, LLVMConstNull(pointerType), "has_exit_hook");
    LLVMBuildCondBr(builder, hasHook, hooked, direct);
    LLVMValueRef arguments[1] = {LLVMGetParam(function, 0)};
    LLVMPositionBuilderAtEnd(builder, hooked);
    LLVMBuildCall2(builder, exitProcessType, installed, arguments, 1, "");
    LLVMBuildUnreachable(builder);
    LLVMPositionBuilderAtEnd(builder, direct);
    // SL1: a normal termination without a hook runs the image's exit handlers first.
    LLVMBuildCall2(builder, LLVMGlobalGetValueType(runAtExit), runAtExit, nullptr, 0, "");
    // Exactly buildTrap's shape (above in this same file) minus the "+128" abnormal-exit-code
    // offset: this is a NORMAL, user-requested exit, so the caller's exit code is passed to
    // ExitProcess completely unmodified. ExitProcess never returns control to the caller, so
    // the block ends in an LLVM "unreachable" terminator rather than a ret -- there is no
    // meaningful value to return past a call that terminates the whole process.
    LLVMBuildCall2(builder, exitProcessType, exitProcess, arguments, 1, "");
    LLVMBuildUnreachable(builder);
    LLVMDisposeBuilder(builder);
    return true;
}

// Stage 53.2b "Environment (variables)" -- GetEnvironmentVariableA/SetEnvironmentVariableA
// (the ANSI, byte-oriented Win32 variants -- NativeSharp's own `char` is a single byte, see
// integralBitWidth() in ProjectMethodBodyModel.cpp, so ANSI is the honest match; there is no
// UTF-16 anywhere in this compiler yet) both take null-terminated C strings, but a
// NativeSharp.Core.String is NEVER null-terminated -- its layout is exactly
// { i64 length; i8 data[length] }, nothing more, nothing padded on the end. Every wrapper below
// needs a scratch null-terminated copy of a NativeSharp string's bytes before it can call
// either Win32 function, so that copy is factored into this one shared routine instead of
// being written out twice.
//
// This builds the copy at the CURRENT builder position and leaves the builder positioned right
// after the copy completes -- the caller keeps emitting from there, exactly like calling an
// inlined helper function would read at the C++ level, except this one emits LLVM IR blocks
// instead of running immediately. The loop itself follows the exact same
// alloca-index-slot/load/compare/branch shape buildPuts (below) already uses to find a C
// string's length -- same idiom, just copying bytes forward instead of just counting them.
LLVMValueRef buildNullTerminatedCopy(LLVMContextRef context, LLVMBuilderRef builder, LLVMValueRef function,
                                     LLVMValueRef sourceString)
{
    LLVMTypeRef i64Type = LLVMInt64TypeInContext(context);
    LLVMTypeRef i8Type = LLVMInt8TypeInContext(context);

    LLVMBasicBlockRef loopBlock = LLVMAppendBasicBlockInContext(context, function, "copy_loop");
    LLVMBasicBlockRef bodyBlock = LLVMAppendBasicBlockInContext(context, function, "copy_body");
    LLVMBasicBlockRef doneBlock = LLVMAppendBasicBlockInContext(context, function, "copy_done");

    // sourceString's length lives in the first 8 bytes (no GEP needed, same as buildPuts/
    // buildConsoleWrite reading a string's length below); its bytes start right after that,
    // at a flat +8 byte offset (dataOffset for a 1-byte-aligned element -- see
    // 53_1_nativesharp_time.md section on NativeSharp's array/string physical layout).
    LLVMValueRef length = LLVMBuildLoad2(builder, i64Type, sourceString, "source_length");
    LLVMValueRef sourceDataIndex[1] = {LLVMConstInt(i64Type, 8, 0)};
    LLVMValueRef sourceData = LLVMBuildGEP2(builder, i8Type, sourceString, sourceDataIndex, 1, "source_data");
    // A dynamic (non-constant-size) stack allocation -- LLVMBuildArrayAlloca accepts a runtime
    // SSA value for the element count, unlike a plain LLVMBuildAlloca. The scratch buffer only
    // needs to live for the rest of THIS runtime function call (it is read once, by the Win32
    // call the caller makes right after this returns), so the stack is the right place for it:
    // no heap allocation, no need to free it.
    LLVMValueRef bufferSize = LLVMBuildAdd(builder, length, LLVMConstInt(i64Type, 1, 0), "buffer_size");
    LLVMValueRef buffer = LLVMBuildArrayAlloca(builder, i8Type, bufferSize, "ansi_buffer");
    LLVMValueRef indexSlot = LLVMBuildAlloca(builder, i64Type, "copy_index_slot");
    LLVMBuildStore(builder, LLVMConstInt(i64Type, 0, 0), indexSlot);
    LLVMBuildBr(builder, loopBlock);

    LLVMPositionBuilderAtEnd(builder, loopBlock);
    LLVMValueRef index = LLVMBuildLoad2(builder, i64Type, indexSlot, "copy_index");
    LLVMValueRef doneCopying = LLVMBuildICmp(builder, LLVMIntUGE, index, length, "copy_done_cond");
    LLVMBuildCondBr(builder, doneCopying, doneBlock, bodyBlock);

    LLVMPositionBuilderAtEnd(builder, bodyBlock);
    LLVMValueRef srcIndex[1] = {index};
    LLVMValueRef srcPtr = LLVMBuildGEP2(builder, i8Type, sourceData, srcIndex, 1, "copy_src_ptr");
    LLVMValueRef character = LLVMBuildLoad2(builder, i8Type, srcPtr, "copy_char");
    LLVMValueRef dstIndex[1] = {index};
    LLVMValueRef dstPtr = LLVMBuildGEP2(builder, i8Type, buffer, dstIndex, 1, "copy_dst_ptr");
    LLVMBuildStore(builder, character, dstPtr);
    LLVMValueRef nextIndex = LLVMBuildAdd(builder, index, LLVMConstInt(i64Type, 1, 0), "copy_next_index");
    LLVMBuildStore(builder, nextIndex, indexSlot);
    LLVMBuildBr(builder, loopBlock);

    LLVMPositionBuilderAtEnd(builder, doneBlock);
    LLVMValueRef terminatorIndex[1] = {length};
    LLVMValueRef terminatorPtr = LLVMBuildGEP2(builder, i8Type, buffer, terminatorIndex, 1, "copy_terminator_ptr");
    LLVMBuildStore(builder, LLVMConstInt(i8Type, 0, 0), terminatorPtr);
    // Builder is left positioned at doneBlock -- every byte is copied and the terminator is
    // written, so the caller can start using `buffer` as a plain LPCSTR immediately.
    return buffer;
}

// NativeSharp strings are UTF-8. Windows filesystem APIs use UTF-16, so path-bearing runtime
// hooks must cross that boundary explicitly instead of sending UTF-8 bytes to an ANSI (*A) API.
// The returned scratch buffer lives in the caller's stack frame and is always null terminated.
LLVMValueRef buildUtf16NullTerminatedCopy(LLVMContextRef context, LLVMBuilderRef builder, LLVMValueRef sourceString,
                                          LLVMValueRef multiByteToWideChar, LLVMTypeRef multiByteToWideCharType)
{
    LLVMTypeRef i64Type = LLVMInt64TypeInContext(context);
    LLVMTypeRef i32Type = LLVMInt32TypeInContext(context);
    LLVMTypeRef i16Type = LLVMInt16TypeInContext(context);
    LLVMTypeRef i8Type = LLVMInt8TypeInContext(context);
    LLVMTypeRef pointerType = LLVMPointerTypeInContext(context, 0);

    LLVMValueRef length64 = LLVMBuildLoad2(builder, i64Type, sourceString, "utf8_length");
    LLVMValueRef length32 = LLVMBuildTrunc(builder, length64, i32Type, "utf8_length32");
    LLVMValueRef dataIndex[1] = {LLVMConstInt(i64Type, 8, 0)};
    LLVMValueRef data = LLVMBuildGEP2(builder, i8Type, sourceString, dataIndex, 1, "utf8_data");
    LLVMValueRef sizeArguments[6] = {LLVMConstInt(i32Type, 65001, 0), // CP_UTF8
                                     LLVMConstInt(i32Type, 0x8, 0),   // MB_ERR_INVALID_CHARS
                                     data,
                                     length32,
                                     LLVMConstNull(pointerType),
                                     LLVMConstInt(i32Type, 0, 0)};
    LLVMValueRef required =
        LLVMBuildCall2(builder, multiByteToWideCharType, multiByteToWideChar, sizeArguments, 6, "utf16_required");
    LLVMValueRef required64 = LLVMBuildZExt(builder, required, i64Type, "utf16_required64");
    LLVMValueRef capacity = LLVMBuildAdd(builder, required64, LLVMConstInt(i64Type, 1, 0), "utf16_capacity");
    LLVMValueRef buffer = LLVMBuildArrayAlloca(builder, i16Type, capacity, "utf16_buffer");
    LLVMValueRef fillArguments[6] = {
        LLVMConstInt(i32Type, 65001, 0), LLVMConstInt(i32Type, 0x8, 0), data, length32, buffer, required};
    LLVMBuildCall2(builder, multiByteToWideCharType, multiByteToWideChar, fillArguments, 6, "utf16_written");
    LLVMValueRef terminatorIndex[1] = {required64};
    LLVMValueRef terminator = LLVMBuildGEP2(builder, i16Type, buffer, terminatorIndex, 1, "utf16_terminator");
    LLVMBuildStore(builder, LLVMConstInt(i16Type, 0, 0), terminator);
    return buffer;
}

bool buildEnvironmentGetVariable(LLVMContextRef context, LLVMModuleRef module, LLVMValueRef getProcessHeap,
                                 LLVMTypeRef getProcessHeapType, LLVMValueRef heapAlloc, LLVMTypeRef heapAllocType,
                                 LLVMValueRef getEnvironmentVariableA, LLVMTypeRef getEnvironmentVariableAType)
{
    LLVMTypeRef i64Type = LLVMInt64TypeInContext(context);
    LLVMTypeRef i32Type = LLVMInt32TypeInContext(context);
    LLVMTypeRef i8Type = LLVMInt8TypeInContext(context);
    LLVMTypeRef pointerType = LLVMPointerTypeInContext(context, 0);
    LLVMTypeRef type = functionType(pointerType, {pointerType});
    LLVMValueRef function = LLVMAddFunction(module, "__nativesharp_environment_get_variable", type);
    if (function == nullptr)
    {
        return false;
    }

    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, function, "entry");
    LLVMBasicBlockRef emptyResult = LLVMAppendBasicBlockInContext(context, function, "empty_result");
    LLVMBasicBlockRef allocateResult = LLVMAppendBasicBlockInContext(context, function, "allocate_result");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, entry);

    LLVMValueRef nameString = LLVMGetParam(function, 0);
    LLVMValueRef nameBuffer = buildNullTerminatedCopy(context, builder, function, nameString);

    // First call: lpBuffer=NULL, nSize=0 -- Win32's documented idiom for "tell me how big a
    // buffer I need", used instead of guessing a size and possibly having to retry. The return
    // value is the required size INCLUDING the null terminator Win32 always writes; 0 means the
    // variable does not exist (or, indistinguishably, that it errored -- see the comment on
    // emptyResult below for why Stage 53.2b treats both the same way on purpose).
    LLVMValueRef sizeArguments[3] = {nameBuffer, LLVMConstNull(pointerType), LLVMConstInt(i32Type, 0, 0)};
    LLVMValueRef requiredSize = LLVMBuildCall2(builder, getEnvironmentVariableAType, getEnvironmentVariableA,
                                               sizeArguments, 3, "required_size");
    LLVMValueRef notFound = LLVMBuildICmp(builder, LLVMIntEQ, requiredSize, LLVMConstInt(i32Type, 0, 0), "not_found");
    LLVMBuildCondBr(builder, notFound, emptyResult, allocateResult);

    // Stage 53.2b deliberately does NOT distinguish "variable does not exist" from "Win32
    // returned an error" -- both collapse to an empty NativeSharp string. A future round could
    // add a bool-returning TryGetEnvironmentVariable if that distinction turns out to matter for
    // a real caller; for this round, "" is the same deliberate simplification already applied
    // to null-vs-missing elsewhere in this project (see Environment.ns's header comment).
    LLVMPositionBuilderAtEnd(builder, emptyResult);
    LLVMValueRef emptyHeap = LLVMBuildCall2(builder, getProcessHeapType, getProcessHeap, nullptr, 0, "empty_heap");
    LLVMValueRef emptyAllocArguments[3] = {emptyHeap, LLVMConstInt(i32Type, 0, 0), LLVMConstInt(i64Type, 8, 0)};
    LLVMValueRef emptyString =
        LLVMBuildCall2(builder, heapAllocType, heapAlloc, emptyAllocArguments, 3, "empty_string");
    LLVMBuildStore(builder, LLVMConstInt(i64Type, 0, 0), emptyString);
    LLVMBuildRet(builder, emptyString);

    LLVMPositionBuilderAtEnd(builder, allocateResult);
    // Allocate exactly 8 (the { i64 length; ... } header) + requiredSize bytes: requiredSize
    // already includes room for Win32's null terminator, which becomes one harmless trailing
    // byte beyond what the NativeSharp `length` field below claims -- nothing in this compiler
    // ever reads past `length`, so that extra byte is simply unused padding, not a bug.
    LLVMValueRef requiredSize64 = LLVMBuildZExt(builder, requiredSize, i64Type, "required_size64");
    LLVMValueRef totalSize = LLVMBuildAdd(builder, requiredSize64, LLVMConstInt(i64Type, 8, 0), "total_size");
    LLVMValueRef heap = LLVMBuildCall2(builder, getProcessHeapType, getProcessHeap, nullptr, 0, "heap");
    LLVMValueRef allocArguments[3] = {heap, LLVMConstInt(i32Type, 0, 0), totalSize};
    LLVMValueRef resultString = LLVMBuildCall2(builder, heapAllocType, heapAlloc, allocArguments, 3, "result_string");
    LLVMValueRef charCount = LLVMBuildSub(builder, requiredSize64, LLVMConstInt(i64Type, 1, 0), "char_count");
    LLVMBuildStore(builder, charCount, resultString);
    LLVMValueRef resultDataIndex[1] = {LLVMConstInt(i64Type, 8, 0)};
    LLVMValueRef resultData = LLVMBuildGEP2(builder, i8Type, resultString, resultDataIndex, 1, "result_data");
    // Second call: this time with a real buffer sized exactly to what the first call reported.
    // Between the two calls another process (or, once Stage 54 threading exists, another
    // thread) could in principle change the same environment variable -- Stage 53.2b does not
    // guard against that race, matching this compiler's current single-threaded scope; it is
    // the same category of "not applicable yet" as every other race-condition concern noted as
    // out of scope until Stage 54 exists.
    LLVMValueRef fillArguments[3] = {nameBuffer, resultData, requiredSize};
    LLVMBuildCall2(builder, getEnvironmentVariableAType, getEnvironmentVariableA, fillArguments, 3, "fill_result");
    LLVMBuildRet(builder, resultString);

    LLVMDisposeBuilder(builder);
    return true;
}

bool buildEnvironmentSetVariable(LLVMContextRef context, LLVMModuleRef module, LLVMValueRef setEnvironmentVariableA,
                                 LLVMTypeRef setEnvironmentVariableAType)
{
    LLVMTypeRef voidType = LLVMVoidTypeInContext(context);
    LLVMTypeRef pointerType = LLVMPointerTypeInContext(context, 0);
    LLVMTypeRef type = functionType(voidType, {pointerType, pointerType});
    LLVMValueRef function = LLVMAddFunction(module, "__nativesharp_environment_set_variable", type);
    if (function == nullptr)
    {
        return false;
    }

    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, function, "entry");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, entry);

    LLVMValueRef nameString = LLVMGetParam(function, 0);
    LLVMValueRef valueString = LLVMGetParam(function, 1);
    // Two independent null-terminated copies -- one per NativeSharp string argument. Calling
    // the shared helper twice inside the same function is fine: LLVM auto-uniquifies the block
    // names ("copy_loop" then "copy_loop.1", etc.), there is no collision.
    LLVMValueRef nameBuffer = buildNullTerminatedCopy(context, builder, function, nameString);
    LLVMValueRef valueBuffer = buildNullTerminatedCopy(context, builder, function, valueString);

    LLVMValueRef arguments[2] = {nameBuffer, valueBuffer};
    LLVMBuildCall2(builder, setEnvironmentVariableAType, setEnvironmentVariableA, arguments, 2, "");
    // SetEnvironmentVariableA's BOOL return is discarded -- same documented rationale as
    // buildOutParamI64Call in Stage 53.1: the only realistic failure mode here (the process
    // environment block running out of memory) is not something Stage 53.2b's scope surfaces as
    // a NativeSharp-visible error. A future round could add a bool-returning
    // TrySetEnvironmentVariable if that turns out to matter for a real caller.
    LLVMBuildRetVoid(builder);
    LLVMDisposeBuilder(builder);
    return true;
}

// Stage 53.3 "Filesystem/Paths" -- GetFileAttributesA/DeleteFileA/CreateDirectoryA, all ANSI
// (see the comment on buildNullTerminatedCopy above for why). Every one of the four functions
// below starts by turning its one NativeSharp string argument (a path) into a null-terminated
// ANSI copy via that same shared helper -- exactly the pattern Stage 53.2b established for
// Environment's two wrappers, just with one string argument instead of one or two.
//
// File.Exists/Directory.Exists both go through GetFileAttributesA, a single call that returns
// one DWORD of bit flags -- no struct marshaling, no second call, much simpler than
// GetEnvironmentVariableA's two-call "ask the size, then fill it" dance. Two Win32 constants
// decide the answer:
//   INVALID_FILE_ATTRIBUTES (0xFFFFFFFF) -- the path does not exist (or GetFileAttributesA
//     failed for some other reason; Stage 53.3 does not distinguish those two cases, the same
//     deliberate simplification Stage 53.2b already applied to a missing environment variable).
//   FILE_ATTRIBUTE_DIRECTORY (0x10) -- set when the path IS a directory. File.Exists must
//     answer false for a path that is a directory (matching real .NET's System.IO.File.Exists);
//     Directory.Exists checks the exact same bit the other way around.
bool buildFileExists(LLVMContextRef context, LLVMModuleRef module, LLVMValueRef getFileAttributesW,
                     LLVMTypeRef getFileAttributesWType, LLVMValueRef multiByteToWideChar,
                     LLVMTypeRef multiByteToWideCharType)
{
    LLVMTypeRef i32Type = LLVMInt32TypeInContext(context);
    LLVMTypeRef i1Type = LLVMInt1TypeInContext(context);
    LLVMTypeRef pointerType = LLVMPointerTypeInContext(context, 0);
    LLVMTypeRef type = functionType(i1Type, {pointerType});
    LLVMValueRef function = LLVMAddFunction(module, "__nativesharp_file_exists", type);
    if (function == nullptr)
    {
        return false;
    }

    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, function, "entry");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, entry);

    LLVMValueRef pathString = LLVMGetParam(function, 0);
    LLVMValueRef pathBuffer =
        buildUtf16NullTerminatedCopy(context, builder, pathString, multiByteToWideChar, multiByteToWideCharType);
    LLVMValueRef arguments[1] = {pathBuffer};
    LLVMValueRef attributes =
        LLVMBuildCall2(builder, getFileAttributesWType, getFileAttributesW, arguments, 1, "attributes");

    LLVMValueRef isInvalid =
        LLVMBuildICmp(builder, LLVMIntEQ, attributes, LLVMConstInt(i32Type, 0xFFFFFFFFu, 0), "is_invalid");
    LLVMValueRef directoryBit = LLVMBuildAnd(builder, attributes, LLVMConstInt(i32Type, 0x10, 0), "directory_bit");
    LLVMValueRef isDirectory =
        LLVMBuildICmp(builder, LLVMIntNE, directoryBit, LLVMConstInt(i32Type, 0, 0), "is_directory");
    // exists == NOT(invalid OR is-a-directory) -- a plain file exists only when the path
    // resolved to something real AND that something is not a directory.
    LLVMValueRef notFile = LLVMBuildOr(builder, isInvalid, isDirectory, "not_file");
    LLVMValueRef exists = LLVMBuildNot(builder, notFile, "file_exists");
    LLVMBuildRet(builder, exists);
    LLVMDisposeBuilder(builder);
    return true;
}

bool buildDirectoryExists(LLVMContextRef context, LLVMModuleRef module, LLVMValueRef getFileAttributesW,
                          LLVMTypeRef getFileAttributesWType, LLVMValueRef multiByteToWideChar,
                          LLVMTypeRef multiByteToWideCharType)
{
    LLVMTypeRef i32Type = LLVMInt32TypeInContext(context);
    LLVMTypeRef i1Type = LLVMInt1TypeInContext(context);
    LLVMTypeRef pointerType = LLVMPointerTypeInContext(context, 0);
    LLVMTypeRef type = functionType(i1Type, {pointerType});
    LLVMValueRef function = LLVMAddFunction(module, "__nativesharp_directory_exists", type);
    if (function == nullptr)
    {
        return false;
    }

    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, function, "entry");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, entry);

    LLVMValueRef pathString = LLVMGetParam(function, 0);
    LLVMValueRef pathBuffer =
        buildUtf16NullTerminatedCopy(context, builder, pathString, multiByteToWideChar, multiByteToWideCharType);
    LLVMValueRef arguments[1] = {pathBuffer};
    LLVMValueRef attributes =
        LLVMBuildCall2(builder, getFileAttributesWType, getFileAttributesW, arguments, 1, "attributes");

    LLVMValueRef isInvalid =
        LLVMBuildICmp(builder, LLVMIntEQ, attributes, LLVMConstInt(i32Type, 0xFFFFFFFFu, 0), "is_invalid");
    LLVMValueRef directoryBit = LLVMBuildAnd(builder, attributes, LLVMConstInt(i32Type, 0x10, 0), "directory_bit");
    LLVMValueRef isDirectory =
        LLVMBuildICmp(builder, LLVMIntNE, directoryBit, LLVMConstInt(i32Type, 0, 0), "is_directory");
    // exists == (NOT invalid) AND is-a-directory -- the mirror image of buildFileExists above.
    LLVMValueRef notInvalid = LLVMBuildNot(builder, isInvalid, "not_invalid");
    LLVMValueRef exists = LLVMBuildAnd(builder, notInvalid, isDirectory, "directory_exists");
    LLVMBuildRet(builder, exists);
    LLVMDisposeBuilder(builder);
    return true;
}

bool buildFileDelete(LLVMContextRef context, LLVMModuleRef module, LLVMValueRef deleteFileA,
                     LLVMTypeRef deleteFileAType, LLVMValueRef multiByteToWideChar, LLVMTypeRef multiByteToWideCharType)
{
    LLVMTypeRef voidType = LLVMVoidTypeInContext(context);
    LLVMTypeRef pointerType = LLVMPointerTypeInContext(context, 0);
    LLVMTypeRef type = functionType(voidType, {pointerType});
    LLVMValueRef function = LLVMAddFunction(module, "__nativesharp_file_delete", type);
    if (function == nullptr)
    {
        return false;
    }

    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, function, "entry");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, entry);

    LLVMValueRef pathString = LLVMGetParam(function, 0);
    LLVMValueRef pathBuffer =
        buildUtf16NullTerminatedCopy(context, builder, pathString, multiByteToWideChar, multiByteToWideCharType);
    LLVMValueRef arguments[1] = {pathBuffer};
    LLVMBuildCall2(builder, deleteFileAType, deleteFileA, arguments, 1, "");
    // DeleteFileA's BOOL return is discarded -- same rationale as SetEnvironmentVariableA above:
    // deleting a path that does not exist, or one this process lacks permission for, is not
    // something Stage 53.3's scope surfaces as a NativeSharp-visible error yet. A future round
    // could add a bool-returning TryDelete if that turns out to matter for a real caller.
    LLVMBuildRetVoid(builder);
    LLVMDisposeBuilder(builder);
    return true;
}

bool buildDirectoryCreate(LLVMContextRef context, LLVMModuleRef module, LLVMValueRef createDirectoryA,
                          LLVMTypeRef createDirectoryAType, LLVMValueRef multiByteToWideChar,
                          LLVMTypeRef multiByteToWideCharType)
{
    LLVMTypeRef voidType = LLVMVoidTypeInContext(context);
    LLVMTypeRef pointerType = LLVMPointerTypeInContext(context, 0);
    LLVMTypeRef type = functionType(voidType, {pointerType});
    LLVMValueRef function = LLVMAddFunction(module, "__nativesharp_directory_create", type);
    if (function == nullptr)
    {
        return false;
    }

    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, function, "entry");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, entry);

    LLVMValueRef pathString = LLVMGetParam(function, 0);
    LLVMValueRef pathBuffer =
        buildUtf16NullTerminatedCopy(context, builder, pathString, multiByteToWideChar, multiByteToWideCharType);
    // CreateDirectoryA(lpPathName, lpSecurityAttributes) -- NULL for the second argument means
    // "use default security attributes", the same thing every other allocation in this runtime
    // already does implicitly (HeapAlloc's process heap has no per-object security choice to
    // make in the first place).
    LLVMValueRef arguments[2] = {pathBuffer, LLVMConstNull(pointerType)};
    LLVMBuildCall2(builder, createDirectoryAType, createDirectoryA, arguments, 2, "");
    // BOOL return discarded -- same rationale as buildFileDelete above (the parent directory not
    // existing, or the directory already existing, are not surfaced as NativeSharp-visible
    // errors in this round; a future TryCreateDirectory could add that).
    LLVMBuildRetVoid(builder);
    LLVMDisposeBuilder(builder);
    return true;
}

// Stage 53.4 "Filesystem/Paths (cierre)" -- RemoveDirectoryA. Calco letra por letra de
// buildFileDelete arriba (mismo shape: un string, void, BOOL descartado), solo cambia la
// funcion Win32 real que se llama. Ver el comentario de cabecera de buildFileDelete para la
// justificacion completa de por que se descarta el BOOL de retorno.
bool buildDirectoryDelete(LLVMContextRef context, LLVMModuleRef module, LLVMValueRef removeDirectoryA,
                          LLVMTypeRef removeDirectoryAType, LLVMValueRef multiByteToWideChar,
                          LLVMTypeRef multiByteToWideCharType)
{
    LLVMTypeRef voidType = LLVMVoidTypeInContext(context);
    LLVMTypeRef pointerType = LLVMPointerTypeInContext(context, 0);
    LLVMTypeRef type = functionType(voidType, {pointerType});
    LLVMValueRef function = LLVMAddFunction(module, "__nativesharp_directory_delete", type);
    if (function == nullptr)
    {
        return false;
    }

    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, function, "entry");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, entry);

    LLVMValueRef pathString = LLVMGetParam(function, 0);
    LLVMValueRef pathBuffer =
        buildUtf16NullTerminatedCopy(context, builder, pathString, multiByteToWideChar, multiByteToWideCharType);
    LLVMValueRef arguments[1] = {pathBuffer};
    LLVMBuildCall2(builder, removeDirectoryAType, removeDirectoryA, arguments, 1, "");
    // BOOL return discarded -- same rationale as buildFileDelete/buildDirectoryCreate above.
    // Nota real de Win32 (no una simplificacion de este compilador): RemoveDirectoryA solo borra
    // directorios VACIOS -- un directorio con contenido simplemente no se borra, sin que haya
    // forma de distinguir ese caso de "no existia" bajo esta simplificacion.
    LLVMBuildRetVoid(builder);
    LLVMDisposeBuilder(builder);
    return true;
}

// Stage 53.3b "Filesystem/Paths (contenido de archivo)" -- the piece Stage 53.3's first round
// deliberately deferred (see File.ns): CreateFileA + GetFileSizeEx + ReadFile/WriteFile +
// CloseHandle, a genuinely longer Win32 sequence than the single-call operations Stage 53 has
// used so far (all of them still ANSI, same reason as ever -- see buildNullTerminatedCopy).
//
// A detail worth calling out explicitly: unlike the PATH argument (which every one of these
// three functions still turns into a null-terminated copy via buildNullTerminatedCopy, because
// CreateFileA needs an LPCSTR), the string CONTENT that WriteAllText/AppendAllText write does
// NOT need that treatment. WriteFile takes an explicit byte buffer plus an explicit byte count
// (no null terminator anywhere in its contract) -- so a NativeSharp string's own data pointer
// (its bytes start at a flat +8 byte offset, see buildNullTerminatedCopy's comment) can be
// handed to WriteFile completely as-is. Only path arguments need the null-terminated detour;
// content arguments never do.
//
// All three check for INVALID_HANDLE_VALUE the same way: CreateFileA returns HANDLE, a pointer
// type in the C API, but INVALID_HANDLE_VALUE is defined as (HANDLE)-1 -- every bit set. That is
// awkward to compare directly as a pointer constant across LLVM versions/opaque-pointer modes, so
// each function converts the returned handle to i64 with LLVMBuildPtrToInt first and compares
// against the all-ones 64-bit constant, which is unambiguous.
LLVMValueRef buildEmptyHeapValue(LLVMBuilderRef builder, LLVMValueRef getProcessHeap, LLVMTypeRef getProcessHeapType,
                                 LLVMValueRef heapAlloc, LLVMTypeRef heapAllocType, LLVMTypeRef i32Type,
                                 LLVMTypeRef i64Type, const char* heapName, const char* resultName)
{
    LLVMValueRef emptyHeap = LLVMBuildCall2(builder, getProcessHeapType, getProcessHeap, nullptr, 0, heapName);
    LLVMValueRef emptyAllocArguments[3] = {emptyHeap, LLVMConstInt(i32Type, 0, 0), LLVMConstInt(i64Type, 8, 0)};
    LLVMValueRef emptyValue = LLVMBuildCall2(builder, heapAllocType, heapAlloc, emptyAllocArguments, 3, resultName);
    LLVMBuildStore(builder, LLVMConstInt(i64Type, 0, 0), emptyValue);
    return emptyValue;
}

bool buildFileReadAllText(LLVMContextRef context, LLVMModuleRef module, LLVMValueRef getProcessHeap,
                          LLVMTypeRef getProcessHeapType, LLVMValueRef heapAlloc, LLVMTypeRef heapAllocType,
                          LLVMValueRef createFileW, LLVMTypeRef createFileWType, LLVMValueRef multiByteToWideChar,
                          LLVMTypeRef multiByteToWideCharType, LLVMValueRef getFileSizeEx,
                          LLVMTypeRef getFileSizeExType, LLVMValueRef readFile, LLVMTypeRef readFileType,
                          LLVMValueRef closeHandle, LLVMTypeRef closeHandleType)
{
    LLVMTypeRef i64Type = LLVMInt64TypeInContext(context);
    LLVMTypeRef i32Type = LLVMInt32TypeInContext(context);
    LLVMTypeRef i8Type = LLVMInt8TypeInContext(context);
    LLVMTypeRef pointerType = LLVMPointerTypeInContext(context, 0);
    LLVMTypeRef type = functionType(pointerType, {pointerType});
    LLVMValueRef function = LLVMAddFunction(module, "__nativesharp_file_read_all_text", type);
    if (function == nullptr)
    {
        return false;
    }

    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, function, "entry");
    LLVMBasicBlockRef emptyResult = LLVMAppendBasicBlockInContext(context, function, "empty_result");
    LLVMBasicBlockRef haveHandle = LLVMAppendBasicBlockInContext(context, function, "have_handle");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, entry);

    LLVMValueRef pathString = LLVMGetParam(function, 0);
    LLVMValueRef pathBuffer =
        buildUtf16NullTerminatedCopy(context, builder, pathString, multiByteToWideChar, multiByteToWideCharType);
    // GENERIC_READ=0x80000000, FILE_SHARE_READ=0x1 (other readers may open the same file
    // concurrently -- there is no writer in this picture yet), lpSecurityAttributes=NULL,
    // OPEN_EXISTING=3 (fail if the file does not exist -- ReadAllText should never CREATE a
    // file), FILE_ATTRIBUTE_NORMAL=0x80, hTemplateFile=NULL.
    LLVMValueRef createArguments[7] = {pathBuffer,
                                       LLVMConstInt(i32Type, 0x80000000u, 0),
                                       LLVMConstInt(i32Type, 0x1, 0),
                                       LLVMConstNull(pointerType),
                                       LLVMConstInt(i32Type, 3, 0),
                                       LLVMConstInt(i32Type, 0x80, 0),
                                       LLVMConstNull(pointerType)};
    LLVMValueRef handle = LLVMBuildCall2(builder, createFileWType, createFileW, createArguments, 7, "handle");
    LLVMValueRef handleAsInt = LLVMBuildPtrToInt(builder, handle, i64Type, "handle_as_int");
    LLVMValueRef invalidHandle = LLVMConstInt(i64Type, static_cast<unsigned long long>(-1), 0);
    LLVMValueRef isInvalid = LLVMBuildICmp(builder, LLVMIntEQ, handleAsInt, invalidHandle, "is_invalid");
    LLVMBuildCondBr(builder, isInvalid, emptyResult, haveHandle);

    // File does not exist (or CreateFileA failed for any other reason) -- Stage 53.3b does not
    // distinguish those cases, the same deliberate simplification already applied to a missing
    // environment variable (53.2b) and to File.Exists/Directory.Exists (53.3): collapse every
    // failure into an empty NativeSharp string, rather than throwing an exception (this compiler
    // has exceptions since Stage 45, but wiring Win32 error codes into NativeSharp exceptions is
    // its own piece of design work, deliberately out of scope here).
    LLVMPositionBuilderAtEnd(builder, emptyResult);
    LLVMValueRef emptyString = buildEmptyHeapValue(builder, getProcessHeap, getProcessHeapType, heapAlloc,
                                                   heapAllocType, i32Type, i64Type, "empty_heap", "empty_string");
    LLVMBuildRet(builder, emptyString);

    LLVMPositionBuilderAtEnd(builder, haveHandle);
    // sizeSlot starts at 0 -- if GetFileSizeEx itself fails (its BOOL return is not checked,
    // same "not surfaced as a NativeSharp-visible error yet" rationale as every other discarded
    // BOOL in this file), the slot keeps its safe default instead of holding uninitialized
    // garbage, so the worst case degrades to "read zero bytes", never undefined behavior.
    LLVMValueRef sizeSlot = LLVMBuildAlloca(builder, i64Type, "size_slot");
    LLVMBuildStore(builder, LLVMConstInt(i64Type, 0, 0), sizeSlot);
    LLVMValueRef sizeArguments[2] = {handle, sizeSlot};
    LLVMBuildCall2(builder, getFileSizeExType, getFileSizeEx, sizeArguments, 2, "");
    LLVMValueRef size = LLVMBuildLoad2(builder, i64Type, sizeSlot, "size");

    LLVMValueRef heap = LLVMBuildCall2(builder, getProcessHeapType, getProcessHeap, nullptr, 0, "heap");
    LLVMValueRef totalSize = LLVMBuildAdd(builder, size, LLVMConstInt(i64Type, 8, 0), "total_size");
    LLVMValueRef allocArguments[3] = {heap, LLVMConstInt(i32Type, 0, 0), totalSize};
    LLVMValueRef resultString = LLVMBuildCall2(builder, heapAllocType, heapAlloc, allocArguments, 3, "result_string");
    LLVMBuildStore(builder, size, resultString);
    LLVMValueRef resultDataIndex[1] = {LLVMConstInt(i64Type, 8, 0)};
    LLVMValueRef resultData = LLVMBuildGEP2(builder, i8Type, resultString, resultDataIndex, 1, "result_data");

    // ReadFile's nNumberOfBytesToRead is a 32-bit DWORD, but a NativeSharp string's length is a
    // 64-bit i64 -- this truncation means a file bigger than ~4 GiB would read only its first
    // ~4 GiB. Deliberately out of scope for this round (a multi-chunk read loop would be needed
    // to handle that correctly): the target domain for this compiler (see
    // claude/03_posicionamiento.md) makes a multi-gigabyte TEXT file an unrealistic input for
    // ReadAllText specifically.
    LLVMValueRef sizeI32 = LLVMBuildTrunc(builder, size, i32Type, "size_i32");
    LLVMValueRef bytesReadSlot = LLVMBuildAlloca(builder, i32Type, "bytes_read_slot");
    LLVMBuildStore(builder, LLVMConstInt(i32Type, 0, 0), bytesReadSlot);
    LLVMValueRef readArguments[5] = {handle, resultData, sizeI32, bytesReadSlot, LLVMConstNull(pointerType)};
    LLVMBuildCall2(builder, readFileType, readFile, readArguments, 5, "");
    LLVMValueRef closeArguments[1] = {handle};
    LLVMBuildCall2(builder, closeHandleType, closeHandle, closeArguments, 1, "");
    LLVMBuildRet(builder, resultString);

    LLVMDisposeBuilder(builder);
    return true;
}

// Bloque 4, fase A -- SHR-030. `File.GetSize(path)`: cuanto ocupa un archivo, sin leerlo.
//
// POR QUE EXISTE Y NO SE DEDUCE DE ReadAllBytes. El driver necesita el tamano ANTES de decidir
// como leer: para reservar el buffer exacto, para saltarse un archivo vacio, o para no intentar
// meter en memoria algo que no cabe. Deducirlo leyendo el archivo entero es justo lo contrario de
// lo que se quiere.
//
// DEVUELVE -1 CUANDO NO SE PUDO. Y esa es la unica diferencia de criterio con el resto de esta
// familia. `File.ReadAllText` colapsa cualquier fallo en la cadena vacia y `File.Exists` en false,
// porque ahi el valor de fallo es indistinguible de un resultado legitimo y da igual. Aqui no:
// **0 es el tamano de un archivo vacio**, que existe y es un caso normal. Devolver 0 para "no se
// pudo abrir" haria imposible distinguir un archivo vacio de uno que no esta, y esa distincion es
// justo la que el driver necesita. -1 no colisiona con ningun tamano posible.
//
// POR ESO SI SE MIRA EL BOOL de GetFileSizeEx, a diferencia de buildFileReadAllText, que lo
// descarta con su motivo escrito. Alli el peor caso al ignorarlo es leer cero bytes; aqui el
// resultado ES el tamano, y devolver un cero silencioso seria devolver un dato falso.
bool buildFileGetSize(LLVMContextRef context, LLVMModuleRef module, LLVMValueRef createFileW,
                      LLVMTypeRef createFileWType, LLVMValueRef multiByteToWideChar,
                      LLVMTypeRef multiByteToWideCharType, LLVMValueRef getFileSizeEx, LLVMTypeRef getFileSizeExType,
                      LLVMValueRef closeHandle, LLVMTypeRef closeHandleType)
{
    LLVMTypeRef i64Type = LLVMInt64TypeInContext(context);
    LLVMTypeRef i32Type = LLVMInt32TypeInContext(context);
    LLVMTypeRef pointerType = LLVMPointerTypeInContext(context, 0);
    LLVMTypeRef type = functionType(i64Type, {pointerType});
    LLVMValueRef function = LLVMAddFunction(module, "__nativesharp_file_get_size", type);
    if (function == nullptr)
    {
        return false;
    }

    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, function, "entry");
    LLVMBasicBlockRef failed = LLVMAppendBasicBlockInContext(context, function, "failed");
    LLVMBasicBlockRef haveHandle = LLVMAppendBasicBlockInContext(context, function, "have_handle");
    LLVMBasicBlockRef sizeFailed = LLVMAppendBasicBlockInContext(context, function, "size_failed");
    LLVMBasicBlockRef sizeOk = LLVMAppendBasicBlockInContext(context, function, "size_ok");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, entry);

    LLVMValueRef pathString = LLVMGetParam(function, 0);
    // EN: The path is UTF-8; CreateFileW receives it as UTF-16 so a non-ASCII path opens the same
    //     file that File.Exists and ReadAllText see (CreateFileA read it in the ANSI code page).
    // ES: La ruta es UTF-8; CreateFileW la recibe en UTF-16 para que una ruta no ASCII abra el
    //     mismo archivo que ven File.Exists y ReadAllText (CreateFileA la leia en la pagina ANSI).
    LLVMValueRef pathBuffer =
        buildUtf16NullTerminatedCopy(context, builder, pathString, multiByteToWideChar, multiByteToWideCharType);
    // Los mismos siete argumentos que buildFileReadAllText, y por los mismos motivos:
    // GENERIC_READ=0x80000000, FILE_SHARE_READ=0x1, sin atributos de seguridad, OPEN_EXISTING=3
    // (preguntar el tamano no puede CREAR el archivo), FILE_ATTRIBUTE_NORMAL=0x80, sin plantilla.
    LLVMValueRef createArguments[7] = {pathBuffer,
                                       LLVMConstInt(i32Type, 0x80000000u, 0),
                                       LLVMConstInt(i32Type, 0x1, 0),
                                       LLVMConstNull(pointerType),
                                       LLVMConstInt(i32Type, 3, 0),
                                       LLVMConstInt(i32Type, 0x80, 0),
                                       LLVMConstNull(pointerType)};
    LLVMValueRef handle = LLVMBuildCall2(builder, createFileWType, createFileW, createArguments, 7, "handle");
    LLVMValueRef handleAsInt = LLVMBuildPtrToInt(builder, handle, i64Type, "handle_as_int");
    LLVMValueRef invalidHandle = LLVMConstInt(i64Type, static_cast<unsigned long long>(-1), 0);
    LLVMValueRef isInvalid = LLVMBuildICmp(builder, LLVMIntEQ, handleAsInt, invalidHandle, "is_invalid");
    LLVMBuildCondBr(builder, isInvalid, failed, haveHandle);

    // No se pudo abrir: no existe, no hay permiso, o esta bloqueado. -1, sin distinguir cual --
    // la misma simplificacion deliberada del resto de la familia (los codigos de error de Win32
    // no estan cableados a excepciones de NativeSharp, y eso es su propio trabajo de diseno).
    LLVMPositionBuilderAtEnd(builder, failed);
    LLVMBuildRet(builder, LLVMConstInt(i64Type, static_cast<unsigned long long>(-1), 0));

    LLVMPositionBuilderAtEnd(builder, haveHandle);
    LLVMValueRef sizeSlot = LLVMBuildAlloca(builder, i64Type, "size_slot");
    LLVMBuildStore(builder, LLVMConstInt(i64Type, 0, 0), sizeSlot);
    LLVMValueRef sizeArguments[2] = {handle, sizeSlot};
    LLVMValueRef sizeOkFlag =
        LLVMBuildCall2(builder, getFileSizeExType, getFileSizeEx, sizeArguments, 2, "size_ok_flag");
    // El handle se cierra en LOS DOS caminos, y por eso se cierra aqui, antes de la bifurcacion:
    // un `return` temprano que se deje el handle abierto es una fuga que no da la cara hasta que
    // el proceso lleva horas corriendo.
    LLVMValueRef closeArguments[1] = {handle};
    LLVMBuildCall2(builder, closeHandleType, closeHandle, closeArguments, 1, "");
    LLVMValueRef sizeFailedFlag =
        LLVMBuildICmp(builder, LLVMIntEQ, sizeOkFlag, LLVMConstInt(i32Type, 0, 0), "size_failed_flag");
    LLVMBuildCondBr(builder, sizeFailedFlag, sizeFailed, sizeOk);

    LLVMPositionBuilderAtEnd(builder, sizeFailed);
    LLVMBuildRet(builder, LLVMConstInt(i64Type, static_cast<unsigned long long>(-1), 0));

    LLVMPositionBuilderAtEnd(builder, sizeOk);
    LLVMValueRef size = LLVMBuildLoad2(builder, i64Type, sizeSlot, "size");
    LLVMBuildRet(builder, size);

    LLVMDisposeBuilder(builder);
    return true;
}

// Bloque 4, fase A -- SHR-028. `File.ReadAllBytes(path)`.
//
// ES EL MISMO CODIGO QUE buildFileReadAllText, Y NO ES PEREZA. Un `byte[]` de NativeSharp y un
// `string` de NativeSharp tienen el MISMO layout en memoria: { i64 longitud; los datos justo
// detras }. Se comprobo mirando el IR de `new byte[8]`, que pide 16 bytes -- 8 de cabecera y 8 de
// datos. Leer un archivo entero a memoria produce exactamente esa forma, se llame como se llame.
//
// POR QUE ENTONCES DOS HOOKS Y NO UNO. Porque el que los distingue es el FRONTEND, por la clave de
// tipo del valor devuelto (`builtin:byte[]` contra `builtin:string`), y esa distincion tiene que
// sobrevivir hasta el IR para que el codigo de arriba sepa que tiene. Compartir el simbolo
// obligaria a que la bajada eligiera el tipo de salida por su cuenta, que es justo la clase de
// decision que no debe estar ahi. El coste son sesenta lineas de IR duplicadas en el runtime; el
// beneficio es que el tipo lo decide quien lo sabe.
//
// LA DIFERENCIA REAL CON ReadAllText es el truncamiento a 32 bits de ReadFile: alli el comentario
// dice que un fichero de TEXTO de mas de 4 GiB es irreal en este dominio, y es cierto. Aqui un
// .obj de esa talla tampoco es realista, pero el argumento ya no es el mismo, asi que queda dicho
// aparte: si algun dia hace falta, la solucion es un bucle de lectura por trozos, no un cambio de
// tipo.
bool buildFileReadAllBytes(LLVMContextRef context, LLVMModuleRef module, LLVMValueRef getProcessHeap,
                           LLVMTypeRef getProcessHeapType, LLVMValueRef heapAlloc, LLVMTypeRef heapAllocType,
                           LLVMValueRef createFileW, LLVMTypeRef createFileWType, LLVMValueRef multiByteToWideChar,
                           LLVMTypeRef multiByteToWideCharType, LLVMValueRef getFileSizeEx,
                           LLVMTypeRef getFileSizeExType, LLVMValueRef readFile, LLVMTypeRef readFileType,
                           LLVMValueRef closeHandle, LLVMTypeRef closeHandleType)
{
    LLVMTypeRef i64Type = LLVMInt64TypeInContext(context);
    LLVMTypeRef i32Type = LLVMInt32TypeInContext(context);
    LLVMTypeRef i8Type = LLVMInt8TypeInContext(context);
    LLVMTypeRef pointerType = LLVMPointerTypeInContext(context, 0);
    LLVMTypeRef type = functionType(pointerType, {pointerType});
    LLVMValueRef function = LLVMAddFunction(module, "__nativesharp_file_read_all_bytes", type);
    if (function == nullptr)
    {
        return false;
    }

    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, function, "entry");
    LLVMBasicBlockRef emptyResult = LLVMAppendBasicBlockInContext(context, function, "empty_result");
    LLVMBasicBlockRef haveHandle = LLVMAppendBasicBlockInContext(context, function, "have_handle");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, entry);

    LLVMValueRef pathString = LLVMGetParam(function, 0);
    // EN: The path is UTF-8; CreateFileW receives it as UTF-16 so a non-ASCII path opens the same
    //     file that File.Exists and ReadAllText see (CreateFileA read it in the ANSI code page).
    // ES: La ruta es UTF-8; CreateFileW la recibe en UTF-16 para que una ruta no ASCII abra el
    //     mismo archivo que ven File.Exists y ReadAllText (CreateFileA la leia en la pagina ANSI).
    LLVMValueRef pathBuffer =
        buildUtf16NullTerminatedCopy(context, builder, pathString, multiByteToWideChar, multiByteToWideCharType);
    LLVMValueRef createArguments[7] = {pathBuffer,
                                       LLVMConstInt(i32Type, 0x80000000u, 0),
                                       LLVMConstInt(i32Type, 0x1, 0),
                                       LLVMConstNull(pointerType),
                                       LLVMConstInt(i32Type, 3, 0),
                                       LLVMConstInt(i32Type, 0x80, 0),
                                       LLVMConstNull(pointerType)};
    LLVMValueRef handle = LLVMBuildCall2(builder, createFileWType, createFileW, createArguments, 7, "handle");
    LLVMValueRef handleAsInt = LLVMBuildPtrToInt(builder, handle, i64Type, "handle_as_int");
    LLVMValueRef invalidHandle = LLVMConstInt(i64Type, static_cast<unsigned long long>(-1), 0);
    LLVMValueRef isInvalid = LLVMBuildICmp(builder, LLVMIntEQ, handleAsInt, invalidHandle, "is_invalid");
    LLVMBuildCondBr(builder, isInvalid, emptyResult, haveHandle);

    // No se pudo abrir: un arreglo VACIO, no nulo. Devolver nulo obligaria a cada llamador a
    // comprobarlo antes de leer `.Length`, y el resto de esta familia ya establecio que un fallo
    // se colapsa en el valor vacio. Quien necesite distinguir "vacio" de "no existe" tiene
    // File.Exists y File.GetSize, que para eso devuelve -1.
    LLVMPositionBuilderAtEnd(builder, emptyResult);
    LLVMValueRef emptyArray = buildEmptyHeapValue(builder, getProcessHeap, getProcessHeapType, heapAlloc, heapAllocType,
                                                  i32Type, i64Type, "empty_heap", "empty_array");
    LLVMBuildRet(builder, emptyArray);

    LLVMPositionBuilderAtEnd(builder, haveHandle);
    LLVMValueRef sizeSlot = LLVMBuildAlloca(builder, i64Type, "size_slot");
    LLVMBuildStore(builder, LLVMConstInt(i64Type, 0, 0), sizeSlot);
    LLVMValueRef sizeArguments[2] = {handle, sizeSlot};
    LLVMBuildCall2(builder, getFileSizeExType, getFileSizeEx, sizeArguments, 2, "");
    LLVMValueRef size = LLVMBuildLoad2(builder, i64Type, sizeSlot, "size");

    LLVMValueRef heap = LLVMBuildCall2(builder, getProcessHeapType, getProcessHeap, nullptr, 0, "heap");
    LLVMValueRef totalSize = LLVMBuildAdd(builder, size, LLVMConstInt(i64Type, 8, 0), "total_size");
    LLVMValueRef allocArguments[3] = {heap, LLVMConstInt(i32Type, 0, 0), totalSize};
    LLVMValueRef resultArray = LLVMBuildCall2(builder, heapAllocType, heapAlloc, allocArguments, 3, "result_array");
    LLVMBuildStore(builder, size, resultArray);
    LLVMValueRef resultDataIndex[1] = {LLVMConstInt(i64Type, 8, 0)};
    LLVMValueRef resultData = LLVMBuildGEP2(builder, i8Type, resultArray, resultDataIndex, 1, "result_data");

    // Mismo truncamiento a DWORD que ReadAllText, y con la misma consecuencia: por encima de
    // ~4 GiB se leeria solo el principio. Ver la cabecera de esta funcion.
    LLVMValueRef sizeI32 = LLVMBuildTrunc(builder, size, i32Type, "size_i32");
    LLVMValueRef bytesReadSlot = LLVMBuildAlloca(builder, i32Type, "bytes_read_slot");
    LLVMBuildStore(builder, LLVMConstInt(i32Type, 0, 0), bytesReadSlot);
    LLVMValueRef readArguments[5] = {handle, resultData, sizeI32, bytesReadSlot, LLVMConstNull(pointerType)};
    LLVMBuildCall2(builder, readFileType, readFile, readArguments, 5, "");
    LLVMValueRef closeArguments[1] = {handle};
    LLVMBuildCall2(builder, closeHandleType, closeHandle, closeArguments, 1, "");
    LLVMBuildRet(builder, resultArray);

    LLVMDisposeBuilder(builder);
    return true;
}

// Bloque 4, fase A -- SHR-028, la variante que NO asigna. `File.ReadBytes(path, destino)`.
//
// POR QUE EXISTE SI YA HAY ReadAllBytes. Porque el driver lee muchos archivos y ReadAllBytes pide
// memoria en cada uno. Con un buffer reutilizado --el patron que Directory.GetFiles establecio--
// se lee un .obj tras otro sin una sola asignacion. Es exactamente lo que el Bloque 3 persigue.
//
// DEVUELVE CUANTOS BYTES SE LEYERON, y lee como mucho lo que quepa: si el archivo es mas grande
// que el destino, se lee el principio y se devuelve la longitud del destino. NO es un error ni se
// trunca en silencio sin decirlo -- el llamador compara lo devuelto con File.GetSize y sabe si se
// quedo corto. La alternativa --fallar-- obligaria a dos llamadas siempre (tamano y lectura) para
// el caso normal en que el buffer sobra.
//
// Devuelve 0 si no se pudo abrir. Aqui 0 no es ambiguo: leer cero bytes de un archivo vacio y no
// poder abrirlo dejan el destino igual, y ninguno de los dos es un caso que el llamador trate
// distinto. Quien necesite la diferencia tiene File.GetSize.
void buildFileReadBytesBody(LLVMContextRef context, LLVMBuilderRef builder, LLVMValueRef destination,
                            LLVMValueRef handle, LLVMValueRef getFileSizeEx, LLVMTypeRef getFileSizeExType,
                            LLVMValueRef readFile, LLVMTypeRef readFileType, LLVMValueRef closeHandle,
                            LLVMTypeRef closeHandleType)
{
    LLVMTypeRef i64Type = LLVMInt64TypeInContext(context);
    LLVMTypeRef i32Type = LLVMInt32TypeInContext(context);
    LLVMTypeRef i8Type = LLVMInt8TypeInContext(context);
    LLVMTypeRef pointerType = LLVMPointerTypeInContext(context, 0);
    // El tamano del archivo y la capacidad del destino; se lee el menor de los dos.
    LLVMValueRef sizeSlot = LLVMBuildAlloca(builder, i64Type, "size_slot");
    LLVMBuildStore(builder, LLVMConstInt(i64Type, 0, 0), sizeSlot);
    LLVMValueRef sizeArguments[2] = {handle, sizeSlot};
    LLVMBuildCall2(builder, getFileSizeExType, getFileSizeEx, sizeArguments, 2, "");
    LLVMValueRef fileSize = LLVMBuildLoad2(builder, i64Type, sizeSlot, "file_size");
    LLVMValueRef capacity = LLVMBuildLoad2(builder, i64Type, destination, "capacity");
    LLVMValueRef fits = LLVMBuildICmp(builder, LLVMIntULE, fileSize, capacity, "fits");
    LLVMValueRef toRead = LLVMBuildSelect(builder, fits, fileSize, capacity, "to_read");
    LLVMValueRef destinationDataIndex[1] = {LLVMConstInt(i64Type, 8, 0)};
    LLVMValueRef destinationData =
        LLVMBuildGEP2(builder, i8Type, destination, destinationDataIndex, 1, "destination_data");
    LLVMValueRef toReadI32 = LLVMBuildTrunc(builder, toRead, i32Type, "to_read_i32");
    LLVMValueRef bytesReadSlot = LLVMBuildAlloca(builder, i32Type, "bytes_read_slot");
    LLVMBuildStore(builder, LLVMConstInt(i32Type, 0, 0), bytesReadSlot);
    LLVMValueRef readArguments[5] = {handle, destinationData, toReadI32, bytesReadSlot, LLVMConstNull(pointerType)};
    LLVMBuildCall2(builder, readFileType, readFile, readArguments, 5, "");
    LLVMValueRef closeArguments[1] = {handle};
    LLVMBuildCall2(builder, closeHandleType, closeHandle, closeArguments, 1, "");
    // Se devuelve lo que ReadFile dice que leyo, no lo que se le pidio: son distintos si el
    // archivo se acorto entre GetFileSizeEx y ReadFile, y el dato honesto es el segundo.
    LLVMValueRef bytesRead = LLVMBuildLoad2(builder, i32Type, bytesReadSlot, "bytes_read");
    LLVMBuildRet(builder, bytesRead);
}

bool buildFileReadBytes(LLVMContextRef context, LLVMModuleRef module, LLVMValueRef createFileW,
                        LLVMTypeRef createFileWType, LLVMValueRef multiByteToWideChar,
                        LLVMTypeRef multiByteToWideCharType, LLVMValueRef getFileSizeEx, LLVMTypeRef getFileSizeExType,
                        LLVMValueRef readFile, LLVMTypeRef readFileType, LLVMValueRef closeHandle,
                        LLVMTypeRef closeHandleType)
{
    LLVMTypeRef i64Type = LLVMInt64TypeInContext(context);
    LLVMTypeRef i32Type = LLVMInt32TypeInContext(context);
    LLVMTypeRef pointerType = LLVMPointerTypeInContext(context, 0);
    LLVMTypeRef type = functionType(i32Type, {pointerType, pointerType});
    LLVMValueRef function = LLVMAddFunction(module, "__nativesharp_file_read_bytes", type);
    if (function == nullptr)
    {
        return false;
    }

    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, function, "entry");
    LLVMBasicBlockRef failed = LLVMAppendBasicBlockInContext(context, function, "failed");
    LLVMBasicBlockRef haveHandle = LLVMAppendBasicBlockInContext(context, function, "have_handle");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, entry);

    LLVMValueRef pathString = LLVMGetParam(function, 0);
    LLVMValueRef destination = LLVMGetParam(function, 1);
    // EN: The path is UTF-8; CreateFileW receives it as UTF-16 so a non-ASCII path opens the same
    //     file that File.Exists and ReadAllText see (CreateFileA read it in the ANSI code page).
    // ES: La ruta es UTF-8; CreateFileW la recibe en UTF-16 para que una ruta no ASCII abra el
    //     mismo archivo que ven File.Exists y ReadAllText (CreateFileA la leia en la pagina ANSI).
    LLVMValueRef pathBuffer =
        buildUtf16NullTerminatedCopy(context, builder, pathString, multiByteToWideChar, multiByteToWideCharType);
    LLVMValueRef createArguments[7] = {pathBuffer,
                                       LLVMConstInt(i32Type, 0x80000000u, 0),
                                       LLVMConstInt(i32Type, 0x1, 0),
                                       LLVMConstNull(pointerType),
                                       LLVMConstInt(i32Type, 3, 0),
                                       LLVMConstInt(i32Type, 0x80, 0),
                                       LLVMConstNull(pointerType)};
    LLVMValueRef handle = LLVMBuildCall2(builder, createFileWType, createFileW, createArguments, 7, "handle");
    LLVMValueRef handleAsInt = LLVMBuildPtrToInt(builder, handle, i64Type, "handle_as_int");
    LLVMValueRef invalidHandle = LLVMConstInt(i64Type, static_cast<unsigned long long>(-1), 0);
    LLVMValueRef isInvalid = LLVMBuildICmp(builder, LLVMIntEQ, handleAsInt, invalidHandle, "is_invalid");
    LLVMBuildCondBr(builder, isInvalid, failed, haveHandle);

    LLVMPositionBuilderAtEnd(builder, failed);
    LLVMBuildRet(builder, LLVMConstInt(i32Type, 0, 0));

    LLVMPositionBuilderAtEnd(builder, haveHandle);
    buildFileReadBytesBody(context, builder, destination, handle, getFileSizeEx, getFileSizeExType, readFile,
                           readFileType, closeHandle, closeHandleType);

    LLVMDisposeBuilder(builder);
    return true;
}

// Bloque 4, fase A -- SHR-029. `File.WriteAllBytes(path, datos, cuantos)`.
//
// CREATE_ALWAYS, igual que WriteAllText: el archivo termina conteniendo SOLO lo que se escribe
// ahora. Si ya existia, se trunca a cero antes.
//
// DEVUELVE bool, y aqui SI se mira el BOOL de WriteFile, a diferencia de WriteAllText que lo
// descarta. El motivo es el mismo que en File.GetSize: escribir un .obj a medias y seguir como si
// nada produce un enlace que falla mucho despues, con un error que no menciona la escritura. Un
// disco lleno es un caso real y barato de detectar aqui.
//
// EL CONTADOR ES EXPLICITO y no la longitud del arreglo -- ver MethodCoreOperationKind. Se recorta
// a la capacidad real del arreglo por si el llamador se pasa: escribir mas alla del final seria
// leer memoria ajena y meterla en un archivo.
void buildFileWriteAllBytesBody(LLVMBuilderRef builder, LLVMValueRef data, LLVMValueRef requestedCount,
                                LLVMValueRef handle, LLVMValueRef writeFile, LLVMTypeRef writeFileType,
                                LLVMValueRef closeHandle, LLVMTypeRef closeHandleType, LLVMTypeRef i64Type,
                                LLVMTypeRef i32Type, LLVMTypeRef i8Type, LLVMTypeRef pointerType)
{
    // El contador pedido se recorta a la longitud real del arreglo. Un llamador que pide escribir
    // mas de lo que tiene esta pidiendo que se lea memoria que no es suya.
    LLVMValueRef requested64 = LLVMBuildSExt(builder, requestedCount, i64Type, "requested64");
    LLVMValueRef length = LLVMBuildLoad2(builder, i64Type, data, "length");
    LLVMValueRef negative = LLVMBuildICmp(builder, LLVMIntSLT, requested64, LLVMConstInt(i64Type, 0, 0), "negative");
    LLVMValueRef nonNegative =
        LLVMBuildSelect(builder, negative, LLVMConstInt(i64Type, 0, 0), requested64, "non_negative");
    LLVMValueRef fits = LLVMBuildICmp(builder, LLVMIntULE, nonNegative, length, "fits");
    LLVMValueRef toWrite = LLVMBuildSelect(builder, fits, nonNegative, length, "to_write");

    LLVMValueRef dataIndex[1] = {LLVMConstInt(i64Type, 8, 0)};
    LLVMValueRef dataStart = LLVMBuildGEP2(builder, i8Type, data, dataIndex, 1, "data_start");
    LLVMValueRef toWriteI32 = LLVMBuildTrunc(builder, toWrite, i32Type, "to_write_i32");
    LLVMValueRef writtenSlot = LLVMBuildAlloca(builder, i32Type, "written_slot");
    LLVMBuildStore(builder, LLVMConstInt(i32Type, 0, 0), writtenSlot);
    LLVMValueRef writeArguments[5] = {handle, dataStart, toWriteI32, writtenSlot, LLVMConstNull(pointerType)};
    LLVMValueRef writeOk = LLVMBuildCall2(builder, writeFileType, writeFile, writeArguments, 5, "write_ok");
    LLVMValueRef closeArguments[1] = {handle};
    LLVMBuildCall2(builder, closeHandleType, closeHandle, closeArguments, 1, "");
    // Verdadero solo si WriteFile dijo que si Y escribio todo lo que se le pidio. Un disco que se
    // llena a mitad devuelve TRUE con menos bytes escritos, y eso es un fallo.
    LLVMValueRef written = LLVMBuildLoad2(builder, i32Type, writtenSlot, "written");
    LLVMValueRef apiOk = LLVMBuildICmp(builder, LLVMIntNE, writeOk, LLVMConstInt(i32Type, 0, 0), "api_ok");
    LLVMValueRef complete = LLVMBuildICmp(builder, LLVMIntEQ, written, toWriteI32, "complete");
    LLVMValueRef succeeded = LLVMBuildAnd(builder, apiOk, complete, "succeeded");
    LLVMBuildRet(builder, succeeded);
}

bool buildFileWriteAllBytes(LLVMContextRef context, LLVMModuleRef module, LLVMValueRef createFileW,
                            LLVMTypeRef createFileWType, LLVMValueRef multiByteToWideChar,
                            LLVMTypeRef multiByteToWideCharType, LLVMValueRef writeFile, LLVMTypeRef writeFileType,
                            LLVMValueRef closeHandle, LLVMTypeRef closeHandleType)
{
    LLVMTypeRef i64Type = LLVMInt64TypeInContext(context);
    LLVMTypeRef i32Type = LLVMInt32TypeInContext(context);
    LLVMTypeRef i8Type = LLVMInt8TypeInContext(context);
    LLVMTypeRef i1Type = LLVMInt1TypeInContext(context);
    LLVMTypeRef pointerType = LLVMPointerTypeInContext(context, 0);
    LLVMTypeRef type = functionType(i1Type, {pointerType, pointerType, i32Type});
    LLVMValueRef function = LLVMAddFunction(module, "__nativesharp_file_write_all_bytes", type);
    if (function == nullptr)
    {
        return false;
    }

    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, function, "entry");
    LLVMBasicBlockRef failed = LLVMAppendBasicBlockInContext(context, function, "failed");
    LLVMBasicBlockRef haveHandle = LLVMAppendBasicBlockInContext(context, function, "have_handle");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, entry);

    LLVMValueRef pathString = LLVMGetParam(function, 0);
    LLVMValueRef data = LLVMGetParam(function, 1);
    LLVMValueRef requestedCount = LLVMGetParam(function, 2);
    // EN: The path is UTF-8; CreateFileW receives it as UTF-16 so a non-ASCII path opens the same
    //     file that File.Exists and ReadAllText see (CreateFileA read it in the ANSI code page).
    // ES: La ruta es UTF-8; CreateFileW la recibe en UTF-16 para que una ruta no ASCII abra el
    //     mismo archivo que ven File.Exists y ReadAllText (CreateFileA la leia en la pagina ANSI).
    LLVMValueRef pathBuffer =
        buildUtf16NullTerminatedCopy(context, builder, pathString, multiByteToWideChar, multiByteToWideCharType);
    // GENERIC_WRITE=0x40000000, sin comparticion, CREATE_ALWAYS=2, FILE_ATTRIBUTE_NORMAL=0x80.
    LLVMValueRef createArguments[7] = {pathBuffer,
                                       LLVMConstInt(i32Type, 0x40000000u, 0),
                                       LLVMConstInt(i32Type, 0, 0),
                                       LLVMConstNull(pointerType),
                                       LLVMConstInt(i32Type, 2, 0),
                                       LLVMConstInt(i32Type, 0x80, 0),
                                       LLVMConstNull(pointerType)};
    LLVMValueRef handle = LLVMBuildCall2(builder, createFileWType, createFileW, createArguments, 7, "handle");
    LLVMValueRef handleAsInt = LLVMBuildPtrToInt(builder, handle, i64Type, "handle_as_int");
    LLVMValueRef invalidHandle = LLVMConstInt(i64Type, static_cast<unsigned long long>(-1), 0);
    LLVMValueRef isInvalid = LLVMBuildICmp(builder, LLVMIntEQ, handleAsInt, invalidHandle, "is_invalid");
    LLVMBuildCondBr(builder, isInvalid, failed, haveHandle);

    LLVMPositionBuilderAtEnd(builder, failed);
    LLVMBuildRet(builder, LLVMConstInt(i1Type, 0, 0));

    LLVMPositionBuilderAtEnd(builder, haveHandle);
    buildFileWriteAllBytesBody(builder, data, requestedCount, handle, writeFile, writeFileType, closeHandle,
                               closeHandleType, i64Type, i32Type, i8Type, pointerType);

    LLVMDisposeBuilder(builder);
    return true;
}

// Bloque 4, fase A. `Environment.CurrentDirectory()` -- cierra `current_path`, la ultima de las
// siete operaciones de filesystem que el doc 81 midio como usadas de verdad por el arbol de nsc.
//
// Mismo idioma de dos llamadas que buildPathGetFullPath: la primera con buffer nulo devuelve el
// tamano necesario INCLUYENDO el terminador; la segunda lo llena. La diferencia es que
// GetCurrentDirectoryA tiene dos parametros y no cuatro, y que el orden es (tamano, buffer).
bool buildEnvironmentCurrentDirectory(LLVMContextRef context, LLVMModuleRef module, LLVMValueRef getProcessHeap,
                                      LLVMTypeRef getProcessHeapType, LLVMValueRef heapAlloc, LLVMTypeRef heapAllocType,
                                      LLVMValueRef getCurrentDirectoryA, LLVMTypeRef getCurrentDirectoryAType)
{
    LLVMTypeRef i64Type = LLVMInt64TypeInContext(context);
    LLVMTypeRef i32Type = LLVMInt32TypeInContext(context);
    LLVMTypeRef i8Type = LLVMInt8TypeInContext(context);
    LLVMTypeRef pointerType = LLVMPointerTypeInContext(context, 0);
    LLVMTypeRef type = functionType(pointerType, {});
    LLVMValueRef function = LLVMAddFunction(module, "__nativesharp_environment_current_directory", type);
    if (function == nullptr)
    {
        return false;
    }

    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, function, "entry");
    LLVMBasicBlockRef emptyResult = LLVMAppendBasicBlockInContext(context, function, "empty_result");
    LLVMBasicBlockRef allocateResult = LLVMAppendBasicBlockInContext(context, function, "allocate_result");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, entry);

    LLVMValueRef sizeArguments[2] = {LLVMConstInt(i32Type, 0, 0), LLVMConstNull(pointerType)};
    LLVMValueRef requiredSize =
        LLVMBuildCall2(builder, getCurrentDirectoryAType, getCurrentDirectoryA, sizeArguments, 2, "required_size");
    LLVMValueRef failed = LLVMBuildICmp(builder, LLVMIntEQ, requiredSize, LLVMConstInt(i32Type, 0, 0), "failed");
    LLVMBuildCondBr(builder, failed, emptyResult, allocateResult);

    LLVMPositionBuilderAtEnd(builder, emptyResult);
    LLVMValueRef emptyHeap = LLVMBuildCall2(builder, getProcessHeapType, getProcessHeap, nullptr, 0, "empty_heap");
    LLVMValueRef emptyAllocArguments[3] = {emptyHeap, LLVMConstInt(i32Type, 0, 0), LLVMConstInt(i64Type, 8, 0)};
    LLVMValueRef emptyString =
        LLVMBuildCall2(builder, heapAllocType, heapAlloc, emptyAllocArguments, 3, "empty_string");
    LLVMBuildStore(builder, LLVMConstInt(i64Type, 0, 0), emptyString);
    LLVMBuildRet(builder, emptyString);

    LLVMPositionBuilderAtEnd(builder, allocateResult);
    LLVMValueRef requiredSize64 = LLVMBuildZExt(builder, requiredSize, i64Type, "required_size64");
    LLVMValueRef totalSize = LLVMBuildAdd(builder, requiredSize64, LLVMConstInt(i64Type, 8, 0), "total_size");
    LLVMValueRef heap = LLVMBuildCall2(builder, getProcessHeapType, getProcessHeap, nullptr, 0, "heap");
    LLVMValueRef allocArguments[3] = {heap, LLVMConstInt(i32Type, 0, 0), totalSize};
    LLVMValueRef resultString = LLVMBuildCall2(builder, heapAllocType, heapAlloc, allocArguments, 3, "result_string");
    LLVMValueRef resultDataIndex[1] = {LLVMConstInt(i64Type, 8, 0)};
    LLVMValueRef resultData = LLVMBuildGEP2(builder, i8Type, resultString, resultDataIndex, 1, "result_data");
    LLVMValueRef fillArguments[2] = {requiredSize, resultData};
    // La SEGUNDA llamada devuelve los caracteres copiados SIN el terminador, que es exactamente
    // la longitud que quiere una cadena de NativeSharp. Se guarda esa, no `requiredSize - 1`: si
    // el directorio cambiara entre las dos llamadas, el dato honesto es el de la segunda.
    LLVMValueRef copied =
        LLVMBuildCall2(builder, getCurrentDirectoryAType, getCurrentDirectoryA, fillArguments, 2, "copied");
    LLVMValueRef copied64 = LLVMBuildZExt(builder, copied, i64Type, "copied64");
    LLVMBuildStore(builder, copied64, resultString);
    LLVMBuildRet(builder, resultString);

    LLVMDisposeBuilder(builder);
    return true;
}

// Bloque 4, fase C. Pone a cero un bloque de pila, en trozos de 8 bytes.
//
// POR QUE NO memset. Porque este runtime tiene un bug ya documentado con memset y su alias (ver
// BUGS_ENCONTRADOS_bug_memset_se_llama_por_su_alias.md), y porque aqui no hace falta: los tres
// bloques que se limpian son de 24, 104 y 24 bytes, o sea tres, trece y tres almacenamientos.
// Emitir un bucle o una llamada para eso seria mas codigo del que se ahorra.
//
// `bytes` tiene que ser multiplo de 8; las tres estructuras de Win32 que se usan aqui lo son en
// x64 por su propio alineamiento.
void buildZeroFillStack(LLVMContextRef context, LLVMBuilderRef builder, LLVMValueRef base, unsigned long long bytes)
{
    LLVMTypeRef i64Type = LLVMInt64TypeInContext(context);
    LLVMTypeRef i8Type = LLVMInt8TypeInContext(context);
    for (unsigned long long offset = 0; offset + 8 <= bytes; offset += 8)
    {
        LLVMValueRef index[1] = {LLVMConstInt(i64Type, offset, 0)};
        LLVMValueRef slot = LLVMBuildGEP2(builder, i8Type, base, index, 1, "zero_slot");
        LLVMBuildStore(builder, LLVMConstInt(i64Type, 0, 0), slot);
    }
}

// Bloque 4, fase C -- SHR-032. `Process.Run(ejecutable, lineaDeComandos, rutaDeSalida)`.
//
// ES EL BLOQUEO DURO DEL AUTO-HOSPEDADO. Sin crear procesos hijos, un `nsc` escrito en NativeSharp
// no puede lanzar el enlazador, y por tanto no puede producir un ejecutable. `Process.ns` existia
// desde Stage 55.1, pero su cabecera decia que crear procesos estaba "deliberadamente fuera de
// alcance"; sus cinco operaciones hablan solo del proceso ACTUAL.
//
// QUE HACE, EN ORDEN:
//   1. abre `rutaDeSalida` para escritura, con el handle marcado como HEREDABLE;
//   2. lanza el proceso con stdout Y stderr apuntando a ese handle;
//   3. espera a que termine, sin limite de tiempo;
//   4. lee su codigo de salida y lo devuelve.
//
// Es exactamente lo que `LldLinker.cpp` hace hoy en C++ para invocar a lld-link, y esa es la
// prueba de que el conjunto es el correcto: no se ha inventado una API, se ha portado la que el
// compilador ya usa.
//
// POR QUE stdout Y stderr AL MISMO FICHERO. Porque un enlazador escribe sus diagnosticos por
// stderr y su ruido por stdout, y quien lee el resultado quiere los dos INTERCALADOS en el orden
// en que ocurrieron. Dos ficheros obligarian a reconstruir ese orden, que no se puede.
//
// POR QUE NO HAY TIEMPO LIMITE. Un enlazador que no termina es un fallo del enlazador, y matarlo a
// los N segundos convertiria ese fallo en "el codigo de salida fue raro" -- que es peor, porque se
// parece a un fallo del programa que se compilaba. WaitForSingleObject con INFINITE deja el
// problema donde esta.
//
// DEVUELVE -1 SI NO SE PUDO LANZAR, y ese valor NO puede confundirse con un codigo de salida: los
// codigos de salida de Windows son DWORD sin signo, y aqui se devuelven como i32, asi que un
// proceso que devolviera 0xFFFFFFFF daria -1 tambien. Es la unica ambiguedad, se acepta a
// sabiendas: ningun enlazador ni compilador de esta familia devuelve ese valor, y la alternativa
// --un out-parameter de exito-- convertiria la firma mas usada del driver en dos argumentos por un
// caso que no ocurre.
//
// UNA RUTA DE SALIDA VACIA NO ES UN CASO ESPECIAL: CreateFileA falla sobre "" y se cae por el
// mismo camino de error, devolviendo -1. No hace falta comprobarlo antes.
LLVMValueRef buildProcessOutputHandle(LLVMContextRef context, LLVMBuilderRef builder, LLVMValueRef outputPathBuffer,
                                      LLVMValueRef createFileA, LLVMTypeRef createFileAType, LLVMBasicBlockRef noOutput,
                                      LLVMBasicBlockRef haveOutput)
{
    LLVMTypeRef i64Type = LLVMInt64TypeInContext(context);
    LLVMTypeRef i32Type = LLVMInt32TypeInContext(context);
    LLVMTypeRef i8Type = LLVMInt8TypeInContext(context);
    LLVMTypeRef pointerType = LLVMPointerTypeInContext(context, 0);
    // SECURITY_ATTRIBUTES { DWORD nLength; LPVOID lpSecurityDescriptor; BOOL bInheritHandle; }
    // 24 bytes en x64. bInheritHandle=TRUE es lo que hace que el handle del fichero sobreviva al
    // CreateProcess: sin eso el hijo recibe un handle invalido y no escribe nada.
    LLVMValueRef securityAttributes =
        LLVMBuildArrayAlloca(builder, i8Type, LLVMConstInt(i64Type, 24, 0), "security_attributes");
    buildZeroFillStack(context, builder, securityAttributes, 24);
    LLVMValueRef saLengthIndex[1] = {LLVMConstInt(i64Type, 0, 0)};
    LLVMValueRef saLength = LLVMBuildGEP2(builder, i8Type, securityAttributes, saLengthIndex, 1, "sa_length");
    LLVMBuildStore(builder, LLVMConstInt(i32Type, 24, 0), saLength);
    LLVMValueRef saInheritIndex[1] = {LLVMConstInt(i64Type, 16, 0)};
    LLVMValueRef saInherit = LLVMBuildGEP2(builder, i8Type, securityAttributes, saInheritIndex, 1, "sa_inherit");
    LLVMBuildStore(builder, LLVMConstInt(i32Type, 1, 0), saInherit);

    // GENERIC_WRITE=0x40000000, FILE_SHARE_READ=0x1 (para poder leer el fichero mientras el hijo
    // escribe), CREATE_ALWAYS=2, FILE_ATTRIBUTE_NORMAL=0x80.
    LLVMValueRef createFileArguments[7] = {
        outputPathBuffer,          LLVMConstInt(i32Type, 0x40000000u, 0), LLVMConstInt(i32Type, 0x1, 0),
        securityAttributes,        LLVMConstInt(i32Type, 2, 0),           LLVMConstInt(i32Type, 0x80, 0),
        LLVMConstNull(pointerType)};
    LLVMValueRef outputHandle =
        LLVMBuildCall2(builder, createFileAType, createFileA, createFileArguments, 7, "output_handle");
    LLVMValueRef outputAsInt = LLVMBuildPtrToInt(builder, outputHandle, i64Type, "output_as_int");
    LLVMValueRef invalidHandle = LLVMConstInt(i64Type, static_cast<unsigned long long>(-1), 0);
    LLVMValueRef outputInvalid = LLVMBuildICmp(builder, LLVMIntEQ, outputAsInt, invalidHandle, "output_invalid");
    LLVMBuildCondBr(builder, outputInvalid, noOutput, haveOutput);
    return outputHandle;
}

LLVMValueRef buildProcessStartupInformation(LLVMContextRef context, LLVMBuilderRef builder, LLVMValueRef outputHandle)
{
    LLVMTypeRef i64Type = LLVMInt64TypeInContext(context);
    LLVMTypeRef i32Type = LLVMInt32TypeInContext(context);
    LLVMTypeRef i8Type = LLVMInt8TypeInContext(context);
    // STARTUPINFOA: 104 bytes en x64. Solo tres campos importan aqui --cb, dwFlags y los tres
    // handles-- y el resto tiene que ser CERO, de ahi el memset: un dwFlags con basura hace que
    // CreateProcess interprete campos que nadie relleno.
    //
    //   cb            0     dwFlags      60     hStdInput   80
    //   hStdOutput   88     hStdError    96
    //
    // STARTF_USESTDHANDLES = 0x100. Sin ese bit, los tres handles se ignoran.
    LLVMValueRef startupInfo = LLVMBuildArrayAlloca(builder, i8Type, LLVMConstInt(i64Type, 104, 0), "startup_info");
    buildZeroFillStack(context, builder, startupInfo, 104);
    LLVMValueRef cbIndex[1] = {LLVMConstInt(i64Type, 0, 0)};
    LLVMBuildStore(builder, LLVMConstInt(i32Type, 104, 0),
                   LLVMBuildGEP2(builder, i8Type, startupInfo, cbIndex, 1, "si_cb"));
    LLVMValueRef flagsIndex[1] = {LLVMConstInt(i64Type, 60, 0)};
    LLVMBuildStore(builder, LLVMConstInt(i32Type, 0x100, 0),
                   LLVMBuildGEP2(builder, i8Type, startupInfo, flagsIndex, 1, "si_flags"));
    LLVMValueRef stdOutIndex[1] = {LLVMConstInt(i64Type, 88, 0)};
    LLVMBuildStore(builder, outputHandle, LLVMBuildGEP2(builder, i8Type, startupInfo, stdOutIndex, 1, "si_stdout"));
    LLVMValueRef stdErrIndex[1] = {LLVMConstInt(i64Type, 96, 0)};
    LLVMBuildStore(builder, outputHandle, LLVMBuildGEP2(builder, i8Type, startupInfo, stdErrIndex, 1, "si_stderr"));
    return startupInfo;
}

LLVMValueRef buildProcessInformation(LLVMContextRef context, LLVMBuilderRef builder)
{
    LLVMTypeRef i64Type = LLVMInt64TypeInContext(context);
    LLVMTypeRef i8Type = LLVMInt8TypeInContext(context);
    // PROCESS_INFORMATION { HANDLE hProcess; HANDLE hThread; DWORD pid; DWORD tid; } -- 24 bytes.
    LLVMValueRef processInformation =
        LLVMBuildArrayAlloca(builder, i8Type, LLVMConstInt(i64Type, 24, 0), "process_information");
    buildZeroFillStack(context, builder, processInformation, 24);
    return processInformation;
}

void buildProcessSpawn(LLVMContextRef context, LLVMBuilderRef builder, LLVMValueRef executableBuffer,
                       LLVMValueRef commandLineBuffer, LLVMValueRef outputHandle, LLVMValueRef startupInfo,
                       LLVMValueRef processInformation, LLVMValueRef createProcessA, LLVMTypeRef createProcessAType,
                       LLVMValueRef closeHandle, LLVMTypeRef closeHandleType, LLVMBasicBlockRef spawnFailed,
                       LLVMBasicBlockRef spawned)
{
    LLVMTypeRef i32Type = LLVMInt32TypeInContext(context);
    LLVMTypeRef pointerType = LLVMPointerTypeInContext(context, 0);
    // bInheritHandles=TRUE es obligatorio para que el handle de salida llegue al hijo; sin el, los
    // campos hStdOutput/hStdError apuntan a un handle que el hijo no tiene.
    LLVMValueRef createProcessArguments[10] = {
        executableBuffer,           commandLineBuffer,           LLVMConstNull(pointerType),
        LLVMConstNull(pointerType), LLVMConstInt(i32Type, 1, 0), LLVMConstInt(i32Type, 0, 0),
        LLVMConstNull(pointerType), LLVMConstNull(pointerType),  startupInfo,
        processInformation};
    LLVMValueRef spawnOk =
        LLVMBuildCall2(builder, createProcessAType, createProcessA, createProcessArguments, 10, "spawn_ok");
    // El handle del fichero se cierra AQUI, en el padre, pase lo que pase: el hijo ya tiene su
    // copia. Dejarlo abierto mantendria el fichero bloqueado despues de que el hijo terminara, y
    // quien quiere leer el resultado justo despues se encontraria con un fichero en uso.
    LLVMValueRef closeOutputArguments[1] = {outputHandle};
    LLVMBuildCall2(builder, closeHandleType, closeHandle, closeOutputArguments, 1, "");
    LLVMValueRef spawnFailedFlag =
        LLVMBuildICmp(builder, LLVMIntEQ, spawnOk, LLVMConstInt(i32Type, 0, 0), "spawn_failed_flag");
    LLVMBuildCondBr(builder, spawnFailedFlag, spawnFailed, spawned);
}

void buildProcessWaitAndReturn(LLVMContextRef context, LLVMBuilderRef builder, LLVMValueRef processInformation,
                               LLVMValueRef waitForSingleObject, LLVMTypeRef waitForSingleObjectType,
                               LLVMValueRef getExitCodeProcess, LLVMTypeRef getExitCodeProcessType,
                               LLVMValueRef closeHandle, LLVMTypeRef closeHandleType)
{
    LLVMTypeRef i64Type = LLVMInt64TypeInContext(context);
    LLVMTypeRef i32Type = LLVMInt32TypeInContext(context);
    LLVMTypeRef i8Type = LLVMInt8TypeInContext(context);
    LLVMTypeRef pointerType = LLVMPointerTypeInContext(context, 0);
    LLVMValueRef processHandleIndex[1] = {LLVMConstInt(i64Type, 0, 0)};
    LLVMValueRef processHandleSlot =
        LLVMBuildGEP2(builder, i8Type, processInformation, processHandleIndex, 1, "process_handle_slot");
    LLVMValueRef processHandle = LLVMBuildLoad2(builder, pointerType, processHandleSlot, "process_handle");
    LLVMValueRef threadHandleIndex[1] = {LLVMConstInt(i64Type, 8, 0)};
    LLVMValueRef threadHandleSlot =
        LLVMBuildGEP2(builder, i8Type, processInformation, threadHandleIndex, 1, "thread_handle_slot");
    LLVMValueRef threadHandle = LLVMBuildLoad2(builder, pointerType, threadHandleSlot, "thread_handle");

    // INFINITE = 0xFFFFFFFF. Ver la cabecera: un enlazador colgado es un fallo del enlazador, y un
    // tiempo limite lo disfrazaria de codigo de salida raro.
    LLVMValueRef waitArguments[2] = {processHandle, LLVMConstInt(i32Type, 0xFFFFFFFFu, 0)};
    LLVMBuildCall2(builder, waitForSingleObjectType, waitForSingleObject, waitArguments, 2, "");
    LLVMValueRef exitCodeSlot = LLVMBuildAlloca(builder, i32Type, "exit_code_slot");
    // Por omision -1: si GetExitCodeProcess fallara, el resultado sigue siendo "no se pudo", que es
    // la verdad, en vez de un cero que diria "todo bien".
    LLVMBuildStore(builder, LLVMConstInt(i32Type, static_cast<unsigned long long>(-1), 0), exitCodeSlot);
    LLVMValueRef exitCodeArguments[2] = {processHandle, exitCodeSlot};
    LLVMBuildCall2(builder, getExitCodeProcessType, getExitCodeProcess, exitCodeArguments, 2, "");
    LLVMValueRef exitCode = LLVMBuildLoad2(builder, i32Type, exitCodeSlot, "exit_code");
    // LOS DOS handles del hijo. Olvidar el del hilo es la fuga clasica de CreateProcess: el
    // proceso termina, su handle se cierra, y el del hilo primario se queda vivo para siempre.
    LLVMValueRef closeThreadArguments[1] = {threadHandle};
    LLVMBuildCall2(builder, closeHandleType, closeHandle, closeThreadArguments, 1, "");
    LLVMValueRef closeProcessArguments[1] = {processHandle};
    LLVMBuildCall2(builder, closeHandleType, closeHandle, closeProcessArguments, 1, "");
    LLVMBuildRet(builder, exitCode);
}

bool buildProcessRun(LLVMContextRef context, LLVMModuleRef module, LLVMValueRef createFileA,
                     LLVMTypeRef createFileAType, LLVMValueRef createProcessA, LLVMTypeRef createProcessAType,
                     LLVMValueRef waitForSingleObject, LLVMTypeRef waitForSingleObjectType,
                     LLVMValueRef getExitCodeProcess, LLVMTypeRef getExitCodeProcessType, LLVMValueRef closeHandle,
                     LLVMTypeRef closeHandleType)
{
    LLVMTypeRef i32Type = LLVMInt32TypeInContext(context);
    LLVMTypeRef pointerType = LLVMPointerTypeInContext(context, 0);
    LLVMTypeRef type = functionType(i32Type, {pointerType, pointerType, pointerType});
    LLVMValueRef function = LLVMAddFunction(module, "__nativesharp_process_run", type);
    if (function == nullptr)
    {
        return false;
    }

    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, function, "entry");
    LLVMBasicBlockRef noOutput = LLVMAppendBasicBlockInContext(context, function, "no_output");
    LLVMBasicBlockRef haveOutput = LLVMAppendBasicBlockInContext(context, function, "have_output");
    LLVMBasicBlockRef spawnFailed = LLVMAppendBasicBlockInContext(context, function, "spawn_failed");
    LLVMBasicBlockRef spawned = LLVMAppendBasicBlockInContext(context, function, "spawned");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, entry);

    LLVMValueRef executableString = LLVMGetParam(function, 0);
    LLVMValueRef commandLineString = LLVMGetParam(function, 1);
    LLVMValueRef outputPathString = LLVMGetParam(function, 2);

    LLVMValueRef executableBuffer = buildNullTerminatedCopy(context, builder, function, executableString);
    // La linea de comandos tiene que estar en memoria ESCRIBIBLE: CreateProcessA puede modificarla
    // en sitio. `buildNullTerminatedCopy` da un alloca, asi que ya lo esta -- pero conviene decirlo,
    // porque pasar un literal de solo lectura ahi es un fallo clasico que en Windows se manifiesta
    // como una violacion de acceso dentro de kernel32.
    LLVMValueRef commandLineBuffer = buildNullTerminatedCopy(context, builder, function, commandLineString);
    LLVMValueRef outputPathBuffer = buildNullTerminatedCopy(context, builder, function, outputPathString);
    LLVMValueRef outputHandle = buildProcessOutputHandle(context, builder, outputPathBuffer, createFileA,
                                                         createFileAType, noOutput, haveOutput);

    // No se pudo abrir el fichero de salida -- incluida la ruta vacia, que cae aqui sola.
    LLVMPositionBuilderAtEnd(builder, noOutput);
    LLVMBuildRet(builder, LLVMConstInt(i32Type, static_cast<unsigned long long>(-1), 0));

    LLVMPositionBuilderAtEnd(builder, haveOutput);
    LLVMValueRef startupInfo = buildProcessStartupInformation(context, builder, outputHandle);
    LLVMValueRef processInformation = buildProcessInformation(context, builder);
    buildProcessSpawn(context, builder, executableBuffer, commandLineBuffer, outputHandle, startupInfo,
                      processInformation, createProcessA, createProcessAType, closeHandle, closeHandleType, spawnFailed,
                      spawned);

    LLVMPositionBuilderAtEnd(builder, spawnFailed);
    LLVMBuildRet(builder, LLVMConstInt(i32Type, static_cast<unsigned long long>(-1), 0));

    LLVMPositionBuilderAtEnd(builder, spawned);
    buildProcessWaitAndReturn(context, builder, processInformation, waitForSingleObject, waitForSingleObjectType,
                              getExitCodeProcess, getExitCodeProcessType, closeHandle, closeHandleType);

    LLVMDisposeBuilder(builder);
    return true;
}

bool buildFileWriteAllText(LLVMContextRef context, LLVMModuleRef module, LLVMValueRef createFileW,
                           LLVMTypeRef createFileWType, LLVMValueRef multiByteToWideChar,
                           LLVMTypeRef multiByteToWideCharType, LLVMValueRef writeFile, LLVMTypeRef writeFileType,
                           LLVMValueRef closeHandle, LLVMTypeRef closeHandleType)
{
    LLVMTypeRef i64Type = LLVMInt64TypeInContext(context);
    LLVMTypeRef i32Type = LLVMInt32TypeInContext(context);
    LLVMTypeRef i8Type = LLVMInt8TypeInContext(context);
    LLVMTypeRef voidType = LLVMVoidTypeInContext(context);
    LLVMTypeRef pointerType = LLVMPointerTypeInContext(context, 0);
    LLVMTypeRef type = functionType(voidType, {pointerType, pointerType});
    LLVMValueRef function = LLVMAddFunction(module, "__nativesharp_file_write_all_text", type);
    if (function == nullptr)
    {
        return false;
    }

    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, function, "entry");
    LLVMBasicBlockRef haveHandle = LLVMAppendBasicBlockInContext(context, function, "have_handle");
    LLVMBasicBlockRef done = LLVMAppendBasicBlockInContext(context, function, "done");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, entry);

    LLVMValueRef pathString = LLVMGetParam(function, 0);
    LLVMValueRef contentString = LLVMGetParam(function, 1);
    // EN: The path is UTF-8; CreateFileW receives it as UTF-16 so a non-ASCII path opens the same
    //     file that File.Exists and ReadAllText see (CreateFileA read it in the ANSI code page).
    // ES: La ruta es UTF-8; CreateFileW la recibe en UTF-16 para que una ruta no ASCII abra el
    //     mismo archivo que ven File.Exists y ReadAllText (CreateFileA la leia en la pagina ANSI).
    LLVMValueRef pathBuffer =
        buildUtf16NullTerminatedCopy(context, builder, pathString, multiByteToWideChar, multiByteToWideCharType);
    // GENERIC_WRITE=0x40000000, dwShareMode=0 (exclusive access -- no other process should be
    // reading or writing this file WHILE this call replaces its content), lpSecurityAttributes=
    // NULL, CREATE_ALWAYS=2 (create a new file, or truncate an existing one to zero length first
    // -- exactly what "WriteAllText" means: the file ends up containing ONLY the new content,
    // nothing left over from a previous longer file), FILE_ATTRIBUTE_NORMAL=0x80,
    // hTemplateFile=NULL.
    LLVMValueRef createArguments[7] = {pathBuffer,
                                       LLVMConstInt(i32Type, 0x40000000u, 0),
                                       LLVMConstInt(i32Type, 0, 0),
                                       LLVMConstNull(pointerType),
                                       LLVMConstInt(i32Type, 2, 0),
                                       LLVMConstInt(i32Type, 0x80, 0),
                                       LLVMConstNull(pointerType)};
    LLVMValueRef handle = LLVMBuildCall2(builder, createFileWType, createFileW, createArguments, 7, "handle");
    LLVMValueRef handleAsInt = LLVMBuildPtrToInt(builder, handle, i64Type, "handle_as_int");
    LLVMValueRef invalidHandle = LLVMConstInt(i64Type, static_cast<unsigned long long>(-1), 0);
    LLVMValueRef isInvalid = LLVMBuildICmp(builder, LLVMIntEQ, handleAsInt, invalidHandle, "is_invalid");
    // CreateFileA failing (e.g. the parent directory does not exist, or a permissions problem)
    // is not surfaced as a NativeSharp-visible error in this round -- same "silently do nothing"
    // rationale as File.Delete/Directory.CreateDirectory in 53.3 when their own single Win32
    // call fails.
    LLVMBuildCondBr(builder, isInvalid, done, haveHandle);

    LLVMPositionBuilderAtEnd(builder, haveHandle);
    // The string CONTENT never goes through buildNullTerminatedCopy -- see this function group's
    // header comment for why: WriteFile takes an explicit byte count, not a null-terminated
    // buffer, so a NativeSharp string's own data pointer (flat +8 byte offset, no copy needed)
    // is exactly what WriteFile wants already.
    LLVMValueRef contentLength = LLVMBuildLoad2(builder, i64Type, contentString, "content_length");
    LLVMValueRef contentDataIndex[1] = {LLVMConstInt(i64Type, 8, 0)};
    LLVMValueRef contentData = LLVMBuildGEP2(builder, i8Type, contentString, contentDataIndex, 1, "content_data");
    // Same ~4 GiB truncation caveat as buildFileReadAllText's sizeI32 -- see that comment.
    LLVMValueRef contentLengthI32 = LLVMBuildTrunc(builder, contentLength, i32Type, "content_length_i32");
    LLVMValueRef bytesWrittenSlot = LLVMBuildAlloca(builder, i32Type, "bytes_written_slot");
    LLVMBuildStore(builder, LLVMConstInt(i32Type, 0, 0), bytesWrittenSlot);
    LLVMValueRef writeArguments[5] = {handle, contentData, contentLengthI32, bytesWrittenSlot,
                                      LLVMConstNull(pointerType)};
    LLVMBuildCall2(builder, writeFileType, writeFile, writeArguments, 5, "");
    LLVMValueRef closeArguments[1] = {handle};
    LLVMBuildCall2(builder, closeHandleType, closeHandle, closeArguments, 1, "");
    LLVMBuildBr(builder, done);

    LLVMPositionBuilderAtEnd(builder, done);
    LLVMBuildRetVoid(builder);
    LLVMDisposeBuilder(builder);
    return true;
}

void buildFileAppendAllTextBody(LLVMContextRef context, LLVMBuilderRef builder, LLVMValueRef contentString,
                                LLVMValueRef handle, LLVMValueRef setFilePointer, LLVMTypeRef setFilePointerType,
                                LLVMValueRef writeFile, LLVMTypeRef writeFileType, LLVMValueRef closeHandle,
                                LLVMTypeRef closeHandleType, LLVMBasicBlockRef done)
{
    LLVMTypeRef i64Type = LLVMInt64TypeInContext(context);
    LLVMTypeRef i32Type = LLVMInt32TypeInContext(context);
    LLVMTypeRef i8Type = LLVMInt8TypeInContext(context);
    LLVMTypeRef pointerType = LLVMPointerTypeInContext(context, 0);
    // The one step buildFileWriteAllText does NOT need: seek the file pointer to the END of the
    // file before writing -- otherwise OPEN_ALWAYS leaves the file position at the START (byte
    // 0), and the write below would OVERWRITE the existing content instead of appending after
    // it. SetFilePointer(handle, 0, NULL, FILE_END=2): move 0 bytes relative to FILE_END, i.e.
    // land exactly at end-of-file. lpDistanceToMoveHigh=NULL because this compiler's files are
    // never expected to exceed 2^31 bytes from a single SetFilePointer call (the same practical
    // scope limit already noted for ReadFile/WriteFile's 32-bit byte counts).
    LLVMValueRef seekArguments[4] = {handle, LLVMConstInt(i32Type, 0, 0), LLVMConstNull(pointerType),
                                     LLVMConstInt(i32Type, 2, 0)};
    LLVMBuildCall2(builder, setFilePointerType, setFilePointer, seekArguments, 4, "");
    LLVMValueRef contentLength = LLVMBuildLoad2(builder, i64Type, contentString, "content_length");
    LLVMValueRef contentDataIndex[1] = {LLVMConstInt(i64Type, 8, 0)};
    LLVMValueRef contentData = LLVMBuildGEP2(builder, i8Type, contentString, contentDataIndex, 1, "content_data");
    LLVMValueRef contentLengthI32 = LLVMBuildTrunc(builder, contentLength, i32Type, "content_length_i32");
    LLVMValueRef bytesWrittenSlot = LLVMBuildAlloca(builder, i32Type, "bytes_written_slot");
    LLVMBuildStore(builder, LLVMConstInt(i32Type, 0, 0), bytesWrittenSlot);
    LLVMValueRef writeArguments[5] = {handle, contentData, contentLengthI32, bytesWrittenSlot,
                                      LLVMConstNull(pointerType)};
    LLVMBuildCall2(builder, writeFileType, writeFile, writeArguments, 5, "");
    LLVMValueRef closeArguments[1] = {handle};
    LLVMBuildCall2(builder, closeHandleType, closeHandle, closeArguments, 1, "");
    LLVMBuildBr(builder, done);
}

bool buildFileAppendAllText(LLVMContextRef context, LLVMModuleRef module, LLVMValueRef createFileW,
                            LLVMTypeRef createFileWType, LLVMValueRef multiByteToWideChar,
                            LLVMTypeRef multiByteToWideCharType, LLVMValueRef setFilePointer,
                            LLVMTypeRef setFilePointerType, LLVMValueRef writeFile, LLVMTypeRef writeFileType,
                            LLVMValueRef closeHandle, LLVMTypeRef closeHandleType)
{
    LLVMTypeRef i64Type = LLVMInt64TypeInContext(context);
    LLVMTypeRef i32Type = LLVMInt32TypeInContext(context);
    LLVMTypeRef voidType = LLVMVoidTypeInContext(context);
    LLVMTypeRef pointerType = LLVMPointerTypeInContext(context, 0);
    LLVMTypeRef type = functionType(voidType, {pointerType, pointerType});
    LLVMValueRef function = LLVMAddFunction(module, "__nativesharp_file_append_all_text", type);
    if (function == nullptr)
    {
        return false;
    }

    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, function, "entry");
    LLVMBasicBlockRef haveHandle = LLVMAppendBasicBlockInContext(context, function, "have_handle");
    LLVMBasicBlockRef done = LLVMAppendBasicBlockInContext(context, function, "done");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, entry);

    LLVMValueRef pathString = LLVMGetParam(function, 0);
    LLVMValueRef contentString = LLVMGetParam(function, 1);
    // EN: The path is UTF-8; CreateFileW receives it as UTF-16 so a non-ASCII path opens the same
    //     file that File.Exists and ReadAllText see (CreateFileA read it in the ANSI code page).
    // ES: La ruta es UTF-8; CreateFileW la recibe en UTF-16 para que una ruta no ASCII abra el
    //     mismo archivo que ven File.Exists y ReadAllText (CreateFileA la leia en la pagina ANSI).
    LLVMValueRef pathBuffer =
        buildUtf16NullTerminatedCopy(context, builder, pathString, multiByteToWideChar, multiByteToWideCharType);
    // Same as buildFileWriteAllText's CreateFileA call, except OPEN_ALWAYS=4 instead of
    // CREATE_ALWAYS=2 -- open the file if it exists (keeping its current content, which is the
    // entire point of "append"), or create it fresh if it does not exist yet (AppendAllText on a
    // missing file behaves like WriteAllText, exactly like System.IO.File.AppendAllText in real
    // .NET).
    LLVMValueRef createArguments[7] = {pathBuffer,
                                       LLVMConstInt(i32Type, 0x40000000u, 0),
                                       LLVMConstInt(i32Type, 0, 0),
                                       LLVMConstNull(pointerType),
                                       LLVMConstInt(i32Type, 4, 0),
                                       LLVMConstInt(i32Type, 0x80, 0),
                                       LLVMConstNull(pointerType)};
    LLVMValueRef handle = LLVMBuildCall2(builder, createFileWType, createFileW, createArguments, 7, "handle");
    LLVMValueRef handleAsInt = LLVMBuildPtrToInt(builder, handle, i64Type, "handle_as_int");
    LLVMValueRef invalidHandle = LLVMConstInt(i64Type, static_cast<unsigned long long>(-1), 0);
    LLVMValueRef isInvalid = LLVMBuildICmp(builder, LLVMIntEQ, handleAsInt, invalidHandle, "is_invalid");
    LLVMBuildCondBr(builder, isInvalid, done, haveHandle);

    LLVMPositionBuilderAtEnd(builder, haveHandle);
    buildFileAppendAllTextBody(context, builder, contentString, handle, setFilePointer, setFilePointerType, writeFile,
                               writeFileType, closeHandle, closeHandleType, done);

    LLVMPositionBuilderAtEnd(builder, done);
    LLVMBuildRetVoid(builder);
    LLVMDisposeBuilder(builder);
    return true;
}

// Stage 53.4/T46 "Filesystem/Paths (cierre)" -- GetFullPathNameW. Calco del mismo patron de dos
// llamadas "pedir tamaño, despues llenar el buffer" que buildEnvironmentGetVariable estableció en
// 53.2b (ver el comentario de cabecera de esa función para el detalle completo del patrón) -- la
// única diferencia real es la firma real de GetFullPathNameW, que tiene CUATRO parámetros en vez
// de tres:
//
//   DWORD GetFullPathNameW(LPCWSTR lpFileName, DWORD nBufferLength, LPWSTR lpBuffer,
//                           LPWSTR *lpFilePart);
//
// lpFilePart (un puntero de salida opcional al componente "nombre de archivo" dentro del buffer
// ya resuelto) se pasa siempre NULL -- este compilador no lo necesita, Path.GetFileName ya
// resuelve esa misma pregunta con manipulación de texto pura (ver Path.ns).
//
// El valor de retorno tiene la MISMA forma de dos casos que GetEnvironmentVariableA: si el buffer
// pasado es demasiado chico (el caso de la primera llamada, con lpBuffer=NULL/nBufferLength=0),
// devuelve el tamaño que hace falta INCLUYENDO el terminador nulo -- exactamente lo que
// buildEnvironmentGetVariable ya asume más abajo. 0 significa fallo (path con caracteres
// inválidos, por ejemplo) -- igual que "variable no encontrada" en 53.2b, Stage 53.4 no distingue
// ese motivo de ningún otro, misma simplificación deliberada de siempre.
//
// Un detalle que vale la pena aclarar porque NO es obvio -- y que la intuición inicial al diseñar
// esta ronda tuvo AL REVÉS: un path "" (vacío) SÍ es un error para GetFullPathNameW bajo Wine
// (devuelve 0, la rama emptyResult de abajo), a diferencia de "." (que sí resuelve al directorio
// de trabajo actual sin problema). "" NO es un sinónimo válido de "." para esta función -- ambos
// se ven parecidos ("ningún path que agregar") pero Win32 los trata distinto. Verificado bajo
// Wine con un probe aislado ANTES de empaquetar esta ronda (ver
// `54_stage53_4_filesystem_paths_cierre_implementacion_paso_a_paso.md` para el detalle completo
// de cómo se detectó la suposición incorrecta original).
void buildFullPathResult(LLVMBuilderRef builder, LLVMValueRef getProcessHeap, LLVMTypeRef getProcessHeapType,
                         LLVMValueRef heapAlloc, LLVMTypeRef heapAllocType, LLVMValueRef getFullPathNameW,
                         LLVMTypeRef getFullPathNameWType, LLVMValueRef wideCharToMultiByte,
                         LLVMTypeRef wideCharToMultiByteType, LLVMTypeRef i64Type, LLVMTypeRef i32Type,
                         LLVMTypeRef i16Type, LLVMTypeRef i8Type, LLVMTypeRef pointerType, LLVMValueRef pathBuffer,
                         LLVMValueRef requiredSize)
{
    // GetFullPathNameW reports UTF-16 code units, including the terminator when the first call's
    // buffer is too small. Resolve into a wide scratch buffer first; NativeSharp strings remain
    // UTF-8 and are allocated only after the path has been canonicalized.
    LLVMValueRef requiredSize64 = LLVMBuildZExt(builder, requiredSize, i64Type, "required_size64");
    LLVMValueRef wideResult = LLVMBuildArrayAlloca(builder, i16Type, requiredSize64, "wide_result");
    // Second call: this time with a real buffer sized exactly to what the first call reported.
    // Its own return value (the length actually copied, excluding the null terminator) is
    // ignored -- same as buildEnvironmentGetVariable's fillArguments call -- because charCount
    // above already derives the same number from requiredSize.
    LLVMValueRef fillArguments[4] = {pathBuffer, requiredSize, wideResult, LLVMConstNull(pointerType)};
    LLVMBuildCall2(builder, getFullPathNameWType, getFullPathNameW, fillArguments, 4, "fill_result");

    LLVMValueRef utf8SizeArguments[8] = {LLVMConstInt(i32Type, 65001, 0),
                                         LLVMConstInt(i32Type, 0x80, 0),
                                         wideResult,
                                         LLVMConstInt(i32Type, 0xFFFFFFFFu, 0),
                                         LLVMConstNull(pointerType),
                                         LLVMConstInt(i32Type, 0, 0),
                                         LLVMConstNull(pointerType),
                                         LLVMConstNull(pointerType)};
    LLVMValueRef utf8Required =
        LLVMBuildCall2(builder, wideCharToMultiByteType, wideCharToMultiByte, utf8SizeArguments, 8, "utf8_required");
    LLVMValueRef utf8Required64 = LLVMBuildZExt(builder, utf8Required, i64Type, "utf8_required64");
    LLVMValueRef totalSize = LLVMBuildAdd(builder, utf8Required64, LLVMConstInt(i64Type, 8, 0), "total_size");
    LLVMValueRef heap = LLVMBuildCall2(builder, getProcessHeapType, getProcessHeap, nullptr, 0, "heap");
    LLVMValueRef allocArguments[3] = {heap, LLVMConstInt(i32Type, 0, 0), totalSize};
    LLVMValueRef resultString = LLVMBuildCall2(builder, heapAllocType, heapAlloc, allocArguments, 3, "result_string");
    LLVMValueRef charCount = LLVMBuildSub(builder, utf8Required64, LLVMConstInt(i64Type, 1, 0), "char_count");
    LLVMBuildStore(builder, charCount, resultString);
    LLVMValueRef resultDataIndex[1] = {LLVMConstInt(i64Type, 8, 0)};
    LLVMValueRef resultData = LLVMBuildGEP2(builder, i8Type, resultString, resultDataIndex, 1, "result_data");
    LLVMValueRef utf8FillArguments[8] = {LLVMConstInt(i32Type, 65001, 0),
                                         LLVMConstInt(i32Type, 0x80, 0),
                                         wideResult,
                                         LLVMConstInt(i32Type, 0xFFFFFFFFu, 0),
                                         resultData,
                                         utf8Required,
                                         LLVMConstNull(pointerType),
                                         LLVMConstNull(pointerType)};
    LLVMBuildCall2(builder, wideCharToMultiByteType, wideCharToMultiByte, utf8FillArguments, 8, "utf8_written");
    LLVMBuildRet(builder, resultString);
}

bool buildPathGetFullPath(LLVMContextRef context, LLVMModuleRef module, LLVMValueRef getProcessHeap,
                          LLVMTypeRef getProcessHeapType, LLVMValueRef heapAlloc, LLVMTypeRef heapAllocType,
                          LLVMValueRef getFullPathNameW, LLVMTypeRef getFullPathNameWType,
                          LLVMValueRef multiByteToWideChar, LLVMTypeRef multiByteToWideCharType,
                          LLVMValueRef wideCharToMultiByte, LLVMTypeRef wideCharToMultiByteType)
{
    LLVMTypeRef i64Type = LLVMInt64TypeInContext(context);
    LLVMTypeRef i32Type = LLVMInt32TypeInContext(context);
    LLVMTypeRef i16Type = LLVMInt16TypeInContext(context);
    LLVMTypeRef i8Type = LLVMInt8TypeInContext(context);
    LLVMTypeRef pointerType = LLVMPointerTypeInContext(context, 0);
    LLVMTypeRef type = functionType(pointerType, {pointerType});
    LLVMValueRef function = LLVMAddFunction(module, "__nativesharp_path_get_full_path", type);
    if (function == nullptr)
    {
        return false;
    }

    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, function, "entry");
    LLVMBasicBlockRef emptyResult = LLVMAppendBasicBlockInContext(context, function, "empty_result");
    LLVMBasicBlockRef allocateResult = LLVMAppendBasicBlockInContext(context, function, "allocate_result");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, entry);

    LLVMValueRef pathString = LLVMGetParam(function, 0);
    LLVMValueRef pathBuffer =
        buildUtf16NullTerminatedCopy(context, builder, pathString, multiByteToWideChar, multiByteToWideCharType);

    // First call: lpBuffer=NULL, nBufferLength=0, lpFilePart=NULL -- same "ask the required size
    // first" idiom as buildEnvironmentGetVariable's first call, just with GetFullPathNameW's
    // extra (always-NULL, in this compiler) fourth parameter.
    LLVMValueRef sizeArguments[4] = {pathBuffer, LLVMConstInt(i32Type, 0, 0), LLVMConstNull(pointerType),
                                     LLVMConstNull(pointerType)};
    LLVMValueRef requiredSize =
        LLVMBuildCall2(builder, getFullPathNameWType, getFullPathNameW, sizeArguments, 4, "required_size");
    LLVMValueRef failed = LLVMBuildICmp(builder, LLVMIntEQ, requiredSize, LLVMConstInt(i32Type, 0, 0), "failed");
    LLVMBuildCondBr(builder, failed, emptyResult, allocateResult);

    // Same deliberate simplification as buildEnvironmentGetVariable's emptyResult block: any
    // failure (not "the path does not exist" -- GetFullPathNameW never checks that, it is pure
    // lexical resolution -- but things like invalid characters) collapses to an empty NativeSharp
    // string, not an exception.
    LLVMPositionBuilderAtEnd(builder, emptyResult);
    LLVMValueRef emptyString = buildEmptyHeapValue(builder, getProcessHeap, getProcessHeapType, heapAlloc,
                                                   heapAllocType, i32Type, i64Type, "empty_heap", "empty_string");
    LLVMBuildRet(builder, emptyString);

    LLVMPositionBuilderAtEnd(builder, allocateResult);
    buildFullPathResult(builder, getProcessHeap, getProcessHeapType, heapAlloc, heapAllocType, getFullPathNameW,
                        getFullPathNameWType, wideCharToMultiByte, wideCharToMultiByteType, i64Type, i32Type, i16Type,
                        i8Type, pointerType, pathBuffer, requiredSize);

    LLVMDisposeBuilder(builder);
    return true;
}

// Stage 53.5 "Command-line arguments" -- GetCommandLineW + CommandLineToArgvW + WideCharToMultiByte
// + LocalFree. Windows has no ANSI CommandLineToArgvA; the official parser only exists in its
// UTF-16 form. T46 also uses UTF-16 for compiler filesystem reads, but command parsing remains a
// separate boundary. Reimplementing its quoting/escaping rules by hand was considered and
// rejected -- see Environment.ns's header comment and
// `55_stage53_5_command_line_args.md` for the full design discussion Alberto and Claude worked
// through -- because CommandLineToArgvW already IS the correct, battle-tested implementation of
// those exact rules, and a hand-rolled reimplementation would only reintroduce the same class of
// risk that produced the real cmd.exe quoting bug documented in
// `15_fix_cmdexe_quoting_tests_host_abi_windows.md`. So this round crosses the ANSI boundary on
// purpose, and converts every UTF-16 result to NativeSharp's canonical UTF-8 representation via
// WideCharToMultiByte(CP_UTF8) before it reaches NativeSharp code.
//
// GetCommandLineArgCount is the simpler of the two: call GetCommandLineW to get the raw UTF-16
// command line Windows built for this process, hand it to CommandLineToArgvW (which parses it
// into an argv-style array AND writes the element count into an out-parameter), read that count,
// free the array CommandLineToArgvW allocated (LocalFree -- CommandLineToArgvW's documented
// allocator, NOT this runtime's own HeapAlloc/HeapFree pair), and return the count. A null return
// from CommandLineToArgvW (its documented failure signal) collapses to 0 -- same deliberate
// "any failure becomes the empty/zero case" simplification as every prior Stage 53 wrapper.
bool buildEnvironmentGetCommandLineArgCount(LLVMContextRef context, LLVMModuleRef module, LLVMValueRef getCommandLineW,
                                            LLVMTypeRef getCommandLineWType, LLVMValueRef commandLineToArgvW,
                                            LLVMTypeRef commandLineToArgvWType, LLVMValueRef localFree,
                                            LLVMTypeRef localFreeType)
{
    LLVMTypeRef i32Type = LLVMInt32TypeInContext(context);
    LLVMTypeRef pointerType = LLVMPointerTypeInContext(context, 0);
    LLVMTypeRef type = functionType(i32Type, {});
    LLVMValueRef function = findOrDeclare(module, "__nativesharp_environment_get_command_line_arg_count", type);
    if (function == nullptr)
    {
        return false;
    }

    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, function, "entry");
    LLVMBasicBlockRef failResult = LLVMAppendBasicBlockInContext(context, function, "fail_result");
    LLVMBasicBlockRef okResult = LLVMAppendBasicBlockInContext(context, function, "ok_result");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, entry);

    LLVMValueRef commandLine =
        LLVMBuildCall2(builder, getCommandLineWType, getCommandLineW, nullptr, 0, "command_line");
    LLVMValueRef argCountSlot = LLVMBuildAlloca(builder, i32Type, "arg_count_slot");
    LLVMValueRef argvArguments[2] = {commandLine, argCountSlot};
    LLVMValueRef argv = LLVMBuildCall2(builder, commandLineToArgvWType, commandLineToArgvW, argvArguments, 2, "argv");
    LLVMValueRef argvIsNull = LLVMBuildICmp(builder, LLVMIntEQ, argv, LLVMConstNull(pointerType), "argv_is_null");
    LLVMBuildCondBr(builder, argvIsNull, failResult, okResult);

    LLVMPositionBuilderAtEnd(builder, failResult);
    LLVMBuildRet(builder, LLVMConstInt(i32Type, 0, 0));

    LLVMPositionBuilderAtEnd(builder, okResult);
    LLVMValueRef argCount = LLVMBuildLoad2(builder, i32Type, argCountSlot, "arg_count");
    LLVMValueRef freeArguments[1] = {argv};
    LLVMBuildCall2(builder, localFreeType, localFree, freeArguments, 1, "");
    LLVMBuildRet(builder, argCount);

    LLVMDisposeBuilder(builder);
    return true;
}

// GetCommandLineArgs: the caller (see Environment.ns) has already called GetCommandLineArgCount
// and allocated `new string[n]`, so `destination` here is that caller-provided buffer -- the
// exact same "buffer provided by caller" workaround NativeSharp.Core.String.Split established for
// the confirmed "hueco de owned string[]" architectural gap (this compiler cannot construct a
// fresh owned string[] whose elements are filled across multiple steps). This function fills
// `destination`'s existing slots and returns how many it actually wrote, mirroring Split's own
// contract.
//
// Per-argument shape: argv[i] (from CommandLineToArgvW) is an LPWSTR -- a UTF-16, null-terminated
// string. It is converted to UTF-8 with the exact same two-call "ask the size, then fill the
// buffer" idiom buildEnvironmentGetVariable/buildPathGetFullPath already established for other
// Win32 APIs, just applied to WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, ..., cchWideChar=-1 for
// "auto-detect the null terminator", ...) instead of GetEnvironmentVariableA/GetFullPathNameW.
//
// writeCount = min(argc, destination.Length) -- if the real command line has more arguments than
// the caller's buffer can hold, the extra ones are silently dropped (no exception, no partial
// write into the last slot) -- this is documented explicitly in Environment.ns's doc comment as a
// real behavioral difference from String.Split (which truncates the LAST element instead).
//
// No PHI nodes anywhere below -- alloca-based index/result slots and branch-to-merge blocks, the
// same style buildNullTerminatedCopy's copy loop and every other loop in this runtime already use.
void buildCommandLineArgsEntry(LLVMContextRef context, LLVMBuilderRef builder, LLVMValueRef getCommandLineW,
                               LLVMTypeRef getCommandLineWType, LLVMValueRef commandLineToArgvW,
                               LLVMTypeRef commandLineToArgvWType, LLVMBasicBlockRef failResult,
                               LLVMBasicBlockRef okEntry, LLVMValueRef& argv, LLVMValueRef& argCountSlot)
{
    LLVMTypeRef i32Type = LLVMInt32TypeInContext(context);
    LLVMTypeRef pointerType = LLVMPointerTypeInContext(context, 0);
    LLVMValueRef commandLine =
        LLVMBuildCall2(builder, getCommandLineWType, getCommandLineW, nullptr, 0, "command_line");
    argCountSlot = LLVMBuildAlloca(builder, i32Type, "arg_count_slot");
    LLVMValueRef argvArguments[2] = {commandLine, argCountSlot};
    argv = LLVMBuildCall2(builder, commandLineToArgvWType, commandLineToArgvW, argvArguments, 2, "argv");
    LLVMValueRef argvIsNull = LLVMBuildICmp(builder, LLVMIntEQ, argv, LLVMConstNull(pointerType), "argv_is_null");
    LLVMBuildCondBr(builder, argvIsNull, failResult, okEntry);

    LLVMPositionBuilderAtEnd(builder, failResult);
    LLVMBuildRet(builder, LLVMConstInt(i32Type, 0, 0));
}

void buildCommandLineArgsCount(LLVMContextRef context, LLVMBuilderRef builder, LLVMValueRef destination,
                               LLVMValueRef argCountSlot, LLVMBasicBlockRef okEntry, LLVMBasicBlockRef useArgCount,
                               LLVMBasicBlockRef useDestLength, LLVMBasicBlockRef loopCheck, LLVMBasicBlockRef loopBody,
                               LLVMBasicBlockRef loopDone, LLVMValueRef& writeCountSlot, LLVMValueRef& indexSlot,
                               LLVMValueRef& elementResultSlot, LLVMValueRef& writeCount, LLVMValueRef& index)
{
    LLVMTypeRef i64Type = LLVMInt64TypeInContext(context);
    LLVMTypeRef i32Type = LLVMInt32TypeInContext(context);
    LLVMTypeRef pointerType = LLVMPointerTypeInContext(context, 0);
    // writeCount = min(argc, destination.Length) -- computed via a branch-to-merge (no Select in
    // this LLVM C API wrapper), same alloca-based idiom as everything else in this function. All
    // three allocas (and indexSlot's zero-initialization) sit here in okEntry, BEFORE the
    // fits-branch's terminator -- useArgCount/useDestLength each only ever add ONE instruction
    // (a store) before their own terminator, since a basic block's terminator must stay the last
    // instruction in that block; loopCheck picks writeCount/index back up via a load, right
    // after the two paths merge into it.
    LLVMPositionBuilderAtEnd(builder, okEntry);
    LLVMValueRef argCount32 = LLVMBuildLoad2(builder, i32Type, argCountSlot, "arg_count");
    LLVMValueRef argCount64 = LLVMBuildZExt(builder, argCount32, i64Type, "arg_count64");
    LLVMValueRef destLength = LLVMBuildLoad2(builder, i64Type, destination, "dest_length");
    LLVMValueRef argCountFits = LLVMBuildICmp(builder, LLVMIntULT, argCount64, destLength, "arg_count_fits");
    writeCountSlot = LLVMBuildAlloca(builder, i64Type, "write_count_slot");
    indexSlot = LLVMBuildAlloca(builder, i64Type, "index_slot");
    elementResultSlot = LLVMBuildAlloca(builder, pointerType, "element_result_slot");
    LLVMBuildStore(builder, LLVMConstInt(i64Type, 0, 0), indexSlot);
    LLVMBuildCondBr(builder, argCountFits, useArgCount, useDestLength);
    LLVMPositionBuilderAtEnd(builder, useArgCount);
    LLVMBuildStore(builder, argCount64, writeCountSlot);
    LLVMBuildBr(builder, loopCheck);
    LLVMPositionBuilderAtEnd(builder, useDestLength);
    LLVMBuildStore(builder, destLength, writeCountSlot);
    LLVMBuildBr(builder, loopCheck);
    LLVMPositionBuilderAtEnd(builder, loopCheck);
    writeCount = LLVMBuildLoad2(builder, i64Type, writeCountSlot, "write_count");
    index = LLVMBuildLoad2(builder, i64Type, indexSlot, "index");
    LLVMValueRef indexDone = LLVMBuildICmp(builder, LLVMIntUGE, index, writeCount, "index_done");
    LLVMBuildCondBr(builder, indexDone, loopDone, loopBody);
}

void buildCommandLineArgsWideElement(LLVMContextRef context, LLVMBuilderRef builder, LLVMValueRef argv,
                                     LLVMValueRef index, LLVMValueRef wideCharToMultiByte,
                                     LLVMTypeRef wideCharToMultiByteType, LLVMBasicBlockRef loopBody,
                                     LLVMBasicBlockRef conversionSizeFailed, LLVMBasicBlockRef elementAlloc,
                                     LLVMValueRef& argvElementByteOffset, LLVMValueRef& wideArg,
                                     LLVMValueRef& requiredSize)
{
    LLVMTypeRef i64Type = LLVMInt64TypeInContext(context);
    LLVMTypeRef i32Type = LLVMInt32TypeInContext(context);
    LLVMTypeRef i8Type = LLVMInt8TypeInContext(context);
    LLVMTypeRef pointerType = LLVMPointerTypeInContext(context, 0);
    // argv (from CommandLineToArgvW) is a plain C array of LPWSTR -- no NativeSharp { i64 length;
    // ... } header, elements start at byte offset 0, element i at offset i*8 (8-byte pointers).
    LLVMPositionBuilderAtEnd(builder, loopBody);
    argvElementByteOffset = LLVMBuildMul(builder, index, LLVMConstInt(i64Type, 8, 0), "argv_element_byte_offset");
    LLVMValueRef argvElementByteOffsetIndex[1] = {argvElementByteOffset};
    LLVMValueRef argvElementAddress =
        LLVMBuildGEP2(builder, i8Type, argv, argvElementByteOffsetIndex, 1, "argv_element_address");
    wideArg = LLVMBuildLoad2(builder, pointerType, argvElementAddress, "wide_arg");
    // First WideCharToMultiByte call: lpMultiByteStr=NULL, cbMultiByte=0 -- same "ask the
    // required size" idiom as GetEnvironmentVariableA/GetFullPathNameW's first call above.
    // cchWideChar=-1 (0xFFFFFFFF) means "the string is null-terminated, figure out its length
    // yourself" -- the required size this returns INCLUDES room for the null terminator.
    LLVMValueRef sizeArguments[8] = {LLVMConstInt(i32Type, 65001, 0), // CP_UTF8
                                     LLVMConstInt(i32Type, 0x80, 0),  // WC_ERR_INVALID_CHARS
                                     wideArg,
                                     LLVMConstInt(i32Type, 0xFFFFFFFFu, 0), // cchWideChar = -1
                                     LLVMConstNull(pointerType),            // lpMultiByteStr
                                     LLVMConstInt(i32Type, 0, 0),           // cbMultiByte
                                     LLVMConstNull(pointerType),            // lpDefaultChar
                                     LLVMConstNull(pointerType)};           // lpUsedDefaultChar
    requiredSize =
        LLVMBuildCall2(builder, wideCharToMultiByteType, wideCharToMultiByte, sizeArguments, 8, "required_size");
    LLVMValueRef elementFailed =
        LLVMBuildICmp(builder, LLVMIntEQ, requiredSize, LLVMConstInt(i32Type, 0, 0), "element_failed");
    LLVMBuildCondBr(builder, elementFailed, conversionSizeFailed, elementAlloc);
}

void buildCommandLineArgsElementResult(LLVMContextRef context, LLVMBuilderRef builder, LLVMValueRef getProcessHeap,
                                       LLVMTypeRef getProcessHeapType, LLVMValueRef heapAlloc,
                                       LLVMTypeRef heapAllocType, LLVMValueRef heapFree, LLVMTypeRef heapFreeType,
                                       LLVMValueRef wideCharToMultiByte, LLVMTypeRef wideCharToMultiByteType,
                                       LLVMValueRef wideArg, LLVMValueRef requiredSize, LLVMValueRef elementResultSlot,
                                       LLVMBasicBlockRef elementAlloc, LLVMBasicBlockRef elementAllocReady,
                                       LLVMBasicBlockRef conversionFailed, LLVMBasicBlockRef allocationFailed,
                                       LLVMBasicBlockRef elementMerge)
{
    LLVMTypeRef i64Type = LLVMInt64TypeInContext(context);
    LLVMTypeRef i32Type = LLVMInt32TypeInContext(context);
    LLVMTypeRef i8Type = LLVMInt8TypeInContext(context);
    LLVMTypeRef pointerType = LLVMPointerTypeInContext(context, 0);
    LLVMPositionBuilderAtEnd(builder, elementAlloc);
    LLVMValueRef requiredSize64 = LLVMBuildZExt(builder, requiredSize, i64Type, "required_size64");
    LLVMValueRef totalSize = LLVMBuildAdd(builder, requiredSize64, LLVMConstInt(i64Type, 8, 0), "total_size");
    LLVMValueRef heap = LLVMBuildCall2(builder, getProcessHeapType, getProcessHeap, nullptr, 0, "heap");
    LLVMValueRef allocArguments[3] = {heap, LLVMConstInt(i32Type, 0, 0), totalSize};
    LLVMValueRef elementString = LLVMBuildCall2(builder, heapAllocType, heapAlloc, allocArguments, 3, "element_string");
    LLVMBuildCondBr(
        builder,
        LLVMBuildICmp(builder, LLVMIntEQ, elementString, LLVMConstNull(pointerType), "element_allocation_failed"),
        allocationFailed, elementAllocReady);
    LLVMPositionBuilderAtEnd(builder, elementAllocReady);
    LLVMValueRef charCount = LLVMBuildSub(builder, requiredSize64, LLVMConstInt(i64Type, 1, 0), "char_count");
    LLVMBuildStore(builder, charCount, elementString);
    LLVMValueRef elementDataIndex[1] = {LLVMConstInt(i64Type, 8, 0)};
    LLVMValueRef elementData = LLVMBuildGEP2(builder, i8Type, elementString, elementDataIndex, 1, "element_data");
    // Second call: a real buffer this time, sized exactly to what the first call reported. Its
    // own return value (bytes written) is ignored -- same as every prior two-call wrapper here --
    // because charCount above already derives the same number from requiredSize.
    LLVMValueRef fillArguments[8] = {LLVMConstInt(i32Type, 65001, 0),
                                     LLVMConstInt(i32Type, 0x80, 0),
                                     wideArg,
                                     LLVMConstInt(i32Type, 0xFFFFFFFFu, 0),
                                     elementData,
                                     requiredSize,
                                     LLVMConstNull(pointerType),
                                     LLVMConstNull(pointerType)};
    LLVMValueRef filled =
        LLVMBuildCall2(builder, wideCharToMultiByteType, wideCharToMultiByte, fillArguments, 8, "filled");
    LLVMBasicBlockRef conversionOk =
        LLVMAppendBasicBlockInContext(context, LLVMGetBasicBlockParent(elementAllocReady), "conversion_ok");
    LLVMBuildCondBr(builder, LLVMBuildICmp(builder, LLVMIntEQ, filled, requiredSize, "conversion_complete"),
                    conversionOk, conversionFailed);
    LLVMPositionBuilderAtEnd(builder, conversionFailed);
    LLVMValueRef freeArguments[3] = {heap, LLVMConstInt(i32Type, 0, 0), elementString};
    LLVMBuildCall2(builder, heapFreeType, heapFree, freeArguments, 3, "");
    LLVMBuildBr(builder, allocationFailed);
    LLVMPositionBuilderAtEnd(builder, conversionOk);
    LLVMBuildStore(builder, elementString, elementResultSlot);
    LLVMBuildBr(builder, elementMerge);
}

void buildCommandLineArgsStoreAndFinish(LLVMContextRef context, LLVMBuilderRef builder, LLVMValueRef destination,
                                        LLVMValueRef argv, LLVMValueRef argvElementByteOffset,
                                        LLVMValueRef elementResultSlot, LLVMValueRef index, LLVMValueRef indexSlot,
                                        LLVMValueRef writeCount, LLVMValueRef localFree, LLVMTypeRef localFreeType,
                                        LLVMBasicBlockRef elementMerge, LLVMBasicBlockRef loopIncrement,
                                        LLVMBasicBlockRef loopCheck, LLVMBasicBlockRef loopDone)
{
    LLVMTypeRef i64Type = LLVMInt64TypeInContext(context);
    LLVMTypeRef i32Type = LLVMInt32TypeInContext(context);
    LLVMTypeRef i8Type = LLVMInt8TypeInContext(context);
    LLVMTypeRef pointerType = LLVMPointerTypeInContext(context, 0);
    LLVMPositionBuilderAtEnd(builder, elementMerge);
    LLVMValueRef elementResult = LLVMBuildLoad2(builder, pointerType, elementResultSlot, "element_result");
    // destination's physical layout is the same NativeSharp array layout as every other
    // string[]/array in this compiler: { i64 length; element0; element1; ... }, dataOffset=8 for
    // 8-byte pointer-sized elements (see lowerArrayElementAddress/lowerArrayAllocate in
    // ProjectOopLlvmLowerer.cpp) -- element i lives at byte offset 8 + i*8, same GEP-with-i8Type
    // idiom the MoveArrayElement MIR case already uses to store a pointer-typed value there.
    LLVMValueRef destElementByteOffset =
        LLVMBuildAdd(builder, argvElementByteOffset, LLVMConstInt(i64Type, 8, 0), "dest_element_byte_offset");
    LLVMValueRef destElementByteOffsetIndex[1] = {destElementByteOffset};
    LLVMValueRef destElementAddress =
        LLVMBuildGEP2(builder, i8Type, destination, destElementByteOffsetIndex, 1, "dest_element_address");
    LLVMBuildStore(builder, elementResult, destElementAddress);
    LLVMBuildBr(builder, loopIncrement);
    LLVMPositionBuilderAtEnd(builder, loopIncrement);
    LLVMValueRef nextIndex = LLVMBuildAdd(builder, index, LLVMConstInt(i64Type, 1, 0), "next_index");
    LLVMBuildStore(builder, nextIndex, indexSlot);
    LLVMBuildBr(builder, loopCheck);
    LLVMPositionBuilderAtEnd(builder, loopDone);
    LLVMValueRef freeArguments[1] = {argv};
    LLVMBuildCall2(builder, localFreeType, localFree, freeArguments, 1, "");
    LLVMValueRef writeCount32 = LLVMBuildTrunc(builder, writeCount, i32Type, "write_count32");
    LLVMBuildRet(builder, writeCount32);
}

bool buildEnvironmentGetCommandLineArgs(LLVMContextRef context, LLVMModuleRef module, LLVMValueRef getProcessHeap,
                                        LLVMTypeRef getProcessHeapType, LLVMValueRef heapAlloc,
                                        LLVMTypeRef heapAllocType, LLVMValueRef heapFree, LLVMTypeRef heapFreeType,
                                        LLVMValueRef getCommandLineW, LLVMTypeRef getCommandLineWType,
                                        LLVMValueRef commandLineToArgvW, LLVMTypeRef commandLineToArgvWType,
                                        LLVMValueRef wideCharToMultiByte, LLVMTypeRef wideCharToMultiByteType,
                                        LLVMValueRef localFree, LLVMTypeRef localFreeType)
{
    LLVMTypeRef i32Type = LLVMInt32TypeInContext(context);
    LLVMTypeRef pointerType = LLVMPointerTypeInContext(context, 0);
    LLVMTypeRef type = functionType(i32Type, {pointerType});
    LLVMValueRef function = findOrDeclare(module, "__nativesharp_environment_get_command_line_args", type);
    if (function == nullptr)
    {
        return false;
    }

    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, function, "entry");
    LLVMBasicBlockRef failResult = LLVMAppendBasicBlockInContext(context, function, "fail_result");
    LLVMBasicBlockRef okEntry = LLVMAppendBasicBlockInContext(context, function, "ok_entry");
    LLVMBasicBlockRef useArgCount = LLVMAppendBasicBlockInContext(context, function, "use_arg_count");
    LLVMBasicBlockRef useDestLength = LLVMAppendBasicBlockInContext(context, function, "use_dest_length");
    LLVMBasicBlockRef loopCheck = LLVMAppendBasicBlockInContext(context, function, "loop_check");
    LLVMBasicBlockRef loopBody = LLVMAppendBasicBlockInContext(context, function, "loop_body");
    LLVMBasicBlockRef elementAlloc = LLVMAppendBasicBlockInContext(context, function, "element_alloc");
    LLVMBasicBlockRef elementAllocReady = LLVMAppendBasicBlockInContext(context, function, "element_alloc_ready");
    LLVMBasicBlockRef conversionFailed = LLVMAppendBasicBlockInContext(context, function, "conversion_failed");
    LLVMBasicBlockRef allocationFailed = LLVMAppendBasicBlockInContext(context, function, "allocation_failed");
    LLVMBasicBlockRef elementMerge = LLVMAppendBasicBlockInContext(context, function, "element_merge");
    LLVMBasicBlockRef loopIncrement = LLVMAppendBasicBlockInContext(context, function, "loop_increment");
    LLVMBasicBlockRef loopDone = LLVMAppendBasicBlockInContext(context, function, "loop_done");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, entry);
    LLVMValueRef destination = LLVMGetParam(function, 0);
    LLVMValueRef argv = nullptr;
    LLVMValueRef argCountSlot = nullptr;
    buildCommandLineArgsEntry(context, builder, getCommandLineW, getCommandLineWType, commandLineToArgvW,
                              commandLineToArgvWType, failResult, okEntry, argv, argCountSlot);
    LLVMValueRef writeCountSlot = nullptr;
    LLVMValueRef indexSlot = nullptr;
    LLVMValueRef elementResultSlot = nullptr;
    LLVMValueRef writeCount = nullptr;
    LLVMValueRef index = nullptr;
    buildCommandLineArgsCount(context, builder, destination, argCountSlot, okEntry, useArgCount, useDestLength,
                              loopCheck, loopBody, loopDone, writeCountSlot, indexSlot, elementResultSlot, writeCount,
                              index);
    LLVMValueRef argvElementByteOffset = nullptr;
    LLVMValueRef wideArg = nullptr;
    LLVMValueRef requiredSize = nullptr;
    buildCommandLineArgsWideElement(context, builder, argv, index, wideCharToMultiByte, wideCharToMultiByteType,
                                    loopBody, allocationFailed, elementAlloc, argvElementByteOffset, wideArg,
                                    requiredSize);
    buildCommandLineArgsElementResult(context, builder, getProcessHeap, getProcessHeapType, heapAlloc, heapAllocType,
                                      heapFree, heapFreeType, wideCharToMultiByte, wideCharToMultiByteType, wideArg,
                                      requiredSize, elementResultSlot, elementAlloc, elementAllocReady,
                                      conversionFailed, allocationFailed, elementMerge);
    LLVMPositionBuilderAtEnd(builder, allocationFailed);
    LLVMValueRef freeArgv[] = {argv};
    LLVMBuildCall2(builder, localFreeType, localFree, freeArgv, 1, "");
    LLVMBuildRet(builder, LLVMBuildTrunc(builder, index, i32Type, "completed_count"));
    buildCommandLineArgsStoreAndFinish(context, builder, destination, argv, argvElementByteOffset, elementResultSlot,
                                       index, indexSlot, writeCount, localFree, localFreeType, elementMerge,
                                       loopIncrement, loopCheck, loopDone);

    LLVMDisposeBuilder(builder);
    return true;
}

// Stage 53.6/T46 directory enumeration uses FindFirstFileW/FindNextFileW/FindClose so paths and
// discovered names survive independently of the active Windows code page. See Directory.ns for
// the full two-pass design (a single pair of C++ helpers parameterized by `wantDirectories`,
// de dos pasadas, un solo par de funciones C++ compartidas parametrizadas por un booleano
// which decides at code-generation time -- not runtime --
// que rama del filtro por atributo emitir, exactamente igual a como buildFileExists/
// buildDirectoryExists share the same GetFileAttributesW constants but invert
// la comparacion).
//
// Layout real de WIN32_FIND_DATAW (struct de Win32, NO decision de este compilador) que este
// runtime asume al leerla campo por campo via GEP con offsets constantes, en vez de declarar el
// struct completo en la capa LLVM C API (que no tiene soporte de structs con nombre en este
// wrapper -- ver LlvmCApi.h):
//   offset  0: DWORD dwFileAttributes            (4 bytes -- el bit FILE_ATTRIBUTE_DIRECTORY,
//                                                  0x10, es el mismo que File.Exists/
//                                                  Directory.Exists ya usan)
//   offset  4: FILETIME ftCreationTime            (8 bytes, sin usar por esta ronda)
//   offset 12: FILETIME ftLastAccessTime          (8 bytes, sin usar)
//   offset 20: FILETIME ftLastWriteTime           (8 bytes, sin usar)
//   offset 28: DWORD nFileSizeHigh                (4 bytes, sin usar)
//   offset 32: DWORD nFileSizeLow                 (4 bytes, sin usar)
//   offset 36: DWORD dwReserved0                  (4 bytes, sin usar)
//   offset 40: DWORD dwReserved1                  (4 bytes, sin usar)
//   offset 44: WCHAR cFileName[260]               (el nombre, null-terminated UTF-16 -- lo unico
//                                                  que GetFiles/GetDirectories realmente leen)
//   offset 564: WCHAR cAlternateFileName[14]       (nombre corto 8.3, sin usar)
//   sizeof == 592 (redondeado a multiplo de 4 -- el struct entero es DWORD-aligned)
// Cada funcion de esta ronda reserva 592 bytes en el stack para este struct via
// LLVMBuildArrayAlloca -- el mismo idiom de scratch-en-el-stack que buildNullTerminatedCopy usa
// para su buffer temporal, ya que el struct solo necesita vivir durante la llamada.

// Construye "path" + "\*" + terminador nulo UTF-16 -- el patron que FindFirstFileW/
// FindNextFileW requieren para enumerar TODO el contenido de un directorio (un patron sin
// comodin, o el path a secas, buscaria solo una entrada exacta). No maneja el caso de un path
// que ya termina en '\\' de forma especial (produciria "C:\foo\\*", que Win32 tolera en la
// practica) -- misma disciplina de simplificacion deliberada de cada ronda anterior. Deja el
// builder posicionado justo despues de que el patron termina de construirse, mismo contrato que
// buildNullTerminatedCopy.
LLVMValueRef buildDirectorySearchPattern(LLVMContextRef context, LLVMBuilderRef builder, LLVMValueRef sourceString,
                                         LLVMValueRef multiByteToWideChar, LLVMTypeRef multiByteToWideCharType)
{
    LLVMTypeRef i64Type = LLVMInt64TypeInContext(context);
    LLVMTypeRef i32Type = LLVMInt32TypeInContext(context);
    LLVMTypeRef i16Type = LLVMInt16TypeInContext(context);
    LLVMTypeRef i8Type = LLVMInt8TypeInContext(context);
    LLVMTypeRef pointerType = LLVMPointerTypeInContext(context, 0);

    LLVMValueRef length64 = LLVMBuildLoad2(builder, i64Type, sourceString, "pattern_source_length");
    LLVMValueRef length32 = LLVMBuildTrunc(builder, length64, i32Type, "pattern_source_length32");
    LLVMValueRef sourceDataIndex[1] = {LLVMConstInt(i64Type, 8, 0)};
    LLVMValueRef sourceData = LLVMBuildGEP2(builder, i8Type, sourceString, sourceDataIndex, 1, "pattern_source_data");
    LLVMValueRef sizeArguments[6] = {
        LLVMConstInt(i32Type, 65001, 0), LLVMConstInt(i32Type, 0x8, 0), sourceData, length32,
        LLVMConstNull(pointerType),      LLVMConstInt(i32Type, 0, 0)};
    LLVMValueRef required =
        LLVMBuildCall2(builder, multiByteToWideCharType, multiByteToWideChar, sizeArguments, 6, "pattern_required");
    LLVMValueRef required64 = LLVMBuildZExt(builder, required, i64Type, "pattern_required64");
    LLVMValueRef capacity = LLVMBuildAdd(builder, required64, LLVMConstInt(i64Type, 3, 0), "pattern_capacity");
    LLVMValueRef buffer = LLVMBuildArrayAlloca(builder, i16Type, capacity, "pattern_buffer");
    LLVMValueRef fillArguments[6] = {
        LLVMConstInt(i32Type, 65001, 0), LLVMConstInt(i32Type, 0x8, 0), sourceData, length32, buffer, required};
    LLVMBuildCall2(builder, multiByteToWideCharType, multiByteToWideChar, fillArguments, 6, "pattern_written");
    LLVMValueRef backslashIndex[1] = {required64};
    LLVMValueRef backslashPtr = LLVMBuildGEP2(builder, i16Type, buffer, backslashIndex, 1, "pattern_backslash_ptr");
    LLVMBuildStore(builder, LLVMConstInt(i16Type, '\\', 0), backslashPtr);
    LLVMValueRef starOffset = LLVMBuildAdd(builder, required64, LLVMConstInt(i64Type, 1, 0), "pattern_star_offset");
    LLVMValueRef starIndex[1] = {starOffset};
    LLVMValueRef starPtr = LLVMBuildGEP2(builder, i16Type, buffer, starIndex, 1, "pattern_star_ptr");
    LLVMBuildStore(builder, LLVMConstInt(i16Type, '*', 0), starPtr);
    LLVMValueRef terminatorOffset =
        LLVMBuildAdd(builder, required64, LLVMConstInt(i64Type, 2, 0), "pattern_terminator_offset");
    LLVMValueRef terminatorIndex[1] = {terminatorOffset};
    LLVMValueRef terminatorPtr = LLVMBuildGEP2(builder, i16Type, buffer, terminatorIndex, 1, "pattern_terminator_ptr");
    LLVMBuildStore(builder, LLVMConstInt(i16Type, 0, 0), terminatorPtr);
    return buffer;
}

// Convierte WIN32_FIND_DATAW.cFileName de UTF-16 a la representacion UTF-8 de
// NativeSharp.Core.String. WideCharToMultiByte incluye el terminador en `required`; el objeto
// guarda `required - 1` como longitud y reserva esos bytes mas el encabezado de ocho bytes.
LLVMValueRef buildWideCStringToNativeSharpString(LLVMContextRef context, LLVMBuilderRef builder, LLVMValueRef function,
                                                 LLVMValueRef getProcessHeap, LLVMTypeRef getProcessHeapType,
                                                 LLVMValueRef heapAlloc, LLVMTypeRef heapAllocType,
                                                 LLVMValueRef wideCharToMultiByte, LLVMTypeRef wideCharToMultiByteType,
                                                 LLVMValueRef cString)
{
    LLVMTypeRef i64Type = LLVMInt64TypeInContext(context);
    LLVMTypeRef i32Type = LLVMInt32TypeInContext(context);
    LLVMTypeRef i8Type = LLVMInt8TypeInContext(context);
    LLVMTypeRef pointerType = LLVMPointerTypeInContext(context, 0);
    (void)function;

    LLVMValueRef sizeArguments[8] = {LLVMConstInt(i32Type, 65001, 0),
                                     LLVMConstInt(i32Type, 0x80, 0),
                                     cString,
                                     LLVMConstInt(i32Type, 0xFFFFFFFFu, 0),
                                     LLVMConstNull(pointerType),
                                     LLVMConstInt(i32Type, 0, 0),
                                     LLVMConstNull(pointerType),
                                     LLVMConstNull(pointerType)};
    LLVMValueRef required =
        LLVMBuildCall2(builder, wideCharToMultiByteType, wideCharToMultiByte, sizeArguments, 8, "cstr_required");
    LLVMValueRef required64 = LLVMBuildZExt(builder, required, i64Type, "cstr_required64");
    LLVMValueRef length = LLVMBuildSub(builder, required64, LLVMConstInt(i64Type, 1, 0), "cstr_length");
    LLVMValueRef heap = LLVMBuildCall2(builder, getProcessHeapType, getProcessHeap, nullptr, 0, "cstr_heap");
    LLVMValueRef totalSize = LLVMBuildAdd(builder, required64, LLVMConstInt(i64Type, 8, 0), "cstr_total_size");
    LLVMValueRef allocArguments[3] = {heap, LLVMConstInt(i32Type, 0, 0), totalSize};
    LLVMValueRef resultString =
        LLVMBuildCall2(builder, heapAllocType, heapAlloc, allocArguments, 3, "cstr_result_string");
    LLVMBuildStore(builder, length, resultString);
    LLVMValueRef resultDataIndex[1] = {LLVMConstInt(i64Type, 8, 0)};
    LLVMValueRef resultData = LLVMBuildGEP2(builder, i8Type, resultString, resultDataIndex, 1, "cstr_result_data");
    LLVMValueRef fillArguments[8] = {LLVMConstInt(i32Type, 65001, 0),
                                     LLVMConstInt(i32Type, 0x80, 0),
                                     cString,
                                     LLVMConstInt(i32Type, 0xFFFFFFFFu, 0),
                                     resultData,
                                     required,
                                     LLVMConstNull(pointerType),
                                     LLVMConstNull(pointerType)};
    LLVMBuildCall2(builder, wideCharToMultiByteType, wideCharToMultiByte, fillArguments, 8, "cstr_written");
    return resultString;
}

// Emite, dentro del bloque actual (`considerEntry`), la prueba de atributo compartida por las
// cuatro funciones de esta ronda: isDirectory = (dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) !=
// 0 (el mismo bit 0x10 que buildFileExists/buildDirectoryExists ya usan), despues matchesKind =
// wantDirectories ? isDirectory : !isDirectory. `wantDirectories` es un booleano de C++ (decide
// en tiempo de generacion de codigo que rama emitir), NO un valor de runtime -- ver el comentario
// de cabecera de este grupo de funciones.
LLVMValueRef buildDirectoryEntryMatchesKind(LLVMBuilderRef builder, LLVMTypeRef i32Type, LLVMValueRef findData,
                                            bool wantDirectories)
{
    LLVMValueRef attributes = LLVMBuildLoad2(builder, i32Type, findData, "attributes");
    LLVMValueRef directoryBit = LLVMBuildAnd(builder, attributes, LLVMConstInt(i32Type, 0x10, 0), "directory_bit");
    LLVMValueRef isDirectory =
        LLVMBuildICmp(builder, LLVMIntNE, directoryBit, LLVMConstInt(i32Type, 0, 0), "is_directory");
    if (wantDirectories)
    {
        return isDirectory;
    }
    return LLVMBuildNot(builder, isDirectory, "is_file");
}

// Emite, dentro del bloque actual, la prueba de "es la entrada pseudo '.' o '..'" -- solo
// llamada cuando wantDirectories es true (GetFiles nunca la necesita: los archivos nunca se
// llaman "." o ".."). cFileName vive en el offset 44 de WIN32_FIND_DATAW (ver el comentario de
// cabecera de este grupo de funciones); comparar los primeros tres wchar_t distingue ambas
// entradas de cualquier nombre real mas largo.
LLVMValueRef buildDirectoryEntryIsPseudo(LLVMBuilderRef builder, LLVMTypeRef i64Type, LLVMTypeRef i8Type,
                                         LLVMTypeRef i16Type, LLVMValueRef findData)
{
    LLVMValueRef nameIndex0[1] = {LLVMConstInt(i64Type, 44, 0)};
    LLVMValueRef namePtr0 = LLVMBuildGEP2(builder, i8Type, findData, nameIndex0, 1, "name_char0_ptr");
    LLVMValueRef wcharIndex1[1] = {LLVMConstInt(i64Type, 1, 0)};
    LLVMValueRef wcharIndex2[1] = {LLVMConstInt(i64Type, 2, 0)};
    LLVMValueRef namePtr1 = LLVMBuildGEP2(builder, i16Type, namePtr0, wcharIndex1, 1, "name_char1_ptr");
    LLVMValueRef namePtr2 = LLVMBuildGEP2(builder, i16Type, namePtr0, wcharIndex2, 1, "name_char2_ptr");
    LLVMValueRef char0 = LLVMBuildLoad2(builder, i16Type, namePtr0, "name_char0");
    LLVMValueRef char1 = LLVMBuildLoad2(builder, i16Type, namePtr1, "name_char1");
    LLVMValueRef char2 = LLVMBuildLoad2(builder, i16Type, namePtr2, "name_char2");

    LLVMValueRef char0IsDot = LLVMBuildICmp(builder, LLVMIntEQ, char0, LLVMConstInt(i16Type, '.', 0), "char0_is_dot");
    LLVMValueRef char1IsNull = LLVMBuildICmp(builder, LLVMIntEQ, char1, LLVMConstInt(i16Type, 0, 0), "char1_is_null");
    LLVMValueRef isDot = LLVMBuildAnd(builder, char0IsDot, char1IsNull, "is_dot");

    LLVMValueRef char1IsDot = LLVMBuildICmp(builder, LLVMIntEQ, char1, LLVMConstInt(i16Type, '.', 0), "char1_is_dot");
    LLVMValueRef char2IsNull = LLVMBuildICmp(builder, LLVMIntEQ, char2, LLVMConstInt(i16Type, 0, 0), "char2_is_null");
    LLVMValueRef dotDotPrefix = LLVMBuildAnd(builder, char0IsDot, char1IsDot, "dotdot_prefix");
    LLVMValueRef isDotDot = LLVMBuildAnd(builder, dotDotPrefix, char2IsNull, "is_dotdot");

    return LLVMBuildOr(builder, isDot, isDotDot, "is_pseudo_entry");
}

// GetFileCount/GetDirectoryCount: primera pasada, solo cuenta -- ver el comentario de cabecera de
// Directory.ns. Un solo recorrido FindFirstFileW/FindNextFileW/FindClose sobre "path\*", filtrado
// por el bit FILE_ATTRIBUTE_DIRECTORY segun `wantDirectories` (y, cuando wantDirectories es true,
// excluyendo ademas "." y ".." -- ver buildDirectoryEntryIsPseudo). Directorio inexistente/
// inaccesible (FindFirstFileW devuelve INVALID_HANDLE_VALUE) colapsa a 0, misma simplificacion
// deliberada de siempre.
void buildDirectoryEntryCountLoopTail(LLVMBuilderRef builder, LLVMTypeRef i32Type, LLVMTypeRef pointerType,
                                      LLVMValueRef countSlot, LLVMValueRef handleSlot, LLVMValueRef findData,
                                      LLVMValueRef findNextFileW, LLVMTypeRef findNextFileWType, LLVMValueRef findClose,
                                      LLVMTypeRef findCloseType, LLVMBasicBlockRef countEntry,
                                      LLVMBasicBlockRef advance, LLVMBasicBlockRef considerEntry,
                                      LLVMBasicBlockRef loopDone)
{
    LLVMPositionBuilderAtEnd(builder, countEntry);
    LLVMValueRef currentCount = LLVMBuildLoad2(builder, i32Type, countSlot, "current_count");
    LLVMValueRef nextCount = LLVMBuildAdd(builder, currentCount, LLVMConstInt(i32Type, 1, 0), "next_count");
    LLVMBuildStore(builder, nextCount, countSlot);
    LLVMBuildBr(builder, advance);

    LLVMPositionBuilderAtEnd(builder, advance);
    LLVMValueRef currentHandle = LLVMBuildLoad2(builder, pointerType, handleSlot, "current_handle");
    LLVMValueRef nextArguments[2] = {currentHandle, findData};
    LLVMValueRef hasNext = LLVMBuildCall2(builder, findNextFileWType, findNextFileW, nextArguments, 2, "has_next");
    LLVMValueRef hasNextBool = LLVMBuildICmp(builder, LLVMIntNE, hasNext, LLVMConstInt(i32Type, 0, 0), "has_next_bool");
    LLVMBuildCondBr(builder, hasNextBool, considerEntry, loopDone);

    LLVMPositionBuilderAtEnd(builder, loopDone);
    LLVMValueRef finalHandle = LLVMBuildLoad2(builder, pointerType, handleSlot, "final_handle");
    LLVMValueRef closeArguments[1] = {finalHandle};
    LLVMBuildCall2(builder, findCloseType, findClose, closeArguments, 1, "");
    LLVMValueRef finalCount = LLVMBuildLoad2(builder, i32Type, countSlot, "final_count");
    LLVMBuildRet(builder, finalCount);
}

bool buildDirectoryGetEntryCount(LLVMContextRef context, LLVMModuleRef module, const char* functionName,
                                 bool wantDirectories, LLVMValueRef findFirstFileW, LLVMTypeRef findFirstFileWType,
                                 LLVMValueRef findNextFileW, LLVMTypeRef findNextFileWType, LLVMValueRef findClose,
                                 LLVMTypeRef findCloseType, LLVMValueRef multiByteToWideChar,
                                 LLVMTypeRef multiByteToWideCharType)
{
    LLVMTypeRef i64Type = LLVMInt64TypeInContext(context);
    LLVMTypeRef i32Type = LLVMInt32TypeInContext(context);
    LLVMTypeRef i16Type = LLVMInt16TypeInContext(context);
    LLVMTypeRef i8Type = LLVMInt8TypeInContext(context);
    LLVMTypeRef pointerType = LLVMPointerTypeInContext(context, 0);
    LLVMTypeRef type = functionType(i32Type, {pointerType});
    LLVMValueRef function = LLVMAddFunction(module, functionName, type);
    if (function == nullptr)
    {
        return false;
    }

    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, function, "entry");
    LLVMBasicBlockRef failResult = LLVMAppendBasicBlockInContext(context, function, "fail_result");
    LLVMBasicBlockRef considerEntry = LLVMAppendBasicBlockInContext(context, function, "consider_entry");
    LLVMBasicBlockRef checkPseudo =
        wantDirectories ? LLVMAppendBasicBlockInContext(context, function, "check_pseudo") : nullptr;
    LLVMBasicBlockRef countEntry = LLVMAppendBasicBlockInContext(context, function, "count_entry");
    LLVMBasicBlockRef advance = LLVMAppendBasicBlockInContext(context, function, "advance");
    LLVMBasicBlockRef loopDone = LLVMAppendBasicBlockInContext(context, function, "loop_done");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, entry);

    LLVMValueRef pathString = LLVMGetParam(function, 0);
    LLVMValueRef searchPattern =
        buildDirectorySearchPattern(context, builder, pathString, multiByteToWideChar, multiByteToWideCharType);
    LLVMValueRef findData = LLVMBuildArrayAlloca(builder, i8Type, LLVMConstInt(i64Type, 592, 0), "find_data");
    LLVMValueRef countSlot = LLVMBuildAlloca(builder, i32Type, "count_slot");
    LLVMValueRef handleSlot = LLVMBuildAlloca(builder, pointerType, "handle_slot");
    LLVMBuildStore(builder, LLVMConstInt(i32Type, 0, 0), countSlot);
    LLVMValueRef firstArguments[2] = {searchPattern, findData};
    LLVMValueRef handle = LLVMBuildCall2(builder, findFirstFileWType, findFirstFileW, firstArguments, 2, "handle");
    LLVMBuildStore(builder, handle, handleSlot);
    LLVMValueRef handleAsInt = LLVMBuildPtrToInt(builder, handle, i64Type, "handle_as_int");
    LLVMValueRef invalidHandle = LLVMConstInt(i64Type, static_cast<unsigned long long>(-1), 0);
    LLVMValueRef isInvalid = LLVMBuildICmp(builder, LLVMIntEQ, handleAsInt, invalidHandle, "is_invalid");
    LLVMBuildCondBr(builder, isInvalid, failResult, considerEntry);

    LLVMPositionBuilderAtEnd(builder, failResult);
    LLVMBuildRet(builder, LLVMConstInt(i32Type, 0, 0));

    LLVMPositionBuilderAtEnd(builder, considerEntry);
    LLVMValueRef matchesKind = buildDirectoryEntryMatchesKind(builder, i32Type, findData, wantDirectories);
    if (wantDirectories)
    {
        LLVMBuildCondBr(builder, matchesKind, checkPseudo, advance);
        LLVMPositionBuilderAtEnd(builder, checkPseudo);
        LLVMValueRef isPseudo = buildDirectoryEntryIsPseudo(builder, i64Type, i8Type, i16Type, findData);
        LLVMBuildCondBr(builder, isPseudo, advance, countEntry);
    }
    else
    {
        LLVMBuildCondBr(builder, matchesKind, countEntry, advance);
    }

    buildDirectoryEntryCountLoopTail(builder, i32Type, pointerType, countSlot, handleSlot, findData, findNextFileW,
                                     findNextFileWType, findClose, findCloseType, countEntry, advance, considerEntry,
                                     loopDone);

    LLVMDisposeBuilder(builder);
    return true;
}

// GetFiles/GetDirectories: segunda pasada, llena `destination` (el buffer provisto por el
// caller) con los NOMBRES que hacen match, y devuelve cuantos escribio de verdad. Mismo recorrido
// FindFirstFileW/FindNextFileW/FindClose y mismo filtro que buildDirectoryGetEntryCount arriba,
// pero en vez de incrementar un contador, cada match se convierte a NativeSharp string (via
// buildWideCStringToNativeSharpString) y se escribe en destination[writeIndex] -- exactamente la
// misma direccion "destination's layout es { i64 length; element0; ... }, elemento i en el byte
// offset 8 + i*8" que buildEnvironmentGetCommandLineArgs ya establecio. Si destination ya esta
// lleno (writeIndex == destination.Length) el loop corta temprano hacia loopDone en vez de seguir
// enumerando -- ya no hay donde escribir mas, y las entradas que sobran se descartan en silencio
// (ver el comentario de cabecera de Directory.ns), sin excepcion.
void buildDirectoryEntryWrite(LLVMContextRef context, LLVMBuilderRef builder, LLVMValueRef function,
                              LLVMValueRef getProcessHeap, LLVMTypeRef getProcessHeapType, LLVMValueRef heapAlloc,
                              LLVMTypeRef heapAllocType, LLVMValueRef wideCharToMultiByte,
                              LLVMTypeRef wideCharToMultiByteType, LLVMTypeRef i64Type, LLVMTypeRef i8Type,
                              LLVMValueRef findData, LLVMValueRef destination, LLVMValueRef destLength,
                              LLVMValueRef writeIndexSlot, LLVMBasicBlockRef spaceCheck, LLVMBasicBlockRef writeEntry,
                              LLVMBasicBlockRef advance, LLVMBasicBlockRef loopDone)
{
    LLVMPositionBuilderAtEnd(builder, spaceCheck);
    LLVMValueRef writeIndexForSpaceCheck = LLVMBuildLoad2(builder, i64Type, writeIndexSlot, "write_index_space_check");
    LLVMValueRef hasSpace = LLVMBuildICmp(builder, LLVMIntULT, writeIndexForSpaceCheck, destLength, "has_space");
    // Sin espacio: cortar directamente a loopDone en vez de a advance -- seguir enumerando no
    // serviria de nada, ya no hay donde escribir mas (ver el comentario de cabecera de esta
    // funcion).
    LLVMBuildCondBr(builder, hasSpace, writeEntry, loopDone);

    LLVMPositionBuilderAtEnd(builder, writeEntry);
    LLVMValueRef nameIndex[1] = {LLVMConstInt(i64Type, 44, 0)};
    LLVMValueRef namePtr = LLVMBuildGEP2(builder, i8Type, findData, nameIndex, 1, "name_ptr");
    LLVMValueRef elementString =
        buildWideCStringToNativeSharpString(context, builder, function, getProcessHeap, getProcessHeapType, heapAlloc,
                                            heapAllocType, wideCharToMultiByte, wideCharToMultiByteType, namePtr);
    LLVMValueRef writeIndex = LLVMBuildLoad2(builder, i64Type, writeIndexSlot, "write_index");
    LLVMValueRef destElementByteOffset = LLVMBuildAdd(
        builder, LLVMBuildMul(builder, writeIndex, LLVMConstInt(i64Type, 8, 0), "dest_element_scaled_offset"),
        LLVMConstInt(i64Type, 8, 0), "dest_element_byte_offset");
    LLVMValueRef destElementByteOffsetIndex[1] = {destElementByteOffset};
    LLVMValueRef destElementAddress =
        LLVMBuildGEP2(builder, i8Type, destination, destElementByteOffsetIndex, 1, "dest_element_address");
    LLVMBuildStore(builder, elementString, destElementAddress);
    LLVMValueRef nextWriteIndex = LLVMBuildAdd(builder, writeIndex, LLVMConstInt(i64Type, 1, 0), "next_write_index");
    LLVMBuildStore(builder, nextWriteIndex, writeIndexSlot);
    LLVMBuildBr(builder, advance);
}

void buildDirectoryEntriesLoopTail(LLVMBuilderRef builder, LLVMTypeRef i64Type, LLVMTypeRef i32Type,
                                   LLVMTypeRef pointerType, LLVMValueRef handleSlot, LLVMValueRef findData,
                                   LLVMValueRef writeIndexSlot, LLVMValueRef findNextFileW,
                                   LLVMTypeRef findNextFileWType, LLVMValueRef findClose, LLVMTypeRef findCloseType,
                                   LLVMBasicBlockRef advance, LLVMBasicBlockRef considerEntry,
                                   LLVMBasicBlockRef loopDone)
{
    LLVMPositionBuilderAtEnd(builder, advance);
    LLVMValueRef currentHandle = LLVMBuildLoad2(builder, pointerType, handleSlot, "current_handle");
    LLVMValueRef nextArguments[2] = {currentHandle, findData};
    LLVMValueRef hasNext = LLVMBuildCall2(builder, findNextFileWType, findNextFileW, nextArguments, 2, "has_next");
    LLVMValueRef hasNextBool = LLVMBuildICmp(builder, LLVMIntNE, hasNext, LLVMConstInt(i32Type, 0, 0), "has_next_bool");
    LLVMBuildCondBr(builder, hasNextBool, considerEntry, loopDone);

    LLVMPositionBuilderAtEnd(builder, loopDone);
    LLVMValueRef finalHandle = LLVMBuildLoad2(builder, pointerType, handleSlot, "final_handle");
    LLVMValueRef closeArguments[1] = {finalHandle};
    LLVMBuildCall2(builder, findCloseType, findClose, closeArguments, 1, "");
    LLVMValueRef finalWriteIndex = LLVMBuildLoad2(builder, i64Type, writeIndexSlot, "final_write_index");
    LLVMValueRef finalWriteIndex32 = LLVMBuildTrunc(builder, finalWriteIndex, i32Type, "final_write_index32");
    LLVMBuildRet(builder, finalWriteIndex32);
}

bool buildDirectoryGetEntries(LLVMContextRef context, LLVMModuleRef module, const char* functionName,
                              bool wantDirectories, LLVMValueRef getProcessHeap, LLVMTypeRef getProcessHeapType,
                              LLVMValueRef heapAlloc, LLVMTypeRef heapAllocType, LLVMValueRef findFirstFileW,
                              LLVMTypeRef findFirstFileWType, LLVMValueRef findNextFileW, LLVMTypeRef findNextFileWType,
                              LLVMValueRef findClose, LLVMTypeRef findCloseType, LLVMValueRef multiByteToWideChar,
                              LLVMTypeRef multiByteToWideCharType, LLVMValueRef wideCharToMultiByte,
                              LLVMTypeRef wideCharToMultiByteType)
{
    LLVMTypeRef i64Type = LLVMInt64TypeInContext(context);
    LLVMTypeRef i32Type = LLVMInt32TypeInContext(context);
    LLVMTypeRef i16Type = LLVMInt16TypeInContext(context);
    LLVMTypeRef i8Type = LLVMInt8TypeInContext(context);
    LLVMTypeRef pointerType = LLVMPointerTypeInContext(context, 0);
    LLVMValueRef function = LLVMAddFunction(module, functionName, functionType(i32Type, {pointerType, pointerType}));
    if (function == nullptr)
    {
        return false;
    }

    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, function, "entry");
    LLVMBasicBlockRef failResult = LLVMAppendBasicBlockInContext(context, function, "fail_result");
    LLVMBasicBlockRef considerEntry = LLVMAppendBasicBlockInContext(context, function, "consider_entry");
    LLVMBasicBlockRef checkPseudo =
        wantDirectories ? LLVMAppendBasicBlockInContext(context, function, "check_pseudo") : nullptr;
    LLVMBasicBlockRef spaceCheck = LLVMAppendBasicBlockInContext(context, function, "space_check");
    LLVMBasicBlockRef writeEntry = LLVMAppendBasicBlockInContext(context, function, "write_entry");
    LLVMBasicBlockRef advance = LLVMAppendBasicBlockInContext(context, function, "advance");
    LLVMBasicBlockRef loopDone = LLVMAppendBasicBlockInContext(context, function, "loop_done");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, entry);

    LLVMValueRef pathString = LLVMGetParam(function, 0);
    LLVMValueRef destination = LLVMGetParam(function, 1);
    LLVMValueRef searchPattern =
        buildDirectorySearchPattern(context, builder, pathString, multiByteToWideChar, multiByteToWideCharType);
    LLVMValueRef findData = LLVMBuildArrayAlloca(builder, i8Type, LLVMConstInt(i64Type, 592, 0), "find_data");
    LLVMValueRef destLength = LLVMBuildLoad2(builder, i64Type, destination, "dest_length");
    LLVMValueRef writeIndexSlot = LLVMBuildAlloca(builder, i64Type, "write_index_slot");
    LLVMValueRef handleSlot = LLVMBuildAlloca(builder, pointerType, "handle_slot");
    LLVMBuildStore(builder, LLVMConstInt(i64Type, 0, 0), writeIndexSlot);
    LLVMValueRef firstArguments[2] = {searchPattern, findData};
    LLVMValueRef handle = LLVMBuildCall2(builder, findFirstFileWType, findFirstFileW, firstArguments, 2, "handle");
    LLVMBuildStore(builder, handle, handleSlot);
    LLVMValueRef handleAsInt = LLVMBuildPtrToInt(builder, handle, i64Type, "handle_as_int");
    LLVMValueRef invalidHandle = LLVMConstInt(i64Type, static_cast<unsigned long long>(-1), 0);
    LLVMValueRef isInvalid = LLVMBuildICmp(builder, LLVMIntEQ, handleAsInt, invalidHandle, "is_invalid");
    LLVMBuildCondBr(builder, isInvalid, failResult, considerEntry);

    LLVMPositionBuilderAtEnd(builder, failResult);
    LLVMBuildRet(builder, LLVMConstInt(i32Type, 0, 0));

    LLVMPositionBuilderAtEnd(builder, considerEntry);
    LLVMValueRef matchesKind = buildDirectoryEntryMatchesKind(builder, i32Type, findData, wantDirectories);
    if (wantDirectories)
    {
        LLVMBuildCondBr(builder, matchesKind, checkPseudo, advance);
        LLVMPositionBuilderAtEnd(builder, checkPseudo);
        LLVMValueRef isPseudo = buildDirectoryEntryIsPseudo(builder, i64Type, i8Type, i16Type, findData);
        LLVMBuildCondBr(builder, isPseudo, advance, spaceCheck);
    }
    else
    {
        LLVMBuildCondBr(builder, matchesKind, spaceCheck, advance);
    }

    buildDirectoryEntryWrite(context, builder, function, getProcessHeap, getProcessHeapType, heapAlloc, heapAllocType,
                             wideCharToMultiByte, wideCharToMultiByteType, i64Type, i8Type, findData, destination,
                             destLength, writeIndexSlot, spaceCheck, writeEntry, advance, loopDone);
    buildDirectoryEntriesLoopTail(builder, i64Type, i32Type, pointerType, handleSlot, findData, writeIndexSlot,
                                  findNextFileW, findNextFileWType, findClose, findCloseType, advance, considerEntry,
                                  loopDone);

    LLVMDisposeBuilder(builder);
    return true;
}

// Stage 54.1 "Threads" -- Thread's four runtime-side pieces. Unlike every Stage 53 round, this
// is the FIRST core operation whose Win32 resource handle (the HANDLE CreateThread returns) must
// persist ACROSS SEPARATE NativeSharp method calls (ThreadCreate returns it, then a LATER,
// separate call to ThreadJoin or ThreadDetach consumes it) rather than being fully created,
// used, and closed within the span of a single runtime wrapper call -- every prior Win32 wrapper
// in this file (File.ReadAllText, Directory.GetFiles, etc.) opened a handle and closed it before
// returning. Thread.ns stores the HANDLE across that gap as a `nint` field (`handle_`), and it
// crosses the LLVM/runtime boundary as a plain `i64` -- see ProjectMethodBodyModel.h's
// MethodCoreOperationKind::ThreadCreate/ThreadJoin/ThreadDetach comment for the full frontend
// side of this design, and Thread.ns's header comment for the complete NativeSharp-visible API.
//
// buildThreadTrampolineFunction builds `__nativesharp_thread_trampoline`, the function
// CreateThread itself calls on the new OS thread. Its signature MUST match Win32's
// `LPTHREAD_START_ROUTINE` exactly: `DWORD WINAPI ThreadProc(LPVOID lpParameter)`, i.e.
// `i32(ptr)` in this LLVM C API. It is built FIRST (before buildThreadCreate, which needs its
// LLVMValueRef to bake into CreateThread's lpStartAddress argument), and it is INTERNAL ONLY: no
// linker symbol, never exported, never imported, never NativeSharp-callable -- its address is
// captured directly in-module by buildThreadCreate below.
LLVMValueRef buildThreadTrampolineFunction(LLVMContextRef context, LLVMModuleRef module)
{
    LLVMTypeRef i8Type = LLVMInt8TypeInContext(context);
    LLVMTypeRef i32Type = LLVMInt32TypeInContext(context);
    LLVMTypeRef i64Type = LLVMInt64TypeInContext(context);
    LLVMTypeRef pointerType = LLVMPointerTypeInContext(context, 0);
    LLVMTypeRef voidType = LLVMVoidTypeInContext(context);
    LLVMTypeRef type = functionType(i32Type, {pointerType});
    LLVMValueRef function = LLVMAddFunction(module, "__nativesharp_thread_trampoline", type);
    if (function == nullptr)
    {
        return nullptr;
    }
    // No LLVMSetLinkage call here (this hand-maintained LlvmCApi.h wrapper does not declare
    // LLVMSetLinkage/LLVMLinkage at all, and it is not worth widening that surface for a purely
    // cosmetic change): the function keeps LLVMAddFunction's default external linkage, which is
    // harmless -- nothing outside this module ever looks it up BY NAME either way. Win32 reaches
    // it purely through the raw function-pointer VALUE CreateThread was handed (baked in
    // directly by buildThreadCreate below, in the SAME module, at LLVM-IR-construction time), not
    // through any name-based symbol lookup -- the same reason the linker symbol lists in
    // WindowsExecutableBuilder.cpp/WindowsLibraryBuilder.cpp do NOT need an entry for this
    // function: those lists are for Win32 functions this runtime IMPORTS by name, and this one is
    // neither imported nor ever looked up by name by anything.

    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, function, "entry");
    LLVMBasicBlockRef instanceBlock = LLVMAppendBasicBlockInContext(context, function, "instance");
    LLVMBasicBlockRef staticBlock = LLVMAppendBasicBlockInContext(context, function, "static");
    LLVMBasicBlockRef doneBlock = LLVMAppendBasicBlockInContext(context, function, "done");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, entry);

    // lpParameter IS the ThreadStart delegate's 16-byte heap cell (see buildThreadCreate below --
    // CreateThread's 4th argument is exactly the pointer ThreadCreate's own single operand
    // lowered to). The cell layout (`ptr code @ byte 0; ptr receiver @ byte 8`) is fixed by
    // ProjectOopLlvmLowerer.cpp's allocateDelegateCell: this trampoline performs the EXACT same
    // two loads and the exact same "branch on receiver != null" dispatch emitDelegateCall
    // performs for every OTHER delegate call in this compiler -- see that function's comment in
    // ProjectOopLlvmLowerer.cpp for the full rationale of that representation.
    LLVMValueRef cell = LLVMGetParam(function, 0);
    LLVMValueRef code = LLVMBuildLoad2(builder, pointerType, cell, "code");
    LLVMValueRef receiverAddressIndex[1] = {LLVMConstInt(i64Type, 8, 0)};
    LLVMValueRef receiverAddress = LLVMBuildGEP2(builder, i8Type, cell, receiverAddressIndex, 1, "receiver_addr");
    LLVMValueRef receiver = LLVMBuildLoad2(builder, pointerType, receiverAddress, "receiver");
    LLVMValueRef hasReceiver = LLVMBuildICmp(builder, LLVMIntNE, receiver, LLVMConstNull(pointerType), "has_receiver");
    LLVMBuildCondBr(builder, hasReceiver, instanceBlock, staticBlock);

    // Static shape: `code` is a plain `static void SomeMethod()` (or a captureless lambda) --
    // called with zero arguments, matching ThreadStart's own zero-argument signature. Same
    // "static" branch shape emitDelegateCall's own staticBlock uses for every other zero-
    // argument delegate call in this compiler.
    LLVMPositionBuilderAtEnd(builder, staticBlock);
    LLVMTypeRef staticCallType = functionType(voidType, {});
    // Deliberate, documented scope limitation (see the Stage 54.1 didactic .md): this is a
    // PLAIN, non-exception-aware LLVMBuildCall2 -- NOT the invoke/funclet machinery
    // buildPotentiallyThrowingCall uses for delegate calls that happen on the main thread's own
    // EH-aware call graph. An unhandled NativeSharp exception escaping ThreadStart here finds no
    // SEH handler anywhere up THIS thread's stack; Windows' default unhandled-exception behavior
    // then terminates the entire PROCESS, exactly as it would for any unhandled SEH exception on
    // any thread of any ordinary Win32/C++ program. This cannot be safely exercised by the
    // packaged example (it would kill the test process), so it is documented here and verified
    // only by reasoning about Windows' own documented behavior, not by a runnable test.
    LLVMBuildCall2(builder, staticCallType, code, nullptr, 0, "");
    LLVMBuildBr(builder, doneBlock);

    // Instance/closure shape: `receiver` is either a real instance's `this` or a lambda's heap-
    // allocated closure environment -- indistinguishable at this level, exactly as
    // emitDelegateCall's own comment already documents for every other delegate call in this
    // compiler. Either way it is passed as the callable's first (and, for zero-argument
    // ThreadStart, only) argument.
    LLVMPositionBuilderAtEnd(builder, instanceBlock);
    LLVMTypeRef instanceCallType = functionType(voidType, {pointerType});
    LLVMValueRef instanceArguments[1] = {receiver};
    LLVMBuildCall2(builder, instanceCallType, code, instanceArguments, 1, "");
    LLVMBuildBr(builder, doneBlock);

    // ThreadProc must return a DWORD -- NativeSharp's ThreadStart is `void`, so there is no real
    // exit status to report; Windows itself does not surface this value anywhere NativeSharp code
    // can observe it (GetExitCodeThread is not part of Stage 54.1's scope), so 0 is a harmless
    // constant, never inspected.
    LLVMPositionBuilderAtEnd(builder, doneBlock);
    LLVMBuildRet(builder, LLVMConstInt(i32Type, 0, 0));

    LLVMDisposeBuilder(builder);
    return function;
}

// buildThreadCreate: `__nativesharp_thread_create`, i64(ptr). Calls
// CreateThread(NULL, 0, trampoline, delegateCell, 0, NULL) and returns the resulting HANDLE
// reinterpreted as i64 (nint) via LLVMBuildPtrToInt directly -- unlike CreateFileA/FindFirstFileW
// above (whose failure sentinel is INVALID_HANDLE_VALUE, all-ones), Win32 defines CreateThread's
// failure return as NULL (all-ZEROS), so a failed CreateThread already becomes exactly the
// NativeSharp-visible `nint` value 0 with no extra comparison needed at all -- the SAME "any
// Win32 failure collapses to a safe/inert value" discipline every prior Stage 53 round has used,
// just free this time because 0 already IS the natural PtrToInt of a NULL HANDLE.
bool buildThreadCreate(LLVMContextRef context, LLVMModuleRef module, LLVMValueRef createThread,
                       LLVMTypeRef createThreadType, LLVMValueRef trampolineFunction)
{
    LLVMTypeRef i32Type = LLVMInt32TypeInContext(context);
    LLVMTypeRef i64Type = LLVMInt64TypeInContext(context);
    LLVMTypeRef pointerType = LLVMPointerTypeInContext(context, 0);
    LLVMTypeRef type = functionType(i64Type, {pointerType});
    LLVMValueRef function = LLVMAddFunction(module, "__nativesharp_thread_create", type);
    if (function == nullptr || trampolineFunction == nullptr)
    {
        return false;
    }

    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, function, "entry");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, entry);

    LLVMValueRef delegateCell = LLVMGetParam(function, 0);
    // CreateThread(lpThreadAttributes=NULL (default security), dwStackSize=0 (default 1 MiB
    // reserved stack -- Stage 54.1 exposes no way to customize this), lpStartAddress=trampoline
    // (the function built just above), lpParameter=delegateCell (handed to the trampoline
    // untouched), dwCreationFlags=0 (start running immediately -- no "create suspended" API in
    // this round), lpThreadId=NULL (Thread does not expose the raw OS thread ID, only the
    // HANDLE)).
    LLVMValueRef arguments[6] = {LLVMConstNull(pointerType),  LLVMConstInt(i64Type, 0, 0),
                                 trampolineFunction,          delegateCell,
                                 LLVMConstInt(i32Type, 0, 0), LLVMConstNull(pointerType)};
    LLVMValueRef handle = LLVMBuildCall2(builder, createThreadType, createThread, arguments, 6, "handle");
    LLVMValueRef handleAsInt = LLVMBuildPtrToInt(builder, handle, i64Type, "handle_as_int");
    LLVMBuildRet(builder, handleAsInt);

    LLVMDisposeBuilder(builder);
    return true;
}

// buildThreadJoin: `__nativesharp_thread_join`, void(i64). A HANDLE value of 0 (the
// "CreateThread failed" case from buildThreadCreate above) is a silent no-op: neither
// WaitForSingleObject nor CloseHandle is meaningful on a HANDLE that was never a real thread
// handle to begin with, and Thread.Join()/~Thread() must never crash or hang just because an
// earlier ThreadCreate happened to fail -- the same "any Win32 failure collapses to a safe/inert
// value" discipline as buildThreadCreate. Otherwise: WaitForSingleObject(handle, INFINITE) blocks
// the CALLING thread until the target thread actually finishes running, and ONLY THEN
// CloseHandle(handle) releases the kernel object -- that order is load-bearing, not stylistic:
// closing the handle first (while the thread might still be running) would let an unrelated
// future CreateThread/CreateFileA/etc. call reuse the same numeric HANDLE value for a completely
// different kernel object while this thread is still executing, a use-after-close hazard.
bool buildThreadJoin(LLVMContextRef context, LLVMModuleRef module, LLVMValueRef waitForSingleObject,
                     LLVMTypeRef waitForSingleObjectType, LLVMValueRef closeHandle, LLVMTypeRef closeHandleType)
{
    LLVMTypeRef i32Type = LLVMInt32TypeInContext(context);
    LLVMTypeRef i64Type = LLVMInt64TypeInContext(context);
    LLVMTypeRef voidType = LLVMVoidTypeInContext(context);
    LLVMTypeRef pointerType = LLVMPointerTypeInContext(context, 0);
    LLVMTypeRef type = functionType(voidType, {i64Type});
    LLVMValueRef function = LLVMAddFunction(module, "__nativesharp_thread_join", type);
    if (function == nullptr)
    {
        return false;
    }

    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, function, "entry");
    LLVMBasicBlockRef haveHandle = LLVMAppendBasicBlockInContext(context, function, "have_handle");
    LLVMBasicBlockRef doneBlock = LLVMAppendBasicBlockInContext(context, function, "done");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, entry);

    LLVMValueRef handleAsInt = LLVMGetParam(function, 0);
    LLVMValueRef isNullHandle =
        LLVMBuildICmp(builder, LLVMIntEQ, handleAsInt, LLVMConstInt(i64Type, 0, 0), "is_null_handle");
    LLVMBuildCondBr(builder, isNullHandle, doneBlock, haveHandle);

    LLVMPositionBuilderAtEnd(builder, haveHandle);
    LLVMValueRef handle = LLVMBuildIntToPtr(builder, handleAsInt, pointerType, "handle");
    // INFINITE = 0xFFFFFFFF -- Stage 54.1 only provides the unconditional "wait as long as it
    // takes" shape (C++ std::thread::join()'s equivalent), no timed-wait overload yet.
    LLVMValueRef waitArguments[2] = {handle, LLVMConstInt(i32Type, 0xFFFFFFFFu, 0)};
    LLVMBuildCall2(builder, waitForSingleObjectType, waitForSingleObject, waitArguments, 2, "");
    LLVMValueRef closeArguments[1] = {handle};
    LLVMBuildCall2(builder, closeHandleType, closeHandle, closeArguments, 1, "");
    LLVMBuildBr(builder, doneBlock);

    LLVMPositionBuilderAtEnd(builder, doneBlock);
    LLVMBuildRetVoid(builder);

    LLVMDisposeBuilder(builder);
    return true;
}

// buildThreadDetach: `__nativesharp_thread_detach`, void(i64). Same null-handle guard as
// buildThreadJoin above (a HANDLE of 0 is a silent no-op). Otherwise: just CloseHandle(handle) --
// no WaitForSingleObject. This is a REAL Win32 fact, not a simplification this compiler is
// choosing: Windows has no distinct pthread-style "detach" syscall. A thread keeps running after
// its HANDLE is closed, because the handle only names the kernel object that tracks the thread's
// lifetime bookkeeping (its exit code, whether anything is still waiting on it) -- it is not what
// keeps the thread's code executing. Closing it merely means NativeSharp gives up the ability to
// ever Join() or otherwise observe that thread again; the thread itself runs to completion (or
// forever) on its own.
bool buildThreadDetach(LLVMContextRef context, LLVMModuleRef module, LLVMValueRef closeHandle,
                       LLVMTypeRef closeHandleType)
{
    LLVMTypeRef i64Type = LLVMInt64TypeInContext(context);
    LLVMTypeRef voidType = LLVMVoidTypeInContext(context);
    LLVMTypeRef pointerType = LLVMPointerTypeInContext(context, 0);
    LLVMTypeRef type = functionType(voidType, {i64Type});
    LLVMValueRef function = LLVMAddFunction(module, "__nativesharp_thread_detach", type);
    if (function == nullptr)
    {
        return false;
    }

    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, function, "entry");
    LLVMBasicBlockRef haveHandle = LLVMAppendBasicBlockInContext(context, function, "have_handle");
    LLVMBasicBlockRef doneBlock = LLVMAppendBasicBlockInContext(context, function, "done");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, entry);

    LLVMValueRef handleAsInt = LLVMGetParam(function, 0);
    LLVMValueRef isNullHandle =
        LLVMBuildICmp(builder, LLVMIntEQ, handleAsInt, LLVMConstInt(i64Type, 0, 0), "is_null_handle");
    LLVMBuildCondBr(builder, isNullHandle, doneBlock, haveHandle);

    LLVMPositionBuilderAtEnd(builder, haveHandle);
    LLVMValueRef handle = LLVMBuildIntToPtr(builder, handleAsInt, pointerType, "handle");
    LLVMValueRef closeArguments[1] = {handle};
    LLVMBuildCall2(builder, closeHandleType, closeHandle, closeArguments, 1, "");
    LLVMBuildBr(builder, doneBlock);

    LLVMPositionBuilderAtEnd(builder, doneBlock);
    LLVMBuildRetVoid(builder);

    LLVMDisposeBuilder(builder);
    return true;
}

// Stage 54.3 "Mutex". buildMutexCreate: `__nativesharp_mutex_create`, i64() -- the FIRST
// zero-parameter runtime hook in this entire project. Calls CreateMutexA(NULL, FALSE, NULL): NULL
// security attributes (default), bInitialOwner=FALSE (the mutex starts UNOWNED -- Mutex.ns never
// exposes a way to create one already locked), NULL name (an ANONYMOUS/unnamed mutex -- this round
// has no need for cross-process named mutexes, only intra-process mutual exclusion between
// NativeSharp threads). Same "any Win32 failure collapses to a safe/inert value" discipline as
// buildThreadCreate: Win32 defines CreateMutexA's failure return as NULL, which LLVMBuildPtrToInt
// already turns into exactly the NativeSharp-visible `nint` value 0 with no extra comparison
// needed -- MutexLock/MutexUnlock/MutexClose below all treat a HANDLE of 0 as a silent no-op,
// exactly like ThreadJoin/ThreadDetach already do for a failed ThreadCreate.
bool buildMutexCreate(LLVMContextRef context, LLVMModuleRef module, LLVMValueRef createMutexA,
                      LLVMTypeRef createMutexAType)
{
    LLVMTypeRef i32Type = LLVMInt32TypeInContext(context);
    LLVMTypeRef i64Type = LLVMInt64TypeInContext(context);
    LLVMTypeRef pointerType = LLVMPointerTypeInContext(context, 0);
    LLVMTypeRef type = functionType(i64Type, {});
    LLVMValueRef function = LLVMAddFunction(module, "__nativesharp_mutex_create", type);
    if (function == nullptr)
    {
        return false;
    }

    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, function, "entry");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, entry);

    LLVMValueRef arguments[3] = {LLVMConstNull(pointerType), LLVMConstInt(i32Type, 0, 0), LLVMConstNull(pointerType)};
    LLVMValueRef handle = LLVMBuildCall2(builder, createMutexAType, createMutexA, arguments, 3, "handle");
    LLVMValueRef handleAsInt = LLVMBuildPtrToInt(builder, handle, i64Type, "handle_as_int");
    LLVMBuildRet(builder, handleAsInt);

    LLVMDisposeBuilder(builder);
    return true;
}

// Item 370. Named mutexes use the same kernel object as MutexCreate, but pass a stable ANSI
// object name so independently started processes can rendezvous on it.
bool buildMutexCreateNamed(LLVMContextRef context, LLVMModuleRef module, LLVMValueRef createMutexA,
                           LLVMTypeRef createMutexAType)
{
    LLVMTypeRef i32Type = LLVMInt32TypeInContext(context);
    LLVMTypeRef i64Type = LLVMInt64TypeInContext(context);
    LLVMTypeRef pointerType = LLVMPointerTypeInContext(context, 0);
    LLVMTypeRef type = functionType(i64Type, {pointerType});
    LLVMValueRef function = LLVMAddFunction(module, "__nativesharp_mutex_create_named", type);
    if (function == nullptr)
    {
        return false;
    }

    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, function, "entry");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, entry);
    LLVMValueRef nameBuffer = buildNullTerminatedCopy(context, builder, function, LLVMGetParam(function, 0));
    LLVMValueRef arguments[3] = {LLVMConstNull(pointerType), LLVMConstInt(i32Type, 0, 0), nameBuffer};
    LLVMValueRef handle = LLVMBuildCall2(builder, createMutexAType, createMutexA, arguments, 3, "handle");
    LLVMBuildRet(builder, LLVMBuildPtrToInt(builder, handle, i64Type, "handle_as_int"));
    LLVMDisposeBuilder(builder);
    return true;
}

// buildMutexLock: `__nativesharp_mutex_lock`, void(i64). A HANDLE value of 0 (the "CreateMutexA
// failed" case from buildMutexCreate above) is a silent no-op -- WaitForSingleObject on a HANDLE
// that was never a real mutex to begin with is meaningless, and Mutex.Lock() must never crash just
// because an earlier MutexCreate happened to fail. Otherwise: WaitForSingleObject(handle, INFINITE)
// -- the EXACT same runtime hook Stage 54.1's buildThreadJoin already declares and uses (see
// buildInternal's wiring below: this round reuses that function/type pair directly instead of
// declaring a second copy). A real kernel Mutex (unlike a bare CRITICAL_SECTION) is RECURSIVELY
// acquirable by the thread that already owns it -- calling Lock() twice from the same thread
// succeeds both times (Win32 increments an internal recursion count), and each acquisition needs a
// matching Unlock() to fully release it. This is a genuine Win32 behavior this compiler relies on,
// not a simplification: Stage 54.3's packaged example exercises this directly (see Main.ns Section
// 2).
bool buildMutexLock(LLVMContextRef context, LLVMModuleRef module, LLVMValueRef waitForSingleObject,
                    LLVMTypeRef waitForSingleObjectType)
{
    LLVMTypeRef i32Type = LLVMInt32TypeInContext(context);
    LLVMTypeRef i64Type = LLVMInt64TypeInContext(context);
    LLVMTypeRef voidType = LLVMVoidTypeInContext(context);
    LLVMTypeRef pointerType = LLVMPointerTypeInContext(context, 0);
    LLVMTypeRef type = functionType(voidType, {i64Type});
    LLVMValueRef function = LLVMAddFunction(module, "__nativesharp_mutex_lock", type);
    if (function == nullptr)
    {
        return false;
    }

    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, function, "entry");
    LLVMBasicBlockRef haveHandle = LLVMAppendBasicBlockInContext(context, function, "have_handle");
    LLVMBasicBlockRef doneBlock = LLVMAppendBasicBlockInContext(context, function, "done");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, entry);

    LLVMValueRef handleAsInt = LLVMGetParam(function, 0);
    LLVMValueRef isNullHandle =
        LLVMBuildICmp(builder, LLVMIntEQ, handleAsInt, LLVMConstInt(i64Type, 0, 0), "is_null_handle");
    LLVMBuildCondBr(builder, isNullHandle, doneBlock, haveHandle);

    LLVMPositionBuilderAtEnd(builder, haveHandle);
    LLVMValueRef handle = LLVMBuildIntToPtr(builder, handleAsInt, pointerType, "handle");
    // INFINITE = 0xFFFFFFFF -- Stage 54.3 only provides the unconditional "block until acquired"
    // shape, no timed-lock overload yet, same limitation Stage 54.1's Join() already documents.
    LLVMValueRef waitArguments[2] = {handle, LLVMConstInt(i32Type, 0xFFFFFFFFu, 0)};
    LLVMBuildCall2(builder, waitForSingleObjectType, waitForSingleObject, waitArguments, 2, "");
    LLVMBuildBr(builder, doneBlock);

    LLVMPositionBuilderAtEnd(builder, doneBlock);
    LLVMBuildRetVoid(builder);

    LLVMDisposeBuilder(builder);
    return true;
}

// buildMutexUnlock: `__nativesharp_mutex_unlock`, void(i64). Same null-handle guard as
// buildMutexLock above. Otherwise: ReleaseMutex(handle) -- its BOOL return is deliberately
// DISCARDED, same "unchecked failure" discipline as CloseHandle/DeleteFileA/etc. elsewhere in this
// runtime. This is significant for one specific corner case Stage 54.3's rigor rule requires
// covering: calling Unlock() on a mutex the CALLING THREAD never actually locked (a
// "never-acquired release") makes ReleaseMutex fail (it sets the last error to
// ERROR_NOT_OWNER and returns FALSE) -- but Win32 does NOT crash or raise any structured exception
// for this, it is an ordinary recoverable failure. Discarding the return value here means
// Mutex.Unlock() on an unowned mutex is a safe, silent no-op at the NativeSharp level too -- see
// Main.ns Section 3 for the packaged verification of this exact case.
bool buildMutexUnlock(LLVMContextRef context, LLVMModuleRef module, LLVMValueRef releaseMutex,
                      LLVMTypeRef releaseMutexType)
{
    LLVMTypeRef i64Type = LLVMInt64TypeInContext(context);
    LLVMTypeRef voidType = LLVMVoidTypeInContext(context);
    LLVMTypeRef pointerType = LLVMPointerTypeInContext(context, 0);
    LLVMTypeRef type = functionType(voidType, {i64Type});
    LLVMValueRef function = LLVMAddFunction(module, "__nativesharp_mutex_unlock", type);
    if (function == nullptr)
    {
        return false;
    }

    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, function, "entry");
    LLVMBasicBlockRef haveHandle = LLVMAppendBasicBlockInContext(context, function, "have_handle");
    LLVMBasicBlockRef doneBlock = LLVMAppendBasicBlockInContext(context, function, "done");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, entry);

    LLVMValueRef handleAsInt = LLVMGetParam(function, 0);
    LLVMValueRef isNullHandle =
        LLVMBuildICmp(builder, LLVMIntEQ, handleAsInt, LLVMConstInt(i64Type, 0, 0), "is_null_handle");
    LLVMBuildCondBr(builder, isNullHandle, doneBlock, haveHandle);

    LLVMPositionBuilderAtEnd(builder, haveHandle);
    LLVMValueRef handle = LLVMBuildIntToPtr(builder, handleAsInt, pointerType, "handle");
    LLVMValueRef releaseArguments[1] = {handle};
    LLVMBuildCall2(builder, releaseMutexType, releaseMutex, releaseArguments, 1, "");
    LLVMBuildBr(builder, doneBlock);

    LLVMPositionBuilderAtEnd(builder, doneBlock);
    LLVMBuildRetVoid(builder);

    LLVMDisposeBuilder(builder);
    return true;
}

// buildMutexClose: `__nativesharp_mutex_close`, void(i64). Same null-handle guard as the two
// functions above; otherwise just CloseHandle(handle) -- the SAME runtime hook Stage 53.3b's
// buildFileReadAllText/etc. already declare (reused directly, see buildInternal's wiring below,
// same "reuse the existing CloseHandle declaration" discipline buildThreadJoin/buildThreadDetach
// already established for Thread's HANDLE). Mutex has no RAII-driven "must run" guarantee the way
// Thread's auto-Join() does -- a Mutex is typically a long-lived STATIC field shared across many
// threads for the whole life of the program, not a short-lived `raii`-scoped local the way each
// Thread in Stage 54.1's examples is, so this destructor path mostly matters for the
// `raii`-scoped-local usage Main.ns Section 4 exercises, not for the shared-counter sections.
bool buildMutexClose(LLVMContextRef context, LLVMModuleRef module, LLVMValueRef closeHandle,
                     LLVMTypeRef closeHandleType)
{
    LLVMTypeRef i64Type = LLVMInt64TypeInContext(context);
    LLVMTypeRef voidType = LLVMVoidTypeInContext(context);
    LLVMTypeRef pointerType = LLVMPointerTypeInContext(context, 0);
    LLVMTypeRef type = functionType(voidType, {i64Type});
    LLVMValueRef function = LLVMAddFunction(module, "__nativesharp_mutex_close", type);
    if (function == nullptr)
    {
        return false;
    }

    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, function, "entry");
    LLVMBasicBlockRef haveHandle = LLVMAppendBasicBlockInContext(context, function, "have_handle");
    LLVMBasicBlockRef doneBlock = LLVMAppendBasicBlockInContext(context, function, "done");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, entry);

    LLVMValueRef handleAsInt = LLVMGetParam(function, 0);
    LLVMValueRef isNullHandle =
        LLVMBuildICmp(builder, LLVMIntEQ, handleAsInt, LLVMConstInt(i64Type, 0, 0), "is_null_handle");
    LLVMBuildCondBr(builder, isNullHandle, doneBlock, haveHandle);

    LLVMPositionBuilderAtEnd(builder, haveHandle);
    LLVMValueRef handle = LLVMBuildIntToPtr(builder, handleAsInt, pointerType, "handle");
    LLVMValueRef closeArguments[1] = {handle};
    LLVMBuildCall2(builder, closeHandleType, closeHandle, closeArguments, 1, "");
    LLVMBuildBr(builder, doneBlock);

    LLVMPositionBuilderAtEnd(builder, doneBlock);
    LLVMBuildRetVoid(builder);

    LLVMDisposeBuilder(builder);
    return true;
}

// Stage 54.3 "Mutex" (fix). buildGetCurrentThreadId: `__nativesharp_get_current_thread_id`,
// i32() -- a trivial pass-through wrapper over Win32's GetCurrentThreadId(). NOT a NativeSharp-
// visible core operation (no NativeSharp source syntax reaches this -- there is no
// `Thread.CurrentId` or similar exposed anywhere in this round): it exists purely as an internal
// implementation detail the COMPILER's own generated code uses, specifically the type-initializer
// ("cctor") guard in ProjectOopLlvmLowerer.cpp's defineTypeInitializers, to distinguish "a
// DIFFERENT thread is currently running this type's static field initializers, I must wait" from
// "I am recursively re-entering my OWN type's initializer (e.g. a self-referencing static field
// initializer like `static int B = Foo.A + 1;`), I must proceed without waiting on myself" -- see
// that function's own header comment for the full guard design this thread-id hook enables.
bool buildGetCurrentThreadId(LLVMContextRef context, LLVMModuleRef module, LLVMValueRef getCurrentThreadId,
                             LLVMTypeRef getCurrentThreadIdType)
{
    LLVMTypeRef i32Type = LLVMInt32TypeInContext(context);
    LLVMTypeRef type = functionType(i32Type, {});
    LLVMValueRef function = LLVMAddFunction(module, "__nativesharp_get_current_thread_id", type);
    if (function == nullptr)
    {
        return false;
    }

    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, function, "entry");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, entry);

    LLVMValueRef tid = LLVMBuildCall2(builder, getCurrentThreadIdType, getCurrentThreadId, nullptr, 0, "tid");
    LLVMBuildRet(builder, tid);

    LLVMDisposeBuilder(builder);
    return true;
}

// Stage 54.4 "Condition Variables". buildMonitorEnter/buildMonitorExit/buildMonitorPulse/
// buildMonitorPulseAll: four trivial single-pointer-argument wrappers over
// AcquireSRWLockExclusive/ReleaseSRWLockExclusive/WakeConditionVariable/WakeAllConditionVariable.
// Unlike every Mutex wrapper above, NONE of these four needs a null-handle guard: the pointer
// argument is always the address of a REAL field inside a REAL, already-null-checked receiver
// object (ProjectOopLlvmLowerer.cpp's checkedReceiver already traps on a null Monitor before this
// wrapper is ever called) -- there is no equivalent of "CreateMutexA returned NULL" failure mode
// here at all, since Monitor's two backing fields (`lock_`, `cv_`) need no creation syscall (see
// MethodCoreOperationKind::MonitorEnter's comment in ProjectMethodBodyModel.h for why: both are
// safely zero-initialized by construction, no Initialize* call needed).
bool buildMonitorEnter(LLVMContextRef context, LLVMModuleRef module, LLVMValueRef acquireSRWLockExclusive,
                       LLVMTypeRef acquireSRWLockExclusiveType)
{
    LLVMTypeRef voidType = LLVMVoidTypeInContext(context);
    LLVMTypeRef pointerType = LLVMPointerTypeInContext(context, 0);
    LLVMTypeRef type = functionType(voidType, {pointerType});
    LLVMValueRef function = LLVMAddFunction(module, "__nativesharp_monitor_enter", type);
    if (function == nullptr)
    {
        return false;
    }

    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, function, "entry");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, entry);

    LLVMValueRef lockPointer = LLVMGetParam(function, 0);
    LLVMValueRef arguments[1] = {lockPointer};
    LLVMBuildCall2(builder, acquireSRWLockExclusiveType, acquireSRWLockExclusive, arguments, 1, "");
    LLVMBuildRetVoid(builder);

    LLVMDisposeBuilder(builder);
    return true;
}

// buildMonitorExit: `__nativesharp_monitor_exit`, void(ptr) over ReleaseSRWLockExclusive. Same
// shape as buildMonitorEnter above -- see its header comment for why no null-handle guard exists.
// NOTE, documented here rather than repeated at every call site: calling Exit() without a matching
// prior Enter() on the SAME thread is undefined behavior at the Win32 level (SRWLOCK has no
// "unowned release" recoverable-failure return the way a kernel Mutex's ReleaseMutex does) -- this
// is a real usage contract, not a NativeSharp simplification, documented in Monitor.ns.
bool buildMonitorExit(LLVMContextRef context, LLVMModuleRef module, LLVMValueRef releaseSRWLockExclusive,
                      LLVMTypeRef releaseSRWLockExclusiveType)
{
    LLVMTypeRef voidType = LLVMVoidTypeInContext(context);
    LLVMTypeRef pointerType = LLVMPointerTypeInContext(context, 0);
    LLVMTypeRef type = functionType(voidType, {pointerType});
    LLVMValueRef function = LLVMAddFunction(module, "__nativesharp_monitor_exit", type);
    if (function == nullptr)
    {
        return false;
    }

    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, function, "entry");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, entry);

    LLVMValueRef lockPointer = LLVMGetParam(function, 0);
    LLVMValueRef arguments[1] = {lockPointer};
    LLVMBuildCall2(builder, releaseSRWLockExclusiveType, releaseSRWLockExclusive, arguments, 1, "");
    LLVMBuildRetVoid(builder);

    LLVMDisposeBuilder(builder);
    return true;
}

// buildMonitorPulse: `__nativesharp_monitor_pulse`, void(ptr) over WakeConditionVariable -- wakes
// ONE thread blocked in Wait() on this condition variable (if any are blocked at all; waking a
// condition variable nobody is waiting on is a well-defined, harmless no-op per Win32).
bool buildMonitorPulse(LLVMContextRef context, LLVMModuleRef module, LLVMValueRef wakeConditionVariable,
                       LLVMTypeRef wakeConditionVariableType)
{
    LLVMTypeRef voidType = LLVMVoidTypeInContext(context);
    LLVMTypeRef pointerType = LLVMPointerTypeInContext(context, 0);
    LLVMTypeRef type = functionType(voidType, {pointerType});
    LLVMValueRef function = LLVMAddFunction(module, "__nativesharp_monitor_pulse", type);
    if (function == nullptr)
    {
        return false;
    }

    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, function, "entry");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, entry);

    LLVMValueRef cvPointer = LLVMGetParam(function, 0);
    LLVMValueRef arguments[1] = {cvPointer};
    LLVMBuildCall2(builder, wakeConditionVariableType, wakeConditionVariable, arguments, 1, "");
    LLVMBuildRetVoid(builder);

    LLVMDisposeBuilder(builder);
    return true;
}

// buildMonitorPulseAll: `__nativesharp_monitor_pulse_all`, void(ptr) over
// WakeAllConditionVariable -- wakes EVERY thread currently blocked in Wait() on this condition
// variable. Same no-blocked-waiters-is-a-no-op guarantee as buildMonitorPulse above.
bool buildMonitorPulseAll(LLVMContextRef context, LLVMModuleRef module, LLVMValueRef wakeAllConditionVariable,
                          LLVMTypeRef wakeAllConditionVariableType)
{
    LLVMTypeRef voidType = LLVMVoidTypeInContext(context);
    LLVMTypeRef pointerType = LLVMPointerTypeInContext(context, 0);
    LLVMTypeRef type = functionType(voidType, {pointerType});
    LLVMValueRef function = LLVMAddFunction(module, "__nativesharp_monitor_pulse_all", type);
    if (function == nullptr)
    {
        return false;
    }

    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, function, "entry");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, entry);

    LLVMValueRef cvPointer = LLVMGetParam(function, 0);
    LLVMValueRef arguments[1] = {cvPointer};
    LLVMBuildCall2(builder, wakeAllConditionVariableType, wakeAllConditionVariable, arguments, 1, "");
    LLVMBuildRetVoid(builder);

    LLVMDisposeBuilder(builder);
    return true;
}

// buildMonitorWait: `__nativesharp_monitor_wait`, i1(ptr cv, ptr lock, i32 dwMilliseconds) over
// SleepConditionVariableSRW(PCONDITION_VARIABLE, PSRWLOCK, DWORD, ULONG Flags) -- Flags is always
// 0 (this round exposes no way to request the SRWLOCK be re-acquired in SHARED mode after waking,
// only the EXCLUSIVE mode Enter()/Exit() already use throughout). Win32's BOOL result (TRUE if
// woken -- by Pulse()/PulseAll(), OR spuriously per Win32's own documented contract, see
// Monitor.ns; FALSE only on real failure, which in practice means the timeout expired) is
// forwarded directly as NativeSharp's builtin:bool -- no extra logic needed, unlike
// buildWaitForHandleTimeout below, which needs its OWN null-handle guard (Monitor's receiver is
// already guaranteed non-null upstream, see buildMonitorEnter's header comment; Semaphore/Event's
// HANDLE can legitimately be 0 if their own Create call failed).
bool buildMonitorWait(LLVMContextRef context, LLVMModuleRef module, LLVMValueRef sleepConditionVariableSRW,
                      LLVMTypeRef sleepConditionVariableSRWType)
{
    LLVMTypeRef i1Type = LLVMInt1TypeInContext(context);
    LLVMTypeRef i32Type = LLVMInt32TypeInContext(context);
    LLVMTypeRef pointerType = LLVMPointerTypeInContext(context, 0);
    LLVMTypeRef type = functionType(i1Type, {pointerType, pointerType, i32Type});
    LLVMValueRef function = LLVMAddFunction(module, "__nativesharp_monitor_wait", type);
    if (function == nullptr)
    {
        return false;
    }

    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, function, "entry");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, entry);

    LLVMValueRef cvPointer = LLVMGetParam(function, 0);
    LLVMValueRef lockPointer = LLVMGetParam(function, 1);
    LLVMValueRef milliseconds = LLVMGetParam(function, 2);
    LLVMValueRef flags = LLVMConstInt(i32Type, 0, 0);
    LLVMValueRef arguments[4] = {cvPointer, lockPointer, milliseconds, flags};
    LLVMValueRef woken =
        LLVMBuildCall2(builder, sleepConditionVariableSRWType, sleepConditionVariableSRW, arguments, 4, "woken");
    LLVMValueRef wokenBool = LLVMBuildICmp(builder, LLVMIntNE, woken, LLVMConstInt(i32Type, 0, 0), "woken_bool");
    LLVMBuildRet(builder, wokenBool);

    LLVMDisposeBuilder(builder);
    return true;
}

// Stage 54.5 "Otras primitivas de sincronizacion". buildWaitForHandleTimeout:
// `__nativesharp_wait_for_handle_timeout`, i1(i64 handleAsInt, i32 dwMilliseconds) -- a SHARED
// runtime hook both Semaphore.Wait and Event.Wait's LLVM lowering call directly (see
// ProjectOopLlvmLowerer.cpp's CoreSemaphoreWait/CoreEventWait cases), the first genuinely shared
// wrapper function two DIFFERENT MethodCoreOperationKind values ever call in this compiler.
// Justified because the underlying operation is IDENTICAL for both: WaitForSingleObject(handle,
// ms), true iff the result is WAIT_OBJECT_0 (0) -- a timeout (WAIT_TIMEOUT, 0x102) or any other
// failure (WAIT_FAILED, 0xFFFFFFFF) both collapse to false, matching this round's "timeouts must
// be observable, not swallowed into a crash or a hang" rigor requirement. Same null-handle guard
// discipline as buildMutexLock (a HANDLE of 0 means an earlier CreateSemaphoreA/CreateEventA
// failed) -- but unlike buildMutexLock (which just no-ops, since Lock() returns void), this
// wrapper must still produce a well-defined `false` in that case: a HANDLE that never existed was
// obviously never "acquired".
bool buildWaitForHandleTimeout(LLVMContextRef context, LLVMModuleRef module, LLVMValueRef waitForSingleObject,
                               LLVMTypeRef waitForSingleObjectType)
{
    LLVMTypeRef i1Type = LLVMInt1TypeInContext(context);
    LLVMTypeRef i32Type = LLVMInt32TypeInContext(context);
    LLVMTypeRef i64Type = LLVMInt64TypeInContext(context);
    LLVMTypeRef pointerType = LLVMPointerTypeInContext(context, 0);
    LLVMTypeRef type = functionType(i1Type, {i64Type, i32Type});
    LLVMValueRef function = LLVMAddFunction(module, "__nativesharp_wait_for_handle_timeout", type);
    if (function == nullptr)
    {
        return false;
    }

    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, function, "entry");
    LLVMBasicBlockRef haveHandle = LLVMAppendBasicBlockInContext(context, function, "have_handle");
    LLVMBasicBlockRef doneBlock = LLVMAppendBasicBlockInContext(context, function, "done");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, entry);

    LLVMValueRef handleAsInt = LLVMGetParam(function, 0);
    LLVMValueRef milliseconds = LLVMGetParam(function, 1);
    LLVMValueRef resultSlot = LLVMBuildAlloca(builder, i1Type, "acquired");
    LLVMBuildStore(builder, LLVMConstInt(i1Type, 0, 0), resultSlot);
    LLVMValueRef isNullHandle =
        LLVMBuildICmp(builder, LLVMIntEQ, handleAsInt, LLVMConstInt(i64Type, 0, 0), "is_null_handle");
    LLVMBuildCondBr(builder, isNullHandle, doneBlock, haveHandle);

    LLVMPositionBuilderAtEnd(builder, haveHandle);
    LLVMValueRef handle = LLVMBuildIntToPtr(builder, handleAsInt, pointerType, "handle");
    LLVMValueRef waitArguments[2] = {handle, milliseconds};
    LLVMValueRef waitResult =
        LLVMBuildCall2(builder, waitForSingleObjectType, waitForSingleObject, waitArguments, 2, "wait_result");
    LLVMValueRef acquired = LLVMBuildICmp(builder, LLVMIntEQ, waitResult, LLVMConstInt(i32Type, 0, 0), "acquired");
    LLVMBuildStore(builder, acquired, resultSlot);
    LLVMBuildBr(builder, doneBlock);

    LLVMPositionBuilderAtEnd(builder, doneBlock);
    LLVMValueRef finalResult = LLVMBuildLoad2(builder, i1Type, resultSlot, "final_result");
    LLVMBuildRet(builder, finalResult);

    LLVMDisposeBuilder(builder);
    return true;
}

// buildSemaphoreCreate: `__nativesharp_semaphore_create`, i64(i32 initialCount, i32 maximumCount)
// over CreateSemaphoreA(NULL, lInitialCount, lMaximumCount, NULL) -- NULL security attributes and
// NULL name (an anonymous/intra-process-only semaphore), same "no cross-process named kernel
// objects needed this round" choice buildMutexCreate already made. NativeSharp's `int` and Win32's
// LONG are both 32-bit signed -- both parameters pass straight through with no conversion. Same
// "any Win32 failure collapses to a safe/inert HANDLE of 0" discipline as buildMutexCreate/
// buildThreadCreate -- Semaphore.ns documents what a 0 handle means for its Wait/Release/Close.
bool buildSemaphoreCreate(LLVMContextRef context, LLVMModuleRef module, LLVMValueRef createSemaphoreA,
                          LLVMTypeRef createSemaphoreAType)
{
    LLVMTypeRef i64Type = LLVMInt64TypeInContext(context);
    LLVMTypeRef i32Type = LLVMInt32TypeInContext(context);
    LLVMTypeRef pointerType = LLVMPointerTypeInContext(context, 0);
    LLVMTypeRef type = functionType(i64Type, {i32Type, i32Type});
    LLVMValueRef function = LLVMAddFunction(module, "__nativesharp_semaphore_create", type);
    if (function == nullptr)
    {
        return false;
    }

    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, function, "entry");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, entry);

    LLVMValueRef initialCount = LLVMGetParam(function, 0);
    LLVMValueRef maximumCount = LLVMGetParam(function, 1);
    LLVMValueRef arguments[4] = {LLVMConstNull(pointerType), initialCount, maximumCount, LLVMConstNull(pointerType)};
    LLVMValueRef handle = LLVMBuildCall2(builder, createSemaphoreAType, createSemaphoreA, arguments, 4, "handle");
    LLVMValueRef handleAsInt = LLVMBuildPtrToInt(builder, handle, i64Type, "handle_as_int");
    LLVMBuildRet(builder, handleAsInt);

    LLVMDisposeBuilder(builder);
    return true;
}

// Item 370. A named semaphore is visible to every process in the same Windows object namespace.
bool buildSemaphoreCreateNamed(LLVMContextRef context, LLVMModuleRef module, LLVMValueRef createSemaphoreA,
                               LLVMTypeRef createSemaphoreAType)
{
    LLVMTypeRef i64Type = LLVMInt64TypeInContext(context);
    LLVMTypeRef i32Type = LLVMInt32TypeInContext(context);
    LLVMTypeRef pointerType = LLVMPointerTypeInContext(context, 0);
    LLVMTypeRef type = functionType(i64Type, {i32Type, i32Type, pointerType});
    LLVMValueRef function = LLVMAddFunction(module, "__nativesharp_semaphore_create_named", type);
    if (function == nullptr)
    {
        return false;
    }

    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, function, "entry");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, entry);
    LLVMValueRef nameBuffer = buildNullTerminatedCopy(context, builder, function, LLVMGetParam(function, 2));
    LLVMValueRef arguments[4] = {LLVMConstNull(pointerType), LLVMGetParam(function, 0), LLVMGetParam(function, 1),
                                 nameBuffer};
    LLVMValueRef handle = LLVMBuildCall2(builder, createSemaphoreAType, createSemaphoreA, arguments, 4, "handle");
    LLVMBuildRet(builder, LLVMBuildPtrToInt(builder, handle, i64Type, "handle_as_int"));
    LLVMDisposeBuilder(builder);
    return true;
}

// buildSemaphoreRelease: `__nativesharp_semaphore_release`, void(i64) over ReleaseSemaphore(handle,
// 1, NULL) -- always releases exactly ONE count (Semaphore.ns documents why a variable-count
// Release(int) overload is deliberately out of scope this round: it is a strict superset that adds
// no new compiler mechanism, just API surface, left for a future round if Alberto asks for it).
// lpPreviousCount is NULL (discarded) -- same "unchecked BOOL failure" discipline as
// buildMutexUnlock: releasing past the semaphore's maximum count fails safely (ReleaseSemaphore
// returns FALSE, the count is left unchanged) rather than corrupting state or crashing. Same
// null-handle guard as buildMutexUnlock/buildMutexClose.
bool buildSemaphoreRelease(LLVMContextRef context, LLVMModuleRef module, LLVMValueRef releaseSemaphore,
                           LLVMTypeRef releaseSemaphoreType)
{
    LLVMTypeRef i32Type = LLVMInt32TypeInContext(context);
    LLVMTypeRef i64Type = LLVMInt64TypeInContext(context);
    LLVMTypeRef voidType = LLVMVoidTypeInContext(context);
    LLVMTypeRef pointerType = LLVMPointerTypeInContext(context, 0);
    LLVMTypeRef type = functionType(voidType, {i64Type});
    LLVMValueRef function = LLVMAddFunction(module, "__nativesharp_semaphore_release", type);
    if (function == nullptr)
    {
        return false;
    }

    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, function, "entry");
    LLVMBasicBlockRef haveHandle = LLVMAppendBasicBlockInContext(context, function, "have_handle");
    LLVMBasicBlockRef doneBlock = LLVMAppendBasicBlockInContext(context, function, "done");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, entry);

    LLVMValueRef handleAsInt = LLVMGetParam(function, 0);
    LLVMValueRef isNullHandle =
        LLVMBuildICmp(builder, LLVMIntEQ, handleAsInt, LLVMConstInt(i64Type, 0, 0), "is_null_handle");
    LLVMBuildCondBr(builder, isNullHandle, doneBlock, haveHandle);

    LLVMPositionBuilderAtEnd(builder, haveHandle);
    LLVMValueRef handle = LLVMBuildIntToPtr(builder, handleAsInt, pointerType, "handle");
    LLVMValueRef releaseArguments[3] = {handle, LLVMConstInt(i32Type, 1, 0), LLVMConstNull(pointerType)};
    LLVMBuildCall2(builder, releaseSemaphoreType, releaseSemaphore, releaseArguments, 3, "");
    LLVMBuildBr(builder, doneBlock);

    LLVMPositionBuilderAtEnd(builder, doneBlock);
    LLVMBuildRetVoid(builder);

    LLVMDisposeBuilder(builder);
    return true;
}

// buildSemaphoreClose: `__nativesharp_semaphore_close`, void(i64) -- CloseHandle(handle), reusing
// the SAME `closeHandle`/`closeHandleType` declaration Stage 53.3b/54.3 already established (no
// new import). Same null-handle guard as buildMutexClose.
bool buildSemaphoreClose(LLVMContextRef context, LLVMModuleRef module, LLVMValueRef closeHandle,
                         LLVMTypeRef closeHandleType)
{
    LLVMTypeRef i64Type = LLVMInt64TypeInContext(context);
    LLVMTypeRef voidType = LLVMVoidTypeInContext(context);
    LLVMTypeRef pointerType = LLVMPointerTypeInContext(context, 0);
    LLVMTypeRef type = functionType(voidType, {i64Type});
    LLVMValueRef function = LLVMAddFunction(module, "__nativesharp_semaphore_close", type);
    if (function == nullptr)
    {
        return false;
    }

    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, function, "entry");
    LLVMBasicBlockRef haveHandle = LLVMAppendBasicBlockInContext(context, function, "have_handle");
    LLVMBasicBlockRef doneBlock = LLVMAppendBasicBlockInContext(context, function, "done");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, entry);

    LLVMValueRef handleAsInt = LLVMGetParam(function, 0);
    LLVMValueRef isNullHandle =
        LLVMBuildICmp(builder, LLVMIntEQ, handleAsInt, LLVMConstInt(i64Type, 0, 0), "is_null_handle");
    LLVMBuildCondBr(builder, isNullHandle, doneBlock, haveHandle);

    LLVMPositionBuilderAtEnd(builder, haveHandle);
    LLVMValueRef handle = LLVMBuildIntToPtr(builder, handleAsInt, pointerType, "handle");
    LLVMValueRef closeArguments[1] = {handle};
    LLVMBuildCall2(builder, closeHandleType, closeHandle, closeArguments, 1, "");
    LLVMBuildBr(builder, doneBlock);

    LLVMPositionBuilderAtEnd(builder, doneBlock);
    LLVMBuildRetVoid(builder);

    LLVMDisposeBuilder(builder);
    return true;
}

// buildEventCreate: `__nativesharp_event_create`, i64(i1 manualReset, i1 initialState) over
// CreateEventA(NULL, bManualReset, bInitialState, NULL) -- NULL security attributes and NULL name
// (anonymous, same choice as Mutex/Semaphore above). NativeSharp's builtin:bool lowers to LLVM i1
// everywhere in this compiler (see buildFileExists's i1 return, Stage 51) -- both parameters are
// zero-extended to Win32's 32-bit BOOL before the real call. manualReset=true means the event
// stays signaled until Reset() is called explicitly (every waiter wakes); manualReset=false means
// Win32 automatically resets it back to non-signaled the instant ONE waiter is released (only ONE
// waiter wakes per Set() -- see Event.ns for the full contract and Stage54_5SyncPrimitivesTests.cpp
// for a packaged test distinguishing the two). Same "any Win32 failure collapses to a safe/inert
// HANDLE of 0" discipline as every other Create* wrapper in this file.
bool buildEventCreate(LLVMContextRef context, LLVMModuleRef module, LLVMValueRef createEventA,
                      LLVMTypeRef createEventAType)
{
    LLVMTypeRef i64Type = LLVMInt64TypeInContext(context);
    LLVMTypeRef i32Type = LLVMInt32TypeInContext(context);
    LLVMTypeRef i1Type = LLVMInt1TypeInContext(context);
    LLVMTypeRef pointerType = LLVMPointerTypeInContext(context, 0);
    LLVMTypeRef type = functionType(i64Type, {i1Type, i1Type});
    LLVMValueRef function = LLVMAddFunction(module, "__nativesharp_event_create", type);
    if (function == nullptr)
    {
        return false;
    }

    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, function, "entry");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, entry);

    LLVMValueRef manualResetI1 = LLVMGetParam(function, 0);
    LLVMValueRef initialStateI1 = LLVMGetParam(function, 1);
    LLVMValueRef manualResetI32 = LLVMBuildZExt(builder, manualResetI1, i32Type, "manual_reset_i32");
    LLVMValueRef initialStateI32 = LLVMBuildZExt(builder, initialStateI1, i32Type, "initial_state_i32");
    LLVMValueRef arguments[4] = {LLVMConstNull(pointerType), manualResetI32, initialStateI32,
                                 LLVMConstNull(pointerType)};
    LLVMValueRef handle = LLVMBuildCall2(builder, createEventAType, createEventA, arguments, 4, "handle");
    LLVMValueRef handleAsInt = LLVMBuildPtrToInt(builder, handle, i64Type, "handle_as_int");
    LLVMBuildRet(builder, handleAsInt);

    LLVMDisposeBuilder(builder);
    return true;
}

// Item 370. Named events preserve Win32's first-creator semantics for reset mode and state.
bool buildEventCreateNamed(LLVMContextRef context, LLVMModuleRef module, LLVMValueRef createEventA,
                           LLVMTypeRef createEventAType)
{
    LLVMTypeRef i64Type = LLVMInt64TypeInContext(context);
    LLVMTypeRef i32Type = LLVMInt32TypeInContext(context);
    LLVMTypeRef i1Type = LLVMInt1TypeInContext(context);
    LLVMTypeRef pointerType = LLVMPointerTypeInContext(context, 0);
    LLVMTypeRef type = functionType(i64Type, {i1Type, i1Type, pointerType});
    LLVMValueRef function = LLVMAddFunction(module, "__nativesharp_event_create_named", type);
    if (function == nullptr)
    {
        return false;
    }

    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, function, "entry");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, entry);
    LLVMValueRef nameBuffer = buildNullTerminatedCopy(context, builder, function, LLVMGetParam(function, 2));
    LLVMValueRef manualReset = LLVMBuildZExt(builder, LLVMGetParam(function, 0), i32Type, "manual_reset_i32");
    LLVMValueRef initialState = LLVMBuildZExt(builder, LLVMGetParam(function, 1), i32Type, "initial_state_i32");
    LLVMValueRef arguments[4] = {LLVMConstNull(pointerType), manualReset, initialState, nameBuffer};
    LLVMValueRef handle = LLVMBuildCall2(builder, createEventAType, createEventA, arguments, 4, "handle");
    LLVMBuildRet(builder, LLVMBuildPtrToInt(builder, handle, i64Type, "handle_as_int"));
    LLVMDisposeBuilder(builder);
    return true;
}

// buildEventSet: `__nativesharp_event_set`, void(i64) over SetEvent(handle) -- signals the event.
// BOOL result discarded (same "unchecked failure" discipline as ReleaseMutex/ReleaseSemaphore
// above). Same null-handle guard as buildMutexUnlock.
bool buildEventSet(LLVMContextRef context, LLVMModuleRef module, LLVMValueRef setEvent, LLVMTypeRef setEventType)
{
    LLVMTypeRef i64Type = LLVMInt64TypeInContext(context);
    LLVMTypeRef voidType = LLVMVoidTypeInContext(context);
    LLVMTypeRef pointerType = LLVMPointerTypeInContext(context, 0);
    LLVMTypeRef type = functionType(voidType, {i64Type});
    LLVMValueRef function = LLVMAddFunction(module, "__nativesharp_event_set", type);
    if (function == nullptr)
    {
        return false;
    }

    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, function, "entry");
    LLVMBasicBlockRef haveHandle = LLVMAppendBasicBlockInContext(context, function, "have_handle");
    LLVMBasicBlockRef doneBlock = LLVMAppendBasicBlockInContext(context, function, "done");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, entry);

    LLVMValueRef handleAsInt = LLVMGetParam(function, 0);
    LLVMValueRef isNullHandle =
        LLVMBuildICmp(builder, LLVMIntEQ, handleAsInt, LLVMConstInt(i64Type, 0, 0), "is_null_handle");
    LLVMBuildCondBr(builder, isNullHandle, doneBlock, haveHandle);

    LLVMPositionBuilderAtEnd(builder, haveHandle);
    LLVMValueRef handle = LLVMBuildIntToPtr(builder, handleAsInt, pointerType, "handle");
    LLVMValueRef setArguments[1] = {handle};
    LLVMBuildCall2(builder, setEventType, setEvent, setArguments, 1, "");
    LLVMBuildBr(builder, doneBlock);

    LLVMPositionBuilderAtEnd(builder, doneBlock);
    LLVMBuildRetVoid(builder);

    LLVMDisposeBuilder(builder);
    return true;
}

// buildEventReset: `__nativesharp_event_reset`, void(i64) over ResetEvent(handle) -- returns a
// manual-reset event to non-signaled explicitly. Meaningless (but harmless -- Win32 defines it as
// a safe no-op) on an auto-reset event, since Win32 already resets those automatically on release;
// Event.ns documents this. Same null-handle guard and discarded-BOOL discipline as buildEventSet.
bool buildEventReset(LLVMContextRef context, LLVMModuleRef module, LLVMValueRef resetEvent, LLVMTypeRef resetEventType)
{
    LLVMTypeRef i64Type = LLVMInt64TypeInContext(context);
    LLVMTypeRef voidType = LLVMVoidTypeInContext(context);
    LLVMTypeRef pointerType = LLVMPointerTypeInContext(context, 0);
    LLVMTypeRef type = functionType(voidType, {i64Type});
    LLVMValueRef function = LLVMAddFunction(module, "__nativesharp_event_reset", type);
    if (function == nullptr)
    {
        return false;
    }

    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, function, "entry");
    LLVMBasicBlockRef haveHandle = LLVMAppendBasicBlockInContext(context, function, "have_handle");
    LLVMBasicBlockRef doneBlock = LLVMAppendBasicBlockInContext(context, function, "done");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, entry);

    LLVMValueRef handleAsInt = LLVMGetParam(function, 0);
    LLVMValueRef isNullHandle =
        LLVMBuildICmp(builder, LLVMIntEQ, handleAsInt, LLVMConstInt(i64Type, 0, 0), "is_null_handle");
    LLVMBuildCondBr(builder, isNullHandle, doneBlock, haveHandle);

    LLVMPositionBuilderAtEnd(builder, haveHandle);
    LLVMValueRef handle = LLVMBuildIntToPtr(builder, handleAsInt, pointerType, "handle");
    LLVMValueRef resetArguments[1] = {handle};
    LLVMBuildCall2(builder, resetEventType, resetEvent, resetArguments, 1, "");
    LLVMBuildBr(builder, doneBlock);

    LLVMPositionBuilderAtEnd(builder, doneBlock);
    LLVMBuildRetVoid(builder);

    LLVMDisposeBuilder(builder);
    return true;
}

// buildEventClose: `__nativesharp_event_close`, void(i64) -- CloseHandle(handle), reusing the same
// shared `closeHandle`/`closeHandleType` declaration every other Close wrapper in this file uses.
// Same null-handle guard.
bool buildEventClose(LLVMContextRef context, LLVMModuleRef module, LLVMValueRef closeHandle,
                     LLVMTypeRef closeHandleType)
{
    LLVMTypeRef i64Type = LLVMInt64TypeInContext(context);
    LLVMTypeRef voidType = LLVMVoidTypeInContext(context);
    LLVMTypeRef pointerType = LLVMPointerTypeInContext(context, 0);
    LLVMTypeRef type = functionType(voidType, {i64Type});
    LLVMValueRef function = LLVMAddFunction(module, "__nativesharp_event_close", type);
    if (function == nullptr)
    {
        return false;
    }

    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, function, "entry");
    LLVMBasicBlockRef haveHandle = LLVMAppendBasicBlockInContext(context, function, "have_handle");
    LLVMBasicBlockRef doneBlock = LLVMAppendBasicBlockInContext(context, function, "done");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, entry);

    LLVMValueRef handleAsInt = LLVMGetParam(function, 0);
    LLVMValueRef isNullHandle =
        LLVMBuildICmp(builder, LLVMIntEQ, handleAsInt, LLVMConstInt(i64Type, 0, 0), "is_null_handle");
    LLVMBuildCondBr(builder, isNullHandle, doneBlock, haveHandle);

    LLVMPositionBuilderAtEnd(builder, haveHandle);
    LLVMValueRef handle = LLVMBuildIntToPtr(builder, handleAsInt, pointerType, "handle");
    LLVMValueRef closeArguments[1] = {handle};
    LLVMBuildCall2(builder, closeHandleType, closeHandle, closeArguments, 1, "");
    LLVMBuildBr(builder, doneBlock);

    LLVMPositionBuilderAtEnd(builder, doneBlock);
    LLVMBuildRetVoid(builder);

    LLVMDisposeBuilder(builder);
    return true;
}

// Stage 55.1 "Process". All five getters obtain the CURRENT process HANDLE internally via
// GetCurrentProcess() -- NativeSharp never sees a process HANDLE the way it does for Mutex/
// Semaphore/Event's Win32 kernel objects, since there is exactly one process this runtime ever
// addresses. GetCurrentProcess() always returns the same pseudo-handle ((HANDLE)-1) by Win32
// contract, so calling it fresh inside every wrapper that needs it (rather than caching it in a
// global) costs nothing and keeps every wrapper trivially self-contained.
bool buildProcessGetCurrentProcessId(LLVMContextRef context, LLVMModuleRef module, LLVMValueRef getCurrentProcessId,
                                     LLVMTypeRef getCurrentProcessIdType)
{
    LLVMTypeRef i64Type = LLVMInt64TypeInContext(context);
    LLVMTypeRef type = functionType(i64Type, {});
    LLVMValueRef function = LLVMAddFunction(module, "__nativesharp_process_get_current_process_id", type);
    if (function == nullptr)
    {
        return false;
    }
    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, function, "entry");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, entry);
    LLVMValueRef pid = LLVMBuildCall2(builder, getCurrentProcessIdType, getCurrentProcessId, nullptr, 0, "pid");
    LLVMValueRef pid64 = LLVMBuildZExt(builder, pid, i64Type, "pid64");
    LLVMBuildRet(builder, pid64);
    LLVMDisposeBuilder(builder);
    return true;
}

bool buildProcessGetWorkingSetSize(LLVMContextRef context, LLVMModuleRef module, LLVMValueRef getCurrentProcess,
                                   LLVMTypeRef getCurrentProcessType, LLVMValueRef getProcessMemoryInfo,
                                   LLVMTypeRef getProcessMemoryInfoType)
{
    LLVMTypeRef i64Type = LLVMInt64TypeInContext(context);
    LLVMTypeRef i32Type = LLVMInt32TypeInContext(context);
    LLVMTypeRef i8Type = LLVMInt8TypeInContext(context);
    LLVMTypeRef type = functionType(i64Type, {});
    LLVMValueRef function = LLVMAddFunction(module, "__nativesharp_process_get_working_set_size", type);
    if (function == nullptr)
    {
        return false;
    }
    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, function, "entry");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, entry);
    // PROCESS_MEMORY_COUNTERS is 72 bytes on x64: DWORD cb; DWORD PageFaultCount; then eight
    // SIZE_T fields, WorkingSetSize being the second one (byte offset 16). cb must be set to the
    // struct's own size before the call -- K32GetProcessMemoryInfo uses it to bound-check.
    LLVMValueRef counters =
        LLVMBuildArrayAlloca(builder, i8Type, LLVMConstInt(i64Type, 72, 0), "process_memory_counters");
    LLVMValueRef cbIndex[1] = {LLVMConstInt(i64Type, 0, 0)};
    LLVMValueRef cbPointer = LLVMBuildGEP2(builder, i8Type, counters, cbIndex, 1, "cb_ptr");
    LLVMBuildStore(builder, LLVMConstInt(i32Type, 72, 0), cbPointer);
    LLVMValueRef handle = LLVMBuildCall2(builder, getCurrentProcessType, getCurrentProcess, nullptr, 0, "handle");
    LLVMValueRef getInfoArguments[3] = {handle, counters, LLVMConstInt(i32Type, 72, 0)};
    LLVMBuildCall2(builder, getProcessMemoryInfoType, getProcessMemoryInfo, getInfoArguments, 3, "");
    LLVMValueRef workingSetIndex[1] = {LLVMConstInt(i64Type, 16, 0)};
    LLVMValueRef workingSetPointer = LLVMBuildGEP2(builder, i8Type, counters, workingSetIndex, 1, "working_set_ptr");
    LLVMValueRef workingSetSize = LLVMBuildLoad2(builder, i64Type, workingSetPointer, "working_set_size");
    LLVMBuildRet(builder, workingSetSize);
    LLVMDisposeBuilder(builder);
    return true;
}

// GetProcessTimes requires four separate FILETIME* out-parameters (creation/exit/kernel/user),
// each 8 bytes -- Win32 does not allow any of the four to be omitted, so both wrappers below
// allocate all four (even though each one only reads one slot back) rather than sharing state
// across two independent runtime functions.
bool buildProcessGetKernelTime(LLVMContextRef context, LLVMModuleRef module, LLVMValueRef getCurrentProcess,
                               LLVMTypeRef getCurrentProcessType, LLVMValueRef getProcessTimes,
                               LLVMTypeRef getProcessTimesType)
{
    LLVMTypeRef i64Type = LLVMInt64TypeInContext(context);
    LLVMTypeRef type = functionType(i64Type, {});
    LLVMValueRef function = LLVMAddFunction(module, "__nativesharp_process_get_kernel_time", type);
    if (function == nullptr)
    {
        return false;
    }
    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, function, "entry");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, entry);
    LLVMValueRef creationTime = LLVMBuildAlloca(builder, i64Type, "creation_time");
    LLVMValueRef exitTime = LLVMBuildAlloca(builder, i64Type, "exit_time");
    LLVMValueRef kernelTime = LLVMBuildAlloca(builder, i64Type, "kernel_time");
    LLVMValueRef userTime = LLVMBuildAlloca(builder, i64Type, "user_time");
    LLVMValueRef handle = LLVMBuildCall2(builder, getCurrentProcessType, getCurrentProcess, nullptr, 0, "handle");
    LLVMValueRef arguments[5] = {handle, creationTime, exitTime, kernelTime, userTime};
    LLVMBuildCall2(builder, getProcessTimesType, getProcessTimes, arguments, 5, "");
    LLVMValueRef result = LLVMBuildLoad2(builder, i64Type, kernelTime, "kernel_time_value");
    LLVMBuildRet(builder, result);
    LLVMDisposeBuilder(builder);
    return true;
}

bool buildProcessGetUserTime(LLVMContextRef context, LLVMModuleRef module, LLVMValueRef getCurrentProcess,
                             LLVMTypeRef getCurrentProcessType, LLVMValueRef getProcessTimes,
                             LLVMTypeRef getProcessTimesType)
{
    LLVMTypeRef i64Type = LLVMInt64TypeInContext(context);
    LLVMTypeRef type = functionType(i64Type, {});
    LLVMValueRef function = LLVMAddFunction(module, "__nativesharp_process_get_user_time", type);
    if (function == nullptr)
    {
        return false;
    }
    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, function, "entry");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, entry);
    LLVMValueRef creationTime = LLVMBuildAlloca(builder, i64Type, "creation_time");
    LLVMValueRef exitTime = LLVMBuildAlloca(builder, i64Type, "exit_time");
    LLVMValueRef kernelTime = LLVMBuildAlloca(builder, i64Type, "kernel_time");
    LLVMValueRef userTime = LLVMBuildAlloca(builder, i64Type, "user_time");
    LLVMValueRef handle = LLVMBuildCall2(builder, getCurrentProcessType, getCurrentProcess, nullptr, 0, "handle");
    LLVMValueRef arguments[5] = {handle, creationTime, exitTime, kernelTime, userTime};
    LLVMBuildCall2(builder, getProcessTimesType, getProcessTimes, arguments, 5, "");
    LLVMValueRef result = LLVMBuildLoad2(builder, i64Type, userTime, "user_time_value");
    LLVMBuildRet(builder, result);
    LLVMDisposeBuilder(builder);
    return true;
}

bool buildProcessGetPriorityClass(LLVMContextRef context, LLVMModuleRef module, LLVMValueRef getCurrentProcess,
                                  LLVMTypeRef getCurrentProcessType, LLVMValueRef getPriorityClass,
                                  LLVMTypeRef getPriorityClassType)
{
    LLVMTypeRef i64Type = LLVMInt64TypeInContext(context);
    LLVMTypeRef type = functionType(i64Type, {});
    LLVMValueRef function = LLVMAddFunction(module, "__nativesharp_process_get_priority_class", type);
    if (function == nullptr)
    {
        return false;
    }
    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, function, "entry");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, entry);
    LLVMValueRef handle = LLVMBuildCall2(builder, getCurrentProcessType, getCurrentProcess, nullptr, 0, "handle");
    LLVMValueRef handleArguments[1] = {handle};
    LLVMValueRef priorityClass =
        LLVMBuildCall2(builder, getPriorityClassType, getPriorityClass, handleArguments, 1, "priority_class");
    LLVMValueRef priorityClass64 = LLVMBuildZExt(builder, priorityClass, i64Type, "priority_class64");
    LLVMBuildRet(builder, priorityClass64);
    LLVMDisposeBuilder(builder);
    return true;
}

bool buildProcessSetPriorityClass(LLVMContextRef context, LLVMModuleRef module, LLVMValueRef getCurrentProcess,
                                  LLVMTypeRef getCurrentProcessType, LLVMValueRef setPriorityClass,
                                  LLVMTypeRef setPriorityClassType)
{
    LLVMTypeRef i32Type = LLVMInt32TypeInContext(context);
    LLVMTypeRef voidType = LLVMVoidTypeInContext(context);
    LLVMTypeRef type = functionType(voidType, {i32Type});
    LLVMValueRef function = LLVMAddFunction(module, "__nativesharp_process_set_priority_class", type);
    if (function == nullptr)
    {
        return false;
    }
    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, function, "entry");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, entry);
    LLVMValueRef handle = LLVMBuildCall2(builder, getCurrentProcessType, getCurrentProcess, nullptr, 0, "handle");
    LLVMValueRef priorityClass = LLVMGetParam(function, 0);
    LLVMValueRef arguments[2] = {handle, priorityClass};
    LLVMBuildCall2(builder, setPriorityClassType, setPriorityClass, arguments, 2, "");
    // SetPriorityClass's BOOL return is discarded -- same documented rationale as
    // SetEnvironmentVariableA above: an invalid priority-class constant or insufficient privilege
    // is not something Stage 55.1's scope surfaces as a NativeSharp-visible error yet.
    LLVMBuildRetVoid(builder);
    LLVMDisposeBuilder(builder);
    return true;
}

// Stage 55.2 "Hardware / System Info". GetSystemInfo fills a 48-byte SYSTEM_INFO struct with no
// return value; each getter below calls it fresh -- SYSTEM_INFO never changes at runtime on a
// given machine, so there is no correctness cost to re-querying it every time, and it keeps every
// wrapper independent (same trade-off buildProcessGetKernelTime/UserTime make above).
bool buildSystemInfoGetPageSize(LLVMContextRef context, LLVMModuleRef module, LLVMValueRef getSystemInfo,
                                LLVMTypeRef getSystemInfoType)
{
    LLVMTypeRef i64Type = LLVMInt64TypeInContext(context);
    LLVMTypeRef i32Type = LLVMInt32TypeInContext(context);
    LLVMTypeRef i8Type = LLVMInt8TypeInContext(context);
    LLVMTypeRef type = functionType(i64Type, {});
    LLVMValueRef function = LLVMAddFunction(module, "__nativesharp_system_info_get_page_size", type);
    if (function == nullptr)
    {
        return false;
    }
    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, function, "entry");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, entry);
    LLVMValueRef info = LLVMBuildArrayAlloca(builder, i8Type, LLVMConstInt(i64Type, 48, 0), "system_info");
    LLVMValueRef arguments[1] = {info};
    LLVMBuildCall2(builder, getSystemInfoType, getSystemInfo, arguments, 1, "");
    // dwPageSize is a DWORD at byte offset 4 of SYSTEM_INFO.
    LLVMValueRef pageSizeIndex[1] = {LLVMConstInt(i64Type, 4, 0)};
    LLVMValueRef pageSizePointer = LLVMBuildGEP2(builder, i8Type, info, pageSizeIndex, 1, "page_size_ptr");
    LLVMValueRef pageSize = LLVMBuildLoad2(builder, i32Type, pageSizePointer, "page_size");
    LLVMValueRef pageSize64 = LLVMBuildZExt(builder, pageSize, i64Type, "page_size64");
    LLVMBuildRet(builder, pageSize64);
    LLVMDisposeBuilder(builder);
    return true;
}

bool buildSystemInfoGetProcessorArchitecture(LLVMContextRef context, LLVMModuleRef module, LLVMValueRef getSystemInfo,
                                             LLVMTypeRef getSystemInfoType)
{
    LLVMTypeRef i64Type = LLVMInt64TypeInContext(context);
    LLVMTypeRef i16Type = LLVMInt16TypeInContext(context);
    LLVMTypeRef i8Type = LLVMInt8TypeInContext(context);
    LLVMTypeRef type = functionType(i64Type, {});
    LLVMValueRef function = LLVMAddFunction(module, "__nativesharp_system_info_get_processor_architecture", type);
    if (function == nullptr)
    {
        return false;
    }
    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, function, "entry");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, entry);
    LLVMValueRef info = LLVMBuildArrayAlloca(builder, i8Type, LLVMConstInt(i64Type, 48, 0), "system_info");
    LLVMValueRef arguments[1] = {info};
    LLVMBuildCall2(builder, getSystemInfoType, getSystemInfo, arguments, 1, "");
    // wProcessorArchitecture is the first WORD of SYSTEM_INFO's union, byte offset 0 -- no GEP
    // needed, same as buildNullTerminatedCopy reading a NativeSharp string's length.
    LLVMValueRef architecture = LLVMBuildLoad2(builder, i16Type, info, "processor_architecture");
    LLVMValueRef architecture64 = LLVMBuildZExt(builder, architecture, i64Type, "processor_architecture64");
    LLVMBuildRet(builder, architecture64);
    LLVMDisposeBuilder(builder);
    return true;
}

bool buildSystemInfoGetAllocationGranularity(LLVMContextRef context, LLVMModuleRef module, LLVMValueRef getSystemInfo,
                                             LLVMTypeRef getSystemInfoType)
{
    LLVMTypeRef i64Type = LLVMInt64TypeInContext(context);
    LLVMTypeRef i32Type = LLVMInt32TypeInContext(context);
    LLVMTypeRef i8Type = LLVMInt8TypeInContext(context);
    LLVMTypeRef type = functionType(i64Type, {});
    LLVMValueRef function = LLVMAddFunction(module, "__nativesharp_system_info_get_allocation_granularity", type);
    if (function == nullptr)
    {
        return false;
    }
    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, function, "entry");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, entry);
    LLVMValueRef info = LLVMBuildArrayAlloca(builder, i8Type, LLVMConstInt(i64Type, 48, 0), "system_info");
    LLVMValueRef arguments[1] = {info};
    LLVMBuildCall2(builder, getSystemInfoType, getSystemInfo, arguments, 1, "");
    // dwAllocationGranularity is a DWORD at byte offset 40 of SYSTEM_INFO.
    LLVMValueRef granularityIndex[1] = {LLVMConstInt(i64Type, 40, 0)};
    LLVMValueRef granularityPointer =
        LLVMBuildGEP2(builder, i8Type, info, granularityIndex, 1, "allocation_granularity_ptr");
    LLVMValueRef granularity = LLVMBuildLoad2(builder, i32Type, granularityPointer, "allocation_granularity");
    LLVMValueRef granularity64 = LLVMBuildZExt(builder, granularity, i64Type, "allocation_granularity64");
    LLVMBuildRet(builder, granularity64);
    LLVMDisposeBuilder(builder);
    return true;
}

// GlobalMemoryStatusEx requires dwLength to be set to sizeof(MEMORYSTATUSEX) (64 on x64) BEFORE
// the call -- the one Win32 struct-out-param call in this entire runtime that needs a field
// written before it is filled, not just read after.
bool buildSystemInfoGetTotalPhysicalMemoryBytes(LLVMContextRef context, LLVMModuleRef module,
                                                LLVMValueRef globalMemoryStatusEx, LLVMTypeRef globalMemoryStatusExType)
{
    LLVMTypeRef i64Type = LLVMInt64TypeInContext(context);
    LLVMTypeRef i32Type = LLVMInt32TypeInContext(context);
    LLVMTypeRef i8Type = LLVMInt8TypeInContext(context);
    LLVMTypeRef type = functionType(i64Type, {});
    LLVMValueRef function = LLVMAddFunction(module, "__nativesharp_system_info_get_total_physical_memory_bytes", type);
    if (function == nullptr)
    {
        return false;
    }
    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, function, "entry");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, entry);
    LLVMValueRef status = LLVMBuildArrayAlloca(builder, i8Type, LLVMConstInt(i64Type, 64, 0), "memory_status");
    LLVMValueRef lengthIndex[1] = {LLVMConstInt(i64Type, 0, 0)};
    LLVMValueRef lengthPointer = LLVMBuildGEP2(builder, i8Type, status, lengthIndex, 1, "length_ptr");
    LLVMBuildStore(builder, LLVMConstInt(i32Type, 64, 0), lengthPointer);
    LLVMValueRef arguments[1] = {status};
    LLVMBuildCall2(builder, globalMemoryStatusExType, globalMemoryStatusEx, arguments, 1, "");
    LLVMValueRef totalIndex[1] = {LLVMConstInt(i64Type, 8, 0)};
    LLVMValueRef totalPointer = LLVMBuildGEP2(builder, i8Type, status, totalIndex, 1, "total_phys_ptr");
    LLVMValueRef total = LLVMBuildLoad2(builder, i64Type, totalPointer, "total_phys");
    LLVMBuildRet(builder, total);
    LLVMDisposeBuilder(builder);
    return true;
}

bool buildSystemInfoGetAvailablePhysicalMemoryBytes(LLVMContextRef context, LLVMModuleRef module,
                                                    LLVMValueRef globalMemoryStatusEx,
                                                    LLVMTypeRef globalMemoryStatusExType)
{
    LLVMTypeRef i64Type = LLVMInt64TypeInContext(context);
    LLVMTypeRef i32Type = LLVMInt32TypeInContext(context);
    LLVMTypeRef i8Type = LLVMInt8TypeInContext(context);
    LLVMTypeRef type = functionType(i64Type, {});
    LLVMValueRef function =
        LLVMAddFunction(module, "__nativesharp_system_info_get_available_physical_memory_bytes", type);
    if (function == nullptr)
    {
        return false;
    }
    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, function, "entry");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, entry);
    LLVMValueRef status = LLVMBuildArrayAlloca(builder, i8Type, LLVMConstInt(i64Type, 64, 0), "memory_status");
    LLVMValueRef lengthIndex[1] = {LLVMConstInt(i64Type, 0, 0)};
    LLVMValueRef lengthPointer = LLVMBuildGEP2(builder, i8Type, status, lengthIndex, 1, "length_ptr");
    LLVMBuildStore(builder, LLVMConstInt(i32Type, 64, 0), lengthPointer);
    LLVMValueRef arguments[1] = {status};
    LLVMBuildCall2(builder, globalMemoryStatusExType, globalMemoryStatusEx, arguments, 1, "");
    LLVMValueRef availIndex[1] = {LLVMConstInt(i64Type, 16, 0)};
    LLVMValueRef availPointer = LLVMBuildGEP2(builder, i8Type, status, availIndex, 1, "avail_phys_ptr");
    LLVMValueRef avail = LLVMBuildLoad2(builder, i64Type, availPointer, "avail_phys");
    LLVMBuildRet(builder, avail);
    LLVMDisposeBuilder(builder);
    return true;
}

bool buildSystemInfoGetMemoryLoadPercent(LLVMContextRef context, LLVMModuleRef module,
                                         LLVMValueRef globalMemoryStatusEx, LLVMTypeRef globalMemoryStatusExType)
{
    LLVMTypeRef i64Type = LLVMInt64TypeInContext(context);
    LLVMTypeRef i32Type = LLVMInt32TypeInContext(context);
    LLVMTypeRef i8Type = LLVMInt8TypeInContext(context);
    LLVMTypeRef type = functionType(i64Type, {});
    LLVMValueRef function = LLVMAddFunction(module, "__nativesharp_system_info_get_memory_load_percent", type);
    if (function == nullptr)
    {
        return false;
    }
    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, function, "entry");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, entry);
    LLVMValueRef status = LLVMBuildArrayAlloca(builder, i8Type, LLVMConstInt(i64Type, 64, 0), "memory_status");
    LLVMValueRef lengthIndex[1] = {LLVMConstInt(i64Type, 0, 0)};
    LLVMValueRef lengthPointer = LLVMBuildGEP2(builder, i8Type, status, lengthIndex, 1, "length_ptr");
    LLVMBuildStore(builder, LLVMConstInt(i32Type, 64, 0), lengthPointer);
    LLVMValueRef arguments[1] = {status};
    LLVMBuildCall2(builder, globalMemoryStatusExType, globalMemoryStatusEx, arguments, 1, "");
    LLVMValueRef loadIndex[1] = {LLVMConstInt(i64Type, 4, 0)};
    LLVMValueRef loadPointer = LLVMBuildGEP2(builder, i8Type, status, loadIndex, 1, "memory_load_ptr");
    LLVMValueRef load = LLVMBuildLoad2(builder, i32Type, loadPointer, "memory_load");
    LLVMValueRef load64 = LLVMBuildZExt(builder, load, i64Type, "memory_load64");
    LLVMBuildRet(builder, load64);
    LLVMDisposeBuilder(builder);
    return true;
}

// Stage 55.3 "Diagnostics".
bool buildDebugIsDebuggerPresent(LLVMContextRef context, LLVMModuleRef module, LLVMValueRef isDebuggerPresent,
                                 LLVMTypeRef isDebuggerPresentType)
{
    LLVMTypeRef i64Type = LLVMInt64TypeInContext(context);
    LLVMTypeRef type = functionType(i64Type, {});
    LLVMValueRef function = LLVMAddFunction(module, "__nativesharp_debug_is_debugger_present", type);
    if (function == nullptr)
    {
        return false;
    }
    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, function, "entry");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, entry);
    LLVMValueRef present = LLVMBuildCall2(builder, isDebuggerPresentType, isDebuggerPresent, nullptr, 0, "present");
    LLVMValueRef present64 = LLVMBuildZExt(builder, present, i64Type, "present64");
    LLVMBuildRet(builder, present64);
    LLVMDisposeBuilder(builder);
    return true;
}

bool buildDebugCaptureStackFrameCount(LLVMContextRef context, LLVMModuleRef module,
                                      LLVMValueRef rtlCaptureStackBackTrace, LLVMTypeRef rtlCaptureStackBackTraceType)
{
    LLVMTypeRef i64Type = LLVMInt64TypeInContext(context);
    LLVMTypeRef i32Type = LLVMInt32TypeInContext(context);
    LLVMTypeRef pointerType = LLVMPointerTypeInContext(context, 0);
    LLVMTypeRef type = functionType(i64Type, {});
    LLVMValueRef function = LLVMAddFunction(module, "__nativesharp_debug_capture_stack_frame_count", type);
    if (function == nullptr)
    {
        return false;
    }
    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, function, "entry");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, entry);
    // Stage 55.3 deliberately surfaces only the FRAME COUNT, not the frame addresses themselves
    // -- returning the raw addresses would need an array-marshaling mechanism this compiler does
    // not have yet (see Debug.ns's header comment). The 62-pointer scratch buffer below (496
    // bytes on x64) is discarded the moment this call returns; RtlCaptureStackBackTrace still
    // performs a REAL stack walk, this just does not surface where it walked to.
    LLVMValueRef backTrace = LLVMBuildArrayAlloca(builder, pointerType, LLVMConstInt(i64Type, 62, 0), "back_trace");
    LLVMValueRef arguments[4] = {LLVMConstInt(i32Type, 0, 0), LLVMConstInt(i32Type, 62, 0), backTrace,
                                 LLVMConstNull(pointerType)};
    LLVMValueRef frameCount =
        LLVMBuildCall2(builder, rtlCaptureStackBackTraceType, rtlCaptureStackBackTrace, arguments, 4, "frame_count");
    LLVMValueRef frameCount64 = LLVMBuildZExt(builder, frameCount, i64Type, "frame_count64");
    LLVMBuildRet(builder, frameCount64);
    LLVMDisposeBuilder(builder);
    return true;
}

bool buildDebugOutputString(LLVMContextRef context, LLVMModuleRef module, LLVMValueRef outputDebugStringA,
                            LLVMTypeRef outputDebugStringAType)
{
    LLVMTypeRef voidType = LLVMVoidTypeInContext(context);
    LLVMTypeRef pointerType = LLVMPointerTypeInContext(context, 0);
    LLVMTypeRef type = functionType(voidType, {pointerType});
    LLVMValueRef function = LLVMAddFunction(module, "__nativesharp_debug_output_string", type);
    if (function == nullptr)
    {
        return false;
    }
    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, function, "entry");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, entry);
    LLVMValueRef messageString = LLVMGetParam(function, 0);
    // Same marshaling EnvironmentSetVariable (53.2b) established: a NativeSharp string is never
    // null-terminated, so a scratch ANSI copy is built before calling the Win32 function.
    LLVMValueRef messageBuffer = buildNullTerminatedCopy(context, builder, function, messageString);
    LLVMValueRef arguments[1] = {messageBuffer};
    LLVMBuildCall2(builder, outputDebugStringAType, outputDebugStringA, arguments, 1, "");
    LLVMBuildRetVoid(builder);
    LLVMDisposeBuilder(builder);
    return true;
}

// Pre-Stage-56 "utilidades basicas" round (Alberto, 2026-08-29). Three small additions requested
// before starting Stage 56 Win32 Windowing.
//
// buildThreadSleep: `__nativesharp_thread_sleep`, void(i32 milliseconds) over Win32's
// VOID Sleep(DWORD dwMilliseconds) -- Sleep genuinely returns nothing at the Win32 level (unlike
// almost every other function this runtime wraps, there is no BOOL to discard here), so the
// NativeSharp argument passes straight through with no conversion and the wrapper is a plain
// call-then-return-void, same shape as buildMonitorPulse's single-pointer-in/void-out body just
// with an i32 instead of a pointer.
bool buildThreadSleep(LLVMContextRef context, LLVMModuleRef module, LLVMValueRef sleep, LLVMTypeRef sleepType)
{
    LLVMTypeRef voidType = LLVMVoidTypeInContext(context);
    LLVMTypeRef i32Type = LLVMInt32TypeInContext(context);
    LLVMTypeRef type = functionType(voidType, {i32Type});
    LLVMValueRef function = LLVMAddFunction(module, "__nativesharp_thread_sleep", type);
    if (function == nullptr)
    {
        return false;
    }
    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, function, "entry");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, entry);
    LLVMValueRef arguments[1] = {LLVMGetParam(function, 0)};
    LLVMBuildCall2(builder, sleepType, sleep, arguments, 1, "");
    LLVMBuildRetVoid(builder);
    LLVMDisposeBuilder(builder);
    return true;
}

// buildFileCopy: `__nativesharp_file_copy`, i1(ptr source, ptr dest, i1 overwrite) over Win32's
// BOOL CopyFileA(LPCSTR lpExistingFileName, LPCSTR lpNewFileName, BOOL bFailIfExists). Two
// independent null-terminated copies, exactly buildEnvironmentSetVariable's (53.2b) two-string
// precedent. The one piece of real translation this wrapper does: NativeSharp's `overwrite`
// parameter and Win32's `bFailIfExists` are the SAME BOOLEAN WITH OPPOSITE POLARITY --
// overwrite=true must become bFailIfExists=FALSE (and vice versa) -- so the i1 argument is
// inverted (XOR against an all-ones i1, the standard LLVM boolean-not idiom) before being
// zero-extended to Win32's 32-bit BOOL, the same zext-to-i32 idiom buildEventCreate (54.5) uses
// for its two i1 parameters. CopyFileA's real BOOL result is compared against zero and returned
// as a genuine builtin:bool (no dummy wrapping) -- a caller can tell success from failure, unlike
// buildFileDelete/buildDirectoryCreate's discarded-BOOL discipline for the older, void-returning
// File/Directory operations.
bool buildFileCopy(LLVMContextRef context, LLVMModuleRef module, LLVMValueRef copyFileA, LLVMTypeRef copyFileAType,
                   LLVMValueRef multiByteToWideChar, LLVMTypeRef multiByteToWideCharType)
{
    LLVMTypeRef i1Type = LLVMInt1TypeInContext(context);
    LLVMTypeRef i32Type = LLVMInt32TypeInContext(context);
    LLVMTypeRef pointerType = LLVMPointerTypeInContext(context, 0);
    LLVMTypeRef type = functionType(i1Type, {pointerType, pointerType, i1Type});
    LLVMValueRef function = LLVMAddFunction(module, "__nativesharp_file_copy", type);
    if (function == nullptr)
    {
        return false;
    }
    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, function, "entry");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, entry);
    LLVMValueRef sourceString = LLVMGetParam(function, 0);
    LLVMValueRef destString = LLVMGetParam(function, 1);
    LLVMValueRef overwriteI1 = LLVMGetParam(function, 2);
    LLVMValueRef sourceBuffer =
        buildUtf16NullTerminatedCopy(context, builder, sourceString, multiByteToWideChar, multiByteToWideCharType);
    LLVMValueRef destBuffer =
        buildUtf16NullTerminatedCopy(context, builder, destString, multiByteToWideChar, multiByteToWideCharType);
    // overwrite -> bFailIfExists is a polarity flip: bFailIfExists = NOT(overwrite).
    LLVMValueRef failIfExistsI1 = LLVMBuildNot(builder, overwriteI1, "fail_if_exists");
    LLVMValueRef failIfExistsI32 = LLVMBuildZExt(builder, failIfExistsI1, i32Type, "fail_if_exists_i32");
    LLVMValueRef arguments[3] = {sourceBuffer, destBuffer, failIfExistsI32};
    LLVMValueRef copyResult = LLVMBuildCall2(builder, copyFileAType, copyFileA, arguments, 3, "copy_result");
    LLVMValueRef succeeded = LLVMBuildICmp(builder, LLVMIntNE, copyResult, LLVMConstInt(i32Type, 0, 0), "succeeded");
    LLVMBuildRet(builder, succeeded);
    LLVMDisposeBuilder(builder);
    return true;
}

// buildMoveFile: `__nativesharp_move_file`, i1(ptr source, ptr dest) over Win32's BOOL
// MoveFileA(LPCSTR lpExistingFileName, LPCSTR lpNewFileName). Shared by BOTH File.MoveRaw and
// Directory.MoveRaw at the LLVM-lowering layer (see the two-case-label CoreFileMove/
// CoreDirectoryMove block in ProjectOopLlvmLowerer.cpp) -- MoveFileA itself works identically for
// a file path or a directory path, so one wrapper serves both NativeSharp-level operations, the
// same "one Win32 call, two MethodCoreOperationKind values" precedent buildWaitForHandleTimeout
// (54.5) established for Semaphore.Wait/Event.Wait. Two independent null-terminated copies, same
// shape as buildFileCopy above (minus the third boolean argument). Real BOOL result surfaced as a
// genuine builtin:bool, same "succeeded" icmp idiom as buildFileCopy.
bool buildMoveFile(LLVMContextRef context, LLVMModuleRef module, LLVMValueRef moveFileA, LLVMTypeRef moveFileAType,
                   LLVMValueRef multiByteToWideChar, LLVMTypeRef multiByteToWideCharType)
{
    LLVMTypeRef i1Type = LLVMInt1TypeInContext(context);
    LLVMTypeRef i32Type = LLVMInt32TypeInContext(context);
    LLVMTypeRef pointerType = LLVMPointerTypeInContext(context, 0);
    LLVMTypeRef type = functionType(i1Type, {pointerType, pointerType});
    LLVMValueRef function = LLVMAddFunction(module, "__nativesharp_move_file", type);
    if (function == nullptr)
    {
        return false;
    }
    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, function, "entry");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, entry);
    LLVMValueRef sourceString = LLVMGetParam(function, 0);
    LLVMValueRef destString = LLVMGetParam(function, 1);
    LLVMValueRef sourceBuffer =
        buildUtf16NullTerminatedCopy(context, builder, sourceString, multiByteToWideChar, multiByteToWideCharType);
    LLVMValueRef destBuffer =
        buildUtf16NullTerminatedCopy(context, builder, destString, multiByteToWideChar, multiByteToWideCharType);
    LLVMValueRef arguments[2] = {sourceBuffer, destBuffer};
    LLVMValueRef moveResult = LLVMBuildCall2(builder, moveFileAType, moveFileA, arguments, 2, "move_result");
    LLVMValueRef succeeded = LLVMBuildICmp(builder, LLVMIntNE, moveResult, LLVMConstInt(i32Type, 0, 0), "succeeded");
    LLVMBuildRet(builder, succeeded);
    LLVMDisposeBuilder(builder);
    return true;
}

// Stage 54.2/Entrega 226 "Atomics". All seven builder families below are parameterized by `bitWidth` (32 or
// 64) to share code between the Int32/Int64 variants, the same `wantDirectories`-style shared-
// helper discipline Stage 53.6's buildDirectoryEntryMatchesKind already established above. Every
// every runtime function built from these families uses LLVM atomic load/store/RMW/CAS operations
// directly. The original ten RMW functions use LLVMBuildAtomicRMW/
// LLVMBuildAtomicCmpXchg directly -- REAL hardware atomic instructions (`lock xadd`/`lock xchg`/
// `lock cmpxchg` on x86-64), NOT a call into any Win32 DLL function.
//
// This is a deliberate pivot from the ORIGINAL Stage 54.2 design, which planned to wrap
// kernel32.dll's InterlockedIncrement/InterlockedExchangeAdd/InterlockedExchange/
// InterlockedCompareExchange exports (and their *64 counterparts), following the exact same "wrap
// one real Win32 function" pattern every earlier core operation in this compiler uses. During
// implementation this was verified against the real Windows headers (mingw-w64's
// psdk_inc/intrin-impl.h, which mirrors the Microsoft SDK's winnt.h on this point): the 32-bit
// InterlockedIncrement/InterlockedDecrement/InterlockedExchangeAdd/InterlockedExchange/
// InterlockedCompareExchange ARE real kernel32.dll exports (a legacy compatibility path dating
// back to before compilers had atomic intrinsics, still present today for old/dynamically-loading
// callers) -- but the 64-bit InterlockedIncrement64/Decrement64/ExchangeAdd64/Exchange64/
// CompareExchange64 family is NOT exported by kernel32.dll at all. On x64, Windows headers define
// every one of those as an inline call straight to a COMPILER intrinsic
// (_InterlockedIncrement64, etc.), which the compiler expands directly into the same
// lock-prefixed machine instruction LLVMBuildAtomicRMW/LLVMBuildAtomicCmpXchg emit here -- there
// was never a DLL-exported fallback for 64-bit atomics, because x64 shipped with hardware 64-bit
// CMPXCHG/XADD support from day one, unlike x86 which needed the older kernel32 exports before
// compilers grew intrinsics of their own.
//
// Rather than have the Int32 half of this feature call through kernel32.dll while the Int64 half
// physically cannot, both widths now use the exact same mechanism the compiler intrinsics
// themselves use under the hood: real LLVM atomic IR instructions, emitted directly in this
// runtime module, with zero Win32 API dependency. This is, if anything, MORE faithful to how a
// real Windows program behaves than the originally planned approach would have been -- a real x64
// build of C#'s Interlocked.Increment (or a hand-written MSVC program calling InterlockedIncrement)
// never actually calls into kernel32.dll either; it inlines the lock-prefixed instruction exactly
// like this does. Consequence for the rest of this round: no new Win32 imports are needed, so
// kernel32Symbols in the five linker-symbol locations stays untouched for Stage 54.2 (a genuine
// difference from every prior round, documented here so it is not mistaken for an oversight).
//
// All five ordering choices below use LLVMAtomicOrderingSequentiallyConsistent, the strongest and
// simplest-to-reason-about ordering LLVM offers -- deliberately NOT economizing with a weaker
// ordering (Acquire/Release/Monotonic), because C#'s System.Threading.Interlocked family is
// itself documented as providing full sequential consistency, and this compiler has no mechanism
// yet for a NativeSharp author to request anything weaker.
bool buildAtomicLoad(LLVMContextRef context, LLVMModuleRef module, const char* functionName, unsigned bitWidth)
{
    LLVMTypeRef valueType = bitWidth == 64 ? LLVMInt64TypeInContext(context) : LLVMInt32TypeInContext(context);
    LLVMTypeRef pointerType = LLVMPointerTypeInContext(context, 0);
    LLVMTypeRef type = functionType(valueType, {pointerType});
    LLVMValueRef function = LLVMAddFunction(module, functionName, type);
    if (function == nullptr)
    {
        return false;
    }

    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, function, "entry");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, entry);
    LLVMValueRef value = LLVMBuildLoad2(builder, valueType, LLVMGetParam(function, 0), "atomic.load.value");
    LLVMSetOrdering(value, LLVMAtomicOrderingSequentiallyConsistent);
    LLVMSetAlignment(value, bitWidth / 8U);
    LLVMBuildRet(builder, value);
    LLVMDisposeBuilder(builder);
    return true;
}

// Item 354: LLVM legalizes scalar binary16 conversions to these compiler-rt entry points on
// baseline x64 targets. NativeSharp links without a CRT, so provide the two helpers in its own
// runtime using integer IEEE-754 field manipulation. This also works on machines without F16C.
LLVMValueRef int32Constant(LLVMTypeRef i32, std::uint64_t value)
{
    return LLVMConstInt(i32, value, 0);
}

bool buildHalfTruncate(LLVMContextRef context, LLVMModuleRef module, LLVMTypeRef i16, LLVMTypeRef i32, LLVMTypeRef f16,
                       LLVMTypeRef f32)
{
    LLVMTypeRef truncType = functionType(f16, {f32});
    LLVMValueRef truncFunction = LLVMAddFunction(module, "__truncsfhf2", truncType);
    if (truncFunction == nullptr)
    {
        return false;
    }
    LLVMBasicBlockRef truncEntry = LLVMAppendBasicBlockInContext(context, truncFunction, "entry");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, truncEntry);
    LLVMValueRef bits = LLVMBuildBitCast(builder, LLVMGetParam(truncFunction, 0), i32, "bits");
    LLVMValueRef sign = LLVMBuildAnd(builder, LLVMBuildLShr(builder, bits, int32Constant(i32, 16), "sign.shift"),
                                     int32Constant(i32, 0x8000), "sign");
    LLVMValueRef exponent = LLVMBuildAnd(builder, LLVMBuildLShr(builder, bits, int32Constant(i32, 23), "exp.shift"),
                                         int32Constant(i32, 0xff), "exp");
    LLVMValueRef mantissa = LLVMBuildAnd(builder, bits, int32Constant(i32, 0x7fffff), "mantissa");
    LLVMValueRef halfExponent = LLVMBuildSub(builder, exponent, int32Constant(i32, 112), "half.exp");
    LLVMValueRef retained =
        LLVMBuildAnd(builder, LLVMBuildLShr(builder, mantissa, int32Constant(i32, 13), "retained.shift"),
                     int32Constant(i32, 1), "retained.bit");
    LLVMValueRef roundedMantissa = LLVMBuildLShr(
        builder,
        LLVMBuildAdd(builder, mantissa, LLVMBuildAdd(builder, int32Constant(i32, 0xfff), retained, "round.bias"),
                     "rounded.source"),
        int32Constant(i32, 13), "rounded.mantissa");
    LLVMValueRef normal =
        LLVMBuildOr(builder, sign,
                    LLVMBuildAdd(builder, LLVMBuildShl(builder, halfExponent, int32Constant(i32, 10), "normal.exp"),
                                 roundedMantissa, "normal.payload"),
                    "normal");
    LLVMValueRef shift = LLVMBuildSub(builder, int32Constant(i32, 126), exponent, "subnormal.shift");
    LLVMValueRef hiddenMantissa = LLVMBuildOr(builder, mantissa, int32Constant(i32, 0x800000), "hidden.mantissa");
    LLVMValueRef subnormalRound =
        LLVMBuildShl(builder, int32Constant(i32, 1),
                     LLVMBuildSub(builder, shift, int32Constant(i32, 1), "subnormal.round.shift"), "subnormal.round");
    LLVMValueRef subnormalPayload =
        LLVMBuildLShr(builder, LLVMBuildAdd(builder, hiddenMantissa, subnormalRound, "subnormal.rounded"), shift,
                      "subnormal.payload");
    LLVMValueRef subnormal = LLVMBuildOr(builder, sign, subnormalPayload, "subnormal");
    LLVMValueRef finiteLow =
        LLVMBuildSelect(builder, LLVMBuildICmp(builder, LLVMIntULT, exponent, int32Constant(i32, 103), "underflows"),
                        sign, subnormal, "finite.low");
    LLVMValueRef finite =
        LLVMBuildSelect(builder, LLVMBuildICmp(builder, LLVMIntULT, exponent, int32Constant(i32, 113), "is.subnormal"),
                        finiteLow, normal, "finite");
    LLVMValueRef infinity = LLVMBuildOr(builder, sign, int32Constant(i32, 0x7c00), "infinity");
    LLVMValueRef overflowed =
        LLVMBuildSelect(builder, LLVMBuildICmp(builder, LLVMIntUGE, exponent, int32Constant(i32, 143), "overflows"),
                        infinity, finite, "overflowed");
    LLVMValueRef nanPayload =
        LLVMBuildOr(builder, LLVMBuildLShr(builder, mantissa, int32Constant(i32, 13), "nan.payload.shift"),
                    int32Constant(i32, 0x200), "nan.payload");
    LLVMValueRef special = LLVMBuildOr(builder, infinity, nanPayload, "special");
    LLVMValueRef result32 =
        LLVMBuildSelect(builder, LLVMBuildICmp(builder, LLVMIntEQ, exponent, int32Constant(i32, 255), "is.special"),
                        special, overflowed, "half.bits.i32");
    LLVMValueRef result16 = LLVMBuildTrunc(builder, result32, i16, "half.bits");
    LLVMBuildRet(builder, LLVMBuildBitCast(builder, result16, f16, "half.value"));
    LLVMDisposeBuilder(builder);
    return true;
}

bool buildHalfExtend(LLVMContextRef context, LLVMModuleRef module, LLVMTypeRef i1, LLVMTypeRef i16, LLVMTypeRef i32,
                     LLVMTypeRef f16, LLVMTypeRef f32)
{
    LLVMTypeRef extendType = functionType(f32, {f16});
    LLVMValueRef extendFunction = LLVMAddFunction(module, "__extendhfsf2", extendType);
    if (extendFunction == nullptr)
    {
        return false;
    }
    LLVMBasicBlockRef extendEntry = LLVMAppendBasicBlockInContext(context, extendFunction, "entry");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, extendEntry);
    LLVMValueRef halfBits16 = LLVMBuildBitCast(builder, LLVMGetParam(extendFunction, 0), i16, "half.bits");
    LLVMValueRef halfBits = LLVMBuildZExt(builder, halfBits16, i32, "half.bits.i32");
    LLVMValueRef wideSign =
        LLVMBuildShl(builder, LLVMBuildAnd(builder, halfBits, int32Constant(i32, 0x8000), "half.sign"),
                     int32Constant(i32, 16), "float.sign");
    LLVMValueRef halfExp =
        LLVMBuildAnd(builder, LLVMBuildLShr(builder, halfBits, int32Constant(i32, 10), "half.exp.shift"),
                     int32Constant(i32, 0x1f), "half.exp");
    LLVMValueRef halfMantissa = LLVMBuildAnd(builder, halfBits, int32Constant(i32, 0x3ff), "half.mantissa");
    LLVMValueRef normalBits = LLVMBuildOr(
        builder, wideSign,
        LLVMBuildOr(builder,
                    LLVMBuildShl(builder, LLVMBuildAdd(builder, halfExp, int32Constant(i32, 112), "float.exp"),
                                 int32Constant(i32, 23), "float.exp.bits"),
                    LLVMBuildShl(builder, halfMantissa, int32Constant(i32, 13), "float.mantissa"), "float.payload"),
        "normal.bits");
    LLVMValueRef specialBits = LLVMBuildOr(
        builder, wideSign,
        LLVMBuildOr(builder, int32Constant(i32, 0x7f800000),
                    LLVMBuildShl(builder, halfMantissa, int32Constant(i32, 13), "special.mantissa"), "special.payload"),
        "special.bits");
    LLVMTypeRef ctlzType = functionType(i32, {i32, i1});
    LLVMValueRef ctlz = LLVMAddFunction(module, "llvm.ctlz.i32", ctlzType);
    LLVMValueRef ctlzArgs[] = {halfMantissa, LLVMConstInt(i1, 0, 0)};
    LLVMValueRef leading = LLVMBuildCall2(builder, ctlzType, ctlz, ctlzArgs, 2, "leading.zeros");
    LLVMValueRef normalizeShift = LLVMBuildSub(builder, leading, int32Constant(i32, 21), "normalize.shift");
    LLVMValueRef normalizedMantissa =
        LLVMBuildAnd(builder, LLVMBuildShl(builder, halfMantissa, normalizeShift, "normalized.source"),
                     int32Constant(i32, 0x3ff), "normalized.mantissa");
    LLVMValueRef subnormalBits = LLVMBuildOr(
        builder, wideSign,
        LLVMBuildOr(builder,
                    LLVMBuildShl(builder,
                                 LLVMBuildSub(builder, int32Constant(i32, 113), normalizeShift, "subnormal.exp"),
                                 int32Constant(i32, 23), "subnormal.exp.bits"),
                    LLVMBuildShl(builder, normalizedMantissa, int32Constant(i32, 13), "subnormal.mantissa"),
                    "subnormal.float.payload"),
        "subnormal.float.bits");
    LLVMValueRef zeroOrSubnormal =
        LLVMBuildSelect(builder, LLVMBuildICmp(builder, LLVMIntEQ, halfMantissa, int32Constant(i32, 0), "is.zero"),
                        wideSign, subnormalBits, "zero.or.subnormal");
    LLVMValueRef finiteBits =
        LLVMBuildSelect(builder, LLVMBuildICmp(builder, LLVMIntEQ, halfExp, int32Constant(i32, 0), "exp.zero"),
                        zeroOrSubnormal, normalBits, "finite.bits");
    LLVMValueRef floatBits =
        LLVMBuildSelect(builder, LLVMBuildICmp(builder, LLVMIntEQ, halfExp, int32Constant(i32, 31), "exp.special"),
                        specialBits, finiteBits, "float.bits");
    LLVMBuildRet(builder, LLVMBuildBitCast(builder, floatBits, f32, "float.value"));
    LLVMDisposeBuilder(builder);
    return true;
}

bool buildHalfCompilerRtSupport(LLVMContextRef context, LLVMModuleRef module)
{
    LLVMTypeRef i1 = LLVMInt1TypeInContext(context);
    LLVMTypeRef i16 = LLVMInt16TypeInContext(context);
    LLVMTypeRef i32 = LLVMInt32TypeInContext(context);
    LLVMTypeRef f16 = LLVMHalfTypeInContext(context);
    LLVMTypeRef f32 = LLVMFloatTypeInContext(context);
    return buildHalfTruncate(context, module, i16, i32, f16, f32) &&
           buildHalfExtend(context, module, i1, i16, i32, f16, f32);
}

bool buildAtomicStore(LLVMContextRef context, LLVMModuleRef module, const char* functionName, unsigned bitWidth)
{
    LLVMTypeRef valueType = bitWidth == 64 ? LLVMInt64TypeInContext(context) : LLVMInt32TypeInContext(context);
    LLVMTypeRef pointerType = LLVMPointerTypeInContext(context, 0);
    LLVMTypeRef type = functionType(LLVMVoidTypeInContext(context), {pointerType, valueType});
    LLVMValueRef function = LLVMAddFunction(module, functionName, type);
    if (function == nullptr)
    {
        return false;
    }

    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, function, "entry");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, entry);
    LLVMValueRef store = LLVMBuildStore(builder, LLVMGetParam(function, 1), LLVMGetParam(function, 0));
    LLVMSetOrdering(store, LLVMAtomicOrderingSequentiallyConsistent);
    LLVMSetAlignment(store, bitWidth / 8U);
    LLVMBuildRetVoid(builder);
    LLVMDisposeBuilder(builder);
    return true;
}

bool buildInterlockedIncrementOrDecrement(LLVMContextRef context, LLVMModuleRef module, const char* functionName,
                                          unsigned bitWidth, bool isIncrement)
{
    LLVMTypeRef valueType = bitWidth == 64 ? LLVMInt64TypeInContext(context) : LLVMInt32TypeInContext(context);
    LLVMTypeRef pointerType = LLVMPointerTypeInContext(context, 0);
    LLVMTypeRef type = functionType(valueType, {pointerType});
    LLVMValueRef function = LLVMAddFunction(module, functionName, type);
    if (function == nullptr)
    {
        return false;
    }

    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, function, "entry");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, entry);

    LLVMValueRef location = LLVMGetParam(function, 0);
    // +1 for Increment, all-ones (two's-complement -1) for Decrement. LLVMAtomicRMWBinOpAdd with
    // a negative operand IS a subtract -- there is no separate "Sub" case needed here, which is
    // why LlvmCApi.h's LLVMAtomicRMWBinOp subset only lists Xchg and Add (see its own comment).
    LLVMValueRef delta =
        isIncrement ? LLVMConstInt(valueType, 1, 0) : LLVMConstInt(valueType, static_cast<unsigned long long>(-1), 1);
    LLVMValueRef oldValue = LLVMBuildAtomicRMW(builder, LLVMAtomicRMWBinOpAdd, location, delta,
                                               LLVMAtomicOrderingSequentiallyConsistent, 0);
    // A raw atomicrmw instruction only ever hands back the OLD value (that is what the hardware
    // instruction itself produces) -- but Win32's InterlockedIncrement/Decrement, and C#'s
    // Interlocked.Increment/Decrement, are documented to return the NEW value (the value AFTER
    // the operation). So the new value is computed here explicitly as old + delta.
    LLVMValueRef newValue = LLVMBuildAdd(builder, oldValue, delta, "interlocked.new_value");
    LLVMBuildRet(builder, newValue);

    LLVMDisposeBuilder(builder);
    return true;
}

bool buildInterlockedAdd(LLVMContextRef context, LLVMModuleRef module, const char* functionName, unsigned bitWidth)
{
    LLVMTypeRef valueType = bitWidth == 64 ? LLVMInt64TypeInContext(context) : LLVMInt32TypeInContext(context);
    LLVMTypeRef pointerType = LLVMPointerTypeInContext(context, 0);
    LLVMTypeRef type = functionType(valueType, {pointerType, valueType});
    LLVMValueRef function = LLVMAddFunction(module, functionName, type);
    if (function == nullptr)
    {
        return false;
    }

    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, function, "entry");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, entry);

    LLVMValueRef location = LLVMGetParam(function, 0);
    LLVMValueRef value = LLVMGetParam(function, 1);
    LLVMValueRef oldValue = LLVMBuildAtomicRMW(builder, LLVMAtomicRMWBinOpAdd, location, value,
                                               LLVMAtomicOrderingSequentiallyConsistent, 0);
    // Same story as Increment/Decrement above: atomicrmw hands back the OLD value, but C#'s
    // Interlocked.Add contract requires the NEW value -- computed here as old + value. This is
    // the exact same adjustment the originally-planned Win32 InterlockedExchangeAdd wrapper would
    // have needed too (Win32's ExchangeAdd also only returns the old value); the pivot to raw
    // atomic IR did not remove this step, it only moved where the "old" value comes from.
    LLVMValueRef newValue = LLVMBuildAdd(builder, oldValue, value, "interlocked.add.new_value");
    LLVMBuildRet(builder, newValue);

    LLVMDisposeBuilder(builder);
    return true;
}

bool buildInterlockedExchange(LLVMContextRef context, LLVMModuleRef module, const char* functionName, unsigned bitWidth)
{
    LLVMTypeRef valueType = bitWidth == 64 ? LLVMInt64TypeInContext(context) : LLVMInt32TypeInContext(context);
    LLVMTypeRef pointerType = LLVMPointerTypeInContext(context, 0);
    LLVMTypeRef type = functionType(valueType, {pointerType, valueType});
    LLVMValueRef function = LLVMAddFunction(module, functionName, type);
    if (function == nullptr)
    {
        return false;
    }

    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, function, "entry");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, entry);

    LLVMValueRef location = LLVMGetParam(function, 0);
    LLVMValueRef value = LLVMGetParam(function, 1);
    LLVMValueRef oldValue = LLVMBuildAtomicRMW(builder, LLVMAtomicRMWBinOpXchg, location, value,
                                               LLVMAtomicOrderingSequentiallyConsistent, 0);
    // Unlike Increment/Decrement/Add, Exchange's C# contract wants the OLD value directly -- the
    // atomicrmw instruction's own natural result -- so no adjustment is needed here at all.
    LLVMBuildRet(builder, oldValue);

    LLVMDisposeBuilder(builder);
    return true;
}

bool buildInterlockedCompareExchange(LLVMContextRef context, LLVMModuleRef module, const char* functionName,
                                     unsigned bitWidth)
{
    LLVMTypeRef valueType = bitWidth == 64 ? LLVMInt64TypeInContext(context) : LLVMInt32TypeInContext(context);
    LLVMTypeRef pointerType = LLVMPointerTypeInContext(context, 0);
    LLVMTypeRef type = functionType(valueType, {pointerType, valueType, valueType});
    LLVMValueRef function = LLVMAddFunction(module, functionName, type);
    if (function == nullptr)
    {
        return false;
    }

    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, function, "entry");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, entry);

    // Parameter order matches Win32's InterlockedCompareExchange(Destination, Exchange,
    // Comparand) and C#'s Interlocked.CompareExchange(location, value, comparand) -- but
    // LLVMBuildAtomicCmpXchg's own parameter order is (pointer, compare, new), so `comparand` and
    // `value` swap positions going into the call below.
    LLVMValueRef location = LLVMGetParam(function, 0);
    LLVMValueRef value = LLVMGetParam(function, 1);
    LLVMValueRef comparand = LLVMGetParam(function, 2);
    LLVMValueRef resultPair =
        LLVMBuildAtomicCmpXchg(builder, location, comparand, value, LLVMAtomicOrderingSequentiallyConsistent,
                               LLVMAtomicOrderingSequentiallyConsistent, 0);
    // LLVMBuildAtomicCmpXchg's result is a `{ valueType, i1 }` aggregate -- the value that was
    // actually AT the location right before the swap attempt, plus whether the swap succeeded.
    // C#'s Interlocked.CompareExchange never exposes that success flag to the caller (callers
    // compare the returned old value against their own comparand themselves, exactly as C#'s
    // does), so only index 0 is extracted here.
    LLVMValueRef oldValue = LLVMBuildExtractValue(builder, resultPair, 0, "interlocked.cmpxchg.old_value");
    LLVMBuildRet(builder, oldValue);

    LLVMDisposeBuilder(builder);
    return true;
}

void buildPutsMeasure(LLVMBuilderRef builder, LLVMValueRef function, LLVMTypeRef i8Type, LLVMTypeRef i64Type,
                      LLVMTypeRef pointerType, LLVMValueRef indexSlot, LLVMBasicBlockRef measure,
                      LLVMBasicBlockRef advance, LLVMBasicBlockRef measured, LLVMBasicBlockRef failure)
{
    LLVMValueRef text = LLVMGetParam(function, 0);
    LLVMValueRef textIsNull = LLVMBuildICmp(builder, LLVMIntEQ, text, LLVMConstNull(pointerType), "text_is_null");
    LLVMBuildCondBr(builder, textIsNull, failure, measure);

    LLVMPositionBuilderAtEnd(builder, measure);
    LLVMValueRef index = LLVMBuildLoad2(builder, i64Type, indexSlot, "index");
    LLVMValueRef indices[1] = {index};
    LLVMValueRef characterPointer = LLVMBuildGEP2(builder, i8Type, text, indices, 1, "character_ptr");
    LLVMValueRef character = LLVMBuildLoad2(builder, i8Type, characterPointer, "character");
    LLVMValueRef terminator = LLVMBuildICmp(builder, LLVMIntEQ, character, LLVMConstInt(i8Type, 0, 0), "terminator");
    LLVMBuildCondBr(builder, terminator, measured, advance);

    LLVMPositionBuilderAtEnd(builder, advance);
    LLVMValueRef nextIndex = LLVMBuildAdd(builder, index, LLVMConstInt(i64Type, 1, 0), "next_index");
    LLVMBuildStore(builder, nextIndex, indexSlot);
    LLVMBuildBr(builder, measure);
}

void buildPutsTextWrite(LLVMBuilderRef builder, LLVMValueRef function, LLVMValueRef getStdHandle,
                        LLVMTypeRef getStdHandleType, LLVMValueRef writeFile, LLVMTypeRef writeFileType,
                        LLVMTypeRef i32Type, LLVMTypeRef i64Type, LLVMTypeRef pointerType, LLVMValueRef indexSlot,
                        LLVMValueRef writtenSlot, LLVMBasicBlockRef measured, LLVMBasicBlockRef writeText,
                        LLVMBasicBlockRef writeNewline, LLVMBasicBlockRef failure, LLVMValueRef& handle)
{
    LLVMPositionBuilderAtEnd(builder, measured);
    LLVMValueRef length64 = LLVMBuildLoad2(builder, i64Type, indexSlot, "length64");
    LLVMValueRef tooLarge =
        LLVMBuildICmp(builder, LLVMIntUGT, length64, LLVMConstInt(i64Type, 0xffffffffULL, 0), "too_large");
    LLVMBuildCondBr(builder, tooLarge, failure, writeText);

    LLVMPositionBuilderAtEnd(builder, writeText);
    LLVMValueRef stdOutputCode = LLVMConstInt(i32Type, 0xfffffff5ULL, 0);
    LLVMValueRef handleArguments[1] = {stdOutputCode};
    handle = LLVMBuildCall2(builder, getStdHandleType, getStdHandle, handleArguments, 1, "stdout_handle");
    LLVMValueRef length32 = LLVMBuildTrunc(builder, length64, i32Type, "length32");
    LLVMBuildStore(builder, LLVMConstInt(i32Type, 0, 0), writtenSlot);
    LLVMValueRef writeArguments[5] = {handle, LLVMGetParam(function, 0), length32, writtenSlot,
                                      LLVMConstNull(pointerType)};
    LLVMValueRef writeResult = LLVMBuildCall2(builder, writeFileType, writeFile, writeArguments, 5, "write_result");
    LLVMValueRef written = LLVMBuildLoad2(builder, i32Type, writtenSlot, "written");
    LLVMValueRef writeSucceeded =
        LLVMBuildICmp(builder, LLVMIntNE, writeResult, LLVMConstInt(i32Type, 0, 0), "write_succeeded");
    LLVMValueRef fullWrite = LLVMBuildICmp(builder, LLVMIntEQ, written, length32, "full_write");
    LLVMValueRef textOk = LLVMBuildAnd(builder, writeSucceeded, fullWrite, "text_ok");
    LLVMBuildCondBr(builder, textOk, writeNewline, failure);
}

void buildPutsNewline(LLVMBuilderRef builder, LLVMValueRef handle, LLVMValueRef writeFile, LLVMTypeRef writeFileType,
                      LLVMTypeRef i32Type, LLVMTypeRef pointerType, LLVMValueRef writtenSlot,
                      LLVMBasicBlockRef writeNewline, LLVMBasicBlockRef success, LLVMBasicBlockRef failure)
{
    LLVMPositionBuilderAtEnd(builder, writeNewline);
    LLVMValueRef newline = LLVMBuildGlobalStringPtr(builder, "\r\n", "newline");
    LLVMBuildStore(builder, LLVMConstInt(i32Type, 0, 0), writtenSlot);
    LLVMValueRef newlineArguments[5] = {handle, newline, LLVMConstInt(i32Type, 2, 0), writtenSlot,
                                        LLVMConstNull(pointerType)};
    LLVMValueRef newlineResult =
        LLVMBuildCall2(builder, writeFileType, writeFile, newlineArguments, 5, "newline_result");
    LLVMValueRef newlineWritten = LLVMBuildLoad2(builder, i32Type, writtenSlot, "newline_written");
    LLVMValueRef newlineSucceeded =
        LLVMBuildICmp(builder, LLVMIntNE, newlineResult, LLVMConstInt(i32Type, 0, 0), "newline_succeeded");
    LLVMValueRef fullNewline =
        LLVMBuildICmp(builder, LLVMIntEQ, newlineWritten, LLVMConstInt(i32Type, 2, 0), "full_newline");
    LLVMValueRef newlineOk = LLVMBuildAnd(builder, newlineSucceeded, fullNewline, "newline_ok");
    LLVMBuildCondBr(builder, newlineOk, success, failure);

    LLVMPositionBuilderAtEnd(builder, success);
    LLVMBuildRet(builder, LLVMConstInt(i32Type, 0, 0));

    LLVMPositionBuilderAtEnd(builder, failure);
    LLVMBuildRet(builder, LLVMConstInt(i32Type, 0xffffffffULL, 0));
}

bool buildPuts(LLVMContextRef context, LLVMModuleRef module, LLVMValueRef getStdHandle, LLVMTypeRef getStdHandleType,
               LLVMValueRef writeFile, LLVMTypeRef writeFileType)
{
    LLVMTypeRef i8Type = LLVMInt8TypeInContext(context);
    LLVMTypeRef i32Type = LLVMInt32TypeInContext(context);
    LLVMTypeRef i64Type = LLVMInt64TypeInContext(context);
    LLVMTypeRef pointerType = LLVMPointerTypeInContext(context, 0);
    LLVMTypeRef putsType = functionType(i32Type, {pointerType});
    LLVMValueRef function = LLVMAddFunction(module, "puts", putsType);
    if (function == nullptr)
    {
        return false;
    }

    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, function, "entry");
    LLVMBasicBlockRef measure = LLVMAppendBasicBlockInContext(context, function, "measure");
    LLVMBasicBlockRef advance = LLVMAppendBasicBlockInContext(context, function, "advance");
    LLVMBasicBlockRef measured = LLVMAppendBasicBlockInContext(context, function, "measured");
    LLVMBasicBlockRef writeText = LLVMAppendBasicBlockInContext(context, function, "write_text");
    LLVMBasicBlockRef writeNewline = LLVMAppendBasicBlockInContext(context, function, "write_newline");
    LLVMBasicBlockRef success = LLVMAppendBasicBlockInContext(context, function, "success");
    LLVMBasicBlockRef failure = LLVMAppendBasicBlockInContext(context, function, "failure");

    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, entry);
    LLVMValueRef indexSlot = LLVMBuildAlloca(builder, i64Type, "index_slot");
    LLVMValueRef writtenSlot = LLVMBuildAlloca(builder, i32Type, "written_slot");
    LLVMBuildStore(builder, LLVMConstInt(i64Type, 0, 0), indexSlot);
    buildPutsMeasure(builder, function, i8Type, i64Type, pointerType, indexSlot, measure, advance, measured, failure);
    LLVMValueRef handle = nullptr;
    buildPutsTextWrite(builder, function, getStdHandle, getStdHandleType, writeFile, writeFileType, i32Type, i64Type,
                       pointerType, indexSlot, writtenSlot, measured, writeText, writeNewline, failure, handle);
    buildPutsNewline(builder, handle, writeFile, writeFileType, i32Type, pointerType, writtenSlot, writeNewline,
                     success, failure);

    LLVMDisposeBuilder(builder);
    return true;
}

bool buildEhInit(LLVMContextRef context, LLVMModuleRef module, LLVMValueRef tlsIndex, LLVMValueRef tlsAlloc,
                 LLVMTypeRef tlsAllocType, LLVMValueRef& functionOut)
{
    LLVMTypeRef i32Type = LLVMInt32TypeInContext(context);
    LLVMTypeRef type = functionType(i32Type, {});
    LLVMValueRef function = LLVMAddFunction(module, "__nativesharp_eh_init", type);
    functionOut = function;
    if (function == nullptr)
    {
        return false;
    }

    LLVMTypeRef tlsFreeType = functionType(i32Type, {i32Type});
    LLVMValueRef tlsFree = findOrDeclare(module, "TlsFree", tlsFreeType);
    if (tlsFree == nullptr)
    {
        return false;
    }

    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, function, "entry");
    LLVMBasicBlockRef allocate = LLVMAppendBasicBlockInContext(context, function, "allocate");
    LLVMBasicBlockRef allocated = LLVMAppendBasicBlockInContext(context, function, "allocated");
    LLVMBasicBlockRef lost = LLVMAppendBasicBlockInContext(context, function, "lost");
    LLVMBasicBlockRef success = LLVMAppendBasicBlockInContext(context, function, "success");
    LLVMBasicBlockRef failure = LLVMAppendBasicBlockInContext(context, function, "failure");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMValueRef outOfIndexes = LLVMConstInt(i32Type, kTlsOutOfIndexes, 0);
    LLVMPositionBuilderAtEnd(builder, entry);

    LLVMValueRef index = LLVMBuildLoad2(builder, i32Type, tlsIndex, "tls_index");
    LLVMSetOrdering(index, LLVMAtomicOrderingSequentiallyConsistent);
    LLVMValueRef uninitialized = LLVMBuildICmp(builder, LLVMIntEQ, index, outOfIndexes, "tls_uninitialized");
    LLVMBuildCondBr(builder, uninitialized, allocate, success);

    LLVMPositionBuilderAtEnd(builder, allocate);
    LLVMValueRef newIndex = LLVMBuildCall2(builder, tlsAllocType, tlsAlloc, nullptr, 0, "new_tls_index");
    LLVMValueRef allocationFailed = LLVMBuildICmp(builder, LLVMIntEQ, newIndex, outOfIndexes, "tls_allocation_failed");
    LLVMBuildCondBr(builder, allocationFailed, failure, allocated);

    LLVMPositionBuilderAtEnd(builder, allocated);
    LLVMValueRef exchange =
        LLVMBuildAtomicCmpXchg(builder, tlsIndex, outOfIndexes, newIndex, LLVMAtomicOrderingSequentiallyConsistent,
                               LLVMAtomicOrderingSequentiallyConsistent, 0);
    LLVMValueRef claimed = LLVMBuildExtractValue(builder, exchange, 1, "tls_claimed");
    LLVMBuildCondBr(builder, claimed, success, lost);

    LLVMPositionBuilderAtEnd(builder, lost);
    LLVMValueRef freeArgs[] = {newIndex};
    LLVMBuildCall2(builder, tlsFreeType, tlsFree, freeArgs, 1, "tls_freed_duplicate");
    LLVMBuildBr(builder, success);

    LLVMPositionBuilderAtEnd(builder, success);
    LLVMBuildRet(builder, LLVMConstInt(i32Type, 1, 0));

    LLVMPositionBuilderAtEnd(builder, failure);
    LLVMBuildRet(builder, LLVMConstInt(i32Type, 0, 0));

    LLVMDisposeBuilder(builder);
    return true;
}

bool buildExceptionCurrent(LLVMContextRef context, LLVMModuleRef module, LLVMValueRef tlsIndex,
                           LLVMValueRef tlsGetValue, LLVMTypeRef tlsGetValueType)
{
    LLVMTypeRef i32Type = LLVMInt32TypeInContext(context);
    LLVMTypeRef pointerType = LLVMPointerTypeInContext(context, 0);
    LLVMTypeRef type = functionType(pointerType, {});
    LLVMValueRef function = LLVMAddFunction(module, "__nativesharp_exception_current", type);
    if (function == nullptr)
    {
        return false;
    }

    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, function, "entry");
    LLVMBasicBlockRef loadValue = LLVMAppendBasicBlockInContext(context, function, "load_value");
    LLVMBasicBlockRef noValue = LLVMAppendBasicBlockInContext(context, function, "no_value");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, entry);

    LLVMValueRef index = LLVMBuildLoad2(builder, i32Type, tlsIndex, "tls_index");
    LLVMValueRef uninitialized =
        LLVMBuildICmp(builder, LLVMIntEQ, index, LLVMConstInt(i32Type, kTlsOutOfIndexes, 0), "tls_uninitialized");
    LLVMBuildCondBr(builder, uninitialized, noValue, loadValue);

    LLVMPositionBuilderAtEnd(builder, loadValue);
    LLVMValueRef arguments[1] = {index};
    LLVMValueRef current = LLVMBuildCall2(builder, tlsGetValueType, tlsGetValue, arguments, 1, "current_exception");
    LLVMBuildRet(builder, current);

    LLVMPositionBuilderAtEnd(builder, noValue);
    LLVMBuildRet(builder, LLVMConstNull(pointerType));

    LLVMDisposeBuilder(builder);
    return true;
}

bool buildExceptionClear(LLVMContextRef context, LLVMModuleRef module, LLVMValueRef tlsIndex, LLVMValueRef tlsSetValue,
                         LLVMTypeRef tlsSetValueType)
{
    LLVMTypeRef voidType = LLVMVoidTypeInContext(context);
    LLVMTypeRef i32Type = LLVMInt32TypeInContext(context);
    LLVMTypeRef pointerType = LLVMPointerTypeInContext(context, 0);
    LLVMTypeRef type = functionType(voidType, {});
    LLVMValueRef function = LLVMAddFunction(module, "__nativesharp_exception_clear", type);
    if (function == nullptr)
    {
        return false;
    }

    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, function, "entry");
    LLVMBasicBlockRef clear = LLVMAppendBasicBlockInContext(context, function, "clear");
    LLVMBasicBlockRef done = LLVMAppendBasicBlockInContext(context, function, "done");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, entry);

    LLVMValueRef index = LLVMBuildLoad2(builder, i32Type, tlsIndex, "tls_index");
    LLVMValueRef uninitialized =
        LLVMBuildICmp(builder, LLVMIntEQ, index, LLVMConstInt(i32Type, kTlsOutOfIndexes, 0), "tls_uninitialized");
    LLVMBuildCondBr(builder, uninitialized, done, clear);

    LLVMPositionBuilderAtEnd(builder, clear);
    LLVMValueRef arguments[2] = {index, LLVMConstNull(pointerType)};
    LLVMBuildCall2(builder, tlsSetValueType, tlsSetValue, arguments, 2, "cleared");
    LLVMBuildBr(builder, done);

    LLVMPositionBuilderAtEnd(builder, done);
    LLVMBuildRetVoid(builder);

    LLVMDisposeBuilder(builder);
    return true;
}

void buildThrowBody(LLVMContextRef context, LLVMBuilderRef builder, LLVMValueRef function, LLVMValueRef tlsIndex,
                    LLVMValueRef ehInit, LLVMTypeRef ehInitType, LLVMValueRef tlsSetValue, LLVMTypeRef tlsSetValueType,
                    LLVMValueRef raiseException, LLVMTypeRef raiseExceptionType, LLVMValueRef exitProcess,
                    LLVMTypeRef exitProcessType, LLVMBasicBlockRef publish, LLVMBasicBlockRef raise,
                    LLVMBasicBlockRef failed)
{
    LLVMTypeRef i32Type = LLVMInt32TypeInContext(context);
    LLVMTypeRef i64Type = LLVMInt64TypeInContext(context);
    LLVMValueRef initialized = LLVMBuildCall2(builder, ehInitType, ehInit, nullptr, 0, "eh_initialized");
    LLVMValueRef initOk = LLVMBuildICmp(builder, LLVMIntNE, initialized, LLVMConstInt(i32Type, 0, 0), "eh_init_ok");
    LLVMBuildCondBr(builder, initOk, publish, failed);
    LLVMPositionBuilderAtEnd(builder, publish);
    LLVMValueRef index = LLVMBuildLoad2(builder, i32Type, tlsIndex, "tls_index");
    LLVMValueRef exception = LLVMGetParam(function, 0);
    LLVMValueRef tlsArguments[2] = {index, exception};
    LLVMValueRef published =
        LLVMBuildCall2(builder, tlsSetValueType, tlsSetValue, tlsArguments, 2, "exception_published");
    LLVMValueRef publishOk =
        LLVMBuildICmp(builder, LLVMIntNE, published, LLVMConstInt(i32Type, 0, 0), "exception_publish_ok");
    LLVMBuildCondBr(builder, publishOk, raise, failed);
    LLVMPositionBuilderAtEnd(builder, raise);
    LLVMValueRef parameterSlot = LLVMBuildAlloca(builder, i64Type, "exception_parameter");
    LLVMValueRef exceptionAddress = LLVMBuildPtrToInt(builder, exception, i64Type, "exception_address");
    LLVMBuildStore(builder, exceptionAddress, parameterSlot);
    LLVMValueRef raiseArguments[4] = {LLVMConstInt(i32Type, kNativeSharpExceptionCode, 0), LLVMConstInt(i32Type, 1, 0),
                                      LLVMConstInt(i32Type, 1, 0), parameterSlot};
    LLVMBuildCall2(builder, raiseExceptionType, raiseException, raiseArguments, 4, "");
    LLVMBuildUnreachable(builder);
    LLVMPositionBuilderAtEnd(builder, failed);
    LLVMValueRef failureArguments[1] = {LLVMConstInt(i32Type, 253, 0)};
    LLVMBuildCall2(builder, exitProcessType, exitProcess, failureArguments, 1, "");
    LLVMBuildUnreachable(builder);
}

bool buildThrow(LLVMContextRef context, LLVMModuleRef module, LLVMValueRef tlsIndex, LLVMValueRef ehInit,
                LLVMTypeRef ehInitType, LLVMValueRef tlsSetValue, LLVMTypeRef tlsSetValueType,
                LLVMValueRef raiseException, LLVMTypeRef raiseExceptionType, LLVMValueRef exitProcess,
                LLVMTypeRef exitProcessType)
{
    LLVMTypeRef voidType = LLVMVoidTypeInContext(context);
    LLVMTypeRef pointerType = LLVMPointerTypeInContext(context, 0);
    LLVMTypeRef type = functionType(voidType, {pointerType});
    LLVMValueRef function = LLVMAddFunction(module, "__nativesharp_throw", type);
    if (function == nullptr)
    {
        return false;
    }

    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, function, "entry");
    LLVMBasicBlockRef publish = LLVMAppendBasicBlockInContext(context, function, "publish");
    LLVMBasicBlockRef raise = LLVMAppendBasicBlockInContext(context, function, "raise");
    LLVMBasicBlockRef failed = LLVMAppendBasicBlockInContext(context, function, "tls_failed");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, entry);
    buildThrowBody(context, builder, function, tlsIndex, ehInit, ehInitType, tlsSetValue, tlsSetValueType,
                   raiseException, raiseExceptionType, exitProcess, exitProcessType, publish, raise, failed);

    LLVMDisposeBuilder(builder);
    return true;
}

void buildEhFilterPayload(LLVMContextRef context, LLVMBuilderRef builder, LLVMValueRef function,
                          LLVMValueRef exceptionRecord, LLVMValueRef tlsIndex, LLVMValueRef ehInit,
                          LLVMTypeRef ehInitType, LLVMValueRef tlsSetValue, LLVMTypeRef tlsSetValueType,
                          LLVMTypeRef i32Type, LLVMTypeRef i64Type, LLVMTypeRef i8Type, LLVMTypeRef pointerType,
                          LLVMBasicBlockRef checkPayload, LLVMBasicBlockRef publish, LLVMBasicBlockRef reject)
{
    // EXCEPTION_RECORD on Win64 stores NumberParameters at byte 24 and the first ULONG_PTR at
    // byte 32. __nativesharp_throw already places the object address there. Importing it here is
    // the crucial module-boundary step: a DLL and its consumer have distinct runtime globals/TLS
    // indices, so consulting only the thrower's slot made a valid exception invisible to the
    // consumer's catch even though Windows transported the pointer in the SEH record.
    LLVMPositionBuilderAtEnd(builder, checkPayload);
    LLVMValueRef parameterCountIndex = LLVMConstInt(i64Type, 24, 0);
    LLVMValueRef parameterCountAddress =
        LLVMBuildGEP2(builder, i8Type, exceptionRecord, &parameterCountIndex, 1, "exception_parameter_count_addr");
    LLVMValueRef parameterCount = LLVMBuildLoad2(builder, i32Type, parameterCountAddress, "exception_parameter_count");
    LLVMValueRef hasPayload =
        LLVMBuildICmp(builder, LLVMIntUGE, parameterCount, LLVMConstInt(i32Type, 1, 0), "exception_has_object_payload");
    LLVMBuildCondBr(builder, hasPayload, publish, reject);

    LLVMPositionBuilderAtEnd(builder, publish);
    LLVMValueRef initialized = LLVMBuildCall2(builder, ehInitType, ehInit, nullptr, 0, "filter_eh_init");
    LLVMValueRef initOk =
        LLVMBuildICmp(builder, LLVMIntNE, initialized, LLVMConstInt(i32Type, 0, 0), "filter_eh_init_ok");
    LLVMBasicBlockRef storePayload = LLVMAppendBasicBlockInContext(context, function, "store_payload");
    LLVMBuildCondBr(builder, initOk, storePayload, reject);

    LLVMPositionBuilderAtEnd(builder, storePayload);
    LLVMValueRef payloadIndex = LLVMConstInt(i64Type, 32, 0);
    LLVMValueRef payloadAddress =
        LLVMBuildGEP2(builder, i8Type, exceptionRecord, &payloadIndex, 1, "exception_payload_addr");
    LLVMValueRef payloadBits = LLVMBuildLoad2(builder, i64Type, payloadAddress, "exception_payload_bits");
    LLVMValueRef payloadObject = LLVMBuildIntToPtr(builder, payloadBits, pointerType, "exception_payload_object");
    LLVMValueRef index = LLVMBuildLoad2(builder, i32Type, tlsIndex, "filter_tls_index");
    LLVMValueRef tlsArguments[2] = {index, payloadObject};
    LLVMValueRef stored =
        LLVMBuildCall2(builder, tlsSetValueType, tlsSetValue, tlsArguments, 2, "filter_exception_published");
    LLVMValueRef storeOk = LLVMBuildICmp(builder, LLVMIntNE, stored, LLVMConstInt(i32Type, 0, 0), "filter_publish_ok");
    LLVMValueRef result = LLVMBuildZExt(builder, storeOk, i32Type, "filter_result");
    LLVMBuildRet(builder, result);

    LLVMPositionBuilderAtEnd(builder, reject);
    LLVMBuildRet(builder, LLVMConstInt(i32Type, 0, 0));
}

bool buildEhFilter(LLVMContextRef context, LLVMModuleRef module, LLVMValueRef tlsIndex, LLVMValueRef ehInit,
                   LLVMTypeRef ehInitType, LLVMValueRef tlsSetValue, LLVMTypeRef tlsSetValueType)
{
    LLVMTypeRef i32Type = LLVMInt32TypeInContext(context);
    LLVMTypeRef i64Type = LLVMInt64TypeInContext(context);
    LLVMTypeRef i8Type = LLVMInt8TypeInContext(context);
    LLVMTypeRef pointerType = LLVMPointerTypeInContext(context, 0);
    LLVMTypeRef type = functionType(i32Type, {pointerType, pointerType});
    LLVMValueRef function = LLVMAddFunction(module, "__nativesharp_eh_filter", type);
    if (function == nullptr)
    {
        return false;
    }

    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, function, "entry");
    LLVMBasicBlockRef loadRecord = LLVMAppendBasicBlockInContext(context, function, "load_record");
    LLVMBasicBlockRef checkCode = LLVMAppendBasicBlockInContext(context, function, "check_code");
    LLVMBasicBlockRef checkPayload = LLVMAppendBasicBlockInContext(context, function, "check_payload");
    LLVMBasicBlockRef publish = LLVMAppendBasicBlockInContext(context, function, "publish_exception");
    LLVMBasicBlockRef reject = LLVMAppendBasicBlockInContext(context, function, "reject");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, entry);

    LLVMValueRef exceptionPointers = LLVMGetParam(function, 0);
    LLVMValueRef pointersNull =
        LLVMBuildICmp(builder, LLVMIntEQ, exceptionPointers, LLVMConstNull(pointerType), "exception_pointers_null");
    LLVMBuildCondBr(builder, pointersNull, reject, loadRecord);

    LLVMPositionBuilderAtEnd(builder, loadRecord);
    LLVMValueRef exceptionRecord = LLVMBuildLoad2(builder, pointerType, exceptionPointers, "exception_record");
    LLVMValueRef recordNull =
        LLVMBuildICmp(builder, LLVMIntEQ, exceptionRecord, LLVMConstNull(pointerType), "exception_record_null");
    LLVMBuildCondBr(builder, recordNull, reject, checkCode);

    LLVMPositionBuilderAtEnd(builder, checkCode);
    LLVMValueRef code = LLVMBuildLoad2(builder, i32Type, exceptionRecord, "exception_code");
    LLVMValueRef nativeSharp = LLVMBuildICmp(
        builder, LLVMIntEQ, code, LLVMConstInt(i32Type, kNativeSharpExceptionCode, 0), "is_nativesharp_exception");
    LLVMBuildCondBr(builder, nativeSharp, checkPayload, reject);

    buildEhFilterPayload(context, builder, function, exceptionRecord, tlsIndex, ehInit, ehInitType, tlsSetValue,
                         tlsSetValueType, i32Type, i64Type, i8Type, pointerType, checkPayload, publish, reject);

    LLVMDisposeBuilder(builder);
    return true;
}
} // namespace

void WindowsRuntimeBuilder::setCrtStartup(bool crtStartup) noexcept
{
    crtStartup_ = crtStartup;
}

std::unique_ptr<llvm_backend::LlvmModule> WindowsRuntimeBuilder::build(std::string& error) const
{
    return buildInternal("Main", true, error);
}

std::unique_ptr<llvm_backend::LlvmModule> WindowsRuntimeBuilder::build(std::string_view mainSymbol,
                                                                       std::string& error) const
{
    return buildInternal(mainSymbol, true, error);
}

std::unique_ptr<llvm_backend::LlvmModule> WindowsRuntimeBuilder::buildSupport(std::string& error) const
{
    return buildInternal({}, false, error);
}

std::unique_ptr<llvm_backend::LlvmModule> WindowsRuntimeBuilder::buildEntry(std::string_view mainSymbol,
                                                                            std::string& error) const
{
    error.clear();
    if (mainSymbol.empty())
    {
        error = "NativeSharp Windows runtime entry symbol is empty";
        return nullptr;
    }
    LLVMContextRef context = LLVMContextCreate();
    if (context == nullptr)
    {
        error = "LLVMContextCreate failed for the NativeSharp Windows runtime entry";
        return nullptr;
    }
    LLVMModuleRef module = LLVMModuleCreateWithNameInContext("nativesharp.windows.entry", context);
    if (module == nullptr)
    {
        LLVMContextDispose(context);
        error = "LLVMModuleCreateWithNameInContext failed for the NativeSharp Windows runtime entry";
        return nullptr;
    }
    const std::string triple(target::TargetInfo::WindowsX64().llvmTriple());
    LLVMSetTarget(module, triple.c_str());
    LLVMTypeRef voidType = LLVMVoidTypeInContext(context);
    LLVMTypeRef i32Type = LLVMInt32TypeInContext(context);
    LLVMTypeRef pointerType = LLVMPointerTypeInContext(context, 0);
    LLVMTypeRef exitProcessType = functionType(voidType, {i32Type});
    LLVMValueRef exitProcess = LLVMAddFunction(module, "ExitProcess", exitProcessType);
    LLVMTypeRef ehInitType = functionType(i32Type, {});
    LLVMValueRef ehInit = LLVMAddFunction(module, "__nativesharp_eh_init", ehInitType);
    LLVMTypeRef panicEhFilterType = functionType(i32Type, {pointerType, pointerType});
    LLVMValueRef panicEhFilter = LLVMAddFunction(module, "__nativesharp_panic_eh_filter", panicEhFilterType);
    if (exitProcess == nullptr || ehInit == nullptr || panicEhFilter == nullptr ||
        !buildStart(context, module, exitProcess, exitProcessType, ehInit, ehInitType, panicEhFilter, mainSymbol,
                    mainArguments_) ||
        (crtStartup_ && !buildStart(context, module, exitProcess, exitProcessType, ehInit, ehInitType, panicEhFilter,
                                    mainSymbol, mainArguments_, "main", true)))
    {
        LLVMDisposeModule(module);
        LLVMContextDispose(context);
        error = "failed to construct the NativeSharp Windows runtime entry";
        return nullptr;
    }
    // WP2: provide fallback `puts` only in non-CRT executables; CRT executables resolve `puts` from ucrt.lib.
    if (!crtStartup_ && includeFallbackPuts_)
    {
        LLVMTypeRef getStdHandleType = functionType(pointerType, {i32Type});
        LLVMValueRef getStdHandle = LLVMAddFunction(module, "GetStdHandle", getStdHandleType);
        LLVMTypeRef writeFileType =
            functionType(i32Type, {pointerType, pointerType, i32Type, pointerType, pointerType});
        LLVMValueRef writeFile = LLVMAddFunction(module, "WriteFile", writeFileType);
        if (getStdHandle == nullptr || writeFile == nullptr ||
            !buildPuts(context, module, getStdHandle, getStdHandleType, writeFile, writeFileType))
        {
            LLVMDisposeModule(module);
            LLVMContextDispose(context);
            error = "failed to construct the NativeSharp Windows runtime entry fallback puts";
            return nullptr;
        }
    }
    std::unique_ptr<llvm_backend::LlvmModule> result(new llvm_backend::LlvmModule(context, module));
    std::string verificationError;
    if (!result->verify(verificationError))
    {
        error = "NativeSharp Windows runtime entry LLVM verification failed: " + verificationError;
        return nullptr;
    }
    if (!verifyRuntimeAbiContract(result->text(), RuntimeAbiImageKind::EntryPoint, verificationError))
    {
        error = "NativeSharp Windows runtime entry ABI contract verification failed: " + verificationError;
        return nullptr;
    }
    return result;
}

std::unique_ptr<llvm_backend::LlvmModule> WindowsRuntimeBuilder::buildSanitizerEntryAdapter(std::string& error) const
{
    error.clear();
    LLVMContextRef context = LLVMContextCreate();
    if (context == nullptr)
    {
        error = "LLVMContextCreate failed for sanitizer entry adapter";
        return nullptr;
    }
    LLVMModuleRef module = LLVMModuleCreateWithNameInContext("nativesharp.sanitizer.entry", context);
    if (module == nullptr)
    {
        LLVMContextDispose(context);
        error = "LLVMModuleCreateWithNameInContext failed for sanitizer entry adapter";
        return nullptr;
    }
    const std::string triple(target::TargetInfo::WindowsX64().llvmTriple());
    LLVMSetTarget(module, triple.c_str());
    LLVMTypeRef startType = functionType(LLVMVoidTypeInContext(context), {});
    LLVMTypeRef mainType = functionType(LLVMInt32TypeInContext(context), {});
    LLVMValueRef start = LLVMAddFunction(module, "__nativesharp_start", startType);
    LLVMValueRef main = LLVMAddFunction(module, "main", mainType);
    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, main, "entry");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, entry);
    LLVMBuildCall2(builder, startType, start, nullptr, 0, "");
    LLVMBuildRet(builder, LLVMConstInt(LLVMInt32TypeInContext(context), 0, 0));
    LLVMDisposeBuilder(builder);
    auto result = std::unique_ptr<llvm_backend::LlvmModule>(new llvm_backend::LlvmModule(context, module));
    std::string verificationError;
    if (!result->verify(verificationError))
    {
        error = "sanitizer entry adapter LLVM verification failed: " + verificationError;
        return nullptr;
    }
    return result;
}

namespace
{
enum class SanitizerHeapOperation
{
    Allocate,
    Reallocate,
    Free
};

// A quarantined ASan allocation is no longer owned, but must still reach ASan's free/realloc
// interceptor so it can diagnose a repeated release. Unknown pointers remain rejected.
LLVMValueRef sanitizerKnownAllocation(LLVMContextRef context, LLVMModuleRef module, LLVMBuilderRef builder,
                                      LLVMValueRef function, LLVMValueRef memory, LLVMValueRef isOwned,
                                      LLVMValueRef isNull)
{
    LLVMTypeRef ptr = LLVMPointerTypeInContext(context, 0);
    LLVMTypeRef i32 = LLVMInt32TypeInContext(context);
    LLVMTypeRef i64 = LLVMInt64TypeInContext(context);
    LLVMValueRef known = LLVMBuildOr(builder, isOwned, isNull, "owned.or.null");
    LLVMBasicBlockRef previous = LLVMGetInsertBlock(builder);
    LLVMBasicBlockRef inspect = LLVMAppendBasicBlockInContext(context, function, "asan.inspect.free");
    LLVMBasicBlockRef merge = LLVMAppendBasicBlockInContext(context, function, "asan.known.merge");
    LLVMBuildCondBr(builder, known, merge, inspect);
    LLVMPositionBuilderAtEnd(builder, inspect);
    LLVMValueRef trace = LLVMBuildAlloca(builder, ptr, "asan.free.trace");
    LLVMValueRef thread = LLVMBuildAlloca(builder, i32, "asan.free.thread");
    LLVMValueRef arguments[] = {memory, trace, LLVMConstInt(i64, 1, 0), thread};
    LLVMValueRef count =
        LLVMBuildCall2(builder, functionType(i64, {ptr, ptr, i64, ptr}),
                       LLVMGetNamedFunction(module, "__asan_get_free_stack"), arguments, 4, "asan.free.frames");
    LLVMValueRef wasFreed = LLVMBuildICmp(builder, LLVMIntNE, count, LLVMConstInt(i64, 0, 0), "asan.was.freed");
    LLVMBuildBr(builder, merge);
    LLVMPositionBuilderAtEnd(builder, merge);
    LLVMValueRef result = LLVMBuildPhi(builder, LLVMInt1TypeInContext(context), "asan.known");
    LLVMValueRef values[] = {known, wasFreed};
    LLVMBasicBlockRef blocks[] = {previous, inspect};
    LLVMAddIncoming(result, values, blocks, 2);
    return result;
}

// A runtime may use only the process heap and zero flags; realloc additionally needs a live
// pointer and a nonzero size so it retains the Windows failure semantics.
LLVMValueRef sanitizerHeapArgumentsValid(LLVMContextRef context, LLVMModuleRef module, LLVMBuilderRef builder,
                                         LLVMValueRef function, SanitizerHeapOperation operation)
{
    LLVMTypeRef ptr = LLVMPointerTypeInContext(context, 0);
    LLVMTypeRef i32 = LLVMInt32TypeInContext(context);
    LLVMTypeRef i64 = LLVMInt64TypeInContext(context);
    LLVMValueRef processHeap = LLVMBuildCall2(builder, functionType(ptr, {}),
                                              LLVMGetNamedFunction(module, "GetProcessHeap"), nullptr, 0, "heap");
    LLVMValueRef sameHeap = LLVMBuildICmp(builder, LLVMIntEQ, LLVMGetParam(function, 0), processHeap, "same.heap");
    LLVMValueRef zeroFlags =
        LLVMBuildICmp(builder, LLVMIntEQ, LLVMGetParam(function, 1), LLVMConstInt(i32, 0, 0), "zero.flags");
    LLVMValueRef valid = LLVMBuildAnd(builder, sameHeap, zeroFlags, "valid.heap");
    if (operation == SanitizerHeapOperation::Allocate)
    {
        return valid;
    }
    LLVMValueRef memory = LLVMGetParam(function, 2);
    LLVMValueRef arguments[] = {memory};
    LLVMValueRef owned =
        LLVMBuildCall2(builder, functionType(i32, {ptr}), LLVMGetNamedFunction(module, "__sanitizer_get_ownership"),
                       arguments, 1, "ownership");
    LLVMValueRef isOwned = LLVMBuildICmp(builder, LLVMIntNE, owned, LLVMConstInt(i32, 0, 0), "owned");
    LLVMValueRef isNull = LLVMBuildICmp(builder, LLVMIntEQ, memory, LLVMConstNull(ptr), "is.null");
    LLVMValueRef known = sanitizerKnownAllocation(context, module, builder, function, memory, isOwned, isNull);
    valid = LLVMBuildAnd(builder, valid, known, "valid.owner");
    if (operation != SanitizerHeapOperation::Reallocate)
    {
        return valid;
    }
    LLVMValueRef nonNull = LLVMBuildICmp(builder, LLVMIntNE, LLVMGetParam(function, 2), LLVMConstNull(ptr), "nonnull");
    LLVMValueRef nonZero =
        LLVMBuildICmp(builder, LLVMIntNE, LLVMGetParam(function, 3), LLVMConstInt(i64, 0, 0), "nonzero");
    return LLVMBuildAnd(builder, valid, LLVMBuildAnd(builder, nonNull, nonZero, "valid.realloc"), "valid");
}

// The adapter's unsupported path cannot safely hand a foreign allocation to the ASan allocator.
void emitUnsupportedSanitizerHeap(LLVMContextRef context, LLVMModuleRef module, LLVMBuilderRef builder)
{
    LLVMTypeRef ptr = LLVMPointerTypeInContext(context, 0);
    LLVMTypeRef i32 = LLVMInt32TypeInContext(context);
    LLVMValueRef message = LLVMBuildGlobalStringPtr(
        builder, "NativeSharp ASan: unsupported heap, flags, allocation, or realloc arguments", "asan.heap.error");
    LLVMValueRef messageArgs[] = {message};
    LLVMBuildCall2(builder, functionType(i32, {ptr}), LLVMGetNamedFunction(module, "puts"), messageArgs, 1, "");
    LLVMValueRef flushArgs[] = {LLVMConstNull(ptr)};
    LLVMBuildCall2(builder, functionType(i32, {ptr}), LLVMGetNamedFunction(module, "fflush"), flushArgs, 1, "");
    LLVMValueRef exitArgs[] = {LLVMConstInt(i32, 87, 0)};
    LLVMBuildCall2(builder, functionType(LLVMVoidTypeInContext(context), {i32}),
                   LLVMGetNamedFunction(module, "ExitProcess"), exitArgs, 1, "");
    LLVMBuildUnreachable(builder);
}

// Emit one process-heap adapter. Unsupported heap handles and flags terminate with a diagnostic
// instead of passing memory between the Windows heap and the sanitizer allocator.
void buildSanitizerHeapOperation(LLVMContextRef context, LLVMModuleRef module, SanitizerHeapOperation operation)
{
    LLVMTypeRef ptr = LLVMPointerTypeInContext(context, 0);
    LLVMTypeRef i32 = LLVMInt32TypeInContext(context);
    LLVMTypeRef i64 = LLVMInt64TypeInContext(context);
    LLVMTypeRef voidType = LLVMVoidTypeInContext(context);
    const bool allocate = operation == SanitizerHeapOperation::Allocate;
    const bool reallocate = operation == SanitizerHeapOperation::Reallocate;
    LLVMTypeRef wrapperType = allocate     ? functionType(ptr, {ptr, i32, i64})
                              : reallocate ? functionType(ptr, {ptr, i32, ptr, i64})
                                           : functionType(i32, {ptr, i32, ptr});
    const char* name = allocate ? "nsc_asan_heap_alloc" : reallocate ? "nsc_asan_heap_realloc" : "nsc_asan_heap_free";
    LLVMValueRef function = LLVMAddFunction(module, name, wrapperType);
    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, function, "entry");
    LLVMBasicBlockRef supported = LLVMAppendBasicBlockInContext(context, function, "supported");
    LLVMBasicBlockRef unsupported = LLVMAppendBasicBlockInContext(context, function, "unsupported");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, entry);
    LLVMValueRef valid = sanitizerHeapArgumentsValid(context, module, builder, function, operation);
    LLVMBuildCondBr(builder, valid, supported, unsupported);
    LLVMPositionBuilderAtEnd(builder, unsupported);
    emitUnsupportedSanitizerHeap(context, module, builder);
    LLVMPositionBuilderAtEnd(builder, supported);
    if (allocate)
    {
        LLVMValueRef arguments[] = {LLVMGetParam(function, 2)};
        LLVMBuildRet(builder, LLVMBuildCall2(builder, functionType(ptr, {i64}), LLVMGetNamedFunction(module, "malloc"),
                                             arguments, 1, "memory"));
    }
    else if (reallocate)
    {
        LLVMValueRef arguments[] = {LLVMGetParam(function, 2), LLVMGetParam(function, 3)};
        LLVMBuildRet(builder, LLVMBuildCall2(builder, functionType(ptr, {ptr, i64}),
                                             LLVMGetNamedFunction(module, "realloc"), arguments, 2, "memory"));
    }
    else
    {
        LLVMValueRef memory = LLVMGetParam(function, 2);
        LLVMValueRef arguments[] = {memory};
        LLVMBuildCall2(builder, functionType(voidType, {ptr}), LLVMGetNamedFunction(module, "free"), arguments, 1, "");
        LLVMValueRef nonNull = LLVMBuildICmp(builder, LLVMIntNE, memory, LLVMConstNull(ptr), "nonnull");
        LLVMBuildRet(builder, LLVMBuildZExt(builder, nonNull, i32, "released"));
    }
    LLVMDisposeBuilder(builder);
}

// Preserve the runtime's null-on-allocation-failure contract by default.
void buildSanitizerDefaultOptions(LLVMContextRef context, LLVMModuleRef module)
{
    LLVMTypeRef ptr = LLVMPointerTypeInContext(context, 0);
    LLVMValueRef function = LLVMAddFunction(module, "__asan_default_options", functionType(ptr, {}));
    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context, function, "entry");
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, entry);
    LLVMValueRef options = LLVMBuildGlobalStringPtr(builder, "allocator_may_return_null=1", "asan.options");
    LLVMBuildRet(builder, options);
    LLVMDisposeBuilder(builder);
}
} // namespace

std::unique_ptr<llvm_backend::LlvmModule> WindowsRuntimeBuilder::buildSanitizerHeapAdapter(std::string& error) const
{
    error.clear();
    LLVMContextRef context = LLVMContextCreate();
    if (context == nullptr)
    {
        error = "LLVMContextCreate failed for sanitizer heap adapter";
        return nullptr;
    }
    LLVMModuleRef module = LLVMModuleCreateWithNameInContext("nativesharp.sanitizer.heap", context);
    if (module == nullptr)
    {
        LLVMContextDispose(context);
        error = "LLVMModuleCreateWithNameInContext failed for sanitizer heap adapter";
        return nullptr;
    }
    const std::string triple(target::TargetInfo::WindowsX64().llvmTriple());
    LLVMSetTarget(module, triple.c_str());
    LLVMTypeRef ptr = LLVMPointerTypeInContext(context, 0);
    LLVMTypeRef i32 = LLVMInt32TypeInContext(context);
    LLVMTypeRef i64 = LLVMInt64TypeInContext(context);
    LLVMAddFunction(module, "GetProcessHeap", functionType(ptr, {}));
    LLVMAddFunction(module, "puts", functionType(i32, {ptr}));
    LLVMAddFunction(module, "fflush", functionType(i32, {ptr}));
    LLVMAddFunction(module, "ExitProcess", functionType(LLVMVoidTypeInContext(context), {i32}));
    LLVMAddFunction(module, "malloc", functionType(ptr, {i64}));
    LLVMAddFunction(module, "realloc", functionType(ptr, {ptr, i64}));
    LLVMAddFunction(module, "free", functionType(LLVMVoidTypeInContext(context), {ptr}));
    LLVMAddFunction(module, "__sanitizer_get_ownership", functionType(i32, {ptr}));
    LLVMAddFunction(module, "__asan_get_free_stack", functionType(i64, {ptr, ptr, i64, ptr}));
    buildSanitizerDefaultOptions(context, module);
    buildSanitizerHeapOperation(context, module, SanitizerHeapOperation::Allocate);
    buildSanitizerHeapOperation(context, module, SanitizerHeapOperation::Reallocate);
    buildSanitizerHeapOperation(context, module, SanitizerHeapOperation::Free);
    auto result = std::unique_ptr<llvm_backend::LlvmModule>(new llvm_backend::LlvmModule(context, module));
    std::string verificationError;
    if (!result->verify(verificationError))
    {
        error = "sanitizer heap adapter LLVM verification failed: " + verificationError;
        return nullptr;
    }
    return result;
}

std::unique_ptr<llvm_backend::LlvmModule> WindowsRuntimeBuilder::buildDynamicLibraryAnchor(std::string& error) const
{
    error.clear();
    LLVMContextRef context = LLVMContextCreate();
    if (context == nullptr)
    {
        error = "LLVMContextCreate failed for the NativeSharp Windows DLL anchor";
        return nullptr;
    }
    LLVMModuleRef module = LLVMModuleCreateWithNameInContext("nativesharp.windows.dll.anchor", context);
    if (module == nullptr)
    {
        LLVMContextDispose(context);
        error = "LLVMModuleCreateWithNameInContext failed for the NativeSharp Windows DLL anchor";
        return nullptr;
    }
    const std::string triple(target::TargetInfo::WindowsX64().llvmTriple());
    LLVMSetTarget(module, triple.c_str());
    LLVMTypeRef i8Type = LLVMInt8TypeInContext(context);
    LLVMValueRef anchor = LLVMAddGlobal(module, i8Type, "__nsc_dll_anchor");
    LLVMSetInitializer(anchor, LLVMConstInt(i8Type, 0, 0));
    LLVMSetGlobalConstant(anchor, 1);

    std::unique_ptr<llvm_backend::LlvmModule> result(new llvm_backend::LlvmModule(context, module));
    std::string verificationError;
    if (!result->verify(verificationError))
    {
        error = "NativeSharp Windows DLL anchor LLVM verification failed: " + verificationError;
        return nullptr;
    }
    return result;
}

bool initializeRuntimeModule(RuntimeModuleState& state, std::string& error)
{
    state.context = LLVMContextCreate();
    if (state.context == nullptr)
    {
        error = "LLVMContextCreate failed for the NativeSharp Windows runtime";
        return false;
    }
    state.module = LLVMModuleCreateWithNameInContext("nativesharp.windows.runtime", state.context);
    if (state.module == nullptr)
    {
        LLVMContextDispose(state.context);
        error = "LLVMModuleCreateWithNameInContext failed for the NativeSharp Windows runtime";
        return false;
    }
    const std::string triple(target::TargetInfo::WindowsX64().llvmTriple());
    LLVMSetTarget(state.module, triple.c_str());
    state.voidType = LLVMVoidTypeInContext(state.context);
    state.i32Type = LLVMInt32TypeInContext(state.context);
    state.i64Type = LLVMInt64TypeInContext(state.context);
    state.pointerType = LLVMPointerTypeInContext(state.context, 0);
    return true;
}

void declareRuntimeFoundations(RuntimeModuleState& state)
{
    state.exitProcessType = functionType(state.voidType, {state.i32Type});
    state.exitProcess = LLVMAddFunction(state.module, "ExitProcess", state.exitProcessType);
    state.getProcessHeapType = functionType(state.pointerType, {});
    state.getProcessHeap = LLVMAddFunction(state.module, "GetProcessHeap", state.getProcessHeapType);
    state.heapAllocType = functionType(state.pointerType, {state.pointerType, state.i32Type, state.i64Type});
    state.heapAlloc = LLVMAddFunction(state.module, "HeapAlloc", state.heapAllocType);
    state.heapReAllocType =
        functionType(state.pointerType, {state.pointerType, state.i32Type, state.pointerType, state.i64Type});
    state.heapReAlloc = LLVMAddFunction(state.module, "HeapReAlloc", state.heapReAllocType);
    state.heapFreeType = functionType(state.i32Type, {state.pointerType, state.i32Type, state.pointerType});
    state.heapFree = LLVMAddFunction(state.module, "HeapFree", state.heapFreeType);
    state.getStdHandleType = functionType(state.pointerType, {state.i32Type});
    state.getStdHandle = LLVMAddFunction(state.module, "GetStdHandle", state.getStdHandleType);
    state.getLastErrorType = functionType(state.i32Type, {});
    state.getLastError = LLVMAddFunction(state.module, "GetLastError", state.getLastErrorType);
    state.writeFileType = functionType(
        state.i32Type, {state.pointerType, state.pointerType, state.i32Type, state.pointerType, state.pointerType});
    state.writeFile = LLVMAddFunction(state.module, "WriteFile", state.writeFileType);
}

void declareRuntimeTimeAndEnvironment(RuntimeModuleState& state)
{
    // Stage 53.1 "Time". All three take one pointer (an "out parameter" in Win32 terms) --
    // QueryPerformanceCounter/QueryPerformanceFrequency additionally return a BOOL success flag
    // (kept in their declared type for ABI correctness even though buildOutParamI64Call never
    // reads it -- see the comment there for why that is deliberate); GetSystemTimeAsFileTime
    // returns nothing.
    state.queryPerformanceCounterType = functionType(state.i32Type, {state.pointerType});
    state.queryPerformanceCounter =
        LLVMAddFunction(state.module, "QueryPerformanceCounter", state.queryPerformanceCounterType);
    state.queryPerformanceFrequencyType = functionType(state.i32Type, {state.pointerType});
    state.queryPerformanceFrequency =
        LLVMAddFunction(state.module, "QueryPerformanceFrequency", state.queryPerformanceFrequencyType);
    state.getSystemTimeAsFileTimeType = functionType(state.voidType, {state.pointerType});
    state.getSystemTimeAsFileTime =
        LLVMAddFunction(state.module, "GetSystemTimeAsFileTime", state.getSystemTimeAsFileTimeType);
    // Stage 53.2 "Environment". GetTickCount64 and GetActiveProcessorCount both return their
    // result directly (no out-parameter pointer, unlike the Stage 53.1 trio above) -- Exit
    // reuses the already-declared ExitProcess/exitProcessType from above, nothing new to
    // declare for it.
    state.i16Type = LLVMInt16TypeInContext(state.context);
    state.getTickCount64Type = functionType(state.i64Type, {});
    state.getTickCount64 = LLVMAddFunction(state.module, "GetTickCount64", state.getTickCount64Type);
    state.getActiveProcessorCountType = functionType(state.i32Type, {state.i16Type});
    state.getActiveProcessorCount =
        LLVMAddFunction(state.module, "GetActiveProcessorCount", state.getActiveProcessorCountType);
    // Stage 53.2b "Environment (variables)". Both are the ANSI (*A) Win32 variants -- see the
    // comment on buildNullTerminatedCopy above for why ANSI, not the *W (UTF-16) ones.
    state.getEnvironmentVariableAType =
        functionType(state.i32Type, {state.pointerType, state.pointerType, state.i32Type});
    state.getEnvironmentVariableA =
        LLVMAddFunction(state.module, "GetEnvironmentVariableA", state.getEnvironmentVariableAType);
    state.setEnvironmentVariableAType = functionType(state.i32Type, {state.pointerType, state.pointerType});
    state.setEnvironmentVariableA =
        LLVMAddFunction(state.module, "SetEnvironmentVariableA", state.setEnvironmentVariableAType);
}

void declareRuntimeFilesystem(RuntimeModuleState& state)
{
    // Stage 53.3 "Filesystem/Paths". The legacy mutation hooks remain ANSI. Existence checks use
    // GetFileAttributesW after an explicit UTF-8 -> UTF-16 conversion so compiler source paths
    // are not constrained by the active Windows code page.
    state.getFileAttributesAType = functionType(state.i32Type, {state.pointerType});
    state.getFileAttributesA = LLVMAddFunction(state.module, "GetFileAttributesA", state.getFileAttributesAType);
    state.getFileAttributesWType = functionType(state.i32Type, {state.pointerType});
    state.getFileAttributesW = LLVMAddFunction(state.module, "GetFileAttributesW", state.getFileAttributesWType);
    state.deleteFileAType = functionType(state.i32Type, {state.pointerType});
    // NSC-NEW-020: the fields keep their historical names; they now bind the W entry points.
    // NSC-NEW-020: los campos conservan su nombre histórico; ahora enlazan los puntos de entrada W.
    state.deleteFileA = LLVMAddFunction(state.module, "DeleteFileW", state.deleteFileAType);
    state.createDirectoryAType = functionType(state.i32Type, {state.pointerType, state.pointerType});
    state.createDirectoryA = LLVMAddFunction(state.module, "CreateDirectoryW", state.createDirectoryAType);
    // Stage 53.3b "Filesystem/Paths (contenido de archivo)". CreateFileA/CreateFileW return HANDLEs
    // pointer in the C API, even though it is opaque); GetFileSizeEx/ReadFile/CloseHandle/
    // SetFilePointer round out the sequence buildFileReadAllText/buildFileWriteAllText/
    // buildFileAppendAllText need. WriteFile itself needs no new declaration -- it is already
    // declared above (`writeFile`/`writeFileType`) for Console.WriteLine, and its real Win32
    // signature is exactly what these three new wrappers need too.
    state.createFileAType =
        functionType(state.pointerType, {state.pointerType, state.i32Type, state.i32Type, state.pointerType,
                                         state.i32Type, state.i32Type, state.pointerType});
    state.createFileA = LLVMAddFunction(state.module, "CreateFileA", state.createFileAType);
    state.createFileWType =
        functionType(state.pointerType, {state.pointerType, state.i32Type, state.i32Type, state.pointerType,
                                         state.i32Type, state.i32Type, state.pointerType});
    state.createFileW = LLVMAddFunction(state.module, "CreateFileW", state.createFileWType);
    state.getFileSizeExType = functionType(state.i32Type, {state.pointerType, state.pointerType});
    state.getFileSizeEx = LLVMAddFunction(state.module, "GetFileSizeEx", state.getFileSizeExType);
    state.readFileType = functionType(
        state.i32Type, {state.pointerType, state.pointerType, state.i32Type, state.pointerType, state.pointerType});
    state.readFile = LLVMAddFunction(state.module, "ReadFile", state.readFileType);
    state.closeHandleType = functionType(state.i32Type, {state.pointerType});
    state.closeHandle = LLVMAddFunction(state.module, "CloseHandle", state.closeHandleType);
    state.setFilePointerType =
        functionType(state.i32Type, {state.pointerType, state.i32Type, state.pointerType, state.i32Type});
    state.setFilePointer = LLVMAddFunction(state.module, "SetFilePointer", state.setFilePointerType);
}

void declareRuntimeFilesystemClosure(RuntimeModuleState& state)
{
    // Stage 53.4 "Filesystem/Paths (cierre)". RemoveDirectoryA: BOOL, un LPCSTR, discarded by
    // buildDirectoryDelete, misma forma que DeleteFileA arriba. GetFullPathNameW: DWORD, cuatro
    // parametros (ver el comentario de cabecera de buildPathGetFullPath para el detalle
    // completo). Ambas ANSI (*A), misma razon de siempre.
    state.removeDirectoryAType = functionType(state.i32Type, {state.pointerType});
    state.removeDirectoryA = LLVMAddFunction(state.module, "RemoveDirectoryW", state.removeDirectoryAType);
    state.getFullPathNameWType =
        functionType(state.i32Type, {state.pointerType, state.i32Type, state.pointerType, state.pointerType});
    state.getFullPathNameW = LLVMAddFunction(state.module, "GetFullPathNameW", state.getFullPathNameWType);
    // Bloque 4, fase A. GetCurrentDirectoryA es el UNICO import de Win32 que esta fase anade: las
    // otras tres operaciones (ReadAllBytes/ReadBytes/WriteAllBytes) reutilizan CreateFileA,
    // GetFileSizeEx, ReadFile, WriteFile y CloseHandle, que ya estaban aqui para las variantes de
    // texto. Su forma es la del "pregunta el tamano primero" de GetFullPathNameW, con un
    // parametro menos:
    //
    //   DWORD GetCurrentDirectoryA(DWORD nBufferLength, LPSTR lpBuffer);
    state.getCurrentDirectoryAType = functionType(state.i32Type, {state.i32Type, state.pointerType});
    state.getCurrentDirectoryA = LLVMAddFunction(state.module, "GetCurrentDirectoryA", state.getCurrentDirectoryAType);
    // Bloque 4, fase C -- Process.Run. CreateProcessA tiene DIEZ parametros; GetExitCodeProcess,
    // dos. WaitForSingleObject y CloseHandle ya estaban (los hilos de Stage 54.1 los importan).
    //
    //   BOOL CreateProcessA(LPCSTR app, LPSTR cmd, LPSECURITY_ATTRIBUTES, LPSECURITY_ATTRIBUTES,
    //                       BOOL inherit, DWORD flags, LPVOID env, LPCSTR cwd,
    //                       LPSTARTUPINFOA, LPPROCESS_INFORMATION);
    state.createProcessAType = functionType(
        state.i32Type, {state.pointerType, state.pointerType, state.pointerType, state.pointerType, state.i32Type,
                        state.i32Type, state.pointerType, state.pointerType, state.pointerType, state.pointerType});
    state.createProcessA = LLVMAddFunction(state.module, "CreateProcessA", state.createProcessAType);
    state.getExitCodeProcessType = functionType(state.i32Type, {state.pointerType, state.pointerType});
    state.getExitCodeProcess = LLVMAddFunction(state.module, "GetExitCodeProcess", state.getExitCodeProcessType);
}

void declareRuntimeCommandLineAndEnumeration(RuntimeModuleState& state)
{
    // Stage 53.5/T46 command-line arguments. GetCommandLineW/CommandLineToArgvW/WideCharToMultiByte/
    // LocalFree -- see buildEnvironmentGetCommandLineArgs's header comment for why this round
    // deliberately uses UTF-16 Win32 calls and preserves all arguments as UTF-8.
    // CommandLineToArgvW lives in SHELL32.dll (not kernel32.dll like every other Win32 function
    // this runtime calls) -- its import comes from a separate import library, wired up alongside
    // KERNELBASE.dll's below; declaring it here is unaffected by which DLL actually exports it,
    // exactly like every other extern function declaration in this module.
    state.getCommandLineWType = functionType(state.pointerType, {});
    state.getCommandLineW = LLVMAddFunction(state.module, "GetCommandLineW", state.getCommandLineWType);
    state.commandLineToArgvWType = functionType(state.pointerType, {state.pointerType, state.pointerType});
    state.commandLineToArgvW = LLVMAddFunction(state.module, "CommandLineToArgvW", state.commandLineToArgvWType);
    state.wideCharToMultiByteType =
        functionType(state.i32Type, {state.i32Type, state.i32Type, state.pointerType, state.i32Type, state.pointerType,
                                     state.i32Type, state.pointerType, state.pointerType});
    state.wideCharToMultiByte = LLVMAddFunction(state.module, "WideCharToMultiByte", state.wideCharToMultiByteType);
    state.multiByteToWideCharType = functionType(state.i32Type, {state.i32Type, state.i32Type, state.pointerType,
                                                                 state.i32Type, state.pointerType, state.i32Type});
    state.multiByteToWideChar = LLVMAddFunction(state.module, "MultiByteToWideChar", state.multiByteToWideCharType);
    state.localFreeType = functionType(state.pointerType, {state.pointerType});
    state.localFree = LLVMAddFunction(state.module, "LocalFree", state.localFreeType);
    // Stage 53.6/T46 directory enumeration. FindFirstFileW/FindNextFileW preserve the compiler's
    // UTF-8 paths through an explicit UTF-16 Windows boundary. FindFirstFileW returns a HANDLE
    // (a search handle, not a file handle) checked for INVALID_HANDLE_VALUE; its second parameter
    // is an out-pointer to a 592-byte WIN32_FIND_DATAW struct (see buildDirectorySearchPattern/
    // buildDirectoryGetEntryCount below for the exact layout this runtime relies on).
    // FindNextFileW reuses the same search handle and struct pointer, returning BOOL (0 means
    // "no more entries", the loop's real termination condition -- NOT an error the way a
    // discarded BOOL elsewhere in this file usually means "ignored"). FindClose releases the
    // search handle -- a different release function from CloseHandle above, because a search
    // handle is not a file handle.
    state.findFirstFileWType = functionType(state.pointerType, {state.pointerType, state.pointerType});
    state.findFirstFileW = LLVMAddFunction(state.module, "FindFirstFileW", state.findFirstFileWType);
    state.findNextFileWType = functionType(state.i32Type, {state.pointerType, state.pointerType});
    state.findNextFileW = LLVMAddFunction(state.module, "FindNextFileW", state.findNextFileWType);
    state.findCloseType = functionType(state.i32Type, {state.pointerType});
    state.findClose = LLVMAddFunction(state.module, "FindClose", state.findCloseType);
}

void declareRuntimeThreading(RuntimeModuleState& state)
{
    // Stage 54.1 "Threads". CreateThread: HANDLE CreateThread(LPSECURITY_ATTRIBUTES,
    // SIZE_T dwStackSize, LPTHREAD_START_ROUTINE, LPVOID lpParameter, DWORD dwCreationFlags,
    // LPDWORD lpThreadId) -- SIZE_T and the two LP*/HANDLE-shaped parameters/result are pointer-
    // sized (i64/ptr on this target), dwCreationFlags is a plain DWORD (i32). See
    // buildThreadCreate below for how each argument is filled in. WaitForSingleObject: DWORD
    // WaitForSingleObject(HANDLE, DWORD dwMilliseconds) -- the first genuinely new
    // synchronization primitive this runtime declares (everything up through Stage 53 was
    // single-threaded by construction, so nothing needed to wait on anything).
    state.createThreadType = functionType(state.pointerType, {state.pointerType, state.i64Type, state.pointerType,
                                                              state.pointerType, state.i32Type, state.pointerType});
    state.createThread = LLVMAddFunction(state.module, "CreateThread", state.createThreadType);
    state.waitForSingleObjectType = functionType(state.i32Type, {state.pointerType, state.i32Type});
    state.waitForSingleObject = LLVMAddFunction(state.module, "WaitForSingleObject", state.waitForSingleObjectType);
    // Stage 54.3 "Mutex". CreateMutexA: HANDLE CreateMutexA(LPSECURITY_ATTRIBUTES
    // lpMutexAttributes, BOOL bInitialOwner, LPCSTR lpName) -- ANSI (*A), same reason as every
    // other Win32 string-taking call this runtime makes (see buildNullTerminatedCopy's comment),
    // though buildMutexCreate below always passes NULL for lpName (an anonymous/unnamed mutex),
    // so no actual ANSI string ever crosses this boundary. ReleaseMutex: BOOL
    // ReleaseMutex(HANDLE hMutex) -- releases ONE level of ownership a thread previously acquired
    // via WaitForSingleObject (which buildMutexLock below reuses directly -- Mutex needs no
    // separate "wait" declaration of its own, Stage 54.1's waitForSingleObject/
    // waitForSingleObjectType above already cover it). WaitForSingleObject/CloseHandle themselves
    // need no new declaration here -- see buildMutexLock/buildMutexClose's own header comments for
    // why both are reused as-is from Stage 54.1/53.3b.
    state.createMutexAType = functionType(state.pointerType, {state.pointerType, state.i32Type, state.pointerType});
    state.createMutexA = LLVMAddFunction(state.module, "CreateMutexA", state.createMutexAType);
    state.releaseMutexType = functionType(state.i32Type, {state.pointerType});
    state.releaseMutex = LLVMAddFunction(state.module, "ReleaseMutex", state.releaseMutexType);
    // Stage 54.3 "Mutex" (fix). GetCurrentThreadId: DWORD GetCurrentThreadId(void) -- see
    // buildGetCurrentThreadId's own header comment above for why this compiler needs it
    // internally (the type-initializer guard's same-thread-recursion check), independent of
    // Mutex itself.
    state.getCurrentThreadIdType = functionType(state.i32Type, {});
    state.getCurrentThreadId = LLVMAddFunction(state.module, "GetCurrentThreadId", state.getCurrentThreadIdType);
}

void declareRuntimeConditionVariables(RuntimeModuleState& state)
{
    // Stage 54.4 "Condition Variables". AcquireSRWLockExclusive/ReleaseSRWLockExclusive: VOID
    // AcquireSRWLockExclusive(PSRWLOCK)/ReleaseSRWLockExclusive(PSRWLOCK) -- a bare pointer in,
    // VOID out, no ANSI/wide string variant to choose between (unlike almost every other Win32
    // call this runtime makes). WakeConditionVariable/WakeAllConditionVariable: VOID
    // WakeConditionVariable(PCONDITION_VARIABLE)/WakeAllConditionVariable(PCONDITION_VARIABLE) --
    // same one-pointer-in/void-out shape. SleepConditionVariableSRW: BOOL
    // SleepConditionVariableSRW(PCONDITION_VARIABLE, PSRWLOCK, DWORD dwMilliseconds, ULONG Flags)
    // -- the one function of this group that returns a real value (see buildMonitorWait above).
    // All five are kernel32.dll exports since Windows Vista (NOT declared anywhere in this runtime
    // before this round) -- see kernel32Symbols in the linker files/host-integration tests for the
    // synchronized five-location listing this round adds them to.
    state.acquireSRWLockExclusiveType = functionType(state.voidType, {state.pointerType});
    state.acquireSRWLockExclusive =
        LLVMAddFunction(state.module, "AcquireSRWLockExclusive", state.acquireSRWLockExclusiveType);
    state.releaseSRWLockExclusiveType = functionType(state.voidType, {state.pointerType});
    state.releaseSRWLockExclusive =
        LLVMAddFunction(state.module, "ReleaseSRWLockExclusive", state.releaseSRWLockExclusiveType);
    state.wakeConditionVariableType = functionType(state.voidType, {state.pointerType});
    state.wakeConditionVariable =
        LLVMAddFunction(state.module, "WakeConditionVariable", state.wakeConditionVariableType);
    state.wakeAllConditionVariableType = functionType(state.voidType, {state.pointerType});
    state.wakeAllConditionVariable =
        LLVMAddFunction(state.module, "WakeAllConditionVariable", state.wakeAllConditionVariableType);
    state.sleepConditionVariableSRWType =
        functionType(state.i32Type, {state.pointerType, state.pointerType, state.i32Type, state.i32Type});
    state.sleepConditionVariableSRW =
        LLVMAddFunction(state.module, "SleepConditionVariableSRW", state.sleepConditionVariableSRWType);
}

void declareRuntimeSynchronization(RuntimeModuleState& state)
{
    // Stage 54.5 "Otras primitivas de sincronizacion". CreateSemaphoreA: HANDLE
    // CreateSemaphoreA(LPSECURITY_ATTRIBUTES, LONG lInitialCount, LONG lMaximumCount, LPCSTR
    // lpName) -- ANSI (*A), same reason as every other Win32 string-taking call this runtime makes
    // (see buildNullTerminatedCopy's comment), though buildSemaphoreCreate below always passes
    // NULL for lpName. ReleaseSemaphore: BOOL ReleaseSemaphore(HANDLE, LONG lReleaseCount, LPLONG
    // lpPreviousCount). CreateEventA: HANDLE CreateEventA(LPSECURITY_ATTRIBUTES, BOOL
    // bManualReset, BOOL bInitialState, LPCSTR lpName) -- same NULL-name anonymous-object choice.
    // SetEvent/ResetEvent: BOOL SetEvent(HANDLE)/ResetEvent(HANDLE). WaitForSingleObject/
    // CloseHandle themselves need no new declaration here -- buildWaitForHandleTimeout/
    // buildSemaphoreClose/buildEventClose above all reuse the Stage 54.1/53.3b declarations
    // directly, same discipline as buildMutexLock/buildMutexClose.
    state.createSemaphoreAType =
        functionType(state.pointerType, {state.pointerType, state.i32Type, state.i32Type, state.pointerType});
    state.createSemaphoreA = LLVMAddFunction(state.module, "CreateSemaphoreA", state.createSemaphoreAType);
    state.releaseSemaphoreType = functionType(state.i32Type, {state.pointerType, state.i32Type, state.pointerType});
    state.releaseSemaphore = LLVMAddFunction(state.module, "ReleaseSemaphore", state.releaseSemaphoreType);
    state.createEventAType =
        functionType(state.pointerType, {state.pointerType, state.i32Type, state.i32Type, state.pointerType});
    state.createEventA = LLVMAddFunction(state.module, "CreateEventA", state.createEventAType);
    state.setEventType = functionType(state.i32Type, {state.pointerType});
    state.setEvent = LLVMAddFunction(state.module, "SetEvent", state.setEventType);
    state.resetEventType = functionType(state.i32Type, {state.pointerType});
    state.resetEvent = LLVMAddFunction(state.module, "ResetEvent", state.resetEventType);
}

void declareRuntimeProcessAndSystem(RuntimeModuleState& state)
{
    // Stage 55.1 "Process". GetCurrentProcessId/GetCurrentProcess: DWORD
    // GetCurrentProcessId(void) / HANDLE GetCurrentProcess(void) -- GetCurrentProcess always
    // returns the same pseudo-handle by Win32 contract, called fresh inside every wrapper that
    // needs it rather than cached, see buildProcessGetCurrentProcessId's header comment.
    // K32GetProcessMemoryInfo: BOOL K32GetProcessMemoryInfo(HANDLE, PPROCESS_MEMORY_COUNTERS,
    // DWORD cb) -- this is the kernel32.dll-exported alias Microsoft added circa Vista precisely
    // so callers do not need psapi.lib/Psapi.dll (see buildProcessGetWorkingSetSize). GetProcessTimes:
    // BOOL GetProcessTimes(HANDLE, LPFILETIME creation, LPFILETIME exit, LPFILETIME kernel,
    // LPFILETIME user). GetPriorityClass/SetPriorityClass: DWORD GetPriorityClass(HANDLE) / BOOL
    // SetPriorityClass(HANDLE, DWORD).
    state.getCurrentProcessIdType = functionType(state.i32Type, {});
    state.getCurrentProcessId = LLVMAddFunction(state.module, "GetCurrentProcessId", state.getCurrentProcessIdType);
    state.getCurrentProcessType = functionType(state.pointerType, {});
    state.getCurrentProcess = LLVMAddFunction(state.module, "GetCurrentProcess", state.getCurrentProcessType);
    state.getProcessMemoryInfoType = functionType(state.i32Type, {state.pointerType, state.pointerType, state.i32Type});
    state.getProcessMemoryInfo =
        LLVMAddFunction(state.module, "K32GetProcessMemoryInfo", state.getProcessMemoryInfoType);
    state.getProcessTimesType = functionType(
        state.i32Type, {state.pointerType, state.pointerType, state.pointerType, state.pointerType, state.pointerType});
    state.getProcessTimes = LLVMAddFunction(state.module, "GetProcessTimes", state.getProcessTimesType);
    state.getPriorityClassType = functionType(state.i32Type, {state.pointerType});
    state.getPriorityClass = LLVMAddFunction(state.module, "GetPriorityClass", state.getPriorityClassType);
    state.setPriorityClassType = functionType(state.i32Type, {state.pointerType, state.i32Type});
    state.setPriorityClass = LLVMAddFunction(state.module, "SetPriorityClass", state.setPriorityClassType);
    // Stage 55.2 "Hardware / System Info". GetSystemInfo: VOID GetSystemInfo(LPSYSTEM_INFO) --
    // no return value, unlike almost every other Win32 call this runtime makes.
    // GlobalMemoryStatusEx: BOOL GlobalMemoryStatusEx(LPMEMORYSTATUSEX) -- the one struct-out-
    // param call in this runtime that requires a field (dwLength) written BEFORE the call, not
    // just read after (see buildSystemInfoGetTotalPhysicalMemoryBytes's header comment).
    state.getSystemInfoType = functionType(state.voidType, {state.pointerType});
    state.getSystemInfo = LLVMAddFunction(state.module, "GetSystemInfo", state.getSystemInfoType);
    state.globalMemoryStatusExType = functionType(state.i32Type, {state.pointerType});
    state.globalMemoryStatusEx = LLVMAddFunction(state.module, "GlobalMemoryStatusEx", state.globalMemoryStatusExType);
}

void declareRuntimeDiagnosticsAndUtilities(RuntimeModuleState& state)
{
    // Stage 55.3 "Diagnostics". OutputDebugStringA: VOID OutputDebugStringA(LPCSTR) -- ANSI,
    // same reason as every other Win32 string-taking call this runtime makes (see
    // buildNullTerminatedCopy's comment). IsDebuggerPresent: BOOL IsDebuggerPresent(void), no
    // arguments. RtlCaptureStackBackTrace: USHORT RtlCaptureStackBackTrace(DWORD FramesToSkip,
    // DWORD FramesToCapture, PVOID *BackTrace, PDWORD BackTraceHash) -- the Windows SDK's
    // CaptureStackBackTrace macro resolves to this exact kernel32.dll export; its USHORT return
    // is declared i16 here for ABI correctness, then zero-extended to builtin:long by the wrapper
    // (see buildDebugCaptureStackFrameCount).
    state.outputDebugStringAType = functionType(state.voidType, {state.pointerType});
    state.outputDebugStringA = LLVMAddFunction(state.module, "OutputDebugStringA", state.outputDebugStringAType);
    state.isDebuggerPresentType = functionType(state.i32Type, {});
    state.isDebuggerPresent = LLVMAddFunction(state.module, "IsDebuggerPresent", state.isDebuggerPresentType);
    state.rtlCaptureStackBackTraceType =
        functionType(state.i16Type, {state.i32Type, state.i32Type, state.pointerType, state.pointerType});
    state.rtlCaptureStackBackTrace =
        LLVMAddFunction(state.module, "RtlCaptureStackBackTrace", state.rtlCaptureStackBackTraceType);
    // Pre-Stage-56 "utilidades basicas" round. Sleep: VOID Sleep(DWORD dwMilliseconds) -- no
    // return value, same shape as GetSystemInfo above. CopyFileA: BOOL CopyFileA(LPCSTR
    // lpExistingFileName, LPCSTR lpNewFileName, BOOL bFailIfExists) -- ANSI, same reason as every
    // other Win32 string-taking call this runtime makes (see buildNullTerminatedCopy's comment).
    // MoveFileA: BOOL MoveFileA(LPCSTR lpExistingFileName, LPCSTR lpNewFileName) -- shared by
    // File.MoveRaw and Directory.MoveRaw (see buildMoveFile's own header comment above).
    state.sleepType = functionType(state.voidType, {state.i32Type});
    state.sleep = LLVMAddFunction(state.module, "Sleep", state.sleepType);
    state.copyFileAType = functionType(state.i32Type, {state.pointerType, state.pointerType, state.i32Type});
    state.copyFileA = LLVMAddFunction(state.module, "CopyFileW", state.copyFileAType);
    state.moveFileAType = functionType(state.i32Type, {state.pointerType, state.pointerType});
    state.moveFileA = LLVMAddFunction(state.module, "MoveFileW", state.moveFileAType);
}

// EN: T19-037. `overridableFltused` makes `_fltused` `weak_odr`. A support library shared by links with and
//     without the static CRT, and a runtime built for `--crt-startup`, meet libcmt.lib, which defines the
//     same marker; any other runtime keeps the plain `global` definition of the runtime contract.
// ES: T19-037. `overridableFltused` deja `_fltused` como `weak_odr`. Una biblioteca de soporte compartida por
//     enlaces con y sin el CRT estatico, y un runtime construido para `--crt-startup`, coinciden con
//     libcmt.lib, que define el mismo marcador; cualquier otro runtime conserva la definicion `global` comun
//     del contrato del runtime.
void declareRuntimeExceptionState(RuntimeModuleState& state, bool overridableFltused)
{
    state.tlsAllocType = functionType(state.i32Type, {});
    state.tlsAlloc = LLVMAddFunction(state.module, "TlsAlloc", state.tlsAllocType);
    state.tlsGetValueType = functionType(state.pointerType, {state.i32Type});
    state.tlsGetValue = LLVMAddFunction(state.module, "TlsGetValue", state.tlsGetValueType);
    state.tlsSetValueType = functionType(state.i32Type, {state.i32Type, state.pointerType});
    state.tlsSetValue = LLVMAddFunction(state.module, "TlsSetValue", state.tlsSetValueType);
    state.raiseExceptionType =
        functionType(state.voidType, {state.i32Type, state.i32Type, state.i32Type, state.pointerType});
    state.raiseException = LLVMAddFunction(state.module, "RaiseException", state.raiseExceptionType);
    LLVMValueRef fltused = LLVMAddGlobal(state.module, state.i32Type, "_fltused");
    LLVMSetInitializer(fltused, LLVMConstInt(state.i32Type, 0, 0));
    if (overridableFltused)
    {
        LLVMSetLinkage(fltused, LLVMWeakODRLinkage);
    }
    state.exceptionTlsIndex = LLVMAddGlobal(state.module, state.i32Type, "__nativesharp_exception_tls_index");
    LLVMSetInitializer(state.exceptionTlsIndex, LLVMConstInt(state.i32Type, kTlsOutOfIndexes, 0));
    state.ehInitType = functionType(state.i32Type, {});
    state.builtEhInit = buildEhInit(state.context, state.module, state.exceptionTlsIndex, state.tlsAlloc,
                                    state.tlsAllocType, state.ehInit);
    // Stage 54.1 "Threads". The trampoline must exist BEFORE buildThreadCreate runs, since
    // buildThreadCreate bakes the trampoline's LLVMValueRef directly into CreateThread's
    // lpStartAddress argument -- see buildThreadTrampolineFunction's own header comment for why
    // this ordering is required and why the trampoline itself needs no linker symbol.
    state.threadTrampoline = buildThreadTrampolineFunction(state.context, state.module);
}

bool runtimeFoundationImportsReady(const RuntimeModuleState& state)
{
    return state.exitProcess != nullptr && state.getProcessHeap != nullptr && state.heapAlloc != nullptr &&
           state.heapFree != nullptr && state.getStdHandle != nullptr && state.writeFile != nullptr &&
           state.queryPerformanceCounter != nullptr && state.queryPerformanceFrequency != nullptr &&
           state.getSystemTimeAsFileTime != nullptr && state.getTickCount64 != nullptr &&
           state.getActiveProcessorCount != nullptr && state.getEnvironmentVariableA != nullptr &&
           state.setEnvironmentVariableA != nullptr && state.getFileAttributesA != nullptr &&
           state.getFileAttributesW != nullptr && state.deleteFileA != nullptr && state.createDirectoryA != nullptr &&
           state.createFileA != nullptr && state.createFileW != nullptr && state.getFileSizeEx != nullptr &&
           state.readFile != nullptr && state.closeHandle != nullptr && state.setFilePointer != nullptr &&
           state.removeDirectoryA != nullptr && state.getFullPathNameW != nullptr && state.getCommandLineW != nullptr &&
           state.commandLineToArgvW != nullptr && state.wideCharToMultiByte != nullptr &&
           state.multiByteToWideChar != nullptr && state.localFree != nullptr && state.findFirstFileW != nullptr &&
           state.findNextFileW != nullptr && state.findClose != nullptr;
}

bool runtimeSynchronizationImportsReady(const RuntimeModuleState& state)
{
    return state.createThread != nullptr && state.waitForSingleObject != nullptr && state.createMutexA != nullptr &&
           state.releaseMutex != nullptr && state.getCurrentThreadId != nullptr &&
           state.acquireSRWLockExclusive != nullptr && state.releaseSRWLockExclusive != nullptr &&
           state.wakeConditionVariable != nullptr && state.wakeAllConditionVariable != nullptr &&
           state.sleepConditionVariableSRW != nullptr && state.createSemaphoreA != nullptr &&
           state.releaseSemaphore != nullptr && state.createEventA != nullptr && state.setEvent != nullptr &&
           state.resetEvent != nullptr;
}

bool runtimeSystemImportsReady(const RuntimeModuleState& state)
{
    return state.getCurrentProcessId != nullptr && state.getCurrentProcess != nullptr &&
           state.getProcessMemoryInfo != nullptr && state.getProcessTimes != nullptr &&
           state.getPriorityClass != nullptr && state.setPriorityClass != nullptr && state.getSystemInfo != nullptr &&
           state.globalMemoryStatusEx != nullptr && state.outputDebugStringA != nullptr &&
           state.isDebuggerPresent != nullptr && state.rtlCaptureStackBackTrace != nullptr && state.sleep != nullptr &&
           state.copyFileA != nullptr && state.moveFileA != nullptr && state.threadTrampoline != nullptr &&
           state.tlsAlloc != nullptr && state.tlsGetValue != nullptr && state.tlsSetValue != nullptr &&
           state.raiseException != nullptr && state.exceptionTlsIndex != nullptr && state.builtEhInit &&
           state.ehInit != nullptr;
}

bool buildRuntimeFoundationFamily(RuntimeModuleState& state, std::string_view mainSymbol, bool includeStart,
                                  bool crtStartup, bool mainArguments, bool genei)
{
    GeneiAllocHookGlobals geneiHooks;
    const GeneiAllocHookGlobals* geneiHooksPtr = nullptr;
    if (genei)
    {
        if (!buildGeneiAllocHookState(state.context, state.module, geneiHooks))
        {
            return false;
        }
        geneiHooksPtr = &geneiHooks;
    }
    return buildExceptionCurrent(state.context, state.module, state.exceptionTlsIndex, state.tlsGetValue,
                                 state.tlsGetValueType) &&
           buildExceptionClear(state.context, state.module, state.exceptionTlsIndex, state.tlsSetValue,
                               state.tlsSetValueType) &&
           buildThrow(state.context, state.module, state.exceptionTlsIndex, state.ehInit, state.ehInitType,
                      state.tlsSetValue, state.tlsSetValueType, state.raiseException, state.raiseExceptionType,
                      state.exitProcess, state.exitProcessType) &&
           buildEhFilter(state.context, state.module, state.exceptionTlsIndex, state.ehInit, state.ehInitType,
                         state.tlsSetValue, state.tlsSetValueType) &&
           buildPanicEhFilter(state.context, state.module) &&
           buildAllocate(state.context, state.module, state.getProcessHeap, state.getProcessHeapType, state.heapAlloc,
                         state.heapAllocType, geneiHooksPtr) &&
           buildFree(state.context, state.module, state.getProcessHeap, state.getProcessHeapType, state.heapFree,
                     state.heapFreeType, geneiHooksPtr) &&
           buildTrap(state.context, state.module, state.exitProcess, state.exitProcessType) &&
           buildHalfCompilerRtSupport(state.context, state.module) &&
           (!includeStart ||
            buildStart(state.context, state.module, state.exitProcess, state.exitProcessType, state.ehInit,
                       state.ehInitType, LLVMGetNamedFunction(state.module, "__nativesharp_panic_eh_filter"),
                       mainSymbol, mainArguments)) &&
           (!includeStart || !crtStartup ||
            buildStart(state.context, state.module, state.exitProcess, state.exitProcessType, state.ehInit,
                       state.ehInitType, LLVMGetNamedFunction(state.module, "__nativesharp_panic_eh_filter"),
                       mainSymbol, mainArguments, "main", true));
}

bool buildRuntimeConsoleAndEnvironmentFamily(RuntimeModuleState& state, bool includePuts)
{
    return buildConsoleWrite(state.context, state.module, state.getStdHandle, state.getStdHandleType, state.writeFile,
                             state.writeFileType) &&
           buildConsoleReadLine(state) &&
           (!includePuts || buildPuts(state.context, state.module, state.getStdHandle, state.getStdHandleType,
                                      state.writeFile, state.writeFileType)) &&
           buildClockQueryCounter(state.context, state.module, state.queryPerformanceCounter,
                                  state.queryPerformanceCounterType) &&
           buildClockQueryFrequency(state.context, state.module, state.queryPerformanceFrequency,
                                    state.queryPerformanceFrequencyType) &&
           buildClockSystemFileTime(state.context, state.module, state.getSystemTimeAsFileTime,
                                    state.getSystemTimeAsFileTimeType) &&
           buildEnvironmentTickCount64(state.context, state.module, state.getTickCount64, state.getTickCount64Type) &&
           buildEnvironmentProcessorCount(state.context, state.module, state.getActiveProcessorCount,
                                          state.getActiveProcessorCountType) &&
           buildEnvironmentExit(state.context, state.module, state.exitProcess, state.exitProcessType) &&
           buildReleaseObject(state.context, state.module) != nullptr &&
           buildEnvironmentGetVariable(state.context, state.module, state.getProcessHeap, state.getProcessHeapType,
                                       state.heapAlloc, state.heapAllocType, state.getEnvironmentVariableA,
                                       state.getEnvironmentVariableAType) &&
           buildEnvironmentSetVariable(state.context, state.module, state.setEnvironmentVariableA,
                                       state.setEnvironmentVariableAType);
}

bool buildRuntimeFilesystemFamily(RuntimeModuleState& state)
{
    return buildFileExists(state.context, state.module, state.getFileAttributesW, state.getFileAttributesWType,
                           state.multiByteToWideChar, state.multiByteToWideCharType) &&
           buildDirectoryExists(state.context, state.module, state.getFileAttributesW, state.getFileAttributesWType,
                                state.multiByteToWideChar, state.multiByteToWideCharType) &&
           buildFileDelete(state.context, state.module, state.deleteFileA, state.deleteFileAType,
                           state.multiByteToWideChar, state.multiByteToWideCharType) &&
           buildDirectoryCreate(state.context, state.module, state.createDirectoryA, state.createDirectoryAType,
                                state.multiByteToWideChar, state.multiByteToWideCharType) &&
           buildFileReadAllText(state.context, state.module, state.getProcessHeap, state.getProcessHeapType,
                                state.heapAlloc, state.heapAllocType, state.createFileW, state.createFileWType,
                                state.multiByteToWideChar, state.multiByteToWideCharType, state.getFileSizeEx,
                                state.getFileSizeExType, state.readFile, state.readFileType, state.closeHandle,
                                state.closeHandleType) &&
           buildFileGetSize(state.context, state.module, state.createFileW, state.createFileWType,
                            state.multiByteToWideChar, state.multiByteToWideCharType, state.getFileSizeEx,
                            state.getFileSizeExType, state.closeHandle, state.closeHandleType) &&
           buildFileReadAllBytes(state.context, state.module, state.getProcessHeap, state.getProcessHeapType,
                                 state.heapAlloc, state.heapAllocType, state.createFileW, state.createFileWType,
                                 state.multiByteToWideChar, state.multiByteToWideCharType, state.getFileSizeEx,
                                 state.getFileSizeExType, state.readFile, state.readFileType, state.closeHandle,
                                 state.closeHandleType) &&
           buildFileReadBytes(state.context, state.module, state.createFileW, state.createFileWType,
                              state.multiByteToWideChar, state.multiByteToWideCharType, state.getFileSizeEx,
                              state.getFileSizeExType, state.readFile, state.readFileType, state.closeHandle,
                              state.closeHandleType) &&
           buildFileWriteAllBytes(state.context, state.module, state.createFileW, state.createFileWType,
                                  state.multiByteToWideChar, state.multiByteToWideCharType, state.writeFile,
                                  state.writeFileType, state.closeHandle, state.closeHandleType);
}

bool buildRuntimePathsAndCommandLineFamily(RuntimeModuleState& state)
{
    return buildEnvironmentCurrentDirectory(state.context, state.module, state.getProcessHeap, state.getProcessHeapType,
                                            state.heapAlloc, state.heapAllocType, state.getCurrentDirectoryA,
                                            state.getCurrentDirectoryAType) &&
           buildProcessRun(state.context, state.module, state.createFileA, state.createFileAType, state.createProcessA,
                           state.createProcessAType, state.waitForSingleObject, state.waitForSingleObjectType,
                           state.getExitCodeProcess, state.getExitCodeProcessType, state.closeHandle,
                           state.closeHandleType) &&
           buildFileWriteAllText(state.context, state.module, state.createFileW, state.createFileWType,
                                 state.multiByteToWideChar, state.multiByteToWideCharType, state.writeFile,
                                 state.writeFileType, state.closeHandle, state.closeHandleType) &&
           buildFileAppendAllText(state.context, state.module, state.createFileW, state.createFileWType,
                                  state.multiByteToWideChar, state.multiByteToWideCharType, state.setFilePointer,
                                  state.setFilePointerType, state.writeFile, state.writeFileType, state.closeHandle,
                                  state.closeHandleType) &&
           buildDirectoryDelete(state.context, state.module, state.removeDirectoryA, state.removeDirectoryAType,
                                state.multiByteToWideChar, state.multiByteToWideCharType) &&
           buildPathGetFullPath(state.context, state.module, state.getProcessHeap, state.getProcessHeapType,
                                state.heapAlloc, state.heapAllocType, state.getFullPathNameW,
                                state.getFullPathNameWType, state.multiByteToWideChar, state.multiByteToWideCharType,
                                state.wideCharToMultiByte, state.wideCharToMultiByteType) &&
           buildEnvironmentGetCommandLineArgCount(state.context, state.module, state.getCommandLineW,
                                                  state.getCommandLineWType, state.commandLineToArgvW,
                                                  state.commandLineToArgvWType, state.localFree, state.localFreeType) &&
           buildEnvironmentGetCommandLineArgs(
               state.context, state.module, state.getProcessHeap, state.getProcessHeapType, state.heapAlloc,
               state.heapAllocType, state.heapFree, state.heapFreeType, state.getCommandLineW,
               state.getCommandLineWType, state.commandLineToArgvW, state.commandLineToArgvWType,
               state.wideCharToMultiByte, state.wideCharToMultiByteType, state.localFree, state.localFreeType);
}

bool buildRuntimeDirectoryFamily(RuntimeModuleState& state)
{
    return buildDirectoryGetEntryCount(state.context, state.module, "__nativesharp_directory_get_file_count", false,
                                       state.findFirstFileW, state.findFirstFileWType, state.findNextFileW,
                                       state.findNextFileWType, state.findClose, state.findCloseType,
                                       state.multiByteToWideChar, state.multiByteToWideCharType) &&
           buildDirectoryGetEntryCount(state.context, state.module, "__nativesharp_directory_get_directory_count", true,
                                       state.findFirstFileW, state.findFirstFileWType, state.findNextFileW,
                                       state.findNextFileWType, state.findClose, state.findCloseType,
                                       state.multiByteToWideChar, state.multiByteToWideCharType) &&
           buildDirectoryGetEntries(state.context, state.module, "__nativesharp_directory_get_files", false,
                                    state.getProcessHeap, state.getProcessHeapType, state.heapAlloc,
                                    state.heapAllocType, state.findFirstFileW, state.findFirstFileWType,
                                    state.findNextFileW, state.findNextFileWType, state.findClose, state.findCloseType,
                                    state.multiByteToWideChar, state.multiByteToWideCharType, state.wideCharToMultiByte,
                                    state.wideCharToMultiByteType) &&
           buildDirectoryGetEntries(state.context, state.module, "__nativesharp_directory_get_directories", true,
                                    state.getProcessHeap, state.getProcessHeapType, state.heapAlloc,
                                    state.heapAllocType, state.findFirstFileW, state.findFirstFileWType,
                                    state.findNextFileW, state.findNextFileWType, state.findClose, state.findCloseType,
                                    state.multiByteToWideChar, state.multiByteToWideCharType, state.wideCharToMultiByte,
                                    state.wideCharToMultiByteType);
}

bool buildRuntimeThreadsAndAtomicsFamily(RuntimeModuleState& state)
{
    return buildThreadCreate(state.context, state.module, state.createThread, state.createThreadType,
                             state.threadTrampoline) &&
           buildThreadJoin(state.context, state.module, state.waitForSingleObject, state.waitForSingleObjectType,
                           state.closeHandle, state.closeHandleType) &&
           buildThreadDetach(state.context, state.module, state.closeHandle, state.closeHandleType) &&
           // Stage 54.2 "Atomics". None of these ten take any Win32 import as an argument -- see
           // buildInterlockedIncrementOrDecrement/buildInterlockedAdd/buildInterlockedExchange/
           // buildInterlockedCompareExchange's own header comment above for why: they emit real
           // atomic IR instructions directly, with no kernel32.dll dependency at all.
           buildAtomicLoad(state.context, state.module, "__nativesharp_atomic_load_int32", 32) &&
           buildAtomicStore(state.context, state.module, "__nativesharp_atomic_store_int32", 32) &&
           buildAtomicLoad(state.context, state.module, "__nativesharp_atomic_load_int64", 64) &&
           buildAtomicStore(state.context, state.module, "__nativesharp_atomic_store_int64", 64) &&
           buildInterlockedIncrementOrDecrement(state.context, state.module,
                                                "__nativesharp_interlocked_increment_int32", 32, true) &&
           buildInterlockedIncrementOrDecrement(state.context, state.module,
                                                "__nativesharp_interlocked_decrement_int32", 32, false) &&
           buildInterlockedIncrementOrDecrement(state.context, state.module,
                                                "__nativesharp_interlocked_increment_int64", 64, true) &&
           buildInterlockedIncrementOrDecrement(state.context, state.module,
                                                "__nativesharp_interlocked_decrement_int64", 64, false) &&
           buildInterlockedAdd(state.context, state.module, "__nativesharp_interlocked_add_int32", 32) &&
           buildInterlockedAdd(state.context, state.module, "__nativesharp_interlocked_add_int64", 64) &&
           buildInterlockedExchange(state.context, state.module, "__nativesharp_interlocked_exchange_int32", 32) &&
           buildInterlockedExchange(state.context, state.module, "__nativesharp_interlocked_exchange_int64", 64) &&
           buildInterlockedCompareExchange(state.context, state.module,
                                           "__nativesharp_interlocked_compare_exchange_int32", 32) &&
           buildInterlockedCompareExchange(state.context, state.module,
                                           "__nativesharp_interlocked_compare_exchange_int64", 64);
}

bool buildRuntimeMutexAndMonitorFamily(RuntimeModuleState& state)
{
    // Stage 54.3 "Mutex". buildMutexLock reuses waitForSingleObject/waitForSingleObjectType
    // directly (Stage 54.1's declaration above) -- Mutex needs no separate WaitForSingleObject
    // import. buildMutexClose reuses closeHandle/closeHandleType directly (Stage 53.3b's
    // declaration above) -- same reason.
    return buildMutexCreate(state.context, state.module, state.createMutexA, state.createMutexAType) &&
           buildMutexCreateNamed(state.context, state.module, state.createMutexA, state.createMutexAType) &&
           buildMutexLock(state.context, state.module, state.waitForSingleObject, state.waitForSingleObjectType) &&
           buildMutexUnlock(state.context, state.module, state.releaseMutex, state.releaseMutexType) &&
           buildMutexClose(state.context, state.module, state.closeHandle, state.closeHandleType) &&
           buildGetCurrentThreadId(state.context, state.module, state.getCurrentThreadId,
                                   state.getCurrentThreadIdType) &&
           // Stage 54.4 "Condition Variables".
           buildMonitorEnter(state.context, state.module, state.acquireSRWLockExclusive,
                             state.acquireSRWLockExclusiveType) &&
           buildMonitorExit(state.context, state.module, state.releaseSRWLockExclusive,
                            state.releaseSRWLockExclusiveType) &&
           buildMonitorPulse(state.context, state.module, state.wakeConditionVariable,
                             state.wakeConditionVariableType) &&
           buildMonitorPulseAll(state.context, state.module, state.wakeAllConditionVariable,
                                state.wakeAllConditionVariableType) &&
           buildMonitorWait(state.context, state.module, state.sleepConditionVariableSRW,
                            state.sleepConditionVariableSRWType);
}

bool buildRuntimeSynchronizationFamily(RuntimeModuleState& state)
{
    // Stage 54.5 "Otras primitivas de sincronizacion". buildWaitForHandleTimeout reuses
    // waitForSingleObject/waitForSingleObjectType directly (Stage 54.1's declaration) --
    // Semaphore/Event need no separate WaitForSingleObject import. buildSemaphoreClose/
    // buildEventClose reuse closeHandle/closeHandleType directly (Stage 53.3b's declaration).
    return buildWaitForHandleTimeout(state.context, state.module, state.waitForSingleObject,
                                     state.waitForSingleObjectType) &&
           buildSemaphoreCreate(state.context, state.module, state.createSemaphoreA, state.createSemaphoreAType) &&
           buildSemaphoreCreateNamed(state.context, state.module, state.createSemaphoreA, state.createSemaphoreAType) &&
           buildSemaphoreRelease(state.context, state.module, state.releaseSemaphore, state.releaseSemaphoreType) &&
           buildSemaphoreClose(state.context, state.module, state.closeHandle, state.closeHandleType) &&
           buildEventCreate(state.context, state.module, state.createEventA, state.createEventAType) &&
           buildEventCreateNamed(state.context, state.module, state.createEventA, state.createEventAType) &&
           buildEventSet(state.context, state.module, state.setEvent, state.setEventType) &&
           buildEventReset(state.context, state.module, state.resetEvent, state.resetEventType) &&
           buildEventClose(state.context, state.module, state.closeHandle, state.closeHandleType);
}

bool buildRuntimeProcessFamily(RuntimeModuleState& state)
{
    // Stage 55.1 "Process".
    return buildProcessGetCurrentProcessId(state.context, state.module, state.getCurrentProcessId,
                                           state.getCurrentProcessIdType) &&
           buildProcessGetWorkingSetSize(state.context, state.module, state.getCurrentProcess,
                                         state.getCurrentProcessType, state.getProcessMemoryInfo,
                                         state.getProcessMemoryInfoType) &&
           buildProcessGetKernelTime(state.context, state.module, state.getCurrentProcess, state.getCurrentProcessType,
                                     state.getProcessTimes, state.getProcessTimesType) &&
           buildProcessGetUserTime(state.context, state.module, state.getCurrentProcess, state.getCurrentProcessType,
                                   state.getProcessTimes, state.getProcessTimesType) &&
           buildProcessGetPriorityClass(state.context, state.module, state.getCurrentProcess,
                                        state.getCurrentProcessType, state.getPriorityClass,
                                        state.getPriorityClassType) &&
           buildProcessSetPriorityClass(state.context, state.module, state.getCurrentProcess,
                                        state.getCurrentProcessType, state.setPriorityClass,
                                        state.setPriorityClassType);
}

bool buildRuntimeSystemAndDiagnosticsFamily(RuntimeModuleState& state)
{
    // Stage 55.2 "Hardware / System Info".
    return buildSystemInfoGetPageSize(state.context, state.module, state.getSystemInfo, state.getSystemInfoType) &&
           buildSystemInfoGetProcessorArchitecture(state.context, state.module, state.getSystemInfo,
                                                   state.getSystemInfoType) &&
           buildSystemInfoGetAllocationGranularity(state.context, state.module, state.getSystemInfo,
                                                   state.getSystemInfoType) &&
           buildSystemInfoGetTotalPhysicalMemoryBytes(state.context, state.module, state.globalMemoryStatusEx,
                                                      state.globalMemoryStatusExType) &&
           buildSystemInfoGetAvailablePhysicalMemoryBytes(state.context, state.module, state.globalMemoryStatusEx,
                                                          state.globalMemoryStatusExType) &&
           buildSystemInfoGetMemoryLoadPercent(state.context, state.module, state.globalMemoryStatusEx,
                                               state.globalMemoryStatusExType) &&
           // Stage 55.3 "Diagnostics".
           buildDebugIsDebuggerPresent(state.context, state.module, state.isDebuggerPresent,
                                       state.isDebuggerPresentType) &&
           buildDebugCaptureStackFrameCount(state.context, state.module, state.rtlCaptureStackBackTrace,
                                            state.rtlCaptureStackBackTraceType) &&
           buildDebugOutputString(state.context, state.module, state.outputDebugStringA,
                                  state.outputDebugStringAType) &&
           // Pre-Stage-56 "utilidades basicas" round.
           buildThreadSleep(state.context, state.module, state.sleep, state.sleepType) &&
           buildFileCopy(state.context, state.module, state.copyFileA, state.copyFileAType, state.multiByteToWideChar,
                         state.multiByteToWideCharType) &&
           buildMoveFile(state.context, state.module, state.moveFileA, state.moveFileAType, state.multiByteToWideChar,
                         state.multiByteToWideCharType);
}

bool buildRuntimeFamilies(RuntimeModuleState& state, std::string_view mainSymbol, bool includeStart, bool crtStartup,
                          bool includeFallbackPuts, bool mainArguments, bool genei)
{
    return runtimeFoundationImportsReady(state) && runtimeSynchronizationImportsReady(state) &&
           runtimeSystemImportsReady(state) &&
           buildRuntimeFoundationFamily(state, mainSymbol, includeStart, crtStartup, mainArguments, genei) &&
           buildRuntimeConsoleAndEnvironmentFamily(state, includeStart && !crtStartup && includeFallbackPuts) &&
           buildRuntimeFilesystemFamily(state) && buildRuntimePathsAndCommandLineFamily(state) &&
           buildRuntimeDirectoryFamily(state) && buildRuntimeThreadsAndAtomicsFamily(state) &&
           buildRuntimeMutexAndMonitorFamily(state) && buildRuntimeSynchronizationFamily(state) &&
           buildRuntimeProcessFamily(state) && buildRuntimeSystemAndDiagnosticsFamily(state);
}

std::unique_ptr<llvm_backend::LlvmModule>
WindowsRuntimeBuilder::finalizeRuntimeModule(RuntimeModuleState& state, bool includeStart, std::string& error) const
{
    std::unique_ptr<llvm_backend::LlvmModule> result(new llvm_backend::LlvmModule(state.context, state.module));
    std::string verificationError;
    if (!result->verify(verificationError))
    {
        error = "NativeSharp Windows runtime LLVM verification failed: " + verificationError;
        return nullptr;
    }
    std::string contractError;
    const RuntimeAbiImageKind imageKind =
        includeStart ? RuntimeAbiImageKind::Executable : RuntimeAbiImageKind::SupportLibrary;
    if (!verifyRuntimeAbiContract(result->text(), imageKind, contractError))
    {
        error = "NativeSharp Windows runtime ABI contract verification failed: " + contractError;
        return nullptr;
    }
    return result;
}

std::unique_ptr<llvm_backend::LlvmModule>
WindowsRuntimeBuilder::buildInternal(std::string_view mainSymbol, bool includeStart, std::string& error) const
{
    error.clear();
    if (includeStart && mainSymbol.empty())
    {
        error = "NativeSharp Windows runtime entry symbol is empty";
        return nullptr;
    }

    RuntimeModuleState state;
    if (!initializeRuntimeModule(state, error))
    {
        return nullptr;
    }

    declareRuntimeFoundations(state);
    declareRuntimeTimeAndEnvironment(state);
    declareRuntimeFilesystem(state);
    declareRuntimeFilesystemClosure(state);
    declareRuntimeCommandLineAndEnumeration(state);
    declareRuntimeThreading(state);
    declareRuntimeConditionVariables(state);
    declareRuntimeSynchronization(state);
    declareRuntimeProcessAndSystem(state);
    declareRuntimeDiagnosticsAndUtilities(state);
    declareRuntimeExceptionState(state, !includeStart || crtStartup_);

    if (!buildRuntimeFamilies(state, mainSymbol, includeStart, crtStartup_, includeFallbackPuts_, mainArguments_,
                              genei_))
    {
        LLVMDisposeModule(state.module);
        LLVMContextDispose(state.context);
        error = "failed to construct one or more NativeSharp Windows runtime functions";
        return nullptr;
    }
    return finalizeRuntimeModule(state, includeStart, error);
}
} // namespace nativesharp::runtime
