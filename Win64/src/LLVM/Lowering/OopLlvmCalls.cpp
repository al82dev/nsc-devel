#include "nativesharp/Interop/CppRecordDeclaration.h"
#include "nativesharp/Interop/CppMemberThunk.h"
#include "nativesharp/Interop/CppAbiPlanQueries.h"
#include "nativesharp/Interop/CppRegCallAbiValidation.h"
#include "nativesharp/Interop/CppVariadicAbiValidation.h"
#include "../Internal/CppSysVRecordAbi.h"
#include "../Internal/CppSwiftRecordAbi.h"
#include "../Internal/OopLlvmImplementation.h"
#include "nativesharp/LLVM/GeneiSectionFormat.h"
#include "../Internal/CppBoolAbi.h"
#include "../Internal/DropCase.h"
#include "../Internal/LlvmExpressionFrame.h"
#include "../Internal/MatchValuePop.h"
#include "OopLlvmSupport.h"
#include "../Internal/CppTlsDllAlias.h"
#include "../Internal/CppDllExportHelper.h"
#include <limits>

namespace nativesharp::llvm_backend
{
using namespace llvm_api;

// Find an export in its own DLL when another DLL exports the same C symbol.
// Pin the module before returning its address, so it cannot be unloaded while
// generated code uses the TLS template. The loader handles concurrent loads.
LLVMValueRef cppDllTlsExportHelper(LLVMContextRef context, LLVMModuleRef module)
{
    constexpr const char* name = "__nsc_cpp_dll_tls_export";
    if (auto existing = LLVMGetNamedFunction(module, name))
    {
        return existing;
    }
    const auto ptr = LLVMPointerTypeInContext(context, 0);
    const auto i16 = LLVMInt16TypeInContext(context);
    const auto i32 = LLVMInt32TypeInContext(context);
    LLVMTypeRef arguments[] = {ptr, ptr};
    const auto type = LLVMFunctionType(ptr, arguments, 2, 0);
    const auto helper = LLVMAddFunction(module, name, type);
    LLVMSetLinkage(helper, LLVMInternalLinkage);
    LLVMTypeRef moduleArgs[] = {i32, ptr, ptr};
    const auto moduleType = LLVMFunctionType(i32, moduleArgs, 3, 0);
    auto getModule = LLVMGetNamedFunction(module, "GetModuleHandleExA");
    if (!getModule)
    {
        getModule = LLVMAddFunction(module, "GetModuleHandleExA", moduleType);
    }
    LLVMSetDLLStorageClass(getModule, LLVMDLLImportStorageClass);
    auto getModuleW = LLVMGetNamedFunction(module, "GetModuleHandleExW");
    if (!getModuleW)
    {
        getModuleW = LLVMAddFunction(module, "GetModuleHandleExW", moduleType);
    }
    LLVMSetDLLStorageClass(getModuleW, LLVMDLLImportStorageClass);
    LLVMTypeRef pathArgs[] = {ptr, ptr, i32};
    const auto pathType = LLVMFunctionType(i32, pathArgs, 3, 0);
    auto getPath = LLVMGetNamedFunction(module, "GetModuleFileNameW");
    if (!getPath)
    {
        getPath = LLVMAddFunction(module, "GetModuleFileNameW", pathType);
    }
    LLVMSetDLLStorageClass(getPath, LLVMDLLImportStorageClass);
    LLVMTypeRef convertArgs[] = {i32, i32, ptr, i32, ptr, i32};
    const auto convertType = LLVMFunctionType(i32, convertArgs, 6, 0);
    auto convert = LLVMGetNamedFunction(module, "MultiByteToWideChar");
    if (!convert)
    {
        convert = LLVMAddFunction(module, "MultiByteToWideChar", convertType);
    }
    LLVMSetDLLStorageClass(convert, LLVMDLLImportStorageClass);
    LLVMTypeRef loadArgs[] = {ptr, ptr, i32};
    const auto loadType = LLVMFunctionType(ptr, loadArgs, 3, 0);
    auto load = LLVMGetNamedFunction(module, "LoadLibraryExW");
    if (!load)
    {
        load = LLVMAddFunction(module, "LoadLibraryExW", loadType);
    }
    LLVMSetDLLStorageClass(load, LLVMDLLImportStorageClass);
    const auto procType = LLVMFunctionType(ptr, arguments, 2, 0);
    auto proc = LLVMGetNamedFunction(module, "GetProcAddress");
    if (!proc)
    {
        proc = LLVMAddFunction(module, "GetProcAddress", procType);
    }
    LLVMSetDLLStorageClass(proc, LLVMDLLImportStorageClass);
    // EN: T08-D05: activation-context isolation of the homonymous transitive dependencies of an alias.
    // ES: T08-D05: aislamiento por contexto de activacion de las dependencias transitivas homonimas de un alias.
    const auto i64 = LLVMInt64TypeInContext(context);
    const auto declare = [&](const char* importName, LLVMTypeRef type)
    {
        auto function = LLVMGetNamedFunction(module, importName);
        if (!function)
        {
            function = LLVMAddFunction(module, importName, type);
        }
        LLVMSetDLLStorageClass(function, LLVMDLLImportStorageClass);
        return function;
    };
    LLVMTypeRef onePointer[] = {ptr};
    const auto attributesType = LLVMFunctionType(i32, onePointer, 1, 0);
    const auto getAttributes = declare("GetFileAttributesW", attributesType);
    const auto createContextType = LLVMFunctionType(ptr, onePointer, 1, 0);
    const auto createContext = declare("CreateActCtxW", createContextType);
    LLVMTypeRef activateArgs[] = {ptr, ptr};
    const auto activateType = LLVMFunctionType(i32, activateArgs, 2, 0);
    const auto activateContext = declare("ActivateActCtx", activateType);
    LLVMTypeRef deactivateArgs[] = {i32, i64};
    const auto deactivateType = LLVMFunctionType(i32, deactivateArgs, 2, 0);
    const auto deactivateContext = declare("DeactivateActCtx", deactivateType);
    const auto releaseType = LLVMFunctionType(LLVMVoidTypeInContext(context), onePointer, 1, 0);
    const auto releaseContext = declare("ReleaseActCtx", releaseType);
    const auto entry = LLVMAppendBasicBlockInContext(context, helper, "entry");
    const auto pathBlock = LLVMAppendBasicBlockInContext(context, helper, "path");
    const auto scanBlock = LLVMAppendBasicBlockInContext(context, helper, "scan");
    const auto characterBlock = LLVMAppendBasicBlockInContext(context, helper, "character");
    const auto convertBlock = LLVMAppendBasicBlockInContext(context, helper, "convert");
    const auto findBlock = LLVMAppendBasicBlockInContext(context, helper, "find");
    const auto loadBlock = LLVMAppendBasicBlockInContext(context, helper, "load");
    const auto plainBlock = LLVMAppendBasicBlockInContext(context, helper, "load.plain");
    const auto isolatedBlock = LLVMAppendBasicBlockInContext(context, helper, "load.isolated");
    const auto activatedBlock = LLVMAppendBasicBlockInContext(context, helper, "load.activated");
    const auto releaseFailBlock = LLVMAppendBasicBlockInContext(context, helper, "load.release.fail");
    const auto loadedBlock = LLVMAppendBasicBlockInContext(context, helper, "load.done");
    const auto pinBlock = LLVMAppendBasicBlockInContext(context, helper, "pin");
    const auto lookup = LLVMAppendBasicBlockInContext(context, helper, "lookup");
    const auto fail = LLVMAppendBasicBlockInContext(context, helper, "fail");
    const auto builder = LLVMCreateBuilderInContext(context);
    const auto zero = LLVMConstInt(i32, 0, 0);
    const auto one = LLVMConstInt(i32, 1, 0);
    const auto pin = LLVMConstInt(i32, 1, 0);
    const auto library = LLVMGetParam(helper, 0);
    const auto symbol = LLVMGetParam(helper, 1);
    LLVMPositionBuilderAtEnd(builder, entry);
    const auto slot = LLVMBuildAlloca(builder, ptr, "module.slot");
    const auto ownerSlot = LLVMBuildAlloca(builder, ptr, "owner.slot");
    const auto scanSlot = LLVMBuildAlloca(builder, i32, "scan.slot");
    const auto capacity = LLVMConstInt(i32, 32768, 0);
    const auto path = LLVMBuildArrayAlloca(builder, i16, capacity, "module.path");
    LLVMBuildStore(builder, LLVMConstNull(ptr), slot);
    LLVMValueRef ownerValues[] = {LLVMConstInt(i32, 6, 0), helper, ownerSlot};
    const auto ownerFound = LLVMBuildCall2(builder, moduleType, getModule, ownerValues, 3, "owner.found");
    LLVMBuildCondBr(builder, LLVMBuildICmp(builder, LLVMIntNE, ownerFound, zero, "owner.ok"), pathBlock, fail);
    LLVMPositionBuilderAtEnd(builder, pathBlock);
    const auto owner = LLVMBuildLoad2(builder, ptr, ownerSlot, "owner");
    LLVMValueRef pathValues[] = {owner, path, capacity};
    const auto length = LLVMBuildCall2(builder, pathType, getPath, pathValues, 3, "path.length");
    const auto nonempty = LLVMBuildICmp(builder, LLVMIntNE, length, zero, "path.nonempty");
    const auto fits = LLVMBuildICmp(builder, LLVMIntULT, length, capacity, "path.fits");
    LLVMBuildStore(builder, length, scanSlot);
    LLVMBuildCondBr(builder, LLVMBuildAnd(builder, nonempty, fits, "path.valid"), scanBlock, fail);
    LLVMPositionBuilderAtEnd(builder, scanBlock);
    const auto index = LLVMBuildLoad2(builder, i32, scanSlot, "scan.index");
    LLVMBuildCondBr(builder, LLVMBuildICmp(builder, LLVMIntNE, index, zero, "scan.valid"), characterBlock, fail);
    LLVMPositionBuilderAtEnd(builder, characterBlock);
    auto previous = LLVMBuildSub(builder, index, one, "scan.previous");
    LLVMBuildStore(builder, previous, scanSlot);
    const auto charPtr = LLVMBuildGEP2(builder, i16, path, &previous, 1, "scan.character.ptr");
    const auto character = LLVMBuildLoad2(builder, i16, charPtr, "scan.character");
    LLVMBuildCondBr(builder, LLVMBuildICmp(builder, LLVMIntEQ, character, LLVMConstInt(i16, '\\', 0), "scan.separator"),
                    convertBlock, scanBlock);
    LLVMPositionBuilderAtEnd(builder, convertBlock);
    auto afterSeparator = LLVMBuildAdd(builder, previous, one, "directory.length");
    const auto suffix = LLVMBuildGEP2(builder, i16, path, &afterSeparator, 1, "path.suffix");
    const auto remaining = LLVMBuildSub(builder, capacity, afterSeparator, "path.remaining");
    LLVMValueRef convertValues[] = {
        LLVMConstInt(i32, 65001, 0), LLVMConstInt(i32, 8, 0), library, LLVMConstInt(i32, -1, 1), suffix, remaining};
    const auto converted = LLVMBuildCall2(builder, convertType, convert, convertValues, 6, "path.converted");
    LLVMBuildCondBr(builder, LLVMBuildICmp(builder, LLVMIntSGT, converted, zero, "convert.ok"), findBlock, fail);
    LLVMPositionBuilderAtEnd(builder, findBlock);
    LLVMValueRef moduleValues[] = {pin, path, slot};
    const auto found = LLVMBuildCall2(builder, moduleType, getModuleW, moduleValues, 3, "module.pinned");
    LLVMBuildCondBr(builder, LLVMBuildICmp(builder, LLVMIntNE, found, zero, "module.found"), lookup, loadBlock);
    // EN: T08-D05. When packaging isolated a homonymous transitive dependency of this alias, NSC published
    //     `<alias>.nsc-isolation.manifest`. The alias is then loaded with that activation context active, so
    //     its imports resolve to the private assembly copies instead of a module already loaded by name.
    // ES: T08-D05. Si el empaquetado aislo una dependencia transitiva homonima de este alias, NSC publico
    //     `<alias>.nsc-isolation.manifest`. El alias se carga con ese contexto de activacion activo, asi que
    //     sus importaciones se resuelven en las copias del ensamblado privado y no en un modulo ya cargado.
    LLVMPositionBuilderAtEnd(builder, loadBlock);
    constexpr std::u16string_view manifestSuffix = u".nsc-isolation.manifest";
    const auto pathEnd =
        LLVMBuildSub(builder, LLVMBuildAdd(builder, afterSeparator, converted, "path.end.raw"), one, "path.end");
    const auto suffixFits =
        LLVMBuildICmp(builder, LLVMIntULT,
                      LLVMBuildAdd(builder, pathEnd, LLVMConstInt(i32, manifestSuffix.size() + 1, 0), "suffix.end"),
                      capacity, "suffix.fits");
    const auto writeSuffix = [&](bool terminateOnly)
    {
        for (std::size_t offset = 0; offset <= manifestSuffix.size(); ++offset)
        {
            if (terminateOnly && offset != 0)
            {
                break;
            }
            const std::uint16_t value = terminateOnly || offset == manifestSuffix.size() ? 0 : manifestSuffix[offset];
            auto position = LLVMBuildAdd(builder, pathEnd, LLVMConstInt(i32, offset, 0), "suffix.index");
            const auto target = LLVMBuildGEP2(builder, i16, path, &position, 1, "suffix.ptr");
            LLVMBuildStore(builder, LLVMConstInt(i16, value, 0), target);
        }
    };
    const auto probeBlock = LLVMAppendBasicBlockInContext(context, helper, "load.probe");
    LLVMBuildCondBr(builder, suffixFits, probeBlock, plainBlock);
    LLVMPositionBuilderAtEnd(builder, probeBlock);
    writeSuffix(false);
    LLVMValueRef manifestValues[] = {path};
    const auto attributes = LLVMBuildCall2(builder, attributesType, getAttributes, manifestValues, 1, "manifest.attrs");
    writeSuffix(true);
    LLVMBuildCondBr(
        builder, LLVMBuildICmp(builder, LLVMIntNE, attributes, LLVMConstInt(i32, 0xffffffffULL, 0), "manifest.present"),
        isolatedBlock, plainBlock);

    LLVMPositionBuilderAtEnd(builder, plainBlock);
    LLVMValueRef loadValues[] = {path, LLVMConstNull(ptr), LLVMConstInt(i32, 8, 0)};
    const auto loaded = LLVMBuildCall2(builder, loadType, load, loadValues, 3, "module.loaded");
    LLVMBuildBr(builder, loadedBlock);

    // EN: ACTCTXW on x64 is 56 bytes; only cbSize (offset 0) and lpSource (offset 8) are set.
    // ES: ACTCTXW ocupa 56 bytes en x64; solo se fijan cbSize (desplazamiento 0) y lpSource (8).
    LLVMPositionBuilderAtEnd(builder, isolatedBlock);
    const auto contextType = LLVMArrayType2(i64, 7);
    const auto contextStorage = LLVMBuildAlloca(builder, contextType, "actctx");
    LLVMBuildStore(builder, LLVMConstNull(contextType), contextStorage);
    LLVMBuildStore(builder, LLVMConstInt(i32, 56, 0), contextStorage);
    auto sourceIndex = LLVMConstInt(i64, 1, 0);
    LLVMBuildStore(builder, path, LLVMBuildGEP2(builder, i64, contextStorage, &sourceIndex, 1, "actctx.source"));
    const auto cookie = LLVMBuildAlloca(builder, i64, "actctx.cookie");
    LLVMBuildStore(builder, LLVMConstInt(i64, 0, 0), cookie);
    writeSuffix(false);
    LLVMValueRef createValues[] = {contextStorage};
    const auto activation = LLVMBuildCall2(builder, createContextType, createContext, createValues, 1, "actctx.handle");
    writeSuffix(true);
    const auto activationBits = LLVMBuildPtrToInt(builder, activation, i64, "actctx.bits");
    const auto activateBlock = LLVMAppendBasicBlockInContext(context, helper, "load.activate");
    LLVMBuildCondBr(builder,
                    LLVMBuildICmp(builder, LLVMIntNE, activationBits, LLVMConstInt(i64, ~0ULL, 0), "actctx.valid"),
                    activateBlock, fail);
    LLVMPositionBuilderAtEnd(builder, activateBlock);
    LLVMValueRef activateValues[] = {activation, cookie};
    const auto activated = LLVMBuildCall2(builder, activateType, activateContext, activateValues, 2, "actctx.active");
    LLVMBuildCondBr(builder, LLVMBuildICmp(builder, LLVMIntNE, activated, zero, "actctx.activated"), activatedBlock,
                    releaseFailBlock);
    LLVMPositionBuilderAtEnd(builder, activatedBlock);
    const auto isolatedLoaded = LLVMBuildCall2(builder, loadType, load, loadValues, 3, "module.loaded.isolated");
    LLVMValueRef deactivateValues[] = {zero, LLVMBuildLoad2(builder, i64, cookie, "actctx.cookie.value")};
    LLVMBuildCall2(builder, deactivateType, deactivateContext, deactivateValues, 2, "");
    LLVMValueRef releaseValues[] = {activation};
    LLVMBuildCall2(builder, releaseType, releaseContext, releaseValues, 1, "");
    LLVMBuildBr(builder, loadedBlock);
    LLVMPositionBuilderAtEnd(builder, releaseFailBlock);
    LLVMBuildCall2(builder, releaseType, releaseContext, releaseValues, 1, "");
    LLVMBuildBr(builder, fail);

    LLVMPositionBuilderAtEnd(builder, loadedBlock);
    const auto loadedValue = LLVMBuildPhi(builder, ptr, "module.loaded.any");
    LLVMValueRef incomingValues[] = {loaded, isolatedLoaded};
    LLVMBasicBlockRef incomingBlocks[] = {plainBlock, activatedBlock};
    LLVMAddIncoming(loadedValue, incomingValues, incomingBlocks, 2);
    LLVMBuildCondBr(builder, LLVMBuildICmp(builder, LLVMIntNE, loadedValue, LLVMConstNull(ptr), "load.ok"), pinBlock,
                    fail);
    LLVMPositionBuilderAtEnd(builder, pinBlock);
    const auto pinned = LLVMBuildCall2(builder, moduleType, getModuleW, moduleValues, 3, "module.pin");
    LLVMBuildCondBr(builder, LLVMBuildICmp(builder, LLVMIntNE, pinned, zero, "pin.ok"), lookup, fail);
    LLVMPositionBuilderAtEnd(builder, lookup);
    const auto moduleValue = LLVMBuildLoad2(builder, ptr, slot, "module");
    LLVMValueRef procValues[] = {moduleValue, symbol};
    LLVMBuildRet(builder, LLVMBuildCall2(builder, procType, proc, procValues, 2, "export"));
    LLVMPositionBuilderAtEnd(builder, fail);
    LLVMBuildRet(builder, LLVMConstNull(ptr));
    LLVMDisposeBuilder(builder);
    return helper;
}

// EN: T19-036. Clang's guard before each access to a C++ thread_local without constant initialization (Microsoft
//     ABI with TLS guards): while this thread's __tls_guard is clear, the CRT's __dyn_tls_on_demand_init runs the
//     image's dynamic TLS initializers and sets it. It is emitted once per module.
// ES: T19-036. La guarda de Clang antes de cada acceso a un thread_local C++ sin inicializacion constante (ABI de
//     Microsoft con guardas TLS): mientras __tls_guard de este hilo es cero, __dyn_tls_on_demand_init del CRT
//     ejecuta los inicializadores TLS dinamicos de la imagen y lo activa. Se emite una vez por modulo.
static LLVMValueRef cppTlsOnDemandGuardHelper(LLVMContextRef context, LLVMModuleRef module, bool& created)
{
    constexpr const char* name = "__nsc_cpp_tls_on_demand_guard";
    created = false;
    if (auto existing = LLVMGetNamedFunction(module, name))
    {
        return existing;
    }
    created = true;
    const auto i8 = LLVMInt8TypeInContext(context);
    const auto type = LLVMFunctionType(LLVMVoidTypeInContext(context), nullptr, 0, 0);
    const auto helper = LLVMAddFunction(module, name, type);
    LLVMSetLinkage(helper, LLVMInternalLinkage);
    auto initialize = LLVMGetNamedFunction(module, "__dyn_tls_on_demand_init");
    if (!initialize)
    {
        initialize = LLVMAddFunction(module, "__dyn_tls_on_demand_init", type);
    }
    const auto guard = LLVMAddGlobal(module, i8, "__tls_guard");
    LLVMSetLinkage(guard, LLVMExternalLinkage);
    LLVMSetThreadLocal(guard, 1);
    const auto entry = LLVMAppendBasicBlockInContext(context, helper, "entry");
    const auto run = LLVMAppendBasicBlockInContext(context, helper, "initialize");
    const auto done = LLVMAppendBasicBlockInContext(context, helper, "done");
    const auto b = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(b, entry);
    const auto state = LLVMBuildLoad2(b, i8, guard, "tls.guard");
    LLVMBuildCondBr(b, LLVMBuildICmp(b, LLVMIntEQ, state, LLVMConstInt(i8, 0, 0), "tls.uninitialized"), run, done);
    LLVMPositionBuilderAtEnd(b, run);
    LLVMBuildCall2(b, type, initialize, nullptr, 0, "");
    LLVMBuildBr(b, done);
    LLVMPositionBuilderAtEnd(b, done);
    LLVMBuildRetVoid(b);
    LLVMDisposeBuilder(b);
    return helper;
}

// Resolve an exported PE TLS template address to this thread's storage.
// The loader keeps the DLL loaded via its import; no reference count is changed.
static LLVMValueRef cppDllTlsAddressHelper(LLVMContextRef context, LLVMModuleRef module)
{
    constexpr const char* name = "__nsc_cpp_dll_tls_address";
    if (auto existing = LLVMGetNamedFunction(module, name))
    {
        return existing;
    }
    const auto ptr = LLVMPointerTypeInContext(context, 0);
    const auto i8 = LLVMInt8TypeInContext(context);
    const auto i16 = LLVMInt16TypeInContext(context);
    const auto i32 = LLVMInt32TypeInContext(context);
    const auto i64 = LLVMInt64TypeInContext(context);
    LLVMTypeRef args[] = {ptr};
    const auto helperType = LLVMFunctionType(ptr, args, 1, 0);
    const auto helper = LLVMAddFunction(module, name, helperType);
    LLVMSetLinkage(helper, LLVMInternalLinkage);
    LLVMTypeRef moduleArgs[] = {i32, ptr, ptr};
    const auto moduleType = LLVMFunctionType(i32, moduleArgs, 3, 0);
    auto getModule = LLVMGetNamedFunction(module, "GetModuleHandleExA");
    if (!getModule)
    {
        getModule = LLVMAddFunction(module, "GetModuleHandleExA", moduleType);
    }
    LLVMSetDLLStorageClass(getModule, LLVMDLLImportStorageClass);

    const auto entry = LLVMAppendBasicBlockInContext(context, helper, "entry");
    const auto dos = LLVMAppendBasicBlockInContext(context, helper, "dos");
    const auto pe = LLVMAppendBasicBlockInContext(context, helper, "pe");
    const auto optional = LLVMAppendBasicBlockInContext(context, helper, "optional");
    const auto tls = LLVMAppendBasicBlockInContext(context, helper, "tls");
    const auto bounds = LLVMAppendBasicBlockInContext(context, helper, "bounds");
    const auto slotsBlock = LLVMAppendBasicBlockInContext(context, helper, "slots");
    const auto elementBlock = LLVMAppendBasicBlockInContext(context, helper, "element");
    const auto done = LLVMAppendBasicBlockInContext(context, helper, "done");
    const auto fail = LLVMAppendBasicBlockInContext(context, helper, "fail");
    const auto b = LLVMCreateBuilderInContext(context);
    const auto constant = [&](LLVMTypeRef type, unsigned long long n)
    {
        return LLVMConstInt(type, n, 0);
    };
    const auto offset = [&](LLVMValueRef base, LLVMValueRef index, const char* label)
    {
        return LLVMBuildGEP2(b, i8, base, &index, 1, label);
    };
    const auto at = [&](LLVMValueRef base, unsigned long long n, const char* label)
    {
        return offset(base, constant(i64, n), label);
    };
    const auto exported = LLVMGetParam(helper, 0);
    LLVMPositionBuilderAtEnd(b, entry);
    const auto moduleSlot = LLVMBuildAlloca(b, ptr, "module.slot");
    LLVMBuildStore(b, LLVMConstNull(ptr), moduleSlot);
    LLVMValueRef callArgs[] = {constant(i32, 6), exported, moduleSlot};
    const auto moduleResult = LLVMBuildCall2(b, moduleType, getModule, callArgs, 3, "module.result");
    LLVMBuildCondBr(b, LLVMBuildICmp(b, LLVMIntNE, moduleResult, constant(i32, 0), "module.ok"), dos, fail);

    LLVMPositionBuilderAtEnd(b, dos);
    const auto image = LLVMBuildLoad2(b, ptr, moduleSlot, "image");
    const auto mz = LLVMBuildLoad2(b, i16, image, "mz");
    LLVMBuildCondBr(b, LLVMBuildICmp(b, LLVMIntEQ, mz, constant(i16, 0x5a4d), "mz.ok"), pe, fail);

    LLVMPositionBuilderAtEnd(b, pe);
    const auto ntOffset = LLVMBuildLoad2(b, i32, at(image, 60, "nt.offset.ptr"), "nt.offset");
    const auto nt = offset(image, LLVMBuildZExt(b, ntOffset, i64, "nt.offset64"), "nt");
    const auto peMagic = LLVMBuildLoad2(b, i32, nt, "pe.magic");
    LLVMBuildCondBr(b, LLVMBuildICmp(b, LLVMIntEQ, peMagic, constant(i32, 0x4550), "pe.ok"), optional, fail);

    LLVMPositionBuilderAtEnd(b, optional);
    const auto magic = LLVMBuildLoad2(b, i16, at(nt, 24, "optional.magic.ptr"), "optional.magic");
    LLVMBuildCondBr(b, LLVMBuildICmp(b, LLVMIntEQ, magic, constant(i16, 0x20b), "optional.ok"), tls, fail);

    LLVMPositionBuilderAtEnd(b, tls);
    const auto tlsRva = LLVMBuildLoad2(b, i32, at(nt, 208, "tls.rva.ptr"), "tls.rva");
    LLVMBuildCondBr(b, LLVMBuildICmp(b, LLVMIntNE, tlsRva, constant(i32, 0), "tls.present"), bounds, fail);

    LLVMPositionBuilderAtEnd(b, bounds);
    const auto directory = offset(image, LLVMBuildZExt(b, tlsRva, i64, "tls.rva64"), "tls.directory");
    const auto start = LLVMBuildLoad2(b, ptr, directory, "tls.raw.start");
    const auto end = LLVMBuildLoad2(b, ptr, at(directory, 8, "tls.raw.end.ptr"), "tls.raw.end");
    const auto indexPtr = LLVMBuildLoad2(b, ptr, at(directory, 16, "tls.index.ptr"), "tls.index.address");
    const auto zeroFill = LLVMBuildLoad2(b, i32, at(directory, 32, "tls.zero.fill.ptr"), "tls.zero.fill");
    const auto endInteger = LLVMBuildPtrToInt(b, end, i64, "tls.raw.end.integer");
    const auto storageEnd =
        LLVMBuildAdd(b, endInteger, LLVMBuildZExt(b, zeroFill, i64, "tls.zero.fill64"), "tls.storage.end");
    const auto exportedInteger = LLVMBuildPtrToInt(b, exported, i64, "tls.export.integer");
    const auto indexValid = LLVMBuildICmp(b, LLVMIntNE, indexPtr, LLVMConstNull(ptr), "tls.index.valid");
    const auto aboveStart = LLVMBuildICmp(b, LLVMIntUGE, exported, start, "tls.above.start");
    const auto belowEnd = LLVMBuildICmp(b, LLVMIntULT, exportedInteger, storageEnd, "tls.below.end");
    const auto inRange = LLVMBuildAnd(b, aboveStart, belowEnd, "tls.in.range");
    LLVMBuildCondBr(b, LLVMBuildAnd(b, indexValid, inRange, "tls.valid"), slotsBlock, fail);

    LLVMPositionBuilderAtEnd(b, slotsBlock);
    const auto gsPtr = LLVMBuildIntToPtr(b, constant(i64, 0x58), LLVMPointerTypeInContext(context, 256), "teb.tls.ptr");
    const auto slotsInteger = LLVMBuildLoad2(b, i64, gsPtr, "teb.tls");
    LLVMSetVolatile(slotsInteger, 1);
    const auto slots = LLVMBuildIntToPtr(b, slotsInteger, ptr, "slots.ptr");
    LLVMBuildCondBr(b, LLVMBuildICmp(b, LLVMIntNE, slots, LLVMConstNull(ptr), "slots.valid"), elementBlock, fail);

    LLVMPositionBuilderAtEnd(b, elementBlock);
    const auto index = LLVMBuildLoad2(b, i32, indexPtr, "tls.index");
    auto index64 = LLVMBuildZExt(b, index, i64, "tls.index64");
    const auto slotAddr = LLVMBuildGEP2(b, ptr, slots, &index64, 1, "slot.address");
    const auto slot = LLVMBuildLoad2(b, ptr, slotAddr, "slot");
    LLVMBuildCondBr(b, LLVMBuildICmp(b, LLVMIntNE, slot, LLVMConstNull(ptr), "slot.valid"), done, fail);

    LLVMPositionBuilderAtEnd(b, done);
    const auto displacement = LLVMBuildSub(b, LLVMBuildPtrToInt(b, exported, i64, "export.integer"),
                                           LLVMBuildPtrToInt(b, start, i64, "start.integer"), "tls.offset");
    LLVMBuildRet(b, offset(slot, displacement, "tls.address"));
    LLVMPositionBuilderAtEnd(b, fail);
    LLVMBuildRet(b, LLVMConstNull(ptr));
    LLVMDisposeBuilder(b);
    return helper;
}

bool OopLlvmImplementation::callArgumentOrder(const frontend::ProjectOopMirNode* node, std::size_t sourceCount,
                                              std::vector<std::size_t>& parameterToSource, std::string& error)
{
    parameterToSource.resize(sourceCount);
    if (node->argumentParameterOrdinals.empty())
    {
        for (std::size_t index = 0; index < sourceCount; ++index)
        {
            parameterToSource[index] = index;
        }
        return true;
    }
    if (node->argumentParameterOrdinals.size() != sourceCount)
    {
        return fail(error, "named call argument map does not match the evaluated argument count");
    }
    std::vector<bool> assigned(sourceCount, false);
    for (std::size_t source = 0; source < sourceCount; ++source)
    {
        const std::size_t parameter = node->argumentParameterOrdinals[source];
        if (parameter >= sourceCount || assigned[parameter])
        {
            return fail(error, "named call argument map is not a parameter permutation");
        }
        assigned[parameter] = true;
        parameterToSource[parameter] = source;
    }
    return true;
}

bool OopLlvmImplementation::applyMustTail(const frontend::ProjectOopMirNode* node, LLVMValueRef call,
                                          std::string& error)
{
    if (!node->mustTailCall)
    {
        return true;
    }
    if (!node->referenceResult && isIndirectStructTypeKey(node->typeKey))
    {
        return fail(error, "T08-F06 must_tail cannot use the current indirect aggregate return ABI");
    }
    if (call == nullptr || LLVMIsACallInst(call) == nullptr)
    {
        return fail(error, "T08-F06 must_tail lowered to an invoke or non-call instruction");
    }
    LLVMSetTailCallKind(call, LLVMTailCallKindMustTail);
    return true;
}

LLVMValueRef OopLlvmImplementation::lowerNullConditionalCall(const frontend::ProjectOopMirNode* node,
                                                             std::string& error)
{
    if (node->children.empty())
    {
        return failValue(error, "null-conditional call is missing its receiver");
    }
    LLVMValueRef receiver = lowerExpression(node->children.front().get(), error);
    if (receiver == nullptr)
    {
        return nullptr;
    }
    LLVMTypeRef pointerType = LLVMPointerTypeInContext(context_, 0);
    LLVMValueRef hasReceiver =
        LLVMBuildICmp(builder_, LLVMIntNE, receiver, LLVMConstNull(pointerType), "nullcall.hasreceiver");
    LLVMBasicBlockRef nullBlock = LLVMGetInsertBlock(builder_);
    LLVMBasicBlockRef callBlock = appendBlock("nullcall.invoke");
    LLVMBasicBlockRef endBlock = appendBlock("nullcall.end");
    LLVMBuildCondBr(builder_, hasReceiver, callBlock, endBlock);

    enterBlock(callBlock);
    LLVMValueRef value = nullptr;
    switch (node->kind)
    {
    case frontend::ProjectOopMirNodeKind::DirectInstanceCall:
        value = lowerCall(node, error, receiver);
        break;
    case frontend::ProjectOopMirNodeKind::VirtualInstanceCall:
        value = lowerVirtualCall(node, error, receiver);
        break;
    case frontend::ProjectOopMirNodeKind::InterfaceInstanceCall:
        value = lowerInterfaceCall(node, error, receiver);
        break;
    default:
        return failValue(error, "null-conditional dispatch requires an instance call");
    }
    if (value == nullptr)
    {
        return nullptr;
    }
    LLVMBasicBlockRef callExit = LLVMGetInsertBlock(builder_);
    if (!terminated())
    {
        LLVMBuildBr(builder_, endBlock);
    }

    enterBlock(endBlock);
    LLVMTypeRef resultType = llvmType(node->typeKey, error);
    // Semantic analysis admits only physical nullable carriers here; every such carrier uses
    // the opaque-pointer ABI.  Do not depend on LLVM's type-introspection C API merely to
    // repeat that already authoritative decision.
    // EN: Optional<T> is admitted too (LKF-291); its zero constant is the empty Optional.
    // ES: También se admite Optional<T> (LKF-291); su constante cero es el Optional vacío.
    if (resultType == nullptr)
    {
        return nullptr;
    }
    LLVMValueRef phi = LLVMBuildPhi(builder_, resultType, "nullcall");
    LLVMValueRef values[] = {LLVMConstNull(resultType), value};
    LLVMBasicBlockRef blocks[] = {nullBlock, callExit};
    LLVMAddIncoming(phi, values, blocks, 2);
    return phi;
}

LLVMValueRef OopLlvmImplementation::lowerRangeSlice(const frontend::ProjectOopMirNode* node, std::string& error)
{
    if (node->children.size() != 3U || node->calleeName.empty() || node->secondaryCalleeName.empty())
    {
        return failValue(error, "T01-F04 range slice requires receiver, two endpoints and Length/Slice targets");
    }
    const auto lengthTarget = functions_.find(node->secondaryCalleeName);
    if (lengthTarget == functions_.end())
    {
        return failValue(error, "T01-F04 Length target was not declared: " + node->secondaryCalleeName);
    }

    LLVMValueRef receiver = lowerExpression(node->children[0].get(), error);
    if (receiver == nullptr)
    {
        return nullptr;
    }
    const bool structReceiver = isStructValue(node->children[0]->typeKey);
    LLVMValueRef checked = receiver;
    if (!structReceiver)
    {
        checked = checkedReceiver(receiver, error);
        if (checked == nullptr)
        {
            return nullptr;
        }
    }

    LLVMValueRef lengthArguments[] = {checked};
    LLVMValueRef length = buildPotentiallyThrowingCall(lengthTarget->second.functionType, lengthTarget->second.function,
                                                       lengthArguments, 1U, "range.length", error);
    if (length == nullptr)
    {
        return nullptr;
    }

    LLVMValueRef writtenStart = lowerExpression(node->children[1].get(), error);
    LLVMValueRef writtenEnd = lowerExpression(node->children[2].get(), error);
    if (writtenStart == nullptr || writtenEnd == nullptr)
    {
        return nullptr;
    }

    constexpr std::uint64_t hasStartBit = 1U;
    constexpr std::uint64_t startFromEndBit = 2U;
    constexpr std::uint64_t hasEndBit = 4U;
    constexpr std::uint64_t endFromEndBit = 8U;
    constexpr std::uint64_t boundsProvenBit = 16U;
    LLVMTypeRef i32 = LLVMInt32TypeInContext(context_);
    LLVMValueRef zero = LLVMConstInt(i32, 0U, 0);
    LLVMValueRef start = (node->integerValue & hasStartBit) != 0U ? writtenStart : zero;
    if ((node->integerValue & startFromEndBit) != 0U)
    {
        start = LLVMBuildSub(builder_, length, start, "range.start.fromend");
    }
    LLVMValueRef end = (node->integerValue & hasEndBit) != 0U ? writtenEnd : length;
    if ((node->integerValue & endFromEndBit) != 0U)
    {
        end = LLVMBuildSub(builder_, length, end, "range.end.fromend");
    }

    if ((node->integerValue & boundsProvenBit) == 0U)
    {
        LLVMValueRef lengthValid = LLVMBuildICmp(builder_, LLVMIntSGE, length, zero, "range.length.nonnegative");
        LLVMValueRef startValid = LLVMBuildICmp(builder_, LLVMIntSGE, start, zero, "range.start.nonnegative");
        LLVMValueRef ordered = LLVMBuildICmp(builder_, LLVMIntSLE, start, end, "range.ordered");
        LLVMValueRef endValid = LLVMBuildICmp(builder_, LLVMIntSLE, end, length, "range.end.inbounds");
        LLVMValueRef valid = LLVMBuildAnd(builder_, lengthValid, startValid, "range.valid.length-start");
        valid = LLVMBuildAnd(builder_, valid, ordered, "range.valid.order");
        valid = LLVMBuildAnd(builder_, valid, endValid, "range.valid.end");
        if (!emitGuard(valid, LlvmTrapReason::BoundsViolation, "range.slice", error))
        {
            return nullptr;
        }
    }

    LLVMValueRef count = LLVMBuildSub(builder_, end, start, "range.count");
    const std::vector<LLVMValueRef> sliceArguments = {start, count};
    return lowerCall(node, error, checked, &sliceArguments);
}

LLVMValueRef OopLlvmImplementation::objectSizeForCallArgument(const frontend::ProjectOopMirNode* node,
                                                              std::size_t source, unsigned mode, LLVMValueRef pointer,
                                                              std::string& error)
{
    const unsigned kind = (mode - 1) % 4;
    if (mode > 8)
    {
        return failValue(error, "unsupported object size mode in imported call");
    }
    const auto* originalExpression = node->children[source].get();
    using Kind = frontend::ProjectOopMirNodeKind;
    enum class IndexKind
    {
        Pure,
        SideEffect,
        Unsupported
    };
    const auto classifyIndex = [&](const auto& self, const frontend::ProjectOopMirNode* value,
                                   unsigned depth) -> IndexKind
    {
        if (!value || depth > 64)
        {
            return IndexKind::Unsupported;
        }
        if (value->volatileAccess)
        {
            return depth == 0 ? IndexKind::SideEffect : IndexKind::Unsupported;
        }
        if (value->kind == Kind::DirectStaticCall)
        {
            return IndexKind::SideEffect;
        }
        if (value->kind == Kind::IntegerConstant || value->kind == Kind::LocalValue ||
            value->kind == Kind::ParameterValue)
        {
            return value->children.empty() ? IndexKind::Pure : IndexKind::Unsupported;
        }
        const std::size_t operands = value->kind == Kind::Unary ? 1 : value->kind == Kind::Binary ? 2 : 0;
        if (!operands || value->children.size() != operands)
        {
            return IndexKind::Unsupported;
        }
        auto result = IndexKind::Pure;
        for (const auto& child : value->children)
        {
            const auto classification = self(self, child.get(), depth + 1);
            if (classification == IndexKind::Unsupported)
            {
                return classification;
            }
            if (classification == IndexKind::SideEffect)
            {
                result = classification;
            }
        }
        return result;
    };
    const auto* indexed = originalExpression && originalExpression->kind == Kind::AddressValue &&
                                  originalExpression->children.size() == 1 && originalExpression->children[0] &&
                                  originalExpression->children[0]->kind == Kind::RawElementAddress
                              ? originalExpression->children[0].get()
                              : nullptr;
    // Clang uses the unknown result for a dynamic-size query when
    // evaluating an array index would repeat a call's side effects.
    if (mode > 4 && indexed && indexed->children.size() == 2 && indexed->children[1] &&
        classifyIndex(classifyIndex, indexed->children[1].get(), 0) == IndexKind::SideEffect)
    {
        return LLVMConstInt(LLVMInt64TypeInContext(context_), kind < 2 ? std::numeric_limits<std::uint64_t>::max() : 0,
                            0);
    }
    if (mode > 4 && indexed && indexed->children.size() == 2 && indexed->children[1] &&
        classifyIndex(classifyIndex, indexed->children[1].get(), 0) == IndexKind::Unsupported)
    {
        return failValue(error, "dynamic object size index expression is not yet supported");
    }
    if (kind == 1 || kind == 3)
    {
        const auto* expression = originalExpression;
        bool unknownArrayIndex = false;
        const bool pointerOffset =
            expression && expression->kind == Kind::PointerArithmetic && expression->children.size() == 2 &&
            expression->children[0] && expression->children[1] && !expression->children[0]->volatileAccess &&
            (expression->children[0]->kind == Kind::LocalValue ||
             expression->children[0]->kind == Kind::ParameterValue) &&
            !expression->children[1]->volatileAccess &&
            classifyIndex(classifyIndex, expression->children[1].get(), 0) != IndexKind::Unsupported;
        const bool pointerSelection =
            expression && expression->kind == Kind::Conditional && expression->children.size() == 3 &&
            expression->children[0] && expression->children[1] && expression->children[2] &&
            !expression->children[0]->volatileAccess &&
            (expression->children[0]->kind == Kind::LocalValue ||
             expression->children[0]->kind == Kind::ParameterValue ||
             expression->children[0]->kind == Kind::BooleanConstant) &&
            !expression->children[1]->volatileAccess && !expression->children[2]->volatileAccess &&
            (expression->children[1]->kind == Kind::LocalValue ||
             expression->children[1]->kind == Kind::ParameterValue) &&
            (expression->children[2]->kind == Kind::LocalValue ||
             expression->children[2]->kind == Kind::ParameterValue);
        if (expression && expression->kind == Kind::StackAllocation && expression->immediate != 0 &&
            !expression->children.empty())
        {
            // Clang's mode 3 treats the alloca result as an unknown
            // subobject even when the requested allocation is constant.
            if (kind == 3)
            {
                return LLVMConstInt(LLVMInt64TypeInContext(context_), 0, 0);
            }
            std::uint64_t bytes = expression->immediate;
            bool known = true;
            for (const auto& extent : expression->children)
            {
                if (!extent || extent->kind != Kind::IntegerConstant ||
                    (extent->integerValue != 0 &&
                     bytes > std::numeric_limits<std::uint64_t>::max() / extent->integerValue))
                {
                    known = false;
                    break;
                }
                bytes *= extent->integerValue;
            }
            if (known)
            {
                return LLVMConstInt(LLVMInt64TypeInContext(context_), bytes, 0);
            }
        }
        if (expression && expression->kind == Kind::AddressValue && expression->children.size() == 1 &&
            expression->children[0] && expression->children[0]->kind == Kind::RawElementAddress)
        {
            const auto* element = expression->children[0].get();
            if (element->children.size() != 2 || !element->children[0] || !element->children[1])
            {
                return failValue(error, "object size array expression is incomplete");
            }
            const auto* base = element->children[0].get();
            const auto* index = element->children[1].get();
            const auto count = frontend::ProjectMemberModel::fixedArrayCount(base->typeKey);
            if (!count || !element->immediate ||
                (base->kind != Kind::LocalAddress && base->kind != Kind::FieldAddress &&
                 base->kind != Kind::RawElementAddress))
            {
                return failValue(error, "object size array bounds are not yet supported");
            }
            if (index->kind == Kind::IntegerConstant)
            {
                if (index->integerValue > *count ||
                    *count - index->integerValue > std::numeric_limits<std::uint64_t>::max() / element->immediate)
                {
                    return failValue(error, "object size array index is not yet supported");
                }
                return LLVMConstInt(LLVMInt64TypeInContext(context_),
                                    (*count - index->integerValue) * element->immediate, 0);
            }
            // HIR has folded known const locals; the other supported
            // expressions have an index unavailable at compile time.
            unknownArrayIndex = classifyIndex(classifyIndex, index, 0) != IndexKind::Unsupported;
            if (!unknownArrayIndex)
            {
                return failValue(error, "object size array index expression is not yet supported");
            }
        }
        if (expression && expression->kind == Kind::AddressValue && expression->children.size() == 1 &&
            expression->children[0] &&
            (expression->children[0]->kind == Kind::LocalAddress ||
             expression->children[0]->kind == Kind::FieldAddress))
        {
            const auto& key = expression->children[0]->typeKey;
            if (key.starts_with("type:") && !key.ends_with('*'))
            {
                const auto ordinal = nameLookup_.typeOrdinalForIdentity(std::string_view(key).substr(5));
                const auto* imported = ordinal ? nameLookup_.cppImportedType(*ordinal) : nullptr;
                if (imported && !imported->isIncomplete && imported->deferredImportError.empty() &&
                    imported->enumBase &&
                    (imported->origin == frontend::CppImportedTypeOrigin::CEnum ||
                     imported->origin == frontend::CppImportedTypeOrigin::CppEnum))
                {
                    LLVMTypeRef type = llvmType(key, error);
                    if (!type)
                    {
                        return nullptr;
                    }
                    return LLVMSizeOf(type);
                }
                if (imported && !imported->isIncomplete && imported->deferredImportError.empty() &&
                    imported->objectLayout && imported->objectLayout->sizeBytes != 0 &&
                    (imported->origin == frontend::CppImportedTypeOrigin::CStruct ||
                     imported->origin == frontend::CppImportedTypeOrigin::CUnion ||
                     (imported->origin == frontend::CppImportedTypeOrigin::CppRecord && imported->cppValueTraits &&
                      imported->cppValueTraits->standardLayout && imported->cppValueTraits->triviallyCopyable)))
                {
                    return LLVMConstInt(LLVMInt64TypeInContext(context_), imported->objectLayout->sizeBytes, 0);
                }
            }
            if ((!key.starts_with("builtin:") && !key.ends_with('*')) || key == "builtin:void" ||
                key.find('[') != std::string::npos)
            {
                return failValue(error, "object size of this subobject type is not yet supported");
            }
            LLVMTypeRef type = llvmType(key, error);
            if (!type)
            {
                return nullptr;
            }
            return LLVMSizeOf(type);
        }
        if (!expression || (!unknownArrayIndex && !pointerOffset && !pointerSelection &&
                            expression->kind != Kind::LocalValue && expression->kind != Kind::ParameterValue &&
                            expression->kind != Kind::PointerLoad && expression->kind != Kind::FieldLoad &&
                            expression->kind != Kind::StaticFieldLoad && expression->kind != Kind::NamespaceStateLoad &&
                            expression->kind != Kind::DirectStaticCall && expression->kind != Kind::StackAllocation))
        {
            return failValue(error, "object size of this subobject expression is not yet supported");
        }
        if (kind == 3)
        {
            return LLVMConstInt(LLVMInt64TypeInContext(context_), 0, 0);
        }
    }
    LLVMTypeRef resultType = LLVMInt64TypeInContext(context_);
    LLVMTypeRef overloadTypes[] = {resultType, LLVMTypeOf(pointer)};
    const char* intrinsicName = "llvm.objectsize";
    const unsigned intrinsicId = LLVMLookupIntrinsicID(intrinsicName, 15);
    LLVMValueRef intrinsic = LLVMGetIntrinsicDeclaration(module_, intrinsicId, overloadTypes, 2);
    LLVMTypeRef boolean = LLVMIntTypeInContext(context_, 1);
    LLVMValueRef sizeArguments[] = {pointer, LLVMConstInt(boolean, kind == 2, 0), LLVMConstInt(boolean, 1, 0),
                                    LLVMConstInt(boolean, mode > 4, 0)};
    return LLVMBuildCall2(builder_, LLVMGlobalGetValueType(intrinsic), intrinsic, sizeArguments, 4, "object.size");
}

LLVMValueRef OopLlvmImplementation::lowerCall(const frontend::ProjectOopMirNode* node, std::string& error,
                                              LLVMValueRef receiverOverride,
                                              const std::vector<LLVMValueRef>* argumentOverrides)
{
    const auto found = functions_.find(node->calleeName);
    if (found == functions_.end())
    {
        return failValue(error, "Macro A call target was not declared: " + node->calleeName);
    }
    if (node->children.empty())
    {
        return failValue(error, "Macro A instance call is missing its explicit receiver operand");
    }

    // X2-05: a NativeSharp method that constructs its C++ result takes the caller's destination, named before
    //     the receiver is evaluated. / Un metodo NativeSharp que construye su resultado C++ toma el destino del
    //     llamador, nombrado antes de evaluar el receptor.
    LLVMValueRef constructedDestination = nullptr;
    if (found->second.mirFunction != nullptr && found->second.mirFunction->cppConstructedResult &&
        !node->referenceResult)
    {
        constructedDestination = cppResultDestination_;
        cppResultDestination_ = nullptr;
        if (constructedDestination == nullptr)
        {
            return failValue(error, "the C++ result of '" + node->calleeName + "' needs a destination");
        }
    }
    LLVMValueRef receiver =
        receiverOverride != nullptr ? receiverOverride : lowerExpression(node->children.front().get(), error);
    if (receiver == nullptr)
    {
        return nullptr;
    }
    if (terminated())
    {
        return receiver;
    }
    const bool structReceiver = node->children.front() != nullptr && isStructValue(node->children.front()->typeKey);
    if (!structReceiver)
    {
        receiver = checkedReceiver(receiver, error);
        if (receiver == nullptr)
        {
            return nullptr;
        }
    }

    // EN: X3-01. `base(args)` of a class derived from a C++ class calls the adapter's constructor entry (the same
    //     ABI as the base constructor) on the hidden storage of the C++ object.
    // ES: X3-01. `base(args)` de una clase derivada de una clase C++ llama a la entrada de construccion del
    //     adaptador (la misma ABI que el constructor base) sobre el almacenamiento oculto del objeto C++.
    LLVMValueRef target = found->second.function;
    if (!node->secondaryCalleeName.empty() && node->kind == frontend::ProjectOopMirNodeKind::DirectInstanceCall &&
        found->second.mirFunction != nullptr && found->second.mirFunction->isCppExternal)
    {
        if (!std::string_view(node->secondaryCalleeName).starts_with(interop::cppMemberThunkPrefix))
        {
            LLVMValueRef offset = LLVMConstInt(LLVMInt64TypeInContext(context_), node->immediate, 0);
            receiver =
                LLVMBuildGEP2(builder_, LLVMInt8TypeInContext(context_), receiver, &offset, 1, "cpp.base.storage");
        }
        target = LLVMGetNamedFunction(module_, node->secondaryCalleeName.c_str());
        if (target == nullptr)
        {
            target = LLVMAddFunction(module_, node->secondaryCalleeName.c_str(), found->second.functionType);
        }
    }
    std::vector<LLVMValueRef> arguments;
    arguments.reserve(node->children.size() + 1);
    arguments.push_back(receiver);
    // Win64 aggregate ABI: an indirect struct return travels through an sret slot placed
    // right after the receiver; indirect struct arguments travel as pointers to per-call
    // copies. Mirrors the signature built in declareFunctions -- and clang's own output.
    // T11-005: a C++ instance method returns any class type through that slot (MS ABI).
    const auto* callee = found->second.mirFunction;
    if (geneiEnabled_ && callee != nullptr && (callee->isImportedC || callee->isCppExternal))
    {
        const SourceRange probeRange = node->syntax != nullptr ? node->syntax->range() : SourceRange{};
        recordGeneiProbe(4U, genei::fnv1a64(callee->mangledName), probeRange);
    }
    const bool cppMemberSret = callee != nullptr && callee->isCppExternal && !callee->isStatic &&
                               callee->abi.returnPassing == frontend::ProjectOopMirAbiPassing::Indirect;
    LLVMValueRef sretSlot = nullptr;
    if (constructedDestination != nullptr)
    {
        sretSlot = constructedDestination;
        arguments.push_back(sretSlot);
    }
    else if (!node->referenceResult && (isIndirectStructTypeKey(node->typeKey) || cppMemberSret))
    {
        LLVMTypeRef carrier = llvmType(node->typeKey, error);
        if (carrier == nullptr)
        {
            return nullptr;
        }
        sretSlot = entryBlockAbiStorage(carrier, node->typeKey, "abi.sret.slot");
        arguments.push_back(sretSlot);
    }
    std::vector<LLVMValueRef> sourceArguments;
    sourceArguments.reserve(node->children.size() - 1);
    LLVMValueRef assignedValue = nullptr;
    LLVMValueRef terminatedValue = nullptr;
    if (!collectCallArguments(node, argumentOverrides, sourceArguments, assignedValue, terminatedValue, error))
    {
        return nullptr;
    }
    if (terminatedValue != nullptr)
    {
        return terminatedValue;
    }
    std::vector<std::size_t> parameterToSource;
    if (!callArgumentOrder(node, sourceArguments.size(), parameterToSource, error))
    {
        return nullptr;
    }
    const auto* imported = found->second.mirFunction;
    for (std::size_t parameter = 0; parameter < parameterToSource.size(); ++parameter)
    {
        const auto source = parameterToSource[parameter];
        arguments.push_back(sourceArguments[source]);
        const auto mode =
            imported && parameter < imported->cppObjectSizeModes.size() ? imported->cppObjectSizeModes[parameter] : 0;
        if (mode)
        {
            auto* hidden = objectSizeForCallArgument(node, source + 1, mode, sourceArguments[source], error);
            if (!hidden)
            {
                return nullptr;
            }
            arguments.push_back(hidden);
        }
    }
    if (!clearCalleeDestroyedDropFlags(node, error))
    {
        return nullptr;
    }
    releaseTransferredArguments(node);
    LLVMValueRef call = buildPotentiallyThrowingCall(
        found->second.functionType, target, arguments.data(), static_cast<unsigned>(arguments.size()),
        node->typeKey == "builtin:void" || sretSlot != nullptr ? "" : "call", error);
    if (call == nullptr)
    {
        return nullptr;
    }
    if (!applyMustTail(node, call, error))
    {
        return nullptr;
    }
    applyExternalBoolAbi(context_, found->second.mirFunction,
                         [&](LLVMAttributeIndex index, LLVMAttributeRef attribute)
                         {
                             LLVMAddCallSiteAttribute(call, index, attribute);
                         });
    if (constructedDestination != nullptr)
    {
        return constructedDestination;
    }
    if (sretSlot != nullptr)
    {
        applySretAttributes(
            [&](LLVMAttributeIndex index, LLVMAttributeRef attribute)
            {
                LLVMAddCallSiteAttribute(call, index, attribute);
            },
            1U, node->typeKey);
        LLVMTypeRef carrier = llvmType(node->typeKey, error);
        return LLVMBuildLoad2(builder_, carrier, sretSlot, "abi.sret.load");
    }
    if (node->returnsAssignedValue)
    {
        if (assignedValue == nullptr)
        {
            return failValue(error, "setter assignment call lost its converted value");
        }
        return assignedValue;
    }
    return call;
}

bool OopLlvmImplementation::collectCallArguments(const frontend::ProjectOopMirNode* node,
                                                 const std::vector<LLVMValueRef>* argumentOverrides,
                                                 std::vector<LLVMValueRef>& sourceArguments,
                                                 LLVMValueRef& assignedValue, LLVMValueRef& terminatedValue,
                                                 std::string& error)
{
    if (argumentOverrides != nullptr && argumentOverrides->size() != node->children.size() - 1U)
    {
        failValue(error, "direct call argument override count does not match MIR operands");
        return false;
    }
    for (std::size_t index = 1; index < node->children.size(); ++index)
    {
        LLVMValueRef value = argumentOverrides != nullptr ? (*argumentOverrides)[index - 1U]
                                                          : lowerExpression(node->children[index].get(), error);
        if (value == nullptr)
        {
            return false;
        }
        if (terminated())
        {
            terminatedValue = value;
            return true;
        }
        if (node->returnsAssignedValue && index + 1U == node->children.size())
        {
            assignedValue = value;
        }
        value = wrapIndirectArgument(value, node->children[index]->typeKey, error);
        if (value == nullptr)
        {
            return false;
        }
        sourceArguments.push_back(value);
    }
    return true;
}

bool OopLlvmImplementation::ensureTypeInitialized(std::size_t typeOrdinal, std::string& error)
{
    const auto found = staticInitFunctions_.find(typeOrdinal);
    if (found == staticInitFunctions_.end())
    {
        return true;
    }
    if (currentFunction_ == nullptr)
    {
        return fail(error, "Stage 37 cannot emit a type-initialization guard without an active function");
    }
    if (buildPotentiallyThrowingCall(found->second.functionType, found->second.function, nullptr, 0, "", error) ==
            nullptr &&
        !error.empty())
    {
        return false;
    }
    return true;
}

// EN: T19-005. A C++ reference global or static member stores the address of its referent: the field's address is
//     that stored address, loaded once at each access, as Clang does.
// ES: T19-005. Una global o miembro static referencia C++ guarda la direccion de su referente: la direccion del campo
//     es esa direccion guardada, cargada una vez en cada acceso, como hace Clang.
LLVMValueRef OopLlvmImplementation::staticFieldAddress(const frontend::ProjectOopMirNode* node, std::string& error)
{
    LLVMValueRef storage = staticFieldStorageAddress(node, error);
    if (storage == nullptr || node == nullptr || !node->memberOrdinal.has_value())
    {
        return storage;
    }
    const auto infoFound = staticFieldInfo_.find(*node->memberOrdinal);
    if (infoFound == staticFieldInfo_.end() || infoFound->second == nullptr || !infoFound->second->isCppExternal ||
        !infoFound->second->cppReferenceStorage)
    {
        return storage;
    }
    const auto load = LLVMBuildLoad2(builder_, LLVMPointerTypeInContext(context_, 0), storage, "cpp.reference");
    if (load == nullptr)
    {
        return failValue(error, "C++ reference storage could not be loaded");
    }
    LLVMSetAlignment(load, 8);
    return load;
}

LLVMValueRef OopLlvmImplementation::staticFieldStorageAddress(const frontend::ProjectOopMirNode* node,
                                                              std::string& error)
{
    if (node == nullptr || !node->memberOrdinal.has_value())
    {
        return failValue(error, "Stage 37 static field MIR is missing its member ordinal");
    }
    const auto globalFound = staticFieldGlobals_.find(*node->memberOrdinal);
    const auto infoFound = staticFieldInfo_.find(*node->memberOrdinal);
    if (infoFound == staticFieldInfo_.end() || infoFound->second == nullptr)
    {
        return failValue(error, "Stage 37 static field has no declared MIR information");
    }
    const frontend::ProjectOopMirStaticField& field = *infoFound->second;
    // T19-041: also a C macro reached through its accessor. / Tambien una macro C alcanzada con su accesora.
    if ((field.isImported && !field.isConst) || field.cppMacroAccessor)
    {
        const auto accessorFound = staticFieldAccessorFunctions_.find(*node->memberOrdinal);
        if (accessorFound == staticFieldAccessorFunctions_.end())
        {
            return failValue(error, "Stage 37 imported static field has no declared accessor");
        }
        // EN: C2-07. A C value macro is evaluated into a stack slot of this function, never a shared static.
        // ES: C2-07. Una macro C de valor se evalua en un espacio de pila de esta funcion, nunca un static
        //     compartido.
        LLVMValueRef storage = nullptr;
        if (field.cppMacroAccessor && field.cppMacroValue)
        {
            LLVMTypeRef valueType = llvmType(field.typeKey, error);
            if (valueType == nullptr)
            {
                return nullptr;
            }
            storage = entryBlockAlloca(valueType, 16, "macro.value");
        }
        LLVMValueRef address =
            buildPotentiallyThrowingCall(accessorFound->second.functionType, accessorFound->second.function,
                                         storage ? &storage : nullptr, storage ? 1U : 0U, "static.address", error);
        if (address == nullptr && !error.empty())
        {
            return nullptr;
        }
        return address;
    }
    if (field.isCppExternal && field.cppTlsOnDemand)
    {
        // The Microsoft ABI has no dllimport thread_local; Clang rejects the declaration.
        // El ABI de Microsoft no tiene thread_local dllimport; Clang rechaza la declaracion.
        if (!field.cppThreadLocal || field.cppDllImport)
        {
            return failValue(error, "C++ on-demand TLS field is not a local thread_local");
        }
        bool created = false;
        const auto guard = cppTlsOnDemandGuardHelper(context_, module_, created);
        if (created)
        {
            applyFunctionAttribute(guard, "nounwind");
            applyFunctionAttribute(LLVMGetNamedFunction(module_, "__dyn_tls_on_demand_init"), "nounwind");
        }
        const auto guardType = LLVMFunctionType(LLVMVoidTypeInContext(context_), nullptr, 0, 0);
        LLVMBuildCall2(builder_, guardType, guard, nullptr, 0, "");
    }
    if (field.isCppExternal && field.cppThreadLocal && field.cppDllImport)
    {
        const auto ptr = LLVMPointerTypeInContext(context_, 0);
        LLVMTypeRef arguments[] = {ptr};
        const auto type = LLVMFunctionType(ptr, arguments, 1, 0);
        const auto helper = cppDllTlsAddressHelper(context_, module_);
        const auto collision =
            !field.cppTlsRuntimeIdentity.empty() &&
            std::any_of(mirModel_.staticFields().begin(), mirModel_.staticFields().end(),
                        [&](const auto& other)
                        {
                            return other.isCppExternal && other.cppThreadLocal && other.cppDllImport &&
                                   other.storageSymbol == field.storageSymbol && !other.cppTlsRuntimeIdentity.empty() &&
                                   other.cppTlsRuntimeIdentity != field.cppTlsRuntimeIdentity;
                        });
        LLVMValueRef exported = nullptr;
        if (collision)
        {
            const auto separator = field.cppTlsRuntimeIdentity.rfind(':');
            if (separator == std::string::npos || separator == 0)
            {
                return failValue(error, "C TLS DLL identity has no runtime name");
            }
            const bool sameNameCollision = std::any_of(
                mirModel_.staticFields().begin(), mirModel_.staticFields().end(),
                [&](const auto& other)
                {
                    return other.isCppExternal && other.cppThreadLocal && other.cppDllImport &&
                           other.storageSymbol == field.storageSymbol &&
                           other.cppTlsRuntimeIdentity != field.cppTlsRuntimeIdentity &&
                           interop::cppTlsSameDllName(field.cppTlsRuntimeIdentity, other.cppTlsRuntimeIdentity);
                });
            const auto libraryName = sameNameCollision ? interop::cppTlsDllAlias(field.cppTlsRuntimeIdentity)
                                                       : field.cppTlsRuntimeIdentity.substr(0, separator);
            if (libraryName.empty())
            {
                return failValue(error, "C TLS DLL identity has an invalid digest");
            }
            const auto library = cStringGlobal(libraryName, "tls_dll");
            const auto symbol = cStringGlobal(field.storageSymbol, "tls_symbol");
            if (!library || !symbol)
            {
                return failValue(error, "C TLS DLL identity strings are unavailable");
            }
            LLVMTypeRef exportArguments[] = {ptr, ptr};
            const auto exportType = LLVMFunctionType(ptr, exportArguments, 2, 0);
            LLVMValueRef exportValues[] = {library, symbol};
            exported = LLVMBuildCall2(builder_, exportType, cppDllTlsExportHelper(context_, module_), exportValues, 2,
                                      "cpp.dll.tls.export");
            exported = checkedReceiver(exported, error);
            if (!exported)
            {
                return nullptr;
            }
        }
        else
        {
            if (globalFound == staticFieldGlobals_.end())
            {
                return failValue(error, "C TLS DLL global was not declared");
            }
            exported = globalFound->second;
        }
        LLVMValueRef values[] = {exported};
        const auto address = LLVMBuildCall2(builder_, type, helper, values, 1, "cpp.dll.tls.address");
        return checkedReceiver(address, error);
    }
    if (globalFound == staticFieldGlobals_.end())
    {
        return failValue(error, "Stage 37 static field has no declared LLVM global");
    }
    if (!field.isConst && !field.isCppExternal && !ensureTypeInitialized(field.declaringTypeOrdinal, error))
    {
        return nullptr;
    }
    return globalFound->second;
}

// EN: Freeze (plan item 118): right before the call instruction, the hidden owner of each argument
//     handed to an `owned` parameter is cleared, so the callee owns it and the full-expression cleanup (or
//     an unwind out of the callee) finds the slot empty. Until here the slot destroys it if anything throws.
// ES: Congelamiento (elemento 118 del plan): justo antes de la instrucción de llamada se limpia el dueño
//     oculto de cada argumento entregado a un parámetro `owned`, así el llamado es el dueño y el cleanup de la
//     expresión completa (o un unwind desde el llamado) encuentra el slot vacío. Hasta aquí el slot lo destruye
//     si algo lanza.
void OopLlvmImplementation::releaseTransferredArguments(const frontend::ProjectOopMirNode* call)
{
    if (call == nullptr || terminated())
    {
        return;
    }
    LLVMValueRef null = LLVMConstNull(LLVMPointerTypeInContext(context_, 0));
    for (const auto& child : call->children)
    {
        if (child == nullptr || child->kind != frontend::ProjectOopMirNodeKind::OwnedTemporaryBorrow ||
            !child->booleanValue || !child->localOrdinal.has_value())
        {
            continue;
        }
        const auto storage = localStorage_.find(*child->localOrdinal);
        if (storage != localStorage_.end() && storage->second != nullptr)
        {
            LLVMBuildStore(builder_, null, storage->second);
        }
    }
}

LLVMValueRef OopLlvmImplementation::lowerDirectClosureCall(const frontend::ProjectOopMirNode* node, std::string& error)
{
    if (node->children.empty() || node->children.size() != node->argumentCount + 1)
    {
        return failValue(error, "generic closure call has invalid MIR children");
    }
    const auto found = functions_.find(node->calleeName);
    if (found == functions_.end())
    {
        return failValue(error, "generic closure target was not declared: " + node->calleeName);
    }

    LLVMValueRef delegateCell = lowerExpression(node->children.front().get(), error);
    if (delegateCell == nullptr)
    {
        return nullptr;
    }
    delegateCell = checkedReceiver(delegateCell, error);
    if (delegateCell == nullptr)
    {
        return nullptr;
    }
    LLVMTypeRef ptr = LLVMPointerTypeInContext(context_, 0);
    LLVMValueRef receiver = LLVMBuildLoad2(builder_, ptr, byteOffset(delegateCell, 8, "generic.closure.receiver.addr"),
                                           "generic.closure.receiver");
    receiver = checkedReceiver(receiver, error);
    if (receiver == nullptr)
    {
        return nullptr;
    }

    std::vector<LLVMValueRef> arguments;
    arguments.reserve(node->argumentCount + 2);
    arguments.push_back(receiver);
    LLVMValueRef sretSlot = nullptr;
    if (!node->referenceResult && isIndirectStructTypeKey(node->typeKey))
    {
        LLVMTypeRef carrier = llvmType(node->typeKey, error);
        if (carrier == nullptr)
        {
            return nullptr;
        }
        sretSlot = entryBlockAbiStorage(carrier, node->typeKey, "abi.sret.slot");
        arguments.push_back(sretSlot);
    }
    for (std::size_t index = 1; index < node->children.size(); ++index)
    {
        LLVMValueRef value = lowerExpression(node->children[index].get(), error);
        if (value == nullptr)
        {
            return nullptr;
        }
        if (terminated())
        {
            return value;
        }
        value = wrapIndirectArgument(value, node->children[index]->typeKey, error);
        if (value == nullptr)
        {
            return nullptr;
        }
        arguments.push_back(value);
    }
    releaseTransferredArguments(node);
    LLVMValueRef call = buildPotentiallyThrowingCall(
        found->second.functionType, found->second.function, arguments.data(), static_cast<unsigned>(arguments.size()),
        node->typeKey == "builtin:void" || sretSlot != nullptr ? "" : "generic.closure.call", error);
    if (call == nullptr)
    {
        return nullptr;
    }
    if (!applyMustTail(node, call, error))
    {
        return nullptr;
    }
    if (sretSlot != nullptr)
    {
        applySretAttributes(
            [&](LLVMAttributeIndex index, LLVMAttributeRef attribute)
            {
                LLVMAddCallSiteAttribute(call, index, attribute);
            },
            1U, node->typeKey);
        LLVMTypeRef carrier = llvmType(node->typeKey, error);
        if (carrier == nullptr)
        {
            return nullptr;
        }
        return LLVMBuildLoad2(builder_, carrier, sretSlot, "abi.sret.load");
    }
    return call;
}

LLVMValueRef OopLlvmImplementation::lowerStaticCall(const frontend::ProjectOopMirNode* node, std::string& error,
                                                    const std::vector<LLVMValueRef>* argumentOverrides)
{
    const auto found = functions_.find(node->calleeName);
    if (found == functions_.end())
    {
        return failValue(error, "Stage 37 static call target was not declared: " + node->calleeName);
    }

    const auto* imported = found->second.mirFunction;
    // X2-05: the drop flags of callee-destroyed temporaries are cleared after the arguments are evaluated
    //     (lowerExpressionFrame020DirectStaticCall). / Se apagan tras evaluar los argumentos.
    if (imported && !imported->cppCalleeDestroyedParameters.empty() && argumentOverrides == nullptr)
    {
        return failValue(error, "X2-05 call with by-value C++ parameter temporaries needs evaluated arguments: " +
                                    node->calleeName);
    }
    bool hasVariadicRecord = false;
    if (imported && imported->cppSysVCall && (imported->isVariadic || imported->cppVariadicBasePlan))
    {
        if (node->argumentTypeKeys.size() != node->children.size() ||
            (!node->argumentParameterOrdinals.empty() &&
             node->argumentParameterOrdinals.size() != node->children.size()))
        {
            return failValue(error, "sysv_abi variadic argument mapping is incomplete");
        }
        for (std::size_t i = 0; i < node->argumentTypeKeys.size(); ++i)
        {
            const auto& key = node->argumentTypeKeys[i];
            if (!key.starts_with("type:") || key.ends_with('*'))
            {
                continue;
            }
            const auto typeOrdinal = nameLookup_.typeOrdinalForIdentity(std::string_view(key).substr(5));
            const auto* type = typeOrdinal ? nameLookup_.cppImportedType(*typeOrdinal) : nullptr;
            const auto parameter = node->argumentParameterOrdinals.empty() ? i : node->argumentParameterOrdinals[i];
            // Optional imported enums already use this plan path for default promotions.
            if (parameter >= imported->parameterTypeKeys.size() || !type ||
                type->origin != frontend::CppImportedTypeOrigin::CppEnum)
            {
                hasVariadicRecord = true;
            }
        }
    }
    const bool recordResult = imported && imported->cppVariadicBasePlan && node->typeKey.starts_with("type:") &&
                              !node->typeKey.ends_with('*');
    if (recordResult)
    {
        hasVariadicRecord = true;
    }
    if (hasVariadicRecord)
    {
        using interop::abi_plan::Passing;
        using interop::abi_plan::TypeKind;
        const auto* plan = imported->isVariadic ? node->cppVariadicCallPlan.get() : imported->cppVariadicBasePlan.get();
        const auto count = node->children.size();
        if (!plan ||
            !interop::validateCppVariadicSysVCallPlan(*plan, imported->cAbiName, imported->parameterTypeKeys.size()) ||
            plan->arguments.size() != count || node->argumentTypeKeys.size() != count || node->referenceResult ||
            node->returnsAssignedValue || (argumentOverrides && argumentOverrides->size() != count))
        {
            return failValue(error, "sysv_abi variadic record call has an invalid or unsupported plan");
        }
        if (imported->cppVariadicBasePlan)
        {
            const auto& base = *imported->cppVariadicBasePlan;
            if (base.physicalParameters.size() > plan->physicalParameters.size() ||
                !interop::variadic_validation_detail::equalVariadicType(base.physicalReturn, plan->physicalReturn) ||
                base.returnSignExtend != plan->returnSignExtend || base.returnZeroExtend != plan->returnZeroExtend ||
                base.result.passing != plan->result.passing || base.result.alignment != plan->result.alignment)
            {
                return failValue(error, "sysv_abi variadic call does not match its base plan");
            }
            for (std::size_t i = 0; i < base.physicalParameters.size(); ++i)
            {
                const auto& a = base.physicalParameters[i];
                const auto& b = plan->physicalParameters[i];
                if (!interop::variadic_validation_detail::equalVariadicType(a.type, b.type) || a.byValue != b.byValue ||
                    a.alignment != b.alignment || a.signExtend != b.signExtend || a.zeroExtend != b.zeroExtend ||
                    a.structureReturn != b.structureReturn)
                {
                    return failValue(error, "sysv_abi variadic fixed parameter does not match its base plan");
                }
            }
        }
        const auto physicalType = [&](const interop::abi_plan::Type& type) -> LLVMTypeRef
        {
            switch (type.kind)
            {
            case TypeKind::Void:
                return LLVMVoidTypeInContext(context_);
            case TypeKind::Integer:
                return LLVMIntTypeInContext(context_, static_cast<unsigned>(type.widthOrCount));
            case TypeKind::Float:
                return LLVMFloatTypeInContext(context_);
            case TypeKind::Double:
                return LLVMDoubleTypeInContext(context_);
            case TypeKind::Pointer:
                return LLVMPointerTypeInContext(context_, 0);
            case TypeKind::Vector:
                return LLVMVectorType(LLVMFloatTypeInContext(context_), 2);
            default:
                return nullptr;
            }
        };
        const bool indirectResult = plan->result.passing == Passing::Indirect;
        LLVMTypeRef resultType = llvmType(node->typeKey, error);
        LLVMValueRef resultSlot = nullptr;
        unsigned resultAlignment = 0;
        const frontend::ProjectOopMirStructLayout* resultLayout = nullptr;
        if (recordResult)
        {
            resultLayout = findStructLayout(mirModel_, node->typeKey);
            if (!resultType || !resultLayout || resultLayout->alignment == 0 ||
                resultLayout->alignment > (1ULL << 29) ||
                (resultLayout->alignment & (resultLayout->alignment - 1)) != 0 ||
                (indirectResult && resultLayout->alignment != plan->result.alignment) ||
                (!indirectResult && plan->result.passing != Passing::Direct))
            {
                return failValue(error, "sysv_abi variadic record return layout does not match its plan");
            }
            resultAlignment = static_cast<unsigned>(resultLayout->alignment);
            resultSlot = entryBlockAlloca(resultType, resultAlignment, "sysv.vararg.result");
        }
        else if (indirectResult || !resultType || resultType != physicalType(plan->physicalReturn))
        {
            return failValue(error, "sysv_abi variadic record return type does not match its plan");
        }
        std::vector<std::size_t> order;
        if (!callArgumentOrder(node, count, order, error) || order.size() != count)
        {
            return nullptr;
        }
        std::vector<LLVMValueRef> evaluated;
        evaluated.reserve(count);
        for (std::size_t i = 0; i < count; ++i)
        {
            auto* value = argumentOverrides ? (*argumentOverrides)[i] : lowerExpression(node->children[i].get(), error);
            if (!value)
            {
                return nullptr;
            }
            if (terminated())
            {
                return value;
            }
            evaluated.push_back(value);
        }
        std::vector<LLVMValueRef> arguments;
        if (indirectResult)
        {
            arguments.push_back(resultSlot);
        }
        std::vector<std::pair<unsigned, LLVMTypeRef>> byValues;
        for (std::size_t i = 0; i < count; ++i)
        {
            if (order[i] >= count)
            {
                return failValue(error, "sysv_abi variadic argument order is invalid");
            }
            const auto source = order[i];
            const auto& logical = plan->arguments[i];
            const auto& key = node->argumentTypeKeys[source];
            const auto typeOrdinal = key.starts_with("type:") && !key.ends_with('*')
                                         ? nameLookup_.typeOrdinalForIdentity(std::string_view(key).substr(5))
                                         : std::nullopt;
            const auto* importedType = typeOrdinal ? nameLookup_.cppImportedType(*typeOrdinal) : nullptr;
            const bool record = key.starts_with("type:") && !key.ends_with('*') &&
                                !(importedType && importedType->origin == frontend::CppImportedTypeOrigin::CppEnum);
            if (!record)
            {
                if (logical.passing == Passing::Ignore)
                {
                    continue;
                }
                if ((logical.passing != Passing::Direct && logical.passing != Passing::Extend) ||
                    logical.physicalCount != 1 || logical.firstPhysical >= plan->physicalParameters.size())
                {
                    return failValue(error, "sysv_abi variadic scalar argument has an unsupported plan");
                }
                auto* expected = physicalType(plan->physicalParameters[logical.firstPhysical].type);
                if (!expected || LLVMTypeOf(evaluated[source]) != expected)
                {
                    return failValue(error, "sysv_abi variadic scalar argument type does not match its plan");
                }
                arguments.push_back(evaluated[source]);
                const auto mode = i < imported->cppObjectSizeModes.size() ? imported->cppObjectSizeModes[i] : 0;
                const bool hiddenSize = i < plan->objectSizeAfter.size() && plan->objectSizeAfter[i] != 0;
                if (hiddenSize != (mode != 0))
                {
                    return failValue(error, "sysv_abi variadic object size plan does not match declaration");
                }
                if (hiddenSize)
                {
                    auto* hidden = objectSizeForCallArgument(node, source, mode, evaluated[source], error);
                    if (!hidden)
                    {
                        return nullptr;
                    }
                    arguments.push_back(hidden);
                }
                continue;
            }
            const auto* layout = findStructLayout(mirModel_, key);
            auto* carrier = llvmType(key, error);
            if (!layout || !carrier || layout->alignment == 0 || layout->alignment > (1ULL << 29) ||
                (layout->alignment & (layout->alignment - 1)) != 0)
            {
                return failValue(error, "sysv_abi variadic record layout is unavailable");
            }
            const auto ordinal = nameLookup_.typeOrdinalForIdentity(std::string_view(key).substr(5));
            const auto* recordType = ordinal ? nameLookup_.cppImportedType(*ordinal) : nullptr;
            if (!recordType || recordType->isIncomplete || !recordType->deferredImportError.empty() ||
                !recordType->objectLayout ||
                (recordType->origin != frontend::CppImportedTypeOrigin::CStruct &&
                 recordType->origin != frontend::CppImportedTypeOrigin::CUnion &&
                 !(recordType->origin == frontend::CppImportedTypeOrigin::CppRecord && recordType->clangUsr &&
                   recordType->cppValueTraits && recordType->cppValueTraits->triviallyCopyable &&
                   recordType->cppValueTraits->standardLayout && recordType->cppValueTraits->trivialDestructor &&
                   !recordType->cppValueTraits->hasNonLiteralOrVolatileFieldsOrBases)) ||
                recordType->objectLayout->sizeBytes != layout->size ||
                recordType->objectLayout->alignmentBytes != layout->alignment)
            {
                return failValue(error, "sysv_abi variadic record provenance or layout is invalid");
            }
            if (LLVMTypeOf(evaluated[source]) != carrier)
            {
                return failValue(error, "sysv_abi variadic record carrier does not match its layout");
            }
            if (logical.passing == Passing::Ignore)
            {
                continue;
            }
            if (logical.passing == Passing::Indirect)
            {
                const auto& p = plan->physicalParameters[logical.firstPhysical];
                if (!p.byValue || p.alignment < layout->alignment)
                {
                    return failValue(error, "sysv_abi variadic record byval alignment is invalid");
                }
                auto* slot = entryBlockAlloca(carrier, static_cast<unsigned>(p.alignment), "sysv.vararg.byval");
                auto* store = LLVMBuildStore(builder_, evaluated[source], slot);
                LLVMSetAlignment(store, static_cast<unsigned>(p.alignment));
                byValues.emplace_back(static_cast<unsigned>(arguments.size()), carrier);
                arguments.push_back(slot);
                continue;
            }
            if (logical.passing != Passing::Direct || logical.physicalCount < 1 || logical.physicalCount > 2)
            {
                return failValue(error, "sysv_abi variadic record pieces are not supported");
            }
            auto* slot = entryBlockAlloca(carrier, static_cast<unsigned>(layout->alignment), "sysv.vararg.record");
            auto* store = LLVMBuildStore(builder_, evaluated[source], slot);
            LLVMSetAlignment(store, static_cast<unsigned>(layout->alignment));
            for (std::size_t piece = 0; piece < logical.physicalCount; ++piece)
            {
                const auto& p = plan->physicalParameters[logical.firstPhysical + piece].type;
                auto* type = physicalType(p);
                const std::uint64_t bytes = p.kind == TypeKind::Integer ? (p.widthOrCount + 7) / 8
                                            : p.kind == TypeKind::Float ? 4
                                            : (p.kind == TypeKind::Double || p.kind == TypeKind::Vector) ? 8
                                                                                                         : 0;
                const std::uint64_t offset = piece * 8;
                if (!type || bytes == 0 || offset > layout->size || bytes > layout->size - offset)
                {
                    return failValue(error, "sysv_abi variadic record piece exceeds its layout");
                }
                auto* address = slot;
                if (offset)
                {
                    auto* index = LLVMConstInt(LLVMInt64TypeInContext(context_), offset, 0);
                    address =
                        LLVMBuildGEP2(builder_, LLVMInt8TypeInContext(context_), slot, &index, 1, "sysv.vararg.second");
                }
                auto* value = LLVMBuildLoad2(builder_, type, address, "sysv.vararg.piece");
                LLVMSetAlignment(value, static_cast<unsigned>(layout->alignment < 8 ? layout->alignment : 8));
                arguments.push_back(value);
            }
        }
        if (arguments.size() != plan->physicalParameters.size())
        {
            return failValue(error, "sysv_abi variadic physical argument count does not match its plan");
        }
        releaseTransferredArguments(node);
        auto* call = buildPotentiallyThrowingCall(
            found->second.functionType, found->second.function, arguments.empty() ? nullptr : arguments.data(),
            static_cast<unsigned>(arguments.size()),
            indirectResult || node->typeKey == "builtin:void" ? "" : "sysv.vararg.call", error);
        if (!call)
        {
            return nullptr;
        }
        LLVMSetInstructionCallConv(call, LLVMX8664SysVCallConv);
        if (indirectResult)
        {
            applySretAttributes(
                [&](LLVMAttributeIndex index, LLVMAttributeRef attribute)
                {
                    LLVMAddCallSiteAttribute(call, index, attribute);
                },
                0, node->typeKey);
        }
        if (!imported->cppVariadicBasePlan)
        {
            applySysVIntegerExtension(
                context_, imported,
                [&](LLVMAttributeIndex index, LLVMAttributeRef attribute)
                {
                    LLVMAddCallSiteAttribute(call, index, attribute);
                },
                &nameLookup_);
            applyExternalBoolAbi(context_, imported,
                                 [&](LLVMAttributeIndex index, LLVMAttributeRef attribute)
                                 {
                                     LLVMAddCallSiteAttribute(call, index, attribute);
                                 });
        }
        else if (plan->returnSignExtend || plan->returnZeroExtend)
        {
            const std::string_view name = plan->returnSignExtend ? "signext" : "zeroext";
            const auto kind = llvm_api::LLVMGetEnumAttributeKindForName(name.data(), name.size());
            if (!kind)
            {
                return failValue(error, "sysv_abi variadic return extension is unavailable");
            }
            LLVMAddCallSiteAttribute(call, 0, llvm_api::LLVMCreateEnumAttribute(context_, kind, 0));
        }
        for (std::size_t i = 0; i < plan->physicalParameters.size(); ++i)
        {
            const auto& parameter = plan->physicalParameters[i];
            if (!parameter.signExtend && !parameter.zeroExtend)
            {
                continue;
            }
            const std::string_view name = parameter.signExtend ? "signext" : "zeroext";
            const auto kind = llvm_api::LLVMGetEnumAttributeKindForName(name.data(), name.size());
            if (!kind)
            {
                return failValue(error, "sysv_abi variadic argument extension is unavailable");
            }
            const auto attribute = llvm_api::LLVMCreateEnumAttribute(context_, kind, 0);
            if (!attribute)
            {
                return failValue(error, "sysv_abi variadic argument extension is unavailable");
            }
            LLVMAddCallSiteAttribute(call, static_cast<LLVMAttributeIndex>(i + 1), attribute);
        }
        for (const auto& [index, carrier] : byValues)
        {
            applySysVRecordByValue(context_, carrier, static_cast<unsigned>(plan->physicalParameters[index].alignment),
                                   index,
                                   [&](LLVMAttributeIndex ordinal, LLVMAttributeRef attribute)
                                   {
                                       LLVMAddCallSiteAttribute(call, ordinal, attribute);
                                   });
        }
        if (!applyMustTail(node, call, error))
        {
            return nullptr;
        }
        if (recordResult)
        {
            if (!indirectResult)
            {
                const auto& physical = plan->physicalReturn;
                const bool aggregate = physical.kind == TypeKind::Structure;
                const auto pieces = aggregate ? physical.elements.size() : 1U;
                if (!pieces || pieces > 2)
                {
                    return failValue(error, "sysv_abi variadic record return pieces are unsupported");
                }
                for (std::size_t i = 0; i < pieces; ++i)
                {
                    const auto& piece = aggregate ? physical.elements[i] : physical;
                    auto* type = physicalType(piece);
                    const std::uint64_t bytes = piece.kind == TypeKind::Integer ? (piece.widthOrCount + 7) / 8
                                                : piece.kind == TypeKind::Float ? 4
                                                : (piece.kind == TypeKind::Double || piece.kind == TypeKind::Vector)
                                                    ? 8
                                                    : 0;
                    const std::uint64_t offset = i * 8;
                    if (!type || !bytes || offset > resultLayout->size || bytes > resultLayout->size - offset)
                    {
                        return failValue(error, "sysv_abi variadic return piece exceeds its layout");
                    }
                    auto* address = resultSlot;
                    if (offset)
                    {
                        auto* index = LLVMConstInt(LLVMInt64TypeInContext(context_), offset, 0);
                        address = LLVMBuildGEP2(builder_, LLVMInt8TypeInContext(context_), resultSlot, &index, 1,
                                                "sysv.vararg.result.second");
                    }
                    auto* value = aggregate ? LLVMBuildExtractValue(builder_, call, static_cast<unsigned>(i),
                                                                    "sysv.vararg.result.piece")
                                            : call;
                    auto* store = LLVMBuildStore(builder_, value, address);
                    LLVMSetAlignment(store, resultAlignment < 8 ? resultAlignment : 8);
                }
            }
            auto* result = LLVMBuildLoad2(builder_, resultType, resultSlot, "sysv.vararg.result.value");
            LLVMSetAlignment(result, resultAlignment);
            return result;
        }
        return call;
    }
    const auto* regCallRecordLayout = findStructLayout(mirModel_, node->typeKey);
    // Records passed only directly as integers or indirectly; HIR reconciled them with the source.
    const bool regCallPlainRecordReturn =
        imported && imported->cppRegCall && imported->cppAbiPlan && regCallRecordLayout &&
        interop::abi_plan::isRegCallWin64NonExpandedRecordsReturningRecord(
            *imported->cppAbiPlan, imported->cAbiName, regCallRecordLayout->size, regCallRecordLayout->alignment);
    const bool regCallPlainRecords =
        regCallPlainRecordReturn ||
        (imported && imported->cppRegCall && imported->cppAbiPlan && !regCallRecordLayout &&
         interop::abi_plan::regCallPhysicalReturnMatchesKey(
             imported->cppAbiPlan->physicalReturn,
             frontend::cppEnumAbiScalarKey(&nameLookup_, node->typeKey).value_or(node->typeKey)) &&
         interop::abi_plan::isRegCallWin64NonExpandedRecordsReturningScalar(
             *imported->cppAbiPlan, imported->cAbiName,
             std::any_of(imported->parameterTypeKeys.begin(), imported->parameterTypeKeys.end(),
                         [&](const std::string& key)
                         {
                             return findStructLayout(mirModel_, key) != nullptr;
                         })));
    // T09-003: a reconciled enum result is read as its underlying integer by the gates below.
    const std::string regCallResultKey =
        regCallRecordLayout ? node->typeKey
                            : frontend::cppEnumAbiScalarKey(&nameLookup_, node->typeKey).value_or(node->typeKey);
    if (imported && imported->cppRegCall && imported->cppAbiPlan &&
        (regCallPlainRecords ||
         ((regCallResultKey == "builtin:int" || regCallResultKey == "builtin:uint") &&
          (interop::abi_plan::isRegCallWin64FloatRecordsReturningInt(*imported->cppAbiPlan, imported->cAbiName) ||
           interop::abi_plan::isRegCallWin64IndirectRecordsReturningInt(*imported->cppAbiPlan, imported->cAbiName))) ||
         (regCallResultKey == "builtin:bool" &&
          interop::abi_plan::isRegCallWin64FloatRecordsReturningBool(*imported->cppAbiPlan, imported->cAbiName)) ||
         (regCallResultKey.ends_with('*') &&
          interop::abi_plan::isRegCallWin64FloatRecordsReturningPointer(*imported->cppAbiPlan, imported->cAbiName)) ||
         ((regCallResultKey == "builtin:sbyte" || regCallResultKey == "builtin:byte" ||
           regCallResultKey == "builtin:short" || regCallResultKey == "builtin:ushort") &&
          interop::abi_plan::isRegCallWin64FloatRecordsReturningNarrowInteger(*imported->cppAbiPlan,
                                                                              imported->cAbiName)) ||
         ((regCallResultKey == "builtin:long" || regCallResultKey == "builtin:ulong") &&
          interop::abi_plan::isRegCallWin64FloatRecordsReturningInt64(*imported->cppAbiPlan, imported->cAbiName)) ||
         (regCallResultKey == "builtin:double" &&
          (interop::abi_plan::isRegCallWin64FloatRecordsReturningDouble(*imported->cppAbiPlan, imported->cAbiName) ||
           interop::abi_plan::isRegCallWin64IndirectRecordsReturningDouble(*imported->cppAbiPlan,
                                                                           imported->cAbiName))) ||
         (regCallResultKey == "builtin:float" &&
          interop::abi_plan::isRegCallWin64FloatRecordsReturningFloat(*imported->cppAbiPlan, imported->cAbiName)) ||
         (regCallResultKey == "builtin:void" &&
          (interop::abi_plan::isRegCallWin64FloatRecordsReturningVoid(*imported->cppAbiPlan, imported->cAbiName) ||
           interop::abi_plan::isRegCallWin64IndirectRecordsReturningVoid(*imported->cppAbiPlan, imported->cAbiName))) ||
         (regCallRecordLayout &&
          (interop::abi_plan::isRegCallWin64FloatRecordInterleaved(
               *imported->cppAbiPlan, imported->cAbiName, regCallRecordLayout->size, regCallRecordLayout->alignment) ||
           (interop::abi_plan::isRegCallWin64DoubleRecordInterleaved(
                *imported->cppAbiPlan, imported->cAbiName, regCallRecordLayout->size, regCallRecordLayout->alignment) ||
            interop::abi_plan::isRegCallWin64HomogeneousRecordReturn(*imported->cppAbiPlan, imported->cAbiName,
                                                                     regCallRecordLayout->size,
                                                                     regCallRecordLayout->alignment)) ||
           interop::abi_plan::isRegCallWin64FloatRecordsReturningCompactRecord(
               *imported->cppAbiPlan, imported->cAbiName, regCallRecordLayout->size, regCallRecordLayout->alignment) ||
           interop::abi_plan::isRegCallWin64FloatRecordsReturningIndirectRecord(
               *imported->cppAbiPlan, imported->cAbiName, regCallRecordLayout->size, regCallRecordLayout->alignment)))))
    {
        const auto logicalCount = imported->cppAbiPlan->logicalParameters.size();
        if (node->children.size() != logicalCount || node->referenceResult || node->returnsAssignedValue ||
            (argumentOverrides && argumentOverrides->size() != logicalCount))
        {
            return failValue(error, "regcall expanded record has an unexpected argument contract");
        }
        std::vector<std::size_t> parameterToSource;
        if (!callArgumentOrder(node, logicalCount, parameterToSource, error) ||
            parameterToSource.size() != logicalCount)
        {
            return nullptr;
        }
        std::vector<LLVMValueRef> logical(logicalCount);
        for (std::size_t source = 0; source < logicalCount; ++source)
        {
            const auto it = std::find(parameterToSource.begin(), parameterToSource.end(), source);
            if (it == parameterToSource.end())
            {
                return failValue(error, "regcall argument mapping is invalid");
            }
            const auto parameter = static_cast<std::size_t>(it - parameterToSource.begin());
            const auto& sourceKey = node->children[source]->typeKey;
            // T09-003: HIR reconciled each C enum with Clang's type; it travels as its underlying integer.
            const std::string actual = findStructLayout(mirModel_, sourceKey)
                                           ? sourceKey
                                           : frontend::cppEnumAbiScalarKey(&nameLookup_, sourceKey).value_or(sourceKey);
            const auto& logicalPlan = imported->cppAbiPlan->logicalParameters[parameter];
            const auto& physicalPlan = imported->cppAbiPlan->physicalParameters[logicalPlan.firstPhysical];
            const auto& type = physicalPlan.type;
            const auto* directRecordLayout = findStructLayout(mirModel_, actual);
            const bool compatible =
                imported->cppAbiPlan->logicalParameters[parameter].passing == interop::abi_plan::Passing::Expand
                    ? parameter < imported->parameterTypeKeys.size() && actual == imported->parameterTypeKeys[parameter]
                : directRecordLayout
                    ? parameter < imported->parameterTypeKeys.size() &&
                          actual == imported->parameterTypeKeys[parameter] && directRecordLayout->alignment &&
                          directRecordLayout->alignment <= directRecordLayout->size &&
                          (logicalPlan.passing == interop::abi_plan::Passing::Indirect
                               ? type.kind == interop::abi_plan::TypeKind::Pointer &&
                                     physicalPlan.alignment == directRecordLayout->alignment
                               : (directRecordLayout->size == 1 || directRecordLayout->size == 2 ||
                                  directRecordLayout->size == 4 || directRecordLayout->size == 8) &&
                                     type.kind == interop::abi_plan::TypeKind::Integer &&
                                     type.widthOrCount == directRecordLayout->size * 8)
                : type.kind == interop::abi_plan::TypeKind::Float   ? actual == "builtin:float"
                : type.kind == interop::abi_plan::TypeKind::Double  ? actual == "builtin:double"
                : type.kind == interop::abi_plan::TypeKind::Pointer ? actual.ends_with('*')
                : type.widthOrCount == 1                            ? actual == "builtin:bool"
                : type.widthOrCount == 8  ? (actual == "builtin:sbyte" || actual == "builtin:byte")
                : type.widthOrCount == 16 ? (actual == "builtin:short" || actual == "builtin:ushort")
                : type.widthOrCount == 64 ? (actual == "builtin:long" || actual == "builtin:ulong")
                                          : (actual == "builtin:int" || actual == "builtin:uint");
            if (logical[parameter] || !compatible)
            {
                return failValue(error, "regcall argument type is invalid");
            }
            logical[parameter] =
                argumentOverrides ? (*argumentOverrides)[source] : lowerExpression(node->children[source].get(), error);
            if (!logical[parameter])
            {
                return nullptr;
            }
            if (terminated())
            {
                return logical[parameter];
            }
        }
        LLVMTypeRef carrier =
            node->typeKey == "builtin:void" ? LLVMVoidTypeInContext(context_) : llvmType(node->typeKey, error);
        if (!carrier)
        {
            return nullptr;
        }
        std::vector<LLVMValueRef> arguments;
        const bool indirectReturn =
            regCallRecordLayout && (interop::abi_plan::isRegCallWin64FloatRecordsReturningIndirectRecord(
                                        *imported->cppAbiPlan, imported->cAbiName, regCallRecordLayout->size,
                                        regCallRecordLayout->alignment) ||
                                    (regCallPlainRecordReturn &&
                                     imported->cppAbiPlan->physicalReturn.kind == interop::abi_plan::TypeKind::Void));
        LLVMValueRef resultSlot = nullptr;
        if (indirectReturn)
        {
            resultSlot =
                entryBlockAlloca(carrier, static_cast<unsigned>(regCallRecordLayout->alignment), "regcall.record.sret");
            arguments.push_back(resultSlot);
        }
        for (std::size_t record = 0; record < logicalCount; ++record)
        {
            if (imported->cppAbiPlan->logicalParameters[record].passing != interop::abi_plan::Passing::Expand)
            {
                const auto* layout = findStructLayout(mirModel_, imported->parameterTypeKeys[record]);
                if (layout)
                {
                    LLVMTypeRef argumentCarrier = llvmType(imported->parameterTypeKeys[record], error);
                    if (!argumentCarrier)
                    {
                        return nullptr;
                    }
                    LLVMValueRef slot =
                        entryBlockAlloca(argumentCarrier, layout->alignment, "regcall.direct.record.arg");
                    LLVMValueRef store = LLVMBuildStore(builder_, logical[record], slot);
                    LLVMSetAlignment(store, layout->alignment);
                    if (imported->cppAbiPlan->logicalParameters[record].passing == interop::abi_plan::Passing::Indirect)
                    {
                        arguments.push_back(slot);
                    }
                    else
                    {
                        LLVMValueRef bits = LLVMBuildLoad2(
                            builder_, LLVMIntTypeInContext(context_, static_cast<unsigned>(layout->size * 8)), slot,
                            "regcall.direct.record.bits");
                        LLVMSetAlignment(bits, layout->alignment);
                        arguments.push_back(bits);
                    }
                }
                else
                {
                    arguments.push_back(logical[record]);
                }
                continue;
            }
            LLVMTypeRef argumentCarrier = llvmType(imported->parameterTypeKeys[record], error);
            if (!argumentCarrier)
            {
                return nullptr;
            }
            const auto& expanded = imported->cppAbiPlan->logicalParameters[record];
            const bool wide = imported->cppAbiPlan->physicalParameters[expanded.firstPhysical].type.kind ==
                              interop::abi_plan::TypeKind::Double;
            const unsigned pieceAlignment = wide ? 8 : 4;
            LLVMTypeRef partType = wide ? LLVMDoubleTypeInContext(context_) : LLVMFloatTypeInContext(context_);
            LLVMValueRef slot = entryBlockAlloca(argumentCarrier, pieceAlignment, "regcall.record.arg");
            LLVMValueRef store = LLVMBuildStore(builder_, logical[record], slot);
            LLVMSetAlignment(store, pieceAlignment);
            for (const auto offset : imported->cppAbiPlan->logicalParameters[record].expandedOffsets)
            {
                LLVMValueRef address = offset ? byteOffset(slot, offset, "regcall.record.part.addr") : slot;
                LLVMValueRef part = LLVMBuildLoad2(builder_, partType, address, "regcall.record.part");
                LLVMSetAlignment(part, pieceAlignment);
                arguments.push_back(part);
            }
        }
        releaseTransferredArguments(node);
        LLVMValueRef call = buildPotentiallyThrowingCall(
            found->second.functionType, found->second.function, arguments.data(),
            static_cast<unsigned>(arguments.size()),
            node->typeKey == "builtin:void" || indirectReturn ? "" : "regcall.record.call", error);
        if (!call)
        {
            return nullptr;
        }
        LLVMSetInstructionCallConv(call, LLVMX86RegCallCallConv);
        if (indirectReturn)
        {
            applySretAttributes(
                [&](LLVMAttributeIndex index, LLVMAttributeRef attribute)
                {
                    LLVMAddCallSiteAttribute(call, index, attribute);
                },
                0U, node->typeKey);
        }
        if (imported->cppAbiPlan->returnZeroExtend)
        {
            applyBoolZeroExtension(context_, 0,
                                   [&](LLVMAttributeIndex index, LLVMAttributeRef attribute)
                                   {
                                       LLVMAddCallSiteAttribute(call, index, attribute);
                                   });
        }
        for (std::size_t i = 0; i < imported->cppAbiPlan->physicalParameters.size(); ++i)
        {
            if (imported->cppAbiPlan->physicalParameters[i].zeroExtend)
            {
                applyBoolZeroExtension(context_, static_cast<unsigned>(i + 1),
                                       [&](LLVMAttributeIndex index, LLVMAttributeRef attribute)
                                       {
                                           LLVMAddCallSiteAttribute(call, index, attribute);
                                       });
            }
        }
        if (!applyMustTail(node, call, error))
        {
            return nullptr;
        }
        if (indirectReturn)
        {
            LLVMValueRef result = LLVMBuildLoad2(builder_, carrier, resultSlot, "regcall.record.sret.value");
            LLVMSetAlignment(result, static_cast<unsigned>(regCallRecordLayout->alignment));
            return result;
        }
        if (node->typeKey == "builtin:int" || node->typeKey == "builtin:uint" || node->typeKey == "builtin:bool" ||
            node->typeKey == "builtin:sbyte" || node->typeKey == "builtin:byte" || node->typeKey == "builtin:short" ||
            node->typeKey == "builtin:ushort" || node->typeKey.ends_with('*') || node->typeKey == "builtin:long" ||
            node->typeKey == "builtin:ulong" || node->typeKey == "builtin:double" || node->typeKey == "builtin:float" ||
            node->typeKey == "builtin:void" || frontend::cppEnumAbiScalarKey(&nameLookup_, node->typeKey))
        {
            return call;
        }
        if (!regCallRecordLayout)
        {
            return failValue(error, "regcall record result has no layout");
        }
        const unsigned resultAlignment = static_cast<unsigned>(regCallRecordLayout->alignment);
        resultSlot = entryBlockAlloca(carrier, resultAlignment, "regcall.record.result");
        LLVMValueRef resultStore = LLVMBuildStore(builder_, call, resultSlot);
        LLVMSetAlignment(resultStore, resultAlignment);
        LLVMValueRef result = LLVMBuildLoad2(builder_, carrier, resultSlot, "regcall.record.value");
        LLVMSetAlignment(result, resultAlignment);
        return result;
    }
    // EN: T19-028. A Swift import with records by value: each record argument is stored to a slot and passed as
    //     its plan says (its pieces at their offsets, the slot's address, or one integer), and a record result is
    //     rebuilt from the returned struct of pieces, the sret slot or the integer.
    // ES: T19-028. Una importacion Swift con records por valor: cada record argumento se guarda en una ranura y se
    //     pasa como dice su plan (sus piezas en sus offsets, la direccion de la ranura o un entero), y un record
    //     resultado se reconstruye del struct de piezas devuelto, de la ranura sret o del entero.
    if (imported && imported->cppAbiPlan && !imported->isVariadic && usesSwiftRecordPlan(*imported->cppAbiPlan))
    {
        using interop::abi_plan::Passing;
        const auto& plan = *imported->cppAbiPlan;
        const auto count = plan.logicalParameters.size();
        if (node->children.size() != count || node->referenceResult || node->returnsAssignedValue ||
            imported->parameterTypeKeys.size() != count || (argumentOverrides && argumentOverrides->size() != count))
        {
            return failValue(error, "Swift record call has an unexpected argument contract");
        }
        std::vector<std::size_t> parameterToSource;
        if (!callArgumentOrder(node, count, parameterToSource, error))
        {
            return nullptr;
        }
        if (parameterToSource.size() != count)
        {
            return failValue(error, "Swift record argument mapping is invalid");
        }
        std::vector<LLVMValueRef> values;
        for (std::size_t index = 0; index < count; ++index)
        {
            LLVMValueRef value =
                argumentOverrides ? (*argumentOverrides)[index] : lowerExpression(node->children[index].get(), error);
            if (!value)
            {
                return nullptr;
            }
            if (terminated())
            {
                return value;
            }
            values.push_back(value);
        }
        const auto* resultLayout = findStructLayout(mirModel_, node->typeKey);
        LLVMTypeRef carrier =
            node->typeKey == "builtin:void" ? LLVMVoidTypeInContext(context_) : llvmType(node->typeKey, error);
        if (!carrier)
        {
            return nullptr;
        }
        std::vector<LLVMValueRef> arguments;
        LLVMValueRef resultSlot = nullptr;
        if (plan.logicalReturn.passing == Passing::Indirect)
        {
            if (!resultLayout)
            {
                return failValue(error, "Swift record result has no layout");
            }
            resultSlot = entryBlockAlloca(carrier, static_cast<unsigned>(resultLayout->alignment), "swift.sret");
            arguments.push_back(resultSlot);
        }
        for (std::size_t parameter = 0; parameter < count; ++parameter)
        {
            const auto source = parameterToSource[parameter];
            if (source >= count)
            {
                return failValue(error, "Swift record argument mapping is invalid");
            }
            const auto& logical = plan.logicalParameters[parameter];
            const auto* layout = findStructLayout(mirModel_, imported->parameterTypeKeys[parameter]);
            const bool recordValue =
                layout && (logical.passing == Passing::Expand || logical.passing == Passing::Indirect ||
                           (logical.passing == Passing::Direct &&
                            !frontend::cppEnumAbiScalarKey(&nameLookup_, imported->parameterTypeKeys[parameter])));
            if (!recordValue)
            {
                arguments.push_back(values[source]);
                continue;
            }
            LLVMTypeRef argumentCarrier = llvmType(imported->parameterTypeKeys[parameter], error);
            if (!argumentCarrier)
            {
                return nullptr;
            }
            LLVMValueRef slot =
                entryBlockAlloca(argumentCarrier, static_cast<unsigned>(layout->alignment), "swift.record.arg");
            LLVMValueRef store = LLVMBuildStore(builder_, values[source], slot);
            LLVMSetAlignment(store, static_cast<unsigned>(layout->alignment));
            if (logical.passing == Passing::Indirect)
            {
                arguments.push_back(slot);
                continue;
            }
            const std::size_t pieces = logical.passing == Passing::Expand ? logical.physicalCount : 1;
            for (std::size_t piece = 0; piece < pieces; ++piece)
            {
                const auto offset = logical.passing == Passing::Expand ? logical.expandedOffsets[piece] : 0;
                LLVMTypeRef pieceType =
                    swiftPlanLlvmType(context_, plan.physicalParameters[logical.firstPhysical + piece].type);
                if (!pieceType)
                {
                    return failValue(error, "Swift record piece is not represented");
                }
                LLVMValueRef address = offset ? byteOffset(slot, offset, "swift.record.piece.addr") : slot;
                LLVMValueRef load = LLVMBuildLoad2(builder_, pieceType, address, "swift.record.piece");
                LLVMSetAlignment(load, 1);
                arguments.push_back(load);
            }
        }
        releaseTransferredArguments(node);
        const bool voidCall = plan.physicalReturn.kind == interop::abi_plan::TypeKind::Void;
        LLVMValueRef call = buildPotentiallyThrowingCall(
            found->second.functionType, found->second.function, arguments.empty() ? nullptr : arguments.data(),
            static_cast<unsigned>(arguments.size()), voidCall ? "" : "swift.call", error);
        if (!call)
        {
            return nullptr;
        }
        LLVMSetInstructionCallConv(call, plan.callingConvention);
        if (plan.returnZeroExtend)
        {
            applyBoolZeroExtension(context_, 0,
                                   [&](LLVMAttributeIndex index, LLVMAttributeRef attribute)
                                   {
                                       LLVMAddCallSiteAttribute(call, index, attribute);
                                   });
        }
        for (std::size_t i = 0; i < plan.physicalParameters.size(); ++i)
        {
            if (plan.physicalParameters[i].zeroExtend)
            {
                applyBoolZeroExtension(context_, static_cast<unsigned>(i + 1),
                                       [&](LLVMAttributeIndex index, LLVMAttributeRef attribute)
                                       {
                                           LLVMAddCallSiteAttribute(call, index, attribute);
                                       });
            }
        }
        if (resultSlot)
        {
            LLVMValueRef result = LLVMBuildLoad2(builder_, carrier, resultSlot, "swift.sret.value");
            LLVMSetAlignment(result, static_cast<unsigned>(resultLayout->alignment));
            return result;
        }
        if (!resultLayout || frontend::cppEnumAbiScalarKey(&nameLookup_, node->typeKey))
        {
            return call;
        }
        const unsigned alignment = static_cast<unsigned>(resultLayout->alignment);
        LLVMValueRef slot = entryBlockAlloca(carrier, alignment, "swift.record.result");
        if (plan.logicalReturn.passing == Passing::Expand &&
            plan.physicalReturn.kind == interop::abi_plan::TypeKind::Structure)
        {
            for (std::size_t piece = 0; piece < plan.logicalReturn.expandedOffsets.size(); ++piece)
            {
                const auto offset = plan.logicalReturn.expandedOffsets[piece];
                LLVMValueRef value =
                    LLVMBuildExtractValue(builder_, call, static_cast<unsigned>(piece), "swift.result.piece");
                LLVMValueRef address = offset ? byteOffset(slot, offset, "swift.result.piece.addr") : slot;
                LLVMValueRef store = LLVMBuildStore(builder_, value, address);
                LLVMSetAlignment(store, 1);
            }
        }
        else
        {
            // A bare piece (at its offset) or one integer. / Una pieza suelta (en su offset) o un entero.
            const auto offset =
                plan.logicalReturn.passing == Passing::Expand && !plan.logicalReturn.expandedOffsets.empty()
                    ? plan.logicalReturn.expandedOffsets.front()
                    : 0;
            LLVMValueRef address = offset ? byteOffset(slot, offset, "swift.result.piece.addr") : slot;
            LLVMValueRef store = LLVMBuildStore(builder_, call, address);
            LLVMSetAlignment(store, 1);
        }
        LLVMValueRef result = LLVMBuildLoad2(builder_, carrier, slot, "swift.record.value");
        LLVMSetAlignment(result, alignment);
        return result;
    }
    if (imported && imported->cppSysVCall && imported->cppAbiPlan &&
        interop::abi_plan::isSysVSmallRecordsRoundTrip(*imported->cppAbiPlan, imported->cAbiName))
    {
        const auto count = imported->cppAbiPlan->logicalParameters.size();
        if (node->children.size() != count || node->referenceResult || node->returnsAssignedValue ||
            (argumentOverrides && argumentOverrides->size() != count))
        {
            return failValue(error, "SysV multiple-record call has an unexpected argument contract");
        }
        LLVMTypeRef carrier = llvmType(node->typeKey, error);
        if (!carrier)
        {
            return nullptr;
        }
        const unsigned alignment = structAlignmentFor(node->typeKey);
        if (alignment == 0)
        {
            return failValue(error, "SysV record has no alignment");
        }
        std::vector<std::size_t> parameterToSource;
        if (!callArgumentOrder(node, count, parameterToSource, error))
        {
            return nullptr;
        }
        if (parameterToSource.size() != count)
        {
            return failValue(error, "SysV record argument mapping is invalid");
        }
        std::vector<std::size_t> sourceToParameter(count, count);
        for (std::size_t parameter = 0; parameter < count; ++parameter)
        {
            const auto source = parameterToSource[parameter];
            if (source >= count || sourceToParameter[source] != count)
            {
                return failValue(error, "SysV record argument mapping is invalid");
            }
            sourceToParameter[source] = parameter;
        }
        std::vector<LLVMValueRef> sourceArguments;
        for (std::size_t index = 0; index < count; ++index)
        {
            LLVMValueRef value =
                argumentOverrides ? (*argumentOverrides)[index] : lowerExpression(node->children[index].get(), error);
            if (!value)
            {
                return nullptr;
            }
            if (terminated())
            {
                return value;
            }
            const auto& typeKey = node->children[index]->typeKey;
            if (typeKey == "builtin:int*" &&
                imported->cppAbiPlan->physicalParameters[sourceToParameter[index]].type.kind ==
                    interop::abi_plan::TypeKind::Pointer)
            {
                sourceArguments.push_back(value);
                continue;
            }
            if ((typeKey == "builtin:float" &&
                 imported->cppAbiPlan->physicalParameters[sourceToParameter[index]].type.kind ==
                     interop::abi_plan::TypeKind::Float) ||
                (typeKey == "builtin:double" &&
                 imported->cppAbiPlan->physicalParameters[sourceToParameter[index]].type.kind ==
                     interop::abi_plan::TypeKind::Double))
            {
                sourceArguments.push_back(value);
                continue;
            }
            if (typeKey == "builtin:int" || typeKey == "builtin:uint" || typeKey == "builtin:long" ||
                typeKey == "builtin:ulong")
            {
                const auto width = imported->cppAbiPlan->physicalParameters[sourceToParameter[index]].type.widthOrCount;
                if (width != (typeKey == "builtin:int" || typeKey == "builtin:uint" ? 32U : 64U))
                {
                    return failValue(error, "SysV scalar argument has an unexpected physical type");
                }
                sourceArguments.push_back(value);
                continue;
            }
            LLVMTypeRef argumentCarrier = llvmType(typeKey, error);
            if (!argumentCarrier)
            {
                return nullptr;
            }
            const unsigned argumentAlignment = structAlignmentFor(typeKey);
            if (argumentAlignment == 0)
            {
                return failValue(error, "SysV record argument has no alignment");
            }
            LLVMTypeRef argumentInteger = LLVMIntTypeInContext(
                context_, static_cast<unsigned>(
                              imported->cppAbiPlan->physicalParameters[sourceToParameter[index]].type.widthOrCount));
            LLVMValueRef slot = entryBlockAlloca(argumentCarrier, argumentAlignment, "sysv.records.arg");
            LLVMValueRef store = LLVMBuildStore(builder_, value, slot);
            LLVMSetAlignment(store, argumentAlignment);
            LLVMValueRef piece = LLVMBuildLoad2(builder_, argumentInteger, slot, "sysv.records.piece");
            LLVMSetAlignment(piece, argumentAlignment);
            sourceArguments.push_back(piece);
        }
        std::vector<LLVMValueRef> arguments;
        arguments.reserve(count);
        for (const auto source : parameterToSource)
        {
            arguments.push_back(sourceArguments[source]);
        }
        releaseTransferredArguments(node);
        LLVMValueRef call =
            buildPotentiallyThrowingCall(found->second.functionType, found->second.function, arguments.data(),
                                         static_cast<unsigned>(arguments.size()), "sysv.records.call", error);
        if (!call)
        {
            return nullptr;
        }
        LLVMSetInstructionCallConv(call, LLVMX8664SysVCallConv);
        if (!applyMustTail(node, call, error))
        {
            return nullptr;
        }
        LLVMValueRef resultSlot = entryBlockAlloca(carrier, alignment, "sysv.records.result");
        LLVMValueRef resultStore = LLVMBuildStore(builder_, call, resultSlot);
        LLVMSetAlignment(resultStore, alignment);
        LLVMValueRef result = LLVMBuildLoad2(builder_, carrier, resultSlot, "sysv.records.value");
        LLVMSetAlignment(result, alignment);
        return result;
    }
    if (imported && imported->cppSysVCall && imported->cppAbiPlan &&
        (interop::abi_plan::isSysVIndirectRecordWithArguments(*imported->cppAbiPlan, imported->cAbiName) ||
         (imported->cppSysVRecordArguments &&
          (interop::abi_plan::isSysVScalarReturnWithRecordArguments(*imported->cppAbiPlan, imported->cAbiName) ||
           interop::abi_plan::isSysVDirectPairReturnWithArguments(*imported->cppAbiPlan, imported->cAbiName) ||
           (imported->cppSysVDirectRecordReturn &&
            interop::abi_plan::isSysVDirectSingleReturnWithArguments(*imported->cppAbiPlan, imported->cAbiName))))))
    {
        const bool indirectReturn =
            interop::abi_plan::isSysVIndirectRecordWithArguments(*imported->cppAbiPlan, imported->cAbiName);
        const bool directPairReturn =
            interop::abi_plan::isSysVDirectPairReturnWithArguments(*imported->cppAbiPlan, imported->cAbiName);
        const bool directSingleReturn =
            imported->cppSysVDirectRecordReturn &&
            interop::abi_plan::isSysVDirectSingleReturnWithArguments(*imported->cppAbiPlan, imported->cAbiName);
        const auto count = imported->cppAbiPlan->logicalParameters.size();
        if (node->children.size() != count || node->referenceResult || node->returnsAssignedValue ||
            (argumentOverrides && argumentOverrides->size() != count))
        {
            return failValue(error, "SysV indirect record call has an unexpected argument contract");
        }
        std::vector<std::size_t> order;
        if (!callArgumentOrder(node, count, order, error))
        {
            return nullptr;
        }
        if (order.size() != count)
        {
            return failValue(error, "SysV indirect argument mapping is invalid");
        }
        std::vector<bool> seen(count, false);
        for (const auto index : order)
        {
            if (index >= count || seen[index])
            {
                return failValue(error, "SysV indirect argument mapping is invalid");
            }
            seen[index] = true;
        }
        std::vector<LLVMValueRef> sourceArguments;
        for (std::size_t i = 0; i < count; ++i)
        {
            LLVMValueRef value =
                argumentOverrides ? (*argumentOverrides)[i] : lowerExpression(node->children[i].get(), error);
            if (!value)
            {
                return nullptr;
            }
            if (terminated())
            {
                return value;
            }
            sourceArguments.push_back(value);
        }
        LLVMTypeRef carrier = nullptr;
        unsigned alignment = 0;
        LLVMValueRef resultSlot = nullptr;
        std::vector<LLVMValueRef> arguments;
        if (indirectReturn || directPairReturn || directSingleReturn)
        {
            carrier = llvmType(node->typeKey, error);
            if (!carrier)
            {
                return nullptr;
            }
            alignment = structAlignmentFor(node->typeKey);
            if (alignment == 0 || (indirectReturn && alignment != imported->cppAbiPlan->logicalReturn.alignment))
            {
                return failValue(error, "SysV indirect record has an unexpected alignment");
            }
            if (indirectReturn)
            {
                resultSlot = entryBlockAlloca(carrier, alignment, "sysv.indirect.mixed.result");
                arguments.push_back(resultSlot);
            }
        }
        for (std::size_t i = 0; i < count; ++i)
        {
            const auto& logical = imported->cppAbiPlan->logicalParameters[i];
            if (logical.passing != interop::abi_plan::Passing::Indirect)
            {
                const auto& argumentKey = node->children[order[i]]->typeKey;
                const auto& physical = imported->cppAbiPlan->physicalParameters[logical.firstPhysical].type;
                if (logical.physicalCount == 2)
                {
                    if (i >= imported->parameterTypeKeys.size() || argumentKey != imported->parameterTypeKeys[i])
                    {
                        return failValue(error, "SysV direct pair argument type is invalid");
                    }
                    LLVMTypeRef argumentCarrier = llvmType(argumentKey, error);
                    if (!argumentCarrier)
                    {
                        return nullptr;
                    }
                    const unsigned argumentAlignment = structAlignmentFor(argumentKey);
                    if (argumentAlignment == 0)
                    {
                        return failValue(error, "SysV direct pair argument has no alignment");
                    }
                    const unsigned pieceAlignment = argumentAlignment < 8 ? argumentAlignment : 8;
                    LLVMValueRef slot =
                        entryBlockAlloca(argumentCarrier, argumentAlignment, "sysv.indirect.mixed.pair");
                    LLVMValueRef store = LLVMBuildStore(builder_, sourceArguments[order[i]], slot);
                    LLVMSetAlignment(store, argumentAlignment);
                    LLVMTypeRef i64 = LLVMInt64TypeInContext(context_);
                    LLVMTypeRef i8 = LLVMInt8TypeInContext(context_);
                    LLVMValueRef offset = LLVMConstInt(i64, 8, 0);
                    LLVMValueRef secondAddress =
                        LLVMBuildGEP2(builder_, i8, slot, &offset, 1, "sysv.indirect.mixed.pair.second.addr");
                    const auto pieceType = [&](const interop::abi_plan::Type& piece)
                    {
                        return piece.kind == interop::abi_plan::TypeKind::Double  ? LLVMDoubleTypeInContext(context_)
                               : piece.kind == interop::abi_plan::TypeKind::Float ? LLVMFloatTypeInContext(context_)
                               : piece.kind == interop::abi_plan::TypeKind::Vector
                                   ? LLVMVectorType(LLVMFloatTypeInContext(context_), 2)
                                   : LLVMIntTypeInContext(context_, static_cast<unsigned>(piece.widthOrCount));
                    };
                    LLVMTypeRef firstType = pieceType(physical);
                    LLVMTypeRef secondType =
                        pieceType(imported->cppAbiPlan->physicalParameters[logical.firstPhysical + 1].type);
                    LLVMValueRef firstPiece =
                        LLVMBuildLoad2(builder_, firstType, slot, "sysv.indirect.mixed.pair.first");
                    LLVMValueRef secondPiece =
                        LLVMBuildLoad2(builder_, secondType, secondAddress, "sysv.indirect.mixed.pair.second");
                    LLVMSetAlignment(firstPiece, pieceAlignment);
                    LLVMSetAlignment(secondPiece, pieceAlignment);
                    arguments.push_back(firstPiece);
                    arguments.push_back(secondPiece);
                    continue;
                }
                const bool scalarInteger = argumentKey == "builtin:int" || argumentKey == "builtin:uint" ||
                                           argumentKey == "builtin:long" || argumentKey == "builtin:ulong" ||
                                           argumentKey == "builtin:sbyte" || argumentKey == "builtin:byte" ||
                                           argumentKey == "builtin:short" || argumentKey == "builtin:ushort";
                const bool scalarArgument =
                    scalarInteger || argumentKey == "builtin:bool" || argumentKey == "builtin:float" ||
                    argumentKey == "builtin:double" || physical.kind == interop::abi_plan::TypeKind::Pointer ||
                    (physical.kind == interop::abi_plan::TypeKind::Integer &&
                     LLVMTypeOf(sourceArguments[order[i]]) ==
                         LLVMIntTypeInContext(context_, static_cast<unsigned>(physical.widthOrCount)));
                if (!scalarArgument)
                {
                    if (i >= imported->parameterTypeKeys.size() || argumentKey != imported->parameterTypeKeys[i])
                    {
                        return failValue(error, "SysV direct argument type is invalid");
                    }
                    LLVMTypeRef argumentCarrier = llvmType(argumentKey, error);
                    if (!argumentCarrier)
                    {
                        return nullptr;
                    }
                    const unsigned argumentAlignment = structAlignmentFor(argumentKey);
                    if (argumentAlignment == 0)
                    {
                        return failValue(error, "SysV direct argument has no alignment");
                    }
                    LLVMValueRef slot =
                        entryBlockAlloca(argumentCarrier, argumentAlignment, "sysv.indirect.mixed.direct");
                    LLVMValueRef store = LLVMBuildStore(builder_, sourceArguments[order[i]], slot);
                    LLVMSetAlignment(store, argumentAlignment);
                    LLVMTypeRef physicalType =
                        physical.kind == interop::abi_plan::TypeKind::Float    ? LLVMFloatTypeInContext(context_)
                        : physical.kind == interop::abi_plan::TypeKind::Double ? LLVMDoubleTypeInContext(context_)
                        : physical.kind == interop::abi_plan::TypeKind::Vector
                            ? LLVMVectorType(LLVMFloatTypeInContext(context_), 2)
                            : LLVMIntTypeInContext(context_, static_cast<unsigned>(physical.widthOrCount));
                    LLVMValueRef piece =
                        LLVMBuildLoad2(builder_, physicalType, slot, "sysv.indirect.mixed.direct.piece");
                    LLVMSetAlignment(piece, argumentAlignment);
                    arguments.push_back(piece);
                }
                else
                {
                    arguments.push_back(sourceArguments[order[i]]);
                }
                continue;
            }
            const auto& argumentKey = node->children[order[i]]->typeKey;
            if (i >= imported->parameterTypeKeys.size() || argumentKey != imported->parameterTypeKeys[i])
            {
                return failValue(error, "SysV indirect argument type is invalid");
            }
            LLVMTypeRef argumentCarrier = llvmType(argumentKey, error);
            if (!argumentCarrier)
            {
                return nullptr;
            }
            const unsigned naturalAlignment = structAlignmentFor(argumentKey);
            if (naturalAlignment == 0)
            {
                return failValue(error, "SysV indirect argument has no alignment");
            }
            const unsigned argumentAlignment =
                static_cast<unsigned>(imported->cppAbiPlan->physicalParameters[logical.firstPhysical].alignment);
            if (argumentAlignment != (naturalAlignment < 8 ? 8U : naturalAlignment))
            {
                return failValue(error, "SysV indirect argument has an unexpected alignment");
            }
            LLVMValueRef slot = entryBlockAlloca(argumentCarrier, argumentAlignment, "sysv.indirect.mixed.argument");
            LLVMValueRef store = LLVMBuildStore(builder_, sourceArguments[order[i]], slot);
            LLVMSetAlignment(store, argumentAlignment);
            arguments.push_back(slot);
        }
        releaseTransferredArguments(node);
        LLVMValueRef call = buildPotentiallyThrowingCall(
            found->second.functionType, found->second.function, arguments.data(),
            static_cast<unsigned>(arguments.size()),
            indirectReturn || node->typeKey == "builtin:void" ? "" : "sysv.scalar.mixed.result", error);
        if (!call)
        {
            return nullptr;
        }
        LLVMSetInstructionCallConv(call, LLVMX8664SysVCallConv);
        applySysVIntegerExtension(
            context_, imported,
            [&](LLVMAttributeIndex index, LLVMAttributeRef attribute)
            {
                LLVMAddCallSiteAttribute(call, index, attribute);
            },
            &nameLookup_);
        applyExternalBoolAbi(context_, imported,
                             [&](LLVMAttributeIndex index, LLVMAttributeRef attribute)
                             {
                                 LLVMAddCallSiteAttribute(call, index, attribute);
                             });
        if (indirectReturn)
        {
            applySretAttributes(
                [&](LLVMAttributeIndex index, LLVMAttributeRef attribute)
                {
                    LLVMAddCallSiteAttribute(call, index, attribute);
                },
                0, node->typeKey);
        }
        for (std::size_t i = 0; i < imported->cppAbiPlan->logicalParameters.size(); ++i)
        {
            const auto& logical = imported->cppAbiPlan->logicalParameters[i];
            if (logical.passing != interop::abi_plan::Passing::Indirect)
            {
                continue;
            }
            const auto ordinal = static_cast<unsigned>(logical.firstPhysical);
            LLVMTypeRef argumentCarrier = llvmType(imported->parameterTypeKeys[i], error);
            if (!argumentCarrier)
            {
                return nullptr;
            }
            applySysVRecordByValue(context_, argumentCarrier,
                                   static_cast<unsigned>(imported->cppAbiPlan->physicalParameters[ordinal].alignment),
                                   ordinal,
                                   [&](LLVMAttributeIndex index, LLVMAttributeRef attribute)
                                   {
                                       LLVMAddCallSiteAttribute(call, index, attribute);
                                   });
        }
        if (!applyMustTail(node, call, error))
        {
            return nullptr;
        }
        if (!indirectReturn && !directPairReturn && !directSingleReturn)
        {
            return call;
        }
        if (directPairReturn)
        {
            resultSlot = entryBlockAlloca(carrier, alignment, "sysv.direct.mixed.result");
            const unsigned pieceAlignment = alignment < 8 ? alignment : 8;
            LLVMValueRef offset = LLVMConstInt(LLVMInt64TypeInContext(context_), 8, 0);
            LLVMValueRef second = LLVMBuildGEP2(builder_, LLVMInt8TypeInContext(context_), resultSlot, &offset, 1,
                                                "sysv.direct.mixed.second");
            LLVMValueRef firstStore =
                LLVMBuildStore(builder_, LLVMBuildExtractValue(builder_, call, 0, "sysv.direct.mixed.r0"), resultSlot);
            LLVMValueRef secondStore =
                LLVMBuildStore(builder_, LLVMBuildExtractValue(builder_, call, 1, "sysv.direct.mixed.r1"), second);
            LLVMSetAlignment(firstStore, pieceAlignment);
            LLVMSetAlignment(secondStore, pieceAlignment);
        }
        if (directSingleReturn)
        {
            resultSlot = entryBlockAlloca(carrier, alignment, "sysv.direct.single.result");
            LLVMValueRef store = LLVMBuildStore(builder_, call, resultSlot);
            LLVMSetAlignment(store, alignment);
        }
        LLVMValueRef result = LLVMBuildLoad2(builder_, carrier, resultSlot, "sysv.indirect.mixed.value");
        LLVMSetAlignment(result, alignment);
        return result;
    }
    if (imported && imported->cppSysVCall && imported->cppAbiPlan &&
        interop::abi_plan::isSysVIndirectRecordRoundTrip(*imported->cppAbiPlan, imported->cAbiName))
    {
        if (node->children.size() != 1 || node->referenceResult || node->returnsAssignedValue ||
            node->children[0]->typeKey != node->typeKey || (argumentOverrides && argumentOverrides->size() != 1))
        {
            return failValue(error, "SysV indirect record call has an unexpected argument contract");
        }
        LLVMValueRef value =
            argumentOverrides ? (*argumentOverrides)[0] : lowerExpression(node->children[0].get(), error);
        if (!value)
        {
            return nullptr;
        }
        if (terminated())
        {
            return value;
        }
        LLVMTypeRef carrier = llvmType(node->typeKey, error);
        if (!carrier)
        {
            return nullptr;
        }
        const unsigned alignment = structAlignmentFor(node->typeKey);
        if (alignment != imported->cppAbiPlan->logicalReturn.alignment)
        {
            return failValue(error, "SysV indirect record has an unexpected alignment");
        }
        LLVMValueRef resultSlot = entryBlockAlloca(carrier, alignment, "sysv.indirect.result");
        const unsigned argumentAlignment = static_cast<unsigned>(imported->cppAbiPlan->physicalParameters[1].alignment);
        LLVMValueRef argumentSlot = entryBlockAlloca(carrier, argumentAlignment, "sysv.indirect.argument");
        LLVMValueRef argumentStore = LLVMBuildStore(builder_, value, argumentSlot);
        LLVMSetAlignment(argumentStore, argumentAlignment);
        LLVMValueRef arguments[] = {resultSlot, argumentSlot};
        releaseTransferredArguments(node);
        LLVMValueRef call =
            buildPotentiallyThrowingCall(found->second.functionType, found->second.function, arguments, 2, "", error);
        if (!call)
        {
            return nullptr;
        }
        LLVMSetInstructionCallConv(call, LLVMX8664SysVCallConv);
        applySretAttributes(
            [&](LLVMAttributeIndex index, LLVMAttributeRef attribute)
            {
                LLVMAddCallSiteAttribute(call, index, attribute);
            },
            0, node->typeKey);
        applySysVRecordByValue(context_, carrier, argumentAlignment, 1,
                               [&](LLVMAttributeIndex index, LLVMAttributeRef attribute)
                               {
                                   LLVMAddCallSiteAttribute(call, index, attribute);
                               });
        if (!applyMustTail(node, call, error))
        {
            return nullptr;
        }
        LLVMValueRef result = LLVMBuildLoad2(builder_, carrier, resultSlot, "sysv.indirect.value");
        LLVMSetAlignment(result, alignment);
        return result;
    }
    if (imported && imported->cppSysVCall && imported->cppAbiPlan &&
        (interop::abi_plan::isSysVTwoIntegerRecordWithScalars(*imported->cppAbiPlan, imported->cAbiName) ||
         interop::abi_plan::isSysVTwoIntegerRecordRoundTrip(*imported->cppAbiPlan, imported->cAbiName) ||
         interop::abi_plan::isSysVMixedRecordRoundTrip(*imported->cppAbiPlan, imported->cAbiName)))
    {
        const auto count = imported->cppAbiPlan->logicalParameters.size();
        if (node->children.size() != count || node->referenceResult || node->returnsAssignedValue ||
            (argumentOverrides && argumentOverrides->size() != count))
        {
            return failValue(error, "SysV two-piece record call has an unexpected argument contract");
        }
        std::vector<std::size_t> order;
        if (!callArgumentOrder(node, count, order, error))
        {
            return nullptr;
        }
        if (order.size() != count)
        {
            return failValue(error, "SysV two-piece argument mapping is invalid");
        }
        std::vector<bool> seen(count, false);
        for (const auto index : order)
        {
            if (index >= count || seen[index])
            {
                return failValue(error, "SysV two-piece argument mapping is invalid");
            }
            seen[index] = true;
        }
        std::vector<LLVMValueRef> sourceArguments;
        for (std::size_t i = 0; i < count; ++i)
        {
            LLVMValueRef value =
                argumentOverrides ? (*argumentOverrides)[i] : lowerExpression(node->children[i].get(), error);
            if (!value)
            {
                return nullptr;
            }
            if (terminated())
            {
                return value;
            }
            sourceArguments.push_back(value);
        }
        LLVMTypeRef carrier = llvmType(node->typeKey, error);
        if (!carrier)
        {
            return nullptr;
        }
        const unsigned alignment = structAlignmentFor(node->typeKey);
        if (alignment == 0)
        {
            return failValue(error, "SysV two-piece record has no alignment");
        }
        const unsigned pieceAlignment = alignment < 8 ? alignment : 8;
        LLVMTypeRef i64 = LLVMInt64TypeInContext(context_);
        LLVMTypeRef i8 = LLVMInt8TypeInContext(context_);
        LLVMValueRef offset = LLVMConstInt(i64, 8, 0);
        const auto second = [&](LLVMValueRef slot, const char* name)
        {
            return LLVMBuildGEP2(builder_, i8, slot, &offset, 1, name);
        };
        std::vector<LLVMValueRef> arguments;
        for (std::size_t i = 0; i < count; ++i)
        {
            if (imported->cppAbiPlan->logicalParameters[i].physicalCount == 2)
            {
                const auto& argumentKey = node->children[order[i]]->typeKey;
                LLVMTypeRef argumentCarrier = llvmType(argumentKey, error);
                if (!argumentCarrier)
                {
                    return nullptr;
                }
                const unsigned argumentAlignment = structAlignmentFor(argumentKey);
                if (argumentAlignment == 0)
                {
                    return failValue(error, "SysV two-piece argument has no alignment");
                }
                const unsigned argumentPieceAlignment = argumentAlignment < 8 ? argumentAlignment : 8;
                const auto physicalIndex = imported->cppAbiPlan->logicalParameters[i].firstPhysical;
                const auto pieceType = [&](std::size_t position)
                {
                    const auto& physical = imported->cppAbiPlan->physicalParameters[position].type;
                    return physical.kind == interop::abi_plan::TypeKind::Double  ? LLVMDoubleTypeInContext(context_)
                           : physical.kind == interop::abi_plan::TypeKind::Float ? LLVMFloatTypeInContext(context_)
                           : physical.kind == interop::abi_plan::TypeKind::Vector
                               ? LLVMVectorType(LLVMFloatTypeInContext(context_), 2)
                               : LLVMIntTypeInContext(context_, static_cast<unsigned>(physical.widthOrCount));
                };
                LLVMTypeRef argumentFirst = pieceType(physicalIndex);
                LLVMTypeRef argumentSecond = pieceType(physicalIndex + 1);
                LLVMValueRef slot = entryBlockAlloca(argumentCarrier, argumentAlignment, "sysv.pair.extra.arg");
                LLVMValueRef store = LLVMBuildStore(builder_, sourceArguments[order[i]], slot);
                LLVMSetAlignment(store, argumentAlignment);
                LLVMValueRef firstPiece = LLVMBuildLoad2(builder_, argumentFirst, slot, "sysv.pair.extra.first");
                LLVMValueRef secondPiece = LLVMBuildLoad2(
                    builder_, argumentSecond, second(slot, "sysv.pair.extra.second.addr"), "sysv.pair.extra.second");
                LLVMSetAlignment(firstPiece, argumentPieceAlignment);
                LLVMSetAlignment(secondPiece, argumentPieceAlignment);
                arguments.push_back(firstPiece);
                arguments.push_back(secondPiece);
            }
            else
            {
                const auto& argumentKey = node->children[order[i]]->typeKey;
                const auto physicalIndex = imported->cppAbiPlan->logicalParameters[i].firstPhysical;
                const auto& physical = imported->cppAbiPlan->physicalParameters[physicalIndex].type;
                const bool scalarInteger = argumentKey == "builtin:int" || argumentKey == "builtin:uint" ||
                                           argumentKey == "builtin:long" || argumentKey == "builtin:ulong";
                if (physical.kind == interop::abi_plan::TypeKind::Integer && !scalarInteger)
                {
                    LLVMTypeRef argumentCarrier = llvmType(argumentKey, error);
                    if (!argumentCarrier)
                    {
                        return nullptr;
                    }
                    const unsigned argumentAlignment = structAlignmentFor(argumentKey);
                    if (argumentAlignment == 0)
                    {
                        return failValue(error, "SysV small argument has no alignment");
                    }
                    LLVMValueRef slot = entryBlockAlloca(argumentCarrier, argumentAlignment, "sysv.pair.small.arg");
                    LLVMValueRef store = LLVMBuildStore(builder_, sourceArguments[order[i]], slot);
                    LLVMSetAlignment(store, argumentAlignment);
                    LLVMTypeRef integer = LLVMIntTypeInContext(context_, static_cast<unsigned>(physical.widthOrCount));
                    LLVMValueRef piece = LLVMBuildLoad2(builder_, integer, slot, "sysv.pair.small.piece");
                    LLVMSetAlignment(piece, argumentAlignment);
                    arguments.push_back(piece);
                }
                else
                {
                    arguments.push_back(sourceArguments[order[i]]);
                }
            }
        }
        releaseTransferredArguments(node);
        LLVMValueRef call =
            buildPotentiallyThrowingCall(found->second.functionType, found->second.function, arguments.data(),
                                         static_cast<unsigned>(arguments.size()), "sysv.pair.call", error);
        if (!call)
        {
            return nullptr;
        }
        LLVMSetInstructionCallConv(call, LLVMX8664SysVCallConv);
        if (!applyMustTail(node, call, error))
        {
            return nullptr;
        }
        LLVMValueRef resultSlot = entryBlockAlloca(carrier, alignment, "sysv.pair.result");
        LLVMValueRef firstStore =
            LLVMBuildStore(builder_, LLVMBuildExtractValue(builder_, call, 0, "sysv.pair.r0"), resultSlot);
        LLVMValueRef secondStore = LLVMBuildStore(builder_, LLVMBuildExtractValue(builder_, call, 1, "sysv.pair.r1"),
                                                  second(resultSlot, "sysv.pair.result.second"));
        LLVMSetAlignment(firstStore, pieceAlignment);
        LLVMSetAlignment(secondStore, pieceAlignment);
        LLVMValueRef result = LLVMBuildLoad2(builder_, carrier, resultSlot, "sysv.pair.value");
        LLVMSetAlignment(result, alignment);
        return result;
    }
    if (imported && imported->cppSysVCall && imported->cppAbiPlan &&
        (interop::abi_plan::isSysVSmallRecordRoundTrip(*imported->cppAbiPlan, imported->cAbiName) ||
         interop::abi_plan::isSysVSingleVector2FRecordRoundTrip(*imported->cppAbiPlan, imported->cAbiName) ||
         interop::abi_plan::isSysVSingleFloatingRecordRoundTrip(*imported->cppAbiPlan, imported->cAbiName)))
    {
        if (node->children.size() != 1 || node->referenceResult || node->returnsAssignedValue ||
            node->children[0]->typeKey != node->typeKey || (argumentOverrides && argumentOverrides->size() != 1))
        {
            return failValue(error, "SysV small record call has an unexpected argument contract");
        }
        LLVMValueRef value =
            argumentOverrides ? (*argumentOverrides)[0] : lowerExpression(node->children[0].get(), error);
        if (!value)
        {
            return nullptr;
        }
        if (terminated())
        {
            return value;
        }
        LLVMTypeRef carrier = llvmType(node->typeKey, error);
        if (!carrier)
        {
            return nullptr;
        }
        const unsigned alignment = structAlignmentFor(node->typeKey);
        if (alignment == 0)
        {
            return failValue(error, "SysV small record has no alignment");
        }
        LLVMValueRef argumentSlot = entryBlockAlloca(carrier, alignment, "sysv.record.arg");
        LLVMValueRef argumentStore = LLVMBuildStore(builder_, value, argumentSlot);
        LLVMSetAlignment(argumentStore, alignment);
        LLVMTypeRef integer =
            interop::abi_plan::isSysVSingleVector2FRecordRoundTrip(*imported->cppAbiPlan, imported->cAbiName)
                ? LLVMVectorType(LLVMFloatTypeInContext(context_), 2)
            : imported->cppAbiPlan->physicalReturn.kind == interop::abi_plan::TypeKind::Float
                ? LLVMFloatTypeInContext(context_)
            : imported->cppAbiPlan->physicalReturn.kind == interop::abi_plan::TypeKind::Double
                ? LLVMDoubleTypeInContext(context_)
                : LLVMIntTypeInContext(context_,
                                       static_cast<unsigned>(imported->cppAbiPlan->physicalReturn.widthOrCount));
        LLVMValueRef physicalArgument = LLVMBuildLoad2(builder_, integer, argumentSlot, "sysv.record.physical");
        LLVMSetAlignment(physicalArgument, alignment);
        releaseTransferredArguments(node);
        LLVMValueRef call = buildPotentiallyThrowingCall(found->second.functionType, found->second.function,
                                                         &physicalArgument, 1, "sysv.record.call", error);
        if (!call)
        {
            return nullptr;
        }
        LLVMSetInstructionCallConv(call, LLVMX8664SysVCallConv);
        if (!applyMustTail(node, call, error))
        {
            return nullptr;
        }
        LLVMValueRef resultSlot = entryBlockAlloca(carrier, alignment, "sysv.record.result");
        LLVMValueRef resultStore = LLVMBuildStore(builder_, call, resultSlot);
        LLVMSetAlignment(resultStore, alignment);
        LLVMValueRef result = LLVMBuildLoad2(builder_, carrier, resultSlot, "sysv.record.value");
        LLVMSetAlignment(result, alignment);
        return result;
    }

    std::vector<LLVMValueRef> arguments;
    arguments.reserve(node->children.size() + 1);
    // Win64 aggregate ABI -- see lowerCall; for a static callee the sret slot leads.
    // T12-001: an imported function also returns through it the C++ records Clang classifies so, whatever
    // their size. / T12-001: una funcion importada tambien devuelve por el los records C++ que Clang
    // clasifica asi, sea cual sea su tamano.
    const auto* staticCallee = found->second.mirFunction;
    if (geneiEnabled_ && staticCallee != nullptr && (staticCallee->isImportedC || staticCallee->isCppExternal))
    {
        const SourceRange probeRange = node->syntax != nullptr ? node->syntax->range() : SourceRange{};
        recordGeneiProbe(4U, genei::fnv1a64(staticCallee->mangledName), probeRange);
    }
    const bool importedRecordSret = staticCallee != nullptr &&
                                    (staticCallee->isCppExternal || staticCallee->isImportedC) &&
                                    staticCallee->abi.returnPassing == frontend::ProjectOopMirAbiPassing::Indirect;
    LLVMValueRef sretSlot = nullptr;
    // X2-05: a constructed C++ result is built in the destination the caller names. / Un resultado C++
    //     construido se construye en el destino que nombra el llamador.
    const bool constructedResult = staticCallee != nullptr && staticCallee->cppConstructedResult;
    bool constructedInDestination = false;
    if (!node->referenceResult && (isIndirectStructTypeKey(node->typeKey) || importedRecordSret || constructedResult))
    {
        if (constructedResult && cppResultDestination_ != nullptr)
        {
            sretSlot = cppResultDestination_;
            cppResultDestination_ = nullptr;
            constructedInDestination = true;
        }
        else
        {
            if (constructedResult)
            {
                return failValue(error, "the C++ result of '" + node->calleeName + "' needs a destination");
            }
            LLVMTypeRef carrier = llvmType(node->typeKey, error);
            if (carrier == nullptr)
            {
                return nullptr;
            }
            sretSlot = entryBlockAbiStorage(carrier, node->typeKey, "abi.sret.slot");
        }
        arguments.push_back(sretSlot);
    }
    std::vector<LLVMValueRef> sourceArguments;
    sourceArguments.reserve(node->children.size());
    // EN: T08-D22: the unwrapped values, for vector/HVA arguments of a `__vectorcall` C import.
    // ES: T08-D22: los valores sin envolver, para argumentos vector/HVA de una importacion C `__vectorcall`.
    std::vector<LLVMValueRef> rawVectorCallArguments;
    LLVMValueRef assignedValue = nullptr;
    if (argumentOverrides != nullptr && argumentOverrides->size() != node->children.size())
    {
        return failValue(error, "static call argument override count does not match MIR operands");
    }
    const frontend::ProjectOopMirFunction* operatorSignature = nullptr;
    if (memberModel_ != nullptr && node->memberOrdinal.has_value())
    {
        const auto members = memberModel_->members();
        if (*node->memberOrdinal < members.size() && members[*node->memberOrdinal].isUserOperator)
        {
            operatorSignature = mirModel_.functionForMangledName(node->calleeName);
        }
    }
    for (std::size_t index = 0; index < node->children.size(); ++index)
    {
        const auto& child = node->children[index];
        LLVMValueRef value =
            argumentOverrides != nullptr ? (*argumentOverrides)[index] : lowerExpression(child.get(), error);
        if (value == nullptr)
        {
            return nullptr;
        }
        if (terminated())
        {
            return value;
        }
        if (node->returnsAssignedValue && index + 1U == node->children.size())
        {
            assignedValue = value;
        }
        rawVectorCallArguments.push_back(value);
        const bool hasParameterOrdinal =
            node->argumentParameterOrdinals.empty() || index < node->argumentParameterOrdinals.size();
        const std::size_t parameterOrdinal = node->argumentParameterOrdinals.empty() ? index
                                             : hasParameterOrdinal ? node->argumentParameterOrdinals[index]
                                                                   : 0U;
        const bool operatorInParameter =
            operatorSignature != nullptr && hasParameterOrdinal &&
            parameterOrdinal < operatorSignature->parameterPassKinds.size() &&
            operatorSignature->parameterPassKinds[parameterOrdinal] == frontend::ParameterPassKind::In;
        // The operand already is the address required by an operator's in parameter.
        // Wrapping it as a by-value aggregate stores the address into an extra carrier.
        // EN: Integration with `development`: a struct operand that already arrives as an address (a materialized
        //     temporary of an `in` or C++ `const T&` operand) is passed as is; wrapping it would store the address
        //     into a struct-sized copy. / ES: Integracion con `development`: un operando struct que ya llega como
        //     direccion (un temporal materializado de un operando `in` o `const T&` de C++) se pasa tal cual;
        //     envolverlo guardaria la direccion en una copia del tamano del struct.
        const bool addressOfIndirectStruct =
            LLVMTypeOf(value) == LLVMPointerTypeInContext(context_, 0) && isIndirectStructTypeKey(child->typeKey);
        if (!operatorInParameter && !addressOfIndirectStruct)
        {
            value = wrapIndirectArgument(value, child->typeKey, error);
        }
        if (value == nullptr)
        {
            return nullptr;
        }
        // EN: T19-044. As Clang does on Windows x64, a 128-bit integer passed as a C variadic argument travels
        //     by the address of a copy aligned to 16.
        // ES: T19-044. Como hace Clang en Windows x64, un entero de 128 bits pasado como argumento variadico C
        //     viaja por la direccion de una copia alineada a 16.
        if (imported != nullptr && cVariadicWideIntegers(*imported) &&
            (child->typeKey == "builtin:i128" || child->typeKey == "builtin:u128"))
        {
            LLVMValueRef slot = entryBlockAlloca(LLVMIntTypeInContext(context_, 128), 16U, "c.i128.vararg.copy");
            LLVMValueRef store = LLVMBuildStore(builder_, value, slot);
            LLVMSetAlignment(store, 16U);
            value = slot;
        }
        sourceArguments.push_back(value);
    }
    std::vector<std::size_t> parameterToSource;
    if (!callArgumentOrder(node, sourceArguments.size(), parameterToSource, error))
    {
        return nullptr;
    }
    for (std::size_t parameter = 0; parameter < parameterToSource.size(); ++parameter)
    {
        const auto source = parameterToSource[parameter];
        arguments.push_back(sourceArguments[source]);
        const auto mode =
            imported && parameter < imported->cppObjectSizeModes.size() ? imported->cppObjectSizeModes[parameter] : 0;
        if (mode)
        {
            auto* hidden = objectSizeForCallArgument(node, source, mode, sourceArguments[source], error);
            if (!hidden)
            {
                return nullptr;
            }
            arguments.push_back(hidden);
        }
    }
    releaseTransferredArguments(node);
    LLVMValueRef target = found->second.function;
    if (imported != nullptr && imported->isVariadic && imported->importRequiresRuntimeBinding &&
        imported->mangledName.starts_with("__nsc_cpp_tls_import_"))
    {
        LLVMTypeRef ptr = LLVMPointerTypeInContext(context_, 0);
        LLVMValueRef library = cStringGlobal(imported->importDllName, "dll");
        LLVMValueRef symbol = cStringGlobal(imported->cAbiName, "sym");
        if (library == nullptr || symbol == nullptr)
        {
            return failValue(error, "variadic TLS import lost its library or symbol identity");
        }
        LLVMTypeRef parameterTypes[] = {ptr, ptr};
        LLVMTypeRef helperType = LLVMFunctionType(ptr, parameterTypes, 2, 0);
        LLVMValueRef helperArgs[] = {library, symbol};
        target = LLVMBuildCall2(builder_, helperType, cppDllTlsExportHelper(context_, module_), helperArgs, 2,
                                "import.address");
        if (!emitGuard(LLVMBuildICmp(builder_, LLVMIntNE, target, LLVMConstNull(ptr), "import.bound"),
                       LlvmTrapReason::ImportBindingFailure, "import.binding", error))
        {
            return nullptr;
        }
    }
    // EN: T08-D22: a `__vectorcall` C import is called through the extern-C function-pointer path with the
    //     vectorcall convention, which already maps Float32x4 and HVAs to the vectorcall ABI.
    // ES: T08-D22: una importacion C `__vectorcall` se llama por el camino de punteros a funcion C con la
    //     convencion vectorcall, que ya traduce Float32x4 y las HVA al ABI vectorcall.
    // EN: T19-036. A C/C++ import with 128-bit vectors in Clang's plan: those arguments travel as LLVM vectors
    //     built from the unwrapped carrier, and a vector result is converted back; the other positions keep
    //     the ordinary call (a struct result still returns through its slot).
    // ES: T19-036. Una importacion C/C++ con vectores de 128 bits en su plan de Clang: esos argumentos viajan
    //     como vectores LLVM hechos del portador sin envolver, y un resultado vector se convierte de vuelta; las
    //     demas posiciones conservan la llamada ordinaria (un resultado struct sigue volviendo por su ranura).
    std::vector<LLVMTypeRef> cVectorParameters;
    LLVMTypeRef cVectorResult = nullptr;
    if (imported != nullptr && cVectorPlanValues(*imported, cVectorParameters, cVectorResult))
    {
        if (parameterToSource.size() != cVectorParameters.size())
        {
            return failValue(error, "C/C++ vector import call lost its parameter mapping");
        }
        std::vector<LLVMValueRef> vectorArguments;
        const bool resultSlot = cVectorResult == nullptr && sretSlot != nullptr;
        if (resultSlot)
        {
            vectorArguments.push_back(sretSlot);
        }
        for (std::size_t parameter = 0; parameter < parameterToSource.size(); ++parameter)
        {
            const auto source = parameterToSource[parameter];
            if (cVectorParameters[parameter] == nullptr)
            {
                vectorArguments.push_back(sourceArguments.at(source));
                continue;
            }
            // T19-004: a 128-bit integer by the address of an aligned copy. / Un entero de 128 bits por la
            //     direccion de una copia alineada.
            const std::string& sourceKey = node->children[source]->typeKey;
            if ((sourceKey == "builtin:i128" || sourceKey == "builtin:u128") &&
                cVectorParameters[parameter] == LLVMPointerTypeInContext(context_, 0))
            {
                LLVMValueRef slot = entryBlockAlloca(LLVMIntTypeInContext(context_, 128), 16U, "c.i128.arg.copy");
                LLVMValueRef value = rawVectorCallArguments.at(source);
                // C3-02: a `_BitInt(N)` argument holds its N bits, extended as Clang stores it. / Un argumento
                //     `_BitInt(N)` guarda sus N bits, extendidos como los guarda Clang.
                if (parameter < imported->cppBitIntWidths.size() && imported->cppBitIntWidths[parameter] > 64U &&
                    imported->cppBitIntWidths[parameter] < 128U)
                {
                    LLVMTypeRef narrow = LLVMIntTypeInContext(context_, imported->cppBitIntWidths[parameter]);
                    LLVMValueRef bits = LLVMBuildTrunc(builder_, value, narrow, "c.bitint.wide.arg");
                    value =
                        sourceKey == "builtin:u128"
                            ? LLVMBuildZExt(builder_, bits, LLVMIntTypeInContext(context_, 128), "c.bitint.wide.zext")
                            : LLVMBuildSExt(builder_, bits, LLVMIntTypeInContext(context_, 128), "c.bitint.wide.sext");
                }
                LLVMValueRef store = LLVMBuildStore(builder_, value, slot);
                LLVMSetAlignment(store, 16U);
                vectorArguments.push_back(slot);
                continue;
            }
            LLVMValueRef value = carrierToAbiValue(rawVectorCallArguments.at(source), node->children[source]->typeKey,
                                                   cVectorParameters[parameter], error);
            if (value == nullptr)
            {
                return nullptr;
            }
            vectorArguments.push_back(value);
        }
        LLVMValueRef call = buildPotentiallyThrowingCall(
            found->second.functionType, target, vectorArguments.empty() ? nullptr : vectorArguments.data(),
            static_cast<unsigned>(vectorArguments.size()),
            node->typeKey == "builtin:void" || resultSlot ? "" : "c.vector.call", error);
        if (call == nullptr)
        {
            return nullptr;
        }
        applyExternalBoolAbi(context_, found->second.mirFunction,
                             [&](LLVMAttributeIndex index, LLVMAttributeRef attribute)
                             {
                                 LLVMAddCallSiteAttribute(call, index, attribute);
                             });
        if (cVectorResult != nullptr)
        {
            return abiValueToCarrier(call, node->typeKey, cVectorResult, error);
        }
        if (resultSlot)
        {
            applySretAttributes(
                [&](LLVMAttributeIndex index, LLVMAttributeRef attribute)
                {
                    LLVMAddCallSiteAttribute(call, index, attribute);
                },
                0U, node->typeKey);
            LLVMTypeRef carrier = llvmType(node->typeKey, error);
            if (carrier == nullptr)
            {
                return nullptr;
            }
            return LLVMBuildLoad2(builder_, carrier, sretSlot, "c.vector.sret.load");
        }
        return call;
    }
    if (imported != nullptr && imported->cppVectorCall && !imported->isVariadic)
    {
        std::vector<LLVMValueRef> vectorArguments;
        std::vector<std::string> argumentTypeKeys;
        for (const std::size_t source : parameterToSource)
        {
            const std::string& typeKey = node->children[source]->typeKey;
            argumentTypeKeys.push_back(typeKey);
            // EN: vectors and HVAs travel unwrapped; every other aggregate keeps its per-call pointer copy.
            // ES: los vectores y las HVA viajan sin envolver; los demas agregados conservan su copia por puntero.
            vectorArguments.push_back(vectorCallAbiType(typeKey) != nullptr ? rawVectorCallArguments.at(source)
                                                                            : sourceArguments.at(source));
        }
        return emitExternCDelegateCall(target, vectorArguments, argumentTypeKeys, node->typeKey, "", true, false,
                                       error);
    }
    LLVMValueRef call = buildPotentiallyThrowingCall(
        found->second.functionType, target, arguments.empty() ? nullptr : arguments.data(),
        static_cast<unsigned>(arguments.size()),
        node->typeKey == "builtin:void" || sretSlot != nullptr ? "" : "static.call", error, node);
    if (call == nullptr)
    {
        return nullptr;
    }
    if (imported != nullptr && imported->cppSysVCall)
    {
        LLVMSetInstructionCallConv(call, LLVMX8664SysVCallConv);
    }
    if (imported != nullptr && imported->cppRegCall)
    {
        LLVMSetInstructionCallConv(call, LLVMX86RegCallCallConv);
    }
    if (imported != nullptr && imported->cppPreserveMost)
    {
        LLVMSetInstructionCallConv(call, LLVMPreserveMostCallConv);
    }
    if (imported != nullptr && imported->cppPreserveAll)
    {
        LLVMSetInstructionCallConv(call, LLVMPreserveAllCallConv);
    }
    if (imported != nullptr && imported->cppPreserveNone)
    {
        LLVMSetInstructionCallConv(call, LLVMPreserveNoneCallConv);
    }
    if (imported != nullptr && imported->isImportedC && imported->cppAbiPlan && !imported->cppSysVCall &&
        !imported->cppRegCall && !imported->cppPreserveMost && !imported->cppPreserveAll &&
        !imported->cppPreserveNone && !imported->cppVectorCall)
    {
        if (const auto convention = interop::abi_plan::cppPlannedScalarConventionOfPlan(*imported->cppAbiPlan))
        {
            LLVMSetInstructionCallConv(call, convention);
        }
    }
    if (!applyMustTail(node, call, error))
    {
        return nullptr;
    }
    applySysVIntegerExtension(
        context_, imported,
        [&](LLVMAttributeIndex index, LLVMAttributeRef attribute)
        {
            LLVMAddCallSiteAttribute(call, index, attribute);
        },
        &nameLookup_);
    applyExternalBoolAbi(context_, found->second.mirFunction,
                         [&](LLVMAttributeIndex index, LLVMAttributeRef attribute)
                         {
                             LLVMAddCallSiteAttribute(call, index, attribute);
                         });
    if (sretSlot != nullptr)
    {
        applySretAttributes(
            [&](LLVMAttributeIndex index, LLVMAttributeRef attribute)
            {
                LLVMAddCallSiteAttribute(call, index, attribute);
            },
            0U, node->typeKey);
        if (constructedInDestination)
        {
            return sretSlot;
        }
        LLVMTypeRef carrier = llvmType(node->typeKey, error);
        return LLVMBuildLoad2(builder_, carrier, sretSlot, "abi.sret.load");
    }
    if (node->returnsAssignedValue)
    {
        if (assignedValue == nullptr)
        {
            return failValue(error, "static setter assignment call lost its converted value");
        }
        return assignedValue;
    }
    // T19-044: XMM0 back to the 128-bit integer. / XMM0 de vuelta al entero de 128 bits.
    if (imported != nullptr && cVariadicWideIntegers(*imported) && !node->referenceResult &&
        (node->typeKey == "builtin:i128" || node->typeKey == "builtin:u128") &&
        LLVMTypeOf(call) == LLVMVectorType(LLVMInt64TypeInContext(context_), 2))
    {
        return LLVMBuildBitCast(builder_, call, LLVMIntTypeInContext(context_, 128), "c.i128.result");
    }
    return call;
}

LLVMValueRef OopLlvmImplementation::loadVirtualTarget(const frontend::ProjectOopMirNode* node, LLVMValueRef receiver,
                                                      std::string& error)
{
    if (!node->virtualSlot.has_value())
    {
        return failValue(error, "T08-F05 virtual target is missing its vtable slot");
    }
    if (descriptorType_ == nullptr)
    {
        return failValue(error, "T08-F05 virtual target has no class-descriptor LLVM type");
    }
    LLVMTypeRef ptr = LLVMPointerTypeInContext(context_, 0);
    LLVMValueRef descriptor = LLVMBuildLoad2(builder_, ptr, receiver, "class.descriptor");
    LLVMValueRef vtableAddress = LLVMBuildStructGEP2(builder_, descriptorType_, descriptor, 1, "vtable.addr");
    LLVMValueRef vtable = LLVMBuildLoad2(builder_, ptr, vtableAddress, "vtable");
    LLVMValueRef slotIndex = LLVMConstInt(LLVMInt64TypeInContext(context_), *node->virtualSlot, 0);
    LLVMValueRef indices[] = {slotIndex};
    LLVMValueRef slotAddress = LLVMBuildGEP2(builder_, ptr, vtable, indices, 1, "vslot.addr");
    return LLVMBuildLoad2(builder_, ptr, slotAddress, "vtarget");
}

bool OopLlvmImplementation::prepareDynamicCallArguments(const frontend::ProjectOopMirNode* node, LLVMValueRef receiver,
                                                        const std::vector<LLVMValueRef>* argumentOverrides,
                                                        std::vector<LLVMValueRef>& arguments,
                                                        std::vector<LLVMTypeRef>& parameterTypes,
                                                        LLVMValueRef& sretSlot, LLVMValueRef& assignedValue,
                                                        LLVMValueRef& terminatedValue, std::string& error)
{
    LLVMTypeRef ptr = LLVMPointerTypeInContext(context_, 0);
    terminatedValue = nullptr;
    arguments.reserve(node->children.size() + 1);
    parameterTypes.reserve(node->children.size() + 1);
    arguments.push_back(receiver);
    parameterTypes.push_back(ptr);
    sretSlot = nullptr;
    if (!node->referenceResult && isIndirectStructTypeKey(node->typeKey))
    {
        LLVMTypeRef carrier = llvmType(node->typeKey, error);
        if (carrier == nullptr)
        {
            return false;
        }
        sretSlot = entryBlockAbiStorage(carrier, node->typeKey, "abi.sret.slot");
        arguments.push_back(sretSlot);
        parameterTypes.push_back(ptr);
    }
    std::vector<LLVMValueRef> sourceArguments;
    std::vector<LLVMTypeRef> sourceParameterTypes;
    sourceArguments.reserve(node->children.size() - 1);
    sourceParameterTypes.reserve(node->children.size() - 1);
    assignedValue = nullptr;
    for (std::size_t index = 1; index < node->children.size(); ++index)
    {
        LLVMValueRef value = argumentOverrides != nullptr ? (*argumentOverrides)[index - 1]
                                                          : lowerExpression(node->children[index].get(), error);
        if (value == nullptr)
        {
            return false;
        }
        // EN: LKF-440: an argument that never completes (`loop { throw ...; }`) ends the block. The
        //     ordinary call path stops there; the virtual and interface paths asked for the ABI
        //     type of `never` and failed. They stop too, as collectCallArguments does.
        // ES: LKF-440: un argumento que nunca termina (`loop { throw ...; }`) cierra el bloque. La
        //     ruta de llamada ordinaria se detiene ahí; las rutas virtual y de interfaz pedían el
        //     tipo ABI de `never` y fallaban. Ahora también se detienen, como collectCallArguments.
        if (terminated())
        {
            terminatedValue = value;
            return true;
        }
        // EN: L-141. An argument that arrives as an address (a temporary materialized in its owner slot for
        //     an `in` parameter, OwnedTemporaryBorrow with a reference result) is passed as that address, as
        //     declareFunctions types the `in` parameter. Its MIR type key is the value type: asking the ABI
        //     type of a C++ record failed ("cannot map named value type"), and a 4-byte record gave i32 for a
        //     pointer operand, which the verifier rejected.
        // ES: L-141. Un argumento que llega como direccion (temporal materializado para un parametro `in`)
        //     se pasa como esa direccion; su clave de tipo MIR es la del valor.
        //     A TemporaryAddress (a trivial C++ value such as SColor) is the same case.
        const bool addressArgument =
            (node->children[index]->referenceResult ||
             node->children[index]->kind == frontend::ProjectOopMirNodeKind::TemporaryAddress) &&
            LLVMTypeOf(value) == ptr;
        LLVMTypeRef parameterType = addressArgument ? ptr : abiParameterType(node->children[index]->typeKey, error);
        if (parameterType == nullptr)
        {
            return false;
        }
        if (node->returnsAssignedValue && index + 1U == node->children.size())
        {
            assignedValue = value;
        }
        value = wrapIndirectArgument(value, node->children[index]->typeKey, error);
        if (value == nullptr)
        {
            return false;
        }
        sourceArguments.push_back(value);
        sourceParameterTypes.push_back(parameterType);
    }
    std::vector<std::size_t> parameterToSource;
    if (!callArgumentOrder(node, sourceArguments.size(), parameterToSource, error))
    {
        return false;
    }
    for (const std::size_t source : parameterToSource)
    {
        arguments.push_back(sourceArguments[source]);
        parameterTypes.push_back(sourceParameterTypes[source]);
    }
    return true;
}

LLVMValueRef OopLlvmImplementation::lowerVirtualCall(const frontend::ProjectOopMirNode* node, std::string& error,
                                                     LLVMValueRef receiverOverride,
                                                     const std::vector<LLVMValueRef>* argumentOverrides)
{
    if (!node->virtualSlot.has_value())
    {
        return failValue(error, "Macro A virtual call is missing its vtable slot");
    }
    if (node->children.empty())
    {
        return failValue(error, "Macro A virtual call is missing its receiver operand");
    }
    if (descriptorType_ == nullptr)
    {
        return failValue(error, "Macro A virtual call has no class-descriptor LLVM type");
    }
    // X2-05: an override that constructs its C++ result takes the caller's destination. / Un override que
    //     construye su resultado C++ toma el destino del llamador.
    LLVMValueRef constructedDestination = nullptr;
    if (const auto* declared = mirModel_.functionForMangledName(node->calleeName);
        declared != nullptr && declared->cppConstructedResult && !node->referenceResult)
    {
        constructedDestination = cppResultDestination_;
        cppResultDestination_ = nullptr;
        if (constructedDestination == nullptr)
        {
            return failValue(error, "the C++ result of '" + node->calleeName + "' needs a destination");
        }
    }
    LLVMValueRef receiver =
        receiverOverride != nullptr ? receiverOverride : lowerExpression(node->children.front().get(), error);
    if (receiver == nullptr)
    {
        return nullptr;
    }
    // EN: LKF-440: the expression machine evaluates the arguments before this call; when one
    //     never completes the block is already terminated, and the receiver check and target
    //     load would be emitted after its terminator. Stop here.
    // ES: LKF-440: la máquina de expresiones evalúa los argumentos antes de esta llamada; si uno
    //     nunca termina, el bloque ya está terminado y la comprobación del receptor y la carga
    //     del destino se emitirían tras su terminador. Se detiene aquí.
    if (terminated())
    {
        return receiver;
    }
    receiver = checkedReceiver(receiver, error);
    if (receiver == nullptr)
    {
        return nullptr;
    }
    LLVMTypeRef ptr = LLVMPointerTypeInContext(context_, 0);
    LLVMValueRef target = loadVirtualTarget(node, receiver, error);
    if (target == nullptr)
    {
        return nullptr;
    }
    std::vector<LLVMValueRef> arguments;
    std::vector<LLVMTypeRef> parameterTypes;
    // Win64 aggregate ABI -- the reconstructed callee type must match what
    // declareFunctions gave every override: sret slot after the receiver, pointer-typed
    // indirect struct parameters.
    LLVMValueRef sretSlot = nullptr;
    LLVMValueRef assignedValue = nullptr;
    LLVMValueRef terminatedValue = nullptr;
    if (!prepareDynamicCallArguments(node, receiver, argumentOverrides, arguments, parameterTypes, sretSlot,
                                     assignedValue, terminatedValue, error))
    {
        return nullptr;
    }
    if (terminatedValue != nullptr)
    {
        return terminatedValue;
    }
    if (constructedDestination != nullptr)
    {
        if (sretSlot != nullptr)
        {
            arguments[1] = constructedDestination;
        }
        else
        {
            arguments.insert(arguments.begin() + 1, constructedDestination);
            parameterTypes.insert(parameterTypes.begin() + 1, ptr);
        }
        sretSlot = constructedDestination;
    }
    LLVMTypeRef returnType = node->referenceResult ? ptr
                             : sretSlot != nullptr ? LLVMVoidTypeInContext(context_)
                                                   : llvmType(node->typeKey, error);
    if (returnType == nullptr)
    {
        return nullptr;
    }
    LLVMTypeRef virtualFunctionType =
        LLVMFunctionType(returnType, parameterTypes.empty() ? nullptr : parameterTypes.data(),
                         static_cast<unsigned>(parameterTypes.size()), 0);
    if (!clearCalleeDestroyedDropFlags(node, error))
    {
        return nullptr;
    }
    releaseTransferredArguments(node);
    LLVMValueRef call = buildPotentiallyThrowingCall(
        virtualFunctionType, target, arguments.data(), static_cast<unsigned>(arguments.size()),
        node->typeKey == "builtin:void" || sretSlot != nullptr ? "" : "vcall", error);
    if (call == nullptr)
    {
        return nullptr;
    }
    if (!applyMustTail(node, call, error))
    {
        return nullptr;
    }
    if (constructedDestination != nullptr)
    {
        return constructedDestination;
    }
    if (sretSlot != nullptr)
    {
        applySretAttributes(
            [&](LLVMAttributeIndex index, LLVMAttributeRef attribute)
            {
                LLVMAddCallSiteAttribute(call, index, attribute);
            },
            1U, node->typeKey);
        LLVMTypeRef carrier = llvmType(node->typeKey, error);
        return LLVMBuildLoad2(builder_, carrier, sretSlot, "abi.sret.load");
    }
    if (node->returnsAssignedValue)
    {
        if (assignedValue == nullptr)
        {
            return failValue(error, "virtual setter assignment call lost its converted value");
        }
        return assignedValue;
    }
    return call;
}

LLVMValueRef OopLlvmImplementation::loadInterfaceTarget(const frontend::ProjectOopMirNode* node, LLVMValueRef receiver,
                                                        std::string& error)
{
    if (!node->interfaceSlot.has_value() || !node->targetTypeOrdinal.has_value())
    {
        return failValue(error, "T08-F05 interface target is missing identity or method slot");
    }
    if (descriptorType_ == nullptr || interfaceMapType_ == nullptr || interfaceMapEntryType_ == nullptr)
    {
        return failValue(error, "T08-F05 interface target has no interface-map LLVM ABI types");
    }

    LLVMTypeRef ptr = LLVMPointerTypeInContext(context_, 0);
    LLVMTypeRef i64 = LLVMInt64TypeInContext(context_);
    LLVMValueRef descriptor = LLVMBuildLoad2(builder_, ptr, receiver, "interface.descriptor");
    LLVMValueRef mapAddress = LLVMBuildStructGEP2(builder_, descriptorType_, descriptor, 4, "interface.map.addr");
    LLVMValueRef map = LLVMBuildLoad2(builder_, ptr, mapAddress, "interface.map");

    LLVMBasicBlockRef mapBlock = appendBlock("interface.map.ok");
    LLVMBasicBlockRef searchBlock = appendBlock("interface.search");
    LLVMBasicBlockRef probeBlock = appendBlock("interface.probe");
    LLVMBasicBlockRef nextBlock = appendBlock("interface.next");
    LLVMBasicBlockRef foundBlock = appendBlock("interface.found");
    LLVMBasicBlockRef missingBlock = appendBlock("interface.missing");
    LLVMValueRef hasMap = LLVMBuildICmp(builder_, LLVMIntNE, map, LLVMConstNull(ptr), "interface.map.nonnull");
    LLVMBuildCondBr(builder_, hasMap, mapBlock, missingBlock);

    enterBlock(mapBlock);
    LLVMValueRef countAddress = LLVMBuildStructGEP2(builder_, interfaceMapType_, map, 0, "interface.map.count.addr");
    LLVMValueRef count = LLVMBuildLoad2(builder_, i64, countAddress, "interface.map.count");
    LLVMValueRef entriesAddress =
        LLVMBuildStructGEP2(builder_, interfaceMapType_, map, 1, "interface.map.entries.addr");
    LLVMValueRef entries = LLVMBuildLoad2(builder_, ptr, entriesAddress, "interface.map.entries");
    LLVMBuildBr(builder_, searchBlock);

    enterBlock(searchBlock);
    LLVMValueRef index = LLVMBuildPhi(builder_, i64, "interface.map.index");
    LLVMValueRef zero = LLVMConstInt(i64, 0, 0);
    LLVMValueRef initialValues[] = {zero};
    LLVMBasicBlockRef initialBlocks[] = {mapBlock};
    LLVMAddIncoming(index, initialValues, initialBlocks, 1);
    LLVMValueRef inRange = LLVMBuildICmp(builder_, LLVMIntULT, index, count, "interface.map.inrange");
    LLVMBuildCondBr(builder_, inRange, probeBlock, missingBlock);

    enterBlock(probeBlock);
    LLVMValueRef entryIndices[] = {index};
    LLVMValueRef entry = LLVMBuildGEP2(builder_, interfaceMapEntryType_, entries, entryIndices, 1, "interface.entry");
    LLVMValueRef idAddress = LLVMBuildStructGEP2(builder_, interfaceMapEntryType_, entry, 0, "interface.entry.id.addr");
    LLVMValueRef id = LLVMBuildLoad2(builder_, i64, idAddress, "interface.entry.id");
    LLVMValueRef wantedId = LLVMConstInt(i64, node->immediate, 0);
    LLVMValueRef matches = LLVMBuildICmp(builder_, LLVMIntEQ, id, wantedId, "interface.entry.matches");
    LLVMBuildCondBr(builder_, matches, foundBlock, nextBlock);

    enterBlock(nextBlock);
    LLVMValueRef one = LLVMConstInt(i64, 1, 0);
    LLVMValueRef nextIndex = LLVMBuildAdd(builder_, index, one, "interface.map.next");
    LLVMBuildBr(builder_, searchBlock);
    LLVMValueRef nextValues[] = {nextIndex};
    LLVMBasicBlockRef nextBlocks[] = {nextBlock};
    LLVMAddIncoming(index, nextValues, nextBlocks, 1);

    enterBlock(missingBlock);
    emitInterfaceDispatchTrap();

    enterBlock(foundBlock);
    return loadInterfaceMethodSlot(node, entry, ptr, i64);
}

void OopLlvmImplementation::emitInterfaceDispatchTrap()
{
    LLVMValueRef reason = LLVMConstInt(LLVMInt32TypeInContext(context_),
                                       static_cast<std::uint64_t>(LlvmTrapReason::InterfaceDispatchFailure), 0);
    LLVMValueRef trapArguments[] = {reason};
    buildNoUnwindCall(trapFunctionType_, trapFunction_, trapArguments, 1, "");
    LLVMBuildUnreachable(builder_);
}

LLVMValueRef OopLlvmImplementation::loadInterfaceMethodSlot(const frontend::ProjectOopMirNode* node, LLVMValueRef entry,
                                                            LLVMTypeRef ptr, LLVMTypeRef i64)
{
    LLVMValueRef tableAddress =
        LLVMBuildStructGEP2(builder_, interfaceMapEntryType_, entry, 1, "interface.entry.table.addr");
    LLVMValueRef methodTable = LLVMBuildLoad2(builder_, ptr, tableAddress, "interface.method.table");
    LLVMValueRef slotIndex = LLVMConstInt(i64, *node->interfaceSlot, 0);
    LLVMValueRef slotIndices[] = {slotIndex};
    LLVMValueRef slotAddress = LLVMBuildGEP2(builder_, ptr, methodTable, slotIndices, 1, "interface.slot.addr");
    return LLVMBuildLoad2(builder_, ptr, slotAddress, "interface.target");
}

LLVMValueRef OopLlvmImplementation::lowerInterfaceCall(const frontend::ProjectOopMirNode* node, std::string& error,
                                                       LLVMValueRef receiverOverride,
                                                       const std::vector<LLVMValueRef>* argumentOverrides)
{
    if (!node->interfaceSlot.has_value() || !node->targetTypeOrdinal.has_value())
    {
        return failValue(error, "Stage 36 interface call is missing interface identity or method slot");
    }
    if (node->children.empty())
    {
        return failValue(error, "Stage 36 interface call is missing its receiver operand");
    }
    if (descriptorType_ == nullptr || interfaceMapType_ == nullptr || interfaceMapEntryType_ == nullptr)
    {
        return failValue(error, "Stage 36 interface call has no interface-map LLVM ABI types");
    }

    LLVMValueRef receiver =
        receiverOverride != nullptr ? receiverOverride : lowerExpression(node->children.front().get(), error);
    if (receiver == nullptr)
    {
        return nullptr;
    }
    // LKF-440: as in lowerVirtualCall. / LKF-440: como en lowerVirtualCall.
    if (terminated())
    {
        return receiver;
    }
    receiver = checkedReceiver(receiver, error);
    if (receiver == nullptr)
    {
        return nullptr;
    }

    LLVMTypeRef ptr = LLVMPointerTypeInContext(context_, 0);
    LLVMValueRef target = loadInterfaceTarget(node, receiver, error);
    if (target == nullptr)
    {
        return nullptr;
    }

    // Win64 aggregate ABI -- same reconstruction rule as lowerVirtualCall: the callee type
    // must match what declareFunctions gave every implementation.
    LLVMValueRef sretSlot = nullptr;
    std::vector<LLVMValueRef> arguments;
    std::vector<LLVMTypeRef> parameterTypes;
    LLVMValueRef assignedValue = nullptr;
    LLVMValueRef terminatedValue = nullptr;
    if (!prepareDynamicCallArguments(node, receiver, argumentOverrides, arguments, parameterTypes, sretSlot,
                                     assignedValue, terminatedValue, error))
    {
        return nullptr;
    }
    if (terminatedValue != nullptr)
    {
        return terminatedValue;
    }
    LLVMTypeRef returnType = node->referenceResult ? ptr
                             : sretSlot != nullptr ? LLVMVoidTypeInContext(context_)
                                                   : llvmType(node->typeKey, error);
    if (returnType == nullptr)
    {
        return nullptr;
    }
    LLVMTypeRef interfaceFunctionType =
        LLVMFunctionType(returnType, parameterTypes.empty() ? nullptr : parameterTypes.data(),
                         static_cast<unsigned>(parameterTypes.size()), 0);
    if (!clearCalleeDestroyedDropFlags(node, error))
    {
        return nullptr;
    }
    releaseTransferredArguments(node);
    LLVMValueRef interfaceCall = buildPotentiallyThrowingCall(
        interfaceFunctionType, target, arguments.data(), static_cast<unsigned>(arguments.size()),
        node->typeKey == "builtin:void" || sretSlot != nullptr ? "" : "icall", error);
    if (interfaceCall == nullptr)
    {
        return nullptr;
    }
    if (!applyMustTail(node, interfaceCall, error))
    {
        return nullptr;
    }
    if (sretSlot != nullptr)
    {
        applySretAttributes(
            [&](LLVMAttributeIndex attributeIndex, LLVMAttributeRef attribute)
            {
                LLVMAddCallSiteAttribute(interfaceCall, attributeIndex, attribute);
            },
            1U, node->typeKey);
        LLVMTypeRef carrier = llvmType(node->typeKey, error);
        return LLVMBuildLoad2(builder_, carrier, sretSlot, "abi.sret.load");
    }
    if (node->returnsAssignedValue)
    {
        if (assignedValue == nullptr)
        {
            return failValue(error, "interface setter assignment call lost its converted value");
        }
        return assignedValue;
    }
    return interfaceCall;
}

} // namespace nativesharp::llvm_backend
