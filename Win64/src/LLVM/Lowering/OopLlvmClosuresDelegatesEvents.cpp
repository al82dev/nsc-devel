#include "../Internal/OopLlvmImplementation.h"
#include "../Internal/CppBoolAbi.h"
#include "../Internal/CppDllExportHelper.h"
#include "../Internal/CppSysVRecordAbi.h"
#include "../Internal/CppRegCallFloatAbi.h"
#include "../Internal/DropCase.h"
#include "../Internal/OopLlvmDirectCFunction.h"
#include "../Internal/LlvmExpressionFrame.h"
#include "../Internal/MatchValuePop.h"
#include "OopLlvmSupport.h"

#include "nativesharp/Interop/CppRecordDeclaration.h"
#include "nativesharp/Interop/LibraryMetadata.h"
#include "nativesharp/Interop/CppAbiPlan.h"
#include "nativesharp/Interop/CppScalarTypeMapping.h"
#include "nativesharp/Interop/CppAbiPlanQueries.h"
#include "nativesharp/Interop/CppSysVRecordAbiValidation.h"
#include "nativesharp/Interop/CppRegCallAbiValidation.h"
#include "nativesharp/Interop/CppVariadicAbiValidation.h"

namespace nativesharp::llvm_backend
{
using namespace llvm_api;

bool OopLlvmImplementation::emitGuard(LLVMValueRef valid, LlvmTrapReason reason, std::string_view stem,
                                      std::string& error)
{
    if (valid == nullptr || trapFunction_ == nullptr || currentFunction_ == nullptr)
    {
        return fail(error, "Stage 41 cannot emit runtime guard");
    }
    LLVMBasicBlockRef okBlock = appendBlock(std::string(stem) + ".ok");
    LLVMBasicBlockRef trapBlock = appendBlock(std::string(stem) + ".trap");
    LLVMBuildCondBr(builder_, valid, okBlock, trapBlock);
    enterBlock(trapBlock);
    LLVMValueRef reasonValue = LLVMConstInt(LLVMInt32TypeInContext(context_), static_cast<std::uint64_t>(reason), 0);
    LLVMValueRef args[] = {reasonValue};
    buildNoUnwindCall(trapFunctionType_, trapFunction_, args, 1, "");
    LLVMBuildUnreachable(builder_);
    enterBlock(okBlock);
    return true;
}

LLVMValueRef OopLlvmImplementation::byteOffset(LLVMValueRef base, std::uint64_t offset, const char* name)
{
    LLVMValueRef index = LLVMConstInt(LLVMInt64TypeInContext(context_), offset, 0);
    LLVMValueRef indices[] = {index};
    return LLVMBuildGEP2(builder_, LLVMInt8TypeInContext(context_), base, indices, 1, name);
}

std::pair<std::uint64_t, std::uint64_t> OopLlvmImplementation::captureValueLayout(std::string_view typeKey,
                                                                                  std::string& error) const
{
    if (const frontend::ProjectOopMirStructLayout* layout = findStructLayout(mirModel_, typeKey); layout != nullptr)
    {
        return {layout->size, layout->alignment};
    }
    if (typeKey.starts_with("type:") && !typeKey.ends_with('*'))
    {
        if (const auto ordinal = nameLookup_.typeOrdinalForIdentity(typeKey.substr(5)))
        {
            if (const auto* imported = nameLookup_.cppImportedType(*ordinal);
                imported && imported->objectLayout && !imported->isIncomplete)
            {
                return {imported->objectLayout->sizeBytes, imported->objectLayout->alignmentBytes};
            }
        }
    }
    if (const frontend::builtins::IntegerTypeInfo* info = frontend::builtins::findIntegerType(typeKey); info != nullptr)
    {
        const std::uint64_t bytes = std::max<std::uint64_t>(1, info->width / 8U);
        return {bytes, bytes};
    }
    if (const frontend::builtins::IntegerTypeInfo* info = findEnumUnderlyingInfo(nameLookup_, typeKey); info != nullptr)
    {
        const std::uint64_t bytes = std::max<std::uint64_t>(1, info->width / 8U);
        return {bytes, bytes};
    }
    if (typeKey == "builtin:bool" || typeKey == "builtin:char")
    {
        return {1, 1};
    }
    if (typeKey == "builtin:float")
    {
        return {4, 4};
    }
    if (typeKey == "builtin:double")
    {
        return {8, 8};
    }
    if (typeKey == "builtin:string" || frontend::ProjectTypeConversion::isNativeArray(typeKey) ||
        isPointerLikeType(typeKey) || isClassReferenceType(nameLookup_, typeKey) ||
        isDelegateReferenceType(nameLookup_, typeKey))
    {
        return {8, 8};
    }
    if (const std::optional<std::string> element = frontend::ProjectMemberModel::fixedArrayElementTypeKey(typeKey);
        element.has_value())
    {
        const std::optional<std::uint64_t> count = frontend::ProjectMemberModel::fixedArrayCount(typeKey);
        const auto [elementSize, elementAlignment] = captureValueLayout(*element, error);
        if (!count.has_value() || elementSize == 0)
        {
            if (error.empty())
            {
                error = "E11 cannot size captured fixed array '" + std::string(typeKey) + "'";
            }
            return {0, 0};
        }
        return {elementSize * *count, elementAlignment};
    }
    error = "E11 cannot determine capture-cell layout for '" + std::string(typeKey) + "'";
    return {0, 0};
}

bool OopLlvmImplementation::ensureCaptureCellRuntime(std::string& error)
{
    if (captureCellRetainFunction_ != nullptr && captureCellReleaseFunction_ != nullptr)
    {
        return true;
    }
    LLVMTypeRef ptr = LLVMPointerTypeInContext(context_, 0);
    LLVMTypeRef parameters[] = {ptr};
    captureCellFunctionType_ = LLVMFunctionType(LLVMVoidTypeInContext(context_), parameters, 1, 0);
    captureCellRetainFunction_ =
        LLVMAddFunction(module_, "__nativesharp_capture_cell_retain", captureCellFunctionType_);
    captureCellReleaseFunction_ =
        LLVMAddFunction(module_, "__nativesharp_capture_cell_release", captureCellFunctionType_);
    if (captureCellRetainFunction_ == nullptr || captureCellReleaseFunction_ == nullptr)
    {
        return fail(error, "E11 could not declare capture-cell lifetime helpers");
    }
    // These helpers are implementation details emitted on demand in every code unit that
    // owns capturing-lambda code. Calls never cross module boundaries, so internal linkage is
    // the precise contract and prevents duplicate strong definitions at the final link.
    LLVMSetLinkage(captureCellRetainFunction_, LLVMInternalLinkage);
    LLVMSetLinkage(captureCellReleaseFunction_, LLVMInternalLinkage);

    LLVMBuilderRef helper = LLVMCreateBuilderInContext(context_);
    LLVMBasicBlockRef retainEntry = LLVMAppendBasicBlockInContext(context_, captureCellRetainFunction_, "entry");
    LLVMPositionBuilderAtEnd(helper, retainEntry);
    LLVMValueRef retainCell = LLVMGetParam(captureCellRetainFunction_, 0);
    LLVMBuildAtomicRMW(helper, LLVMAtomicRMWBinOpAdd, retainCell, LLVMConstInt(LLVMInt64TypeInContext(context_), 1, 0),
                       LLVMAtomicOrderingSequentiallyConsistent, 0);
    LLVMBuildRetVoid(helper);

    LLVMBasicBlockRef releaseEntry = LLVMAppendBasicBlockInContext(context_, captureCellReleaseFunction_, "entry");
    LLVMBasicBlockRef releaseFree = LLVMAppendBasicBlockInContext(context_, captureCellReleaseFunction_, "free");
    LLVMBasicBlockRef releaseDone = LLVMAppendBasicBlockInContext(context_, captureCellReleaseFunction_, "done");
    LLVMPositionBuilderAtEnd(helper, releaseEntry);
    LLVMValueRef releaseCell = LLVMGetParam(captureCellReleaseFunction_, 0);
    LLVMValueRef oldCount = LLVMBuildAtomicRMW(helper, LLVMAtomicRMWBinOpAdd, releaseCell,
                                               LLVMConstInt(LLVMInt64TypeInContext(context_), ~std::uint64_t{0}, 0),
                                               LLVMAtomicOrderingSequentiallyConsistent, 0);
    LLVMValueRef last = LLVMBuildICmp(helper, LLVMIntEQ, oldCount, LLVMConstInt(LLVMInt64TypeInContext(context_), 1, 0),
                                      "capture.cell.last");
    LLVMBuildCondBr(helper, last, releaseFree, releaseDone);
    LLVMPositionBuilderAtEnd(helper, releaseFree);
    LLVMValueRef freeArguments[] = {releaseCell};
    LLVMBuildCall2(helper, deallocationFunctionType_, deallocationFunction_, freeArguments, 1, "");
    LLVMBuildBr(helper, releaseDone);
    LLVMPositionBuilderAtEnd(helper, releaseDone);
    LLVMBuildRetVoid(helper);
    LLVMDisposeBuilder(helper);
    return true;
}

LLVMValueRef OopLlvmImplementation::allocateCaptureCell(std::string_view typeKey, LLVMValueRef& valueAddress,
                                                        std::string_view stem, std::string& error)
{
    if (!ensureCaptureCellRuntime(error))
    {
        return nullptr;
    }
    const auto [valueSize, valueAlignment] = captureValueLayout(typeKey, error);
    if (valueSize == 0 || valueAlignment == 0)
    {
        return nullptr;
    }
    const std::uint64_t valueOffset = ((8U + valueAlignment - 1U) / valueAlignment) * valueAlignment;
    LLVMValueRef bytes = LLVMConstInt(LLVMInt64TypeInContext(context_), valueOffset + valueSize, 0);
    LLVMValueRef arguments[] = {bytes};
    LLVMValueRef cell = buildNoUnwindCall(allocationFunctionType_, allocationFunction_, arguments, 1,
                                          (std::string(stem) + ".cell").c_str());
    cell = checkedStage42Allocation(cell, std::string(stem) + ".cell.alloc", error);
    if (cell == nullptr)
    {
        return nullptr;
    }
    LLVMBuildStore(builder_, LLVMConstInt(LLVMInt64TypeInContext(context_), 1, 0), cell);
    valueAddress = byteOffset(cell, valueOffset, (std::string(stem) + ".value.addr").c_str());
    return cell;
}

LLVMValueRef OopLlvmImplementation::captureCellValueAddress(LLVMValueRef cell, std::string_view typeKey,
                                                            std::string_view stem, std::string& error)
{
    const auto [valueSize, valueAlignment] = captureValueLayout(typeKey, error);
    if (cell == nullptr || valueSize == 0 || valueAlignment == 0)
    {
        return nullptr;
    }
    const std::uint64_t valueOffset = ((8U + valueAlignment - 1U) / valueAlignment) * valueAlignment;
    return byteOffset(cell, valueOffset, (std::string(stem) + ".value.addr").c_str());
}

void OopLlvmImplementation::retainCaptureCell(LLVMValueRef cell)
{
    LLVMValueRef arguments[] = {cell};
    buildNoUnwindCall(captureCellFunctionType_, captureCellRetainFunction_, arguments, 1, "");
}

void OopLlvmImplementation::releaseCaptureCell(LLVMValueRef cell)
{
    LLVMValueRef arguments[] = {cell};
    buildNoUnwindCall(captureCellFunctionType_, captureCellReleaseFunction_, arguments, 1, "");
}

void OopLlvmImplementation::releaseOwnedCaptureCells()
{
    for (LLVMValueRef cell : ownedCaptureCells_)
    {
        releaseCaptureCell(cell);
    }
}

LLVMBasicBlockRef OopLlvmImplementation::captureCellExceptionalCleanup(std::string& error)
{
    if (captureCellExceptionalCleanupBlock_ != nullptr)
    {
        return captureCellExceptionalCleanupBlock_;
    }
    if (ownedCaptureCells_.empty())
    {
        return nullptr;
    }

    LLVMBasicBlockRef sourceBlock = LLVMGetInsertBlock(builder_);
    if (sourceBlock == nullptr)
    {
        error = "E11 cannot emit capture-cell exceptional cleanup without an insertion block";
        return nullptr;
    }

    const std::vector<FuncletContext> savedFunclets = funcletStack_;
    captureCellExceptionalCleanupBlock_ = appendBlock("eh.capture.cells");
    enterBlock(captureCellExceptionalCleanupBlock_);
    LLVMValueRef cleanupPad = LLVMBuildCleanupPad(builder_, nullptr, nullptr, 0, "eh.capture.cells.pad");
    if (cleanupPad == nullptr)
    {
        captureCellExceptionalCleanupBlock_ = nullptr;
        enterBlock(sourceBlock);
        error = "E11 failed to create the function-level capture-cell cleanuppad";
        return nullptr;
    }

    // The release calls are emitted inside this funclet and therefore carry the required
    // operand bundle on Windows SEH. The cells themselves dominate the block because all are
    // allocated in the function entry before statement lowering starts.
    funcletStack_.clear();
    funcletStack_.push_back(FuncletContext{cleanupPad, FuncletKind::Cleanup, 0, nullptr, nullptr});
    releaseOwnedCaptureCells();
    LLVMBuildCleanupRet(builder_, cleanupPad, nullptr);
    funcletStack_ = savedFunclets;
    enterBlock(sourceBlock);
    return captureCellExceptionalCleanupBlock_;
}

LLVMValueRef OopLlvmImplementation::closureContextDestroy(std::string_view calleeName, std::size_t captureCount,
                                                          std::string& error)
{
    const auto existing = closureContextDestroyFunctions_.find(std::string(calleeName));
    if (existing != closureContextDestroyFunctions_.end())
    {
        return existing->second;
    }
    if (!ensureCaptureCellRuntime(error))
    {
        return nullptr;
    }

    const frontend::ProjectOopMirFunction* origin = mirModel_.functionForMangledName(calleeName);
    if (origin == nullptr || origin->captureTypeKeys.size() != captureCount ||
        origin->captureModes.size() != captureCount || origin->captureOwnsValues.size() != captureCount)
    {
        return failValue(error, "T08-F03 closure destroy lost capture ownership metadata");
    }

    const std::string name = "__nsc_closure_context_destroy_" + std::string(calleeName);
    LLVMMetadataRef subprogram = nullptr;
    SourceRange debugRange;
    LLVMValueRef function = createClosureContextDestroyFunction(*origin, name, debugRange, subprogram, error);
    if (function == nullptr)
    {
        return nullptr;
    }
    if (!emitClosureContextDestroyFunctionBody(function, *origin, captureCount, debugRange, subprogram, error))
    {
        return nullptr;
    }
    closureContextDestroyFunctions_[std::string(calleeName)] = function;
    return function;
}

LLVMValueRef OopLlvmImplementation::createClosureContextDestroyFunction(const frontend::ProjectOopMirFunction& origin,
                                                                        std::string_view name, SourceRange& debugRange,
                                                                        LLVMMetadataRef& subprogram, std::string& error)
{
    LLVMTypeRef ptr = LLVMPointerTypeInContext(context_, 0);
    LLVMTypeRef parameters[] = {ptr};
    LLVMTypeRef functionType = LLVMFunctionType(LLVMVoidTypeInContext(context_), parameters, 1, 0);
    LLVMValueRef function = LLVMAddFunction(module_, std::string(name).c_str(), functionType);
    if (function == nullptr)
    {
        return failValue(error, "E11 could not create closure-context destroy helper");
    }
    if (memberModel_ != nullptr && origin.memberOrdinal < memberModel_->members().size() &&
        origin.declaringTypeOrdinal < nameLookup_.namedTypes().size())
    {
        const frontend::ClassMemberSymbol& member = memberModel_->members()[origin.memberOrdinal];
        debugRange = member.range;
        if (origin.body != nullptr && origin.body->syntax != nullptr && origin.body->syntax->range().isValid())
        {
            debugRange = origin.body->syntax->range();
        }
        std::string displayName =
            nameLookup_.namedTypes()[origin.declaringTypeOrdinal].identity.fullyQualifiedName() + "." + member.name;
        if (origin.isLambda)
        {
            displayName += ".lambda#" + std::to_string(origin.lambdaOrdinal.value_or(0));
        }
        displayName += " [generated: closure context destroy]";
        const std::vector<std::string> debugParameters = {"builtin:void*"};
        subprogram = createSynthesizedDebugSubprogram(debugRange, displayName, name, "builtin:void", debugParameters,
                                                      true, false);
    }
    else if (origin.isLambda && memberModel_ != nullptr && origin.memberOrdinal >= memberModel_->members().size() &&
             origin.declaringTypeOrdinal == nameLookup_.namedTypes().size() && origin.body != nullptr &&
             origin.body->syntax != nullptr && origin.body->syntax->range().isValid())
    {
        debugRange = origin.body->syntax->range();
        const std::string displayName = origin.mangledName + " [generated: closure context destroy]";
        const std::vector<std::string> debugParameters = {"builtin:void*"};
        subprogram = createSynthesizedDebugSubprogram(debugRange, displayName, name, "builtin:void", debugParameters,
                                                      true, false);
    }
    if (debugBuilder_ != nullptr && subprogram == nullptr)
    {
        return failValue(error,
                         "failed to create debug subprogram for closure-context destroy helper " + std::string(name));
    }
    if (subprogram != nullptr)
    {
        LLVMSetSubprogram(function, subprogram);
    }
    return function;
}

bool OopLlvmImplementation::dropClosureContextCaptures(LLVMValueRef environment,
                                                       const frontend::ProjectOopMirFunction& origin,
                                                       std::size_t captureCount, std::string& error)
{
    LLVMTypeRef ptr = LLVMPointerTypeInContext(context_, 0);
    for (std::size_t index = 0; index < captureCount; ++index)
    {
        LLVMValueRef slot = byteOffset(environment, static_cast<std::uint64_t>(index) * 8U, "closure.cell.slot");
        LLVMValueRef cell = LLVMBuildLoad2(builder_, ptr, slot, "closure.cell");
        if (origin.captureModes[index] == language::CaptureMode::Move && origin.captureOwnsValues[index])
        {
            const std::string& typeKey = origin.captureTypeKeys[index];
            LLVMValueRef valueAddress = captureCellValueAddress(cell, typeKey, "closure.owned.capture", error);
            if (valueAddress == nullptr)
            {
                return false;
            }
            if (requiresOwnedDestruction(typeKey))
            {
                LLVMValueRef value = LLVMBuildLoad2(builder_, ptr, valueAddress, "closure.owned.capture.load");
                LLVMBuildStore(builder_, LLVMConstNull(ptr), valueAddress);
                if (!emitOwnedPointerDestroy(value, typeKey, "closure.owned.capture.destroy", error))
                {
                    return false;
                }
            }
            else if (!emitValueDropAddress(valueAddress, typeKey, "closure.owned.capture.drop", error))
            {
                return false;
            }
        }
        releaseCaptureCell(cell);
    }
    return true;
}

bool OopLlvmImplementation::emitClosureContextDestroyFunctionBody(LLVMValueRef function,
                                                                  const frontend::ProjectOopMirFunction& origin,
                                                                  std::size_t captureCount,
                                                                  const SourceRange& debugRange,
                                                                  LLVMMetadataRef subprogram, std::string& error)
{
    LLVMBuilderRef savedBuilder = builder_;
    LLVMValueRef savedFunction = currentFunction_;
    const frontend::ProjectOopMirFunction* savedMirFunction = currentMirFunction_;
    const std::size_t savedBlockCounter = blockCounter_;
    const std::vector<std::size_t> savedActiveCleanupRegions = activeCleanupRegions_;
    const std::vector<ExceptionHandlerContext> savedExceptionHandlers = exceptionHandlerStack_;
    const std::vector<FuncletContext> savedFunclets = funcletStack_;
    const std::vector<LLVMValueRef> savedOwnedCaptureCells = ownedCaptureCells_;
    LLVMBasicBlockRef savedCaptureCellCleanup = captureCellExceptionalCleanupBlock_;
    LLVMBuilderRef helper = LLVMCreateBuilderInContext(context_);
    builder_ = helper;
    currentFunction_ = function;
    currentMirFunction_ = nullptr;
    blockCounter_ = 0;
    activeCleanupRegions_.clear();
    exceptionHandlerStack_.clear();
    funcletStack_.clear();
    ownedCaptureCells_.clear();
    captureCellExceptionalCleanupBlock_ = nullptr;
    const auto restoreLoweringState = [&]()
    {
        builder_ = savedBuilder;
        currentFunction_ = savedFunction;
        currentMirFunction_ = savedMirFunction;
        blockCounter_ = savedBlockCounter;
        activeCleanupRegions_ = savedActiveCleanupRegions;
        exceptionHandlerStack_ = savedExceptionHandlers;
        funcletStack_ = savedFunclets;
        ownedCaptureCells_ = savedOwnedCaptureCells;
        captureCellExceptionalCleanupBlock_ = savedCaptureCellCleanup;
    };
    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context_, function, "entry");
    enterBlock(entry);
    {
        ScopedDebugLocation generatedLocation(builder_, debugSubprogramLocation(debugRange, subprogram));
        LLVMValueRef environment = LLVMGetParam(function, 0);
        LLVMSetValueName2(environment, "context", 7);
        if (!dropClosureContextCaptures(environment, origin, captureCount, error))
        {
            restoreLoweringState();
            LLVMDisposeBuilder(helper);
            return false;
        }
        LLVMValueRef freeArguments[] = {environment};
        buildNoUnwindCall(deallocationFunctionType_, deallocationFunction_, freeArguments, 1, "");
        LLVMBuildRetVoid(builder_);
    }
    restoreLoweringState();
    LLVMDisposeBuilder(helper);
    return true;
}

LLVMValueRef OopLlvmImplementation::checkedStage42Allocation(LLVMValueRef memory, std::string_view stem,
                                                             std::string& error)
{
    if (memory == nullptr)
    {
        return nullptr;
    }
    LLVMValueRef notNull =
        LLVMBuildICmp(builder_, LLVMIntNE, memory, LLVMConstNull(LLVMPointerTypeInContext(context_, 0)),
                      (std::string(stem) + ".nonnull").c_str());
    return emitGuard(notNull, LlvmTrapReason::AllocationFailure, stem, error) ? memory : nullptr;
}

LLVMValueRef OopLlvmImplementation::allocateDelegateCell(LLVMValueRef code, LLVMValueRef receiver,
                                                         LLVMValueRef contextDestroy, std::string_view stem,
                                                         std::string& error)
{
    // Native ABI 1.0, delegate ABI 1:
    //   +0  code pointer
    //   +8  receiver/closure environment
    //   +16 optional context destroy function
    //   +24 cell free function
    // Both callbacks are addresses from the PRODUCER module. A consumer may therefore own and
    // destroy a delegate returned by a DLL without guessing which allocator created either
    // allocation. The old 16-byte cell had no route back to its producer and leaked closures.
    LLVMValueRef bytes = LLVMConstInt(LLVMInt64TypeInContext(context_), interop::kManagedDelegateCellSize, 0);
    LLVMValueRef allocArgs[] = {bytes};
    LLVMValueRef cell = buildNoUnwindCall(allocationFunctionType_, allocationFunction_, allocArgs, 1,
                                          (std::string(stem) + ".cell").c_str());
    cell = checkedStage42Allocation(cell, std::string(stem) + ".alloc", error);
    if (cell == nullptr)
    {
        return nullptr;
    }
    LLVMBuildStore(builder_, code, cell);
    LLVMValueRef receiverAddress = byteOffset(cell, 8, (std::string(stem) + ".receiver.addr").c_str());
    LLVMBuildStore(builder_, receiver, receiverAddress);
    LLVMValueRef contextDestroyAddress = byteOffset(cell, 16, (std::string(stem) + ".context.destroy.addr").c_str());
    LLVMBuildStore(builder_, contextDestroy, contextDestroyAddress);
    LLVMValueRef cellFreeAddress = byteOffset(cell, 24, (std::string(stem) + ".cell.free.addr").c_str());
    LLVMBuildStore(builder_, deallocationFunction_, cellFreeAddress);
    return cell;
}

bool OopLlvmImplementation::emitDelegateDestroy(LLVMValueRef cell, std::string_view stem, std::string& error)
{
    LLVMTypeRef ptr = LLVMPointerTypeInContext(context_, 0);
    LLVMBasicBlockRef destroyBlock = appendBlock(std::string(stem) + ".destroy");
    LLVMBasicBlockRef doneBlock = appendBlock(std::string(stem) + ".done");
    LLVMValueRef isNull =
        LLVMBuildICmp(builder_, LLVMIntEQ, cell, LLVMConstNull(ptr), (std::string(stem) + ".isnull").c_str());
    LLVMBuildCondBr(builder_, isNull, doneBlock, destroyBlock);
    enterBlock(destroyBlock);

    LLVMValueRef context =
        LLVMBuildLoad2(builder_, ptr, byteOffset(cell, 8, "delegate.destroy.context.addr"), "delegate.destroy.context");
    LLVMValueRef destroyContext = LLVMBuildLoad2(builder_, ptr, byteOffset(cell, 16, "delegate.destroy.callback.addr"),
                                                 "delegate.destroy.callback");
    LLVMValueRef hasContext =
        LLVMBuildICmp(builder_, LLVMIntNE, context, LLVMConstNull(ptr), "delegate.destroy.has.context");
    LLVMValueRef hasDestroy =
        LLVMBuildICmp(builder_, LLVMIntNE, destroyContext, LLVMConstNull(ptr), "delegate.destroy.has.callback");
    LLVMValueRef destroyEnvironment = LLVMBuildAnd(builder_, hasContext, hasDestroy, "delegate.destroy.environment");
    LLVMBasicBlockRef environmentBlock = appendBlock(std::string(stem) + ".environment");
    LLVMBasicBlockRef freeCellBlock = appendBlock(std::string(stem) + ".cell");
    LLVMBuildCondBr(builder_, destroyEnvironment, environmentBlock, freeCellBlock);

    enterBlock(environmentBlock);
    LLVMValueRef contextArguments[] = {context};
    buildNoUnwindCall(deallocationFunctionType_, destroyContext, contextArguments, 1, "");
    LLVMBuildBr(builder_, freeCellBlock);

    enterBlock(freeCellBlock);
    LLVMValueRef freeCell = LLVMBuildLoad2(builder_, ptr, byteOffset(cell, 24, "delegate.destroy.cell.callback.addr"),
                                           "delegate.destroy.cell.callback");
    LLVMValueRef callbackPresent =
        LLVMBuildICmp(builder_, LLVMIntNE, freeCell, LLVMConstNull(ptr), "delegate.destroy.cell.callback.present");
    LLVMBasicBlockRef callbackBlock = appendBlock(std::string(stem) + ".cell.callback");
    LLVMBuildCondBr(builder_, callbackPresent, callbackBlock, doneBlock);
    enterBlock(callbackBlock);
    LLVMValueRef cellArguments[] = {cell};
    buildNoUnwindCall(deallocationFunctionType_, freeCell, cellArguments, 1, "");
    LLVMBuildBr(builder_, doneBlock);
    enterBlock(doneBlock);
    return error.empty();
}

LLVMValueRef OopLlvmImplementation::closureCaptureCell(const frontend::ProjectOopMirNode* node, std::string& error)
{
    return closureCaptureCellAt(static_cast<std::size_t>(node->immediate), error);
}

LLVMValueRef OopLlvmImplementation::closureCaptureCellAt(std::size_t capture, std::string& error)
{
    if (currentMirFunction_ == nullptr || !currentMirFunction_->isLambda ||
        !currentMirFunction_->hasClosureEnvironment || closureEnvironment_ == nullptr)
    {
        return failValue(error, "E11 closure capture has no environment receiver");
    }
    if (capture >= currentMirFunction_->captureTypeKeys.size())
    {
        return failValue(error, "E11 closure capture ordinal is invalid");
    }
    LLVMValueRef slot =
        byteOffset(closureEnvironment_, static_cast<std::uint64_t>(capture) * 8U, "closure.capture.cell.addr");
    return LLVMBuildLoad2(builder_, LLVMPointerTypeInContext(context_, 0), slot, "closure.capture.cell");
}

LLVMValueRef OopLlvmImplementation::closureCaptureAddress(const frontend::ProjectOopMirNode* node, std::string& error)
{
    const std::size_t capture = static_cast<std::size_t>(node->immediate);
    if (const auto cached = closureCaptureAddresses_.find(capture); cached != closureCaptureAddresses_.end())
    {
        return cached->second;
    }
    return closureCaptureValueAddress(capture, node->typeKey, error);
}

LLVMValueRef OopLlvmImplementation::closureCaptureValueAddress(std::size_t capture, std::string_view typeKey,
                                                               std::string& error)
{
    LLVMValueRef cell = closureCaptureCellAt(capture, error);
    if (cell == nullptr)
    {
        return nullptr;
    }
    const auto [valueSize, valueAlignment] = captureValueLayout(typeKey, error);
    if (valueSize == 0 || valueAlignment == 0)
    {
        return nullptr;
    }
    const std::uint64_t valueOffset = ((8U + valueAlignment - 1U) / valueAlignment) * valueAlignment;
    return byteOffset(cell, valueOffset, "closure.capture.value.addr");
}

// ES: La dirección de cada captura se calcula aquí, al entrar a la lambda, y la reutilizan todos
// los accesos (closureCaptureAddress); así sigue viva en todo el cuerpo y la variable de
// depuración tiene ubicación en todo él.
// EN: Each capture's address is computed here, on entry to the lambda, and every access reuses it
// (closureCaptureAddress); it therefore stays live across the whole body and the debug variable
// has a location throughout it.
//
// ES: Antes, la variable de depuración de una captura se declaraba en su primer uso, sobre una
// dirección calculada ahí, y cada lectura añadía además un dbg.value con el valor cargado. LLVM
// mezclaba ambas descripciones: en DeepFunctional, dentro de la lambda, `calls` aparecía como
// `<optimized out>` y `bias` no aparecía antes de su primera lectura. Ahora cada captura se declara
// una sola vez al entrar a la lambda, sobre la dirección de su valor dentro de la celda compartida,
// así el depurador lee el valor vivo (las capturas son por referencia) en todo el cuerpo.
// EN: The debug variable of a capture used to be declared at its first use, over an address computed
// there, and every read also added a dbg.value with the loaded value. LLVM mixed both descriptions:
// in DeepFunctional, inside the lambda, `calls` showed as `<optimized out>` and `bias` did not exist
// before its first read. Each capture is now declared once on entry to the lambda, over the address
// of its value inside the shared cell, so the debugger reads the live value (captures are by
// reference) throughout the body.
void OopLlvmImplementation::emitClosureCaptureDebugVariables(const frontend::ProjectOopMirFunction& function)
{
    if (!function.isLambda || !function.hasClosureEnvironment || closureEnvironment_ == nullptr)
    {
        return;
    }
    for (std::size_t capture = 0; capture < function.captureTypeKeys.size(); ++capture)
    {
        std::string ignored;
        LLVMValueRef address = closureCaptureValueAddress(capture, function.captureTypeKeys[capture], ignored);
        if (address != nullptr)
        {
            closureCaptureAddresses_.emplace(capture, address);
        }
    }
    if (debugInformation_ != DebugInformationKind::Full || currentDebugSubprogram_ == nullptr ||
        function.body == nullptr || function.body->syntax == nullptr || !function.body->syntax->range().isValid())
    {
        return;
    }
    const SourceRange range = function.body->syntax->range();
    LLVMMetadataRef file = debugFile(range.begin());
    if (file == nullptr)
    {
        return;
    }
    const source::SourcePosition position = sourceManager_->getPosition(range.begin());
    // ES: En orden de captura, para que la salida sea determinista.
    // EN: In capture order, so the output is deterministic.
    for (std::size_t capture = 0; capture < function.captureTypeKeys.size(); ++capture)
    {
        const auto cached = closureCaptureAddresses_.find(capture);
        if (cached == closureCaptureAddresses_.end())
        {
            continue;
        }
        LLVMValueRef address = cached->second;
        const std::string name = capture < function.captureNames.size() && !function.captureNames[capture].empty()
                                     ? function.captureNames[capture]
                                     : "capture#" + std::to_string(capture);
        LLVMMetadataRef type = debugType(function.captureTypeKeys[capture]);
        if (type == nullptr)
        {
            continue;
        }
        // ES: La dirección se guarda en una ranura del bloque de entrada y la variable se declara
        // sobre esa ranura con DW_OP_deref: la variable vive en la dirección guardada. Así tiene
        // ubicación en memoria durante todo el cuerpo (una dirección en registro dura sólo hasta
        // que el registro se reutiliza) y CodeView la describe como referencia al tipo de la
        // captura, que es lo que es: las capturas son por referencia.
        // EN: The address is stored in an entry-block slot and the variable is declared over that
        // slot with DW_OP_deref: the variable lives at the stored address. It thus has a memory
        // location throughout the body (an address held in a register only lasts until the
        // register is reused) and CodeView describes it as a reference to the capture's type,
        // which is what it is: captures are by reference.
        LLVMValueRef slot = entryBlockAlloca(LLVMPointerTypeInContext(context_, 0), 8,
                                             ("capture" + std::to_string(capture) + ".debug.addr").c_str());
        LLVMBuildStore(builder_, address, slot);
        LLVMMetadataRef variable =
            LLVMDIBuilderCreateAutoVariable(debugBuilder_, currentDebugSubprogram_, name.data(), name.size(), file,
                                            position.line, type, 1, LLVMDIFlagZero, 0);
        std::uint64_t dereference[] = {0x06};
        LLVMMetadataRef expression = LLVMDIBuilderCreateExpression(debugBuilder_, dereference, 1);
        LLVMMetadataRef location = LLVMDIBuilderCreateDebugLocation(context_, position.line, position.column,
                                                                    currentDebugSubprogram_, nullptr);
        if (variable == nullptr || expression == nullptr || location == nullptr ||
            LLVMDIBuilderInsertDeclareRecordAtEnd(debugBuilder_, slot, variable, expression, location,
                                                  LLVMGetInsertBlock(builder_)) == nullptr)
        {
            continue;
        }
        debugCaptureVariables_.emplace(capture, variable);
    }
}

LLVMValueRef OopLlvmImplementation::lowerClosureCaptureLoad(const frontend::ProjectOopMirNode* node, std::string& error)
{
    LLVMValueRef address = closureCaptureAddress(node, error);
    if (address == nullptr)
    {
        return nullptr;
    }
    const std::size_t capture = static_cast<std::size_t>(node->immediate);
    LLVMTypeRef type = llvmType(currentMirFunction_->captureTypeKeys[capture], error);
    if (type == nullptr || type == LLVMVoidTypeInContext(context_))
    {
        return failValue(error, "E11 closure capture has invalid LLVM type");
    }
    return LLVMBuildLoad2(builder_, type, address, "closure.capture.load");
}

LLVMValueRef OopLlvmImplementation::lowerCaptureCellReference(const frontend::ProjectOopMirNode* node,
                                                              std::string& error)
{
    if (node->localOrdinal.has_value())
    {
        const auto found = localCaptureCells_.find(*node->localOrdinal);
        if (found != localCaptureCells_.end())
        {
            return found->second;
        }
    }
    else if (node->parameterOrdinal.has_value())
    {
        const auto found = parameterCaptureCells_.find(*node->parameterOrdinal);
        if (found != parameterCaptureCells_.end())
        {
            return found->second;
        }
        if (currentMirFunction_ != nullptr && !currentMirFunction_->asyncFrameParameters.empty() &&
            parameterStorage_.find(0) != parameterStorage_.end())
        {
            for (const auto& [paramOrdinal, offset, typeKey] : currentMirFunction_->asyncFrameParameters)
            {
                if (paramOrdinal != *node->parameterOrdinal)
                {
                    continue;
                }
                LLVMTypeRef ptr = LLVMPointerTypeInContext(context_, 0);
                LLVMValueRef self = LLVMBuildLoad2(builder_, ptr, parameterStorage_[0], "capture.param.self");
                if (currentMirFunction_->mangledName.ends_with("$moveNext$poll"))
                {
                    self = LLVMBuildLoad2(builder_, ptr, byteOffset(self, 8, "capture.param.iter.addr"),
                                          "capture.param.iter");
                }
                LLVMValueRef frame = LLVMBuildLoad2(builder_, ptr, byteOffset(self, 8, "capture.param.frame.addr"),
                                                    "capture.param.frame");
                LLVMTypeRef paramType = llvmType(typeKey, error);
                if (paramType == nullptr)
                {
                    return nullptr;
                }
                LLVMValueRef value = LLVMBuildLoad2(
                    builder_, paramType, byteOffset(frame, offset, "capture.param.slot"), "capture.param.val");
                LLVMValueRef valueAddress = nullptr;
                LLVMValueRef cell =
                    allocateCaptureCell(typeKey, valueAddress, "capture.async.p" + std::to_string(paramOrdinal), error);
                if (cell == nullptr || valueAddress == nullptr)
                {
                    return nullptr;
                }
                LLVMBuildStore(builder_, value, valueAddress);
                return cell;
            }
        }
    }
    else if (thisCaptureCell_ != nullptr)
    {
        return thisCaptureCell_;
    }
    else if (currentMirFunction_ != nullptr && !currentMirFunction_->asyncFrameParameters.empty())
    {
        for (const auto& [paramOrdinal, offset, typeKey] : currentMirFunction_->asyncFrameParameters)
        {
            if (paramOrdinal != frontend::kAsyncFrameThisOrdinal)
            {
                continue;
            }
            (void)offset;
            LLVMValueRef capturedThis = capturedAsyncThis(error);
            if (capturedThis == nullptr)
            {
                return nullptr;
            }
            LLVMValueRef valueAddress = nullptr;
            LLVMValueRef cell = allocateCaptureCell(typeKey, valueAddress, "capture.async.this", error);
            if (cell == nullptr || valueAddress == nullptr)
            {
                return nullptr;
            }
            if (isStructValue(typeKey))
            {
                LLVMTypeRef type = llvmType(typeKey, error);
                if (type == nullptr)
                {
                    return nullptr;
                }
                capturedThis = LLVMBuildLoad2(builder_, type, capturedThis, "capture.async.this.load");
            }
            LLVMBuildStore(builder_, capturedThis, valueAddress);
            return cell;
        }
    }
    return failValue(error, "E11 lambda creation cannot find the shared capture cell in " +
                                (currentMirFunction_ != nullptr ? currentMirFunction_->mangledName : "<unknown>"));
}

LLVMValueRef OopLlvmImplementation::lowerLambdaCreate(const frontend::ProjectOopMirNode* node, std::string& error)
{
    const auto found = functions_.find(node->calleeName);
    if (found == functions_.end() || found->second.function == nullptr)
    {
        return failValue(error, "Stage 43 lambda generated callable is unavailable: " + node->calleeName);
    }

    if (language::isAnonymousLambdaTypeIdentity(node->typeKey))
    {
        if (!node->children.empty())
        {
            return failValue(error, "T08-F02 anonymous lambda reached LLVM with captured state");
        }
        LLVMTypeRef zeroSize = llvmType(node->typeKey, error);
        return zeroSize == nullptr ? nullptr : LLVMConstNull(zeroSize);
    }

    if (isExternCDelegateType(node->typeKey))
    {
        if (!node->children.empty())
        {
            return failValue(error, "E11 extern C lambda reached LLVM with captured state");
        }
        return callbackGuardThunk(node->calleeName, error, isVectorCallDelegateType(node->typeKey), true,
                                  isSysVDelegateType(node->typeKey), node->typeKey);
    }

    LLVMValueRef receiver = LLVMConstNull(LLVMPointerTypeInContext(context_, 0));
    if (!node->children.empty())
    {
        receiver = createLambdaCaptureEnvironment(node, error);
        if (receiver == nullptr)
        {
            return nullptr;
        }
    }
    LLVMValueRef contextDestroy = node->children.empty()
                                      ? LLVMConstNull(LLVMPointerTypeInContext(context_, 0))
                                      : closureContextDestroy(node->calleeName, node->children.size(), error);
    if (contextDestroy == nullptr && !node->children.empty())
    {
        return nullptr;
    }
    return allocateDelegateCell(found->second.function, receiver, contextDestroy, "lambda.delegate", error);
}

LLVMValueRef OopLlvmImplementation::createLambdaCaptureEnvironment(const frontend::ProjectOopMirNode* node,
                                                                   std::string& error)
{
    const std::uint64_t bytesCount = static_cast<std::uint64_t>(node->children.size()) * 8U;
    LLVMValueRef bytes = LLVMConstInt(LLVMInt64TypeInContext(context_), bytesCount, 0);
    LLVMValueRef args[] = {bytes};
    LLVMValueRef receiver = buildNoUnwindCall(allocationFunctionType_, allocationFunction_, args, 1, "closure.env");
    receiver = checkedStage42Allocation(receiver, "closure.env.alloc", error);
    if (receiver == nullptr)
    {
        return nullptr;
    }

    for (std::size_t index = 0; index < node->children.size(); ++index)
    {
        const frontend::ProjectOopMirNode* capture = node->children[index].get();
        LLVMValueRef sourceCell = lowerExpression(capture, error);
        if (sourceCell == nullptr)
        {
            return nullptr;
        }
        LLVMValueRef value = sourceCell;
        if (capture->captureMode == language::CaptureMode::Copy || capture->captureMode == language::CaptureMode::Move)
        {
            LLVMValueRef sourceAddress =
                captureCellValueAddress(sourceCell, capture->typeKey, "closure.capture.source", error);
            LLVMValueRef destinationAddress = nullptr;
            value = allocateCaptureCell(capture->typeKey, destinationAddress, "closure.capture.snapshot", error);
            LLVMTypeRef captureType = llvmType(capture->typeKey, error);
            if (sourceAddress == nullptr || destinationAddress == nullptr || captureType == nullptr ||
                captureType == LLVMVoidTypeInContext(context_))
            {
                return nullptr;
            }
            LLVMValueRef snapshot =
                LLVMBuildLoad2(builder_, captureType, sourceAddress, "closure.capture.snapshot.load");
            LLVMBuildStore(builder_, snapshot, destinationAddress);
            if (capture->captureMode == language::CaptureMode::Move && capture->booleanValue)
            {
                LLVMBuildStore(builder_, LLVMConstNull(captureType), sourceAddress);
                if (capture->localOrdinal.has_value())
                {
                    const auto flag = localValueDropFlags_.find(*capture->localOrdinal);
                    if (flag != localValueDropFlags_.end())
                    {
                        LLVMBuildStore(builder_, LLVMConstInt(LLVMInt1TypeInContext(context_), 0, 0), flag->second);
                    }
                }
                else if (capture->parameterOrdinal.has_value())
                {
                    const auto flag = parameterValueDropFlags_.find(*capture->parameterOrdinal);
                    if (flag != parameterValueDropFlags_.end())
                    {
                        LLVMBuildStore(builder_, LLVMConstInt(LLVMInt1TypeInContext(context_), 0, 0), flag->second);
                    }
                }
            }
        }
        else
        {
            retainCaptureCell(value);
        }
        LLVMValueRef address =
            byteOffset(receiver, static_cast<std::uint64_t>(index) * 8U, "closure.capture.store.addr");
        LLVMBuildStore(builder_, value, address);
    }
    return receiver;
}

LLVMValueRef OopLlvmImplementation::lowerDelegateCreate(const frontend::ProjectOopMirNode* node, std::string& error)
{
    if (node->children.size() > 1)
    {
        return failValue(error, "Stage 42 delegate-create accepts at most one receiver");
    }

    const bool dynamicTarget = node->virtualSlot.has_value() || node->interfaceSlot.has_value();
    const auto found = functions_.find(node->calleeName);
    if (!dynamicTarget && (found == functions_.end() || found->second.function == nullptr))
    {
        return failValue(error, "Stage 42 delegate target function is unavailable: " + node->calleeName);
    }

    // Interop Foundation (callbacks C -> NativeSharp): an extern C delegate is a raw C
    // function pointer END TO END, so binding a static method to one yields the function's
    // ADDRESS -- no cell. MEASURED before this branch existed: the cell pointer was stored
    // where C expected code, and invoking it executed the cell's bytes (exit 5 for a
    // fixture whose answer is 42). No thunk is needed: since Stage 40.2 the internal
    // function's LLVM signature IS the Win64 C ABI for every C-expressible type (indirect
    // aggregates included), so the pointer a host receives is directly callable from
    // MSVC-compiled code -- certified by execution in the cross-host suite. Instance
    // methods and lambdas are rejected in semantic analysis (a C function pointer has no
    // receiver/environment channel); the null-receiver check here is the backend belt to
    // that suspender.
    if (isExternCDelegateType(node->typeKey))
    {
        if (!node->children.empty())
        {
            return failValue(error,
                             "Stage 47 extern C delegate cannot capture a receiver; only static methods convert");
        }
        const auto* imported = found->second.mirFunction;
        // EN: T08-D18: a C function keeps its identity, as in C: the pointer is the C symbol's address (or
        //     the address bound at run time for a TLS alias), so `s->op == mul` holds in C. C code cannot
        //     raise a NativeSharp exception, so it needs no callback boundary.
        // ES: T08-D18: una funcion C conserva su identidad, como en C: el puntero es la direccion del simbolo C
        //     (o la que se enlaza en ejecucion para un alias TLS), asi que `s->op == mul` se cumple en C. El
        //     codigo C no lanza excepciones NativeSharp, asi que no necesita frontera de callback.
        if (directCFunctionAddress(imported) && !imported->importRequiresRuntimeBinding)
        {
            return found->second.function;
        }
        if (directCFunctionAddress(imported) && imported->importRequiresRuntimeBinding &&
            imported->mangledName.starts_with("__nsc_cpp_tls_import_"))
        {
            LLVMTypeRef ptr = LLVMPointerTypeInContext(context_, 0);
            LLVMValueRef library = cStringGlobal(imported->importDllName, "dll");
            LLVMValueRef symbol = cStringGlobal(imported->cAbiName, "sym");
            if (library == nullptr || symbol == nullptr)
            {
                return failValue(error, "TLS import lost its library or symbol identity");
            }
            LLVMTypeRef parameters[] = {ptr, ptr};
            LLVMTypeRef helperType = LLVMFunctionType(ptr, parameters, 2, 0);
            LLVMValueRef arguments[] = {library, symbol};
            LLVMValueRef target = LLVMBuildCall2(builder_, helperType, cppDllTlsExportHelper(context_, module_),
                                                 arguments, 2, "import.address");
            if (!emitGuard(LLVMBuildICmp(builder_, LLVMIntNE, target, LLVMConstNull(ptr), "import.bound"),
                           LlvmTrapReason::ImportBindingFailure, "import.binding", error))
            {
                return nullptr;
            }
            return target;
        }
        // C1.3 "callback exception boundary": what C receives is the GUARD THUNK's address,
        // not the target's. The thunk has the target's exact signature -- which is already the
        // Win64 C ABI -- so nothing about the call changes for the host; what changes is that
        // a NativeSharp exception reaching the outer edge of the callback traps there instead
        // of unwinding into foreign frames. defineCallbackGuardThunks emitted it before any
        // body was lowered, and it is cached per target, so two conversions of the same method
        // still yield the same pointer.
        return callbackGuardThunk(node->calleeName, error, isVectorCallDelegateType(node->typeKey), true,
                                  isSysVDelegateType(node->typeKey), node->typeKey);
    }

    LLVMValueRef receiver = LLVMConstNull(LLVMPointerTypeInContext(context_, 0));
    if (!node->children.empty())
    {
        receiver = lowerExpression(node->children.front().get(), error);
        if (receiver == nullptr)
        {
            return nullptr;
        }
        receiver = checkedReceiver(receiver, error);
        if (receiver == nullptr)
        {
            return nullptr;
        }
    }

    LLVMValueRef code = dynamicTarget ? (node->interfaceSlot.has_value() ? loadInterfaceTarget(node, receiver, error)
                                                                         : loadVirtualTarget(node, receiver, error))
                                      : found->second.function;
    if (code == nullptr)
    {
        return nullptr;
    }

    LLVMValueRef contextDestroy = LLVMConstNull(LLVMPointerTypeInContext(context_, 0));
    if (node->ownership == sema::OwnershipKind::Owned)
    {
        if (descriptorType_ == nullptr)
        {
            return failValue(error, "T08-F05 owning method value has no class descriptor ABI");
        }
        LLVMTypeRef ptr = LLVMPointerTypeInContext(context_, 0);
        LLVMValueRef descriptor = LLVMBuildLoad2(builder_, ptr, receiver, "delegate.receiver.descriptor");
        LLVMValueRef entryAddress =
            LLVMBuildStructGEP2(builder_, descriptorType_, descriptor, 5, "delegate.receiver.destroy.addr");
        contextDestroy = LLVMBuildLoad2(builder_, ptr, entryAddress, "delegate.receiver.destroy");
    }
    return allocateDelegateCell(code, receiver, contextDestroy, "delegate", error);
}

bool OopLlvmImplementation::prepareDelegateCallTypes(const std::vector<std::string>& argumentTypeKeys,
                                                     std::string_view returnTypeKey, LLVMValueRef& sretSlot,
                                                     LLVMTypeRef& returnType, LLVMTypeRef& staticFunctionType,
                                                     LLVMTypeRef& instanceFunctionType, std::string& error)
{
    LLVMTypeRef ptr = LLVMPointerTypeInContext(context_, 0);
    // Win64 aggregate ABI: the reconstructed target types must match declareFunctions --
    // pointer-typed indirect parameters (the caller already wrapped the values), and an
    // indirect return through an sret slot: leading for a static target, after the
    // receiver for an instance target. Both branches store into the SAME slot, so the
    // merge reads the slot instead of phi-ing an aggregate.
    const bool sretReturn = isIndirectStructTypeKey(returnTypeKey);
    sretSlot = nullptr;
    if (sretReturn)
    {
        LLVMTypeRef carrier = llvmType(returnTypeKey, error);
        if (carrier == nullptr)
        {
            return false;
        }
        sretSlot = entryBlockAbiStorage(carrier, returnTypeKey, "abi.sret.slot");
    }
    returnType = sretReturn ? LLVMVoidTypeInContext(context_) : llvmType(returnTypeKey, error);
    if (returnType == nullptr)
    {
        return false;
    }
    std::vector<LLVMTypeRef> staticTypes;
    staticTypes.reserve(argumentTypeKeys.size() + 1);
    if (sretReturn)
    {
        staticTypes.push_back(ptr);
    }
    for (const std::string& typeKey : argumentTypeKeys)
    {
        LLVMTypeRef type = abiParameterType(typeKey, error);
        if (type == nullptr || type == LLVMVoidTypeInContext(context_))
        {
            failValue(error, "Stage 42 delegate has invalid parameter type '" + typeKey + "'");
            return false;
        }
        staticTypes.push_back(type);
    }
    std::vector<LLVMTypeRef> instanceTypes;
    instanceTypes.reserve(staticTypes.size() + 1);
    instanceTypes.push_back(ptr);
    instanceTypes.insert(instanceTypes.end(), staticTypes.begin(), staticTypes.end());
    staticFunctionType = LLVMFunctionType(returnType, staticTypes.empty() ? nullptr : staticTypes.data(),
                                          static_cast<unsigned>(staticTypes.size()), 0);
    instanceFunctionType =
        LLVMFunctionType(returnType, instanceTypes.data(), static_cast<unsigned>(instanceTypes.size()), 0);
    return true;
}

LLVMValueRef OopLlvmImplementation::emitDelegateCall(LLVMValueRef delegateCell,
                                                     const std::vector<LLVMValueRef>& argumentValues,
                                                     const std::vector<std::string>& argumentTypeKeys,
                                                     std::string_view returnTypeKey, std::string& error)
{
    if (argumentValues.size() != argumentTypeKeys.size())
    {
        return failValue(error, "Stage 42 delegate invocation lost signature argument types");
    }
    delegateCell = checkedReceiver(delegateCell, error);
    if (delegateCell == nullptr)
    {
        return nullptr;
    }
    LLVMTypeRef ptr = LLVMPointerTypeInContext(context_, 0);
    LLVMValueRef code = LLVMBuildLoad2(builder_, ptr, delegateCell, "delegate.code");
    LLVMValueRef receiverAddress = byteOffset(delegateCell, 8, "delegate.receiver.addr");
    LLVMValueRef receiver = LLVMBuildLoad2(builder_, ptr, receiverAddress, "delegate.receiver");
    LLVMValueRef hasReceiver =
        LLVMBuildICmp(builder_, LLVMIntNE, receiver, LLVMConstNull(ptr), "delegate.has.receiver");
    LLVMValueRef sretSlot = nullptr;
    LLVMTypeRef returnType = nullptr;
    LLVMTypeRef staticFunctionType = nullptr;
    LLVMTypeRef instanceFunctionType = nullptr;
    if (!prepareDelegateCallTypes(argumentTypeKeys, returnTypeKey, sretSlot, returnType, staticFunctionType,
                                  instanceFunctionType, error))
    {
        return nullptr;
    }

    LLVMBasicBlockRef instanceBlock = appendBlock("delegate.instance");
    LLVMBasicBlockRef staticBlock = appendBlock("delegate.static");
    LLVMBasicBlockRef mergeBlock = appendBlock("delegate.merge");
    LLVMBuildCondBr(builder_, hasReceiver, instanceBlock, staticBlock);
    LLVMBasicBlockRef staticIncoming = nullptr;
    LLVMValueRef staticResult =
        emitDelegateBranchCall(staticBlock, mergeBlock, staticFunctionType, code, nullptr, sretSlot, argumentValues,
                               returnType, returnTypeKey, "delegate.static.result", 0U, staticIncoming, error);
    if (staticResult == nullptr)
    {
        return nullptr;
    }
    LLVMBasicBlockRef instanceIncoming = nullptr;
    LLVMValueRef instanceResult = emitDelegateBranchCall(instanceBlock, mergeBlock, instanceFunctionType, code,
                                                         receiver, sretSlot, argumentValues, returnType, returnTypeKey,
                                                         "delegate.instance.result", 1U, instanceIncoming, error);
    if (instanceResult == nullptr)
    {
        return nullptr;
    }

    enterBlock(mergeBlock);
    if (sretSlot != nullptr)
    {
        LLVMTypeRef carrier = llvmType(returnTypeKey, error);
        if (carrier == nullptr)
        {
            return nullptr;
        }
        return LLVMBuildLoad2(builder_, carrier, sretSlot, "abi.sret.load");
    }
    if (returnType == LLVMVoidTypeInContext(context_))
    {
        return LLVMConstInt(LLVMInt1TypeInContext(context_), 0, 0);
    }
    LLVMValueRef phi = LLVMBuildPhi(builder_, returnType, "delegate.result");
    LLVMValueRef values[] = {staticResult, instanceResult};
    LLVMBasicBlockRef blocks[] = {staticIncoming, instanceIncoming};
    LLVMAddIncoming(phi, values, blocks, 2);
    return phi;
}

LLVMValueRef OopLlvmImplementation::emitDelegateBranchCall(LLVMBasicBlockRef branchBlock, LLVMBasicBlockRef mergeBlock,
                                                           LLVMTypeRef functionType, LLVMValueRef code,
                                                           LLVMValueRef receiver, LLVMValueRef sretSlot,
                                                           const std::vector<LLVMValueRef>& argumentValues,
                                                           LLVMTypeRef returnType, std::string_view returnTypeKey,
                                                           const char* resultName, unsigned sretPosition,
                                                           LLVMBasicBlockRef& incomingBlock, std::string& error)
{
    enterBlock(branchBlock);
    std::vector<LLVMValueRef> arguments;
    arguments.reserve(argumentValues.size() + 2);
    if (receiver != nullptr)
    {
        arguments.push_back(receiver);
    }
    if (sretSlot != nullptr)
    {
        arguments.push_back(sretSlot);
    }
    arguments.insert(arguments.end(), argumentValues.begin(), argumentValues.end());
    LLVMValueRef result = buildPotentiallyThrowingCall(
        functionType, code, arguments.empty() ? nullptr : arguments.data(), static_cast<unsigned>(arguments.size()),
        returnType == LLVMVoidTypeInContext(context_) ? "" : resultName, error);
    if (result == nullptr)
    {
        return nullptr;
    }
    if (sretSlot != nullptr)
    {
        applySretAttributes(
            [&](LLVMAttributeIndex attributeIndex, LLVMAttributeRef attribute)
            {
                LLVMAddCallSiteAttribute(result, attributeIndex, attribute);
            },
            sretPosition, returnTypeKey);
    }
    LLVMBuildBr(builder_, mergeBlock);
    incomingBlock = LLVMGetInsertBlock(builder_);
    return result;
}

bool OopLlvmImplementation::appendExternCDelegateParameterTypes(const std::vector<std::string>& argumentTypeKeys,
                                                                std::size_t fixedParameterCount, bool sretReturn,
                                                                const std::vector<VectorCallPassing>& passing,
                                                                std::vector<LLVMTypeRef>& parameterTypes,
                                                                std::string& error)
{
    parameterTypes.reserve(fixedParameterCount + 1);
    if (sretReturn)
    {
        parameterTypes.push_back(LLVMPointerTypeInContext(context_, 0));
    }
    for (std::size_t index = 0; index < fixedParameterCount; ++index)
    {
        const std::string& typeKey = argumentTypeKeys[index];
        const VectorCallPassing kind = index < passing.size() ? passing[index] : VectorCallPassing::Ordinary;
        LLVMTypeRef type = nullptr;
        if (kind == VectorCallPassing::Vector || kind == VectorCallPassing::HvaInReg)
        {
            type = vectorCallAbiType(typeKey);
        }
        else if (kind == VectorCallPassing::HvaIndirect)
        {
            type = LLVMPointerTypeInContext(context_, 0);
        }
        else
        {
            type = abiParameterType(typeKey, error);
        }
        if (type == nullptr || type == LLVMVoidTypeInContext(context_))
        {
            failValue(error, "Stage 47 extern C delegate has invalid parameter type '" + typeKey + "'");
            return false;
        }
        parameterTypes.push_back(type);
    }
    return true;
}

LLVMValueRef OopLlvmImplementation::emitExternCDelegateCall(LLVMValueRef functionPointer,
                                                            const std::vector<LLVMValueRef>& argumentValues,
                                                            const std::vector<std::string>& argumentTypeKeys,
                                                            std::string_view returnTypeKey,
                                                            std::string_view delegateTypeKey, bool vectorCall,
                                                            bool regCallRecordRoundTrip, std::string& error)
{
    if (argumentValues.size() != argumentTypeKeys.size())
    {
        return failValue(error, "Stage 47 extern C delegate invocation lost signature argument types");
    }
    functionPointer = checkedReceiver(functionPointer, error);
    if (functionPointer == nullptr)
    {
        return nullptr;
    }

    // Ordinary extern-C delegates use the normal Win64 aggregate ABI.  Item 345 specializes
    // the vectorcall boundary: Float32x4 and HVAs are direct vector-shaped values, including
    // returns, while every other aggregate keeps the established pointer/sret contract.
    // EN: T08-D22: HVAs follow Clang's register count (vectorCallPassing), HFAs of float/double included.
    // ES: T08-D22: las HVA siguen el conteo de registros de Clang, incluidas las HFA de float/double.
    // EN: T19-036. A C++ record that the Microsoft ABI returns through memory (T12-001) keeps the hidden
    //     pointer under vectorcall too, even when it is a homogeneous aggregate, as Clang classifies it.
    // ES: T19-036. Un record C++ que el ABI de Microsoft devuelve en memoria (T12-001) conserva el puntero
    //     oculto tambien con vectorcall, aunque sea un agregado homogeneo, como lo clasifica Clang.
    // EN: T19-036. The same holds for a pointer of the default Win64 C convention (cdecl, ms_abi, and stdcall
    //     or fastcall, which x64 ignores): Clang (MicrosoftCXXABI::classifyReturnType) returns such a record
    //     through a hidden pointer, not in RAX. / ES: T19-036. Lo mismo vale para un puntero de la convencion C
    //     por omision de Win64: Clang devuelve ese record por un puntero oculto, no en RAX.
    const std::optional<language::FunctionType> returnConvention = language::parseFunctionTypeIdentity(delegateTypeKey);
    const bool win64DefaultConvention =
        returnConvention && (returnConvention->callingConvention == language::CallingConvention::C ||
                             returnConvention->callingConvention == language::CallingConvention::Win64 ||
                             returnConvention->callingConvention == language::CallingConvention::StdCall ||
                             returnConvention->callingConvention == language::CallingConvention::FastCall);
    const bool cppMemoryReturn = (vectorCall || win64DefaultConvention) && cppIndirectReturnTypeKey(returnTypeKey);
    LLVMTypeRef vectorReturnType = vectorCall && !cppMemoryReturn ? vectorCallAbiType(returnTypeKey) : nullptr;
    // C3-02: a wide `_BitInt(N)` (64 < N < 128) result comes back through memory, as Clang returns it. / Un
    //     resultado `_BitInt(N)` ancho vuelve en memoria, como lo devuelve Clang.
    const bool wideBitIntReturn = win64DefaultConvention && !vectorCall && returnConvention->resultBitIntWidth > 64U;
    const bool sretReturn =
        cppMemoryReturn || wideBitIntReturn || (isIndirectStructTypeKey(returnTypeKey) && vectorReturnType == nullptr);
    LLVMValueRef sretSlot = nullptr;
    if (sretReturn)
    {
        LLVMTypeRef carrier = llvmType(returnTypeKey, error);
        if (carrier == nullptr)
        {
            return nullptr;
        }
        sretSlot = entryBlockAbiStorage(carrier, returnTypeKey, "abi.sret.slot");
    }
    LLVMTypeRef returnType = sretReturn
                                 ? LLVMVoidTypeInContext(context_)
                                 : (vectorReturnType != nullptr ? vectorReturnType : llvmType(returnTypeKey, error));
    if (returnType == nullptr)
    {
        return nullptr;
    }
    // EN: T19-044. With the Win64 C convention Clang passes a 128-bit integer by the address of a copy aligned to
    //     16 (also as a variadic argument) and returns it in XMM0 as `<2 x i64>`, as for a declared function.
    // ES: T19-044. Con la convencion C de Win64 Clang pasa un entero de 128 bits por la direccion de una copia
    //     alineada a 16 (tambien como argumento variadico) y lo devuelve en XMM0 como `<2 x i64>`, como para una
    //     funcion declarada.
    const auto wideInteger = [](std::string_view key)
    {
        return key == "builtin:i128" || key == "builtin:u128";
    };
    const bool wideReturn = win64DefaultConvention && !sretReturn && !vectorCall && wideInteger(returnTypeKey);
    if (wideReturn)
    {
        returnType = LLVMVectorType(LLVMInt64TypeInContext(context_), 2);
    }
    // C3-01: a `_Float16` result comes back in XMM. / Un resultado `_Float16` vuelve en XMM.
    const bool halfReturn =
        win64DefaultConvention && !sretReturn && !vectorCall && returnTypeKey == interop::kCppHalfTypeKey;
    if (halfReturn)
    {
        returnType = LLVMHalfTypeInContext(context_);
    }
    // C3-02: a narrow `_BitInt(N)` result comes back as `iN`. / Un resultado `_BitInt(N)` estrecho vuelve como `iN`.
    const unsigned bitIntReturn = win64DefaultConvention && returnConvention && !sretReturn && !vectorCall &&
                                          returnConvention->resultBitIntWidth <= 64U
                                      ? returnConvention->resultBitIntWidth
                                      : 0U;
    if (bitIntReturn != 0U)
    {
        returnType = LLVMIntTypeInContext(context_, bitIntReturn);
    }
    const std::optional<language::FunctionType> structuralFunction =
        language::parseFunctionTypeIdentity(delegateTypeKey);
    const bool sysvCall =
        structuralFunction && structuralFunction->callingConvention == language::CallingConvention::SysV;
    const bool regCall =
        structuralFunction && structuralFunction->callingConvention == language::CallingConvention::RegCall;
    const bool preserveMost =
        structuralFunction && structuralFunction->callingConvention == language::CallingConvention::PreserveMost;
    const bool preserveAll =
        structuralFunction && structuralFunction->callingConvention == language::CallingConvention::PreserveAll;
    const bool preserveNone =
        structuralFunction && structuralFunction->callingConvention == language::CallingConvention::PreserveNone;
    // T19-028: swiftcc (16), swifttailcc (20) and intel_ocl_bicc (77). / Sus convenciones LLVM.
    const unsigned plannedConvention =
        !structuralFunction                                                                  ? 0U
        : structuralFunction->callingConvention == language::CallingConvention::Swift        ? 16U
        : structuralFunction->callingConvention == language::CallingConvention::SwiftAsync   ? 20U
        : structuralFunction->callingConvention == language::CallingConvention::IntelOclBicc ? 77U
                                                                                             : 0U;
    // EN: T09-003. Clang passes a C enum by value as its underlying integer; the convention gates below
    //     read the reconciled C enums of the pointer type as that integer.
    // ES: T09-003. Clang pasa un enum C por valor como su entero subyacente; las compuertas siguientes
    //     leen los enums C conciliados del tipo de puntero como ese entero.
    const auto cEnumAbiKey = [&](std::string_view key)
    {
        const auto mapped = frontend::cppEnumAbiScalarKey(&nameLookup_, key);
        return mapped ? *mapped : std::string(key);
    };
    const std::string abiReturnKey = cEnumAbiKey(returnTypeKey);
    std::vector<std::string> abiArgumentKeys;
    abiArgumentKeys.reserve(argumentTypeKeys.size());
    for (const auto& key : argumentTypeKeys)
    {
        abiArgumentKeys.push_back(cEnumAbiKey(key));
    }
    const bool preserveNoneMixed = abiReturnKey == "builtin:double" && abiArgumentKeys.size() == 4 &&
                                   abiArgumentKeys[0] == "builtin:double" && abiArgumentKeys[1] == "builtin:int*" &&
                                   abiArgumentKeys[2] == "builtin:short" && abiArgumentKeys[3] == "builtin:bool";
    const bool preserveNoneSingle =
        abiArgumentKeys.size() == 1 && abiReturnKey == abiArgumentKeys[0] &&
        (abiReturnKey == "builtin:float" || abiReturnKey == "builtin:uint" || abiReturnKey == "builtin:ulong" ||
         abiReturnKey == "builtin:double" || abiReturnKey == "builtin:sbyte" || abiReturnKey == "builtin:byte" ||
         abiReturnKey == "builtin:short" || abiReturnKey == "builtin:ushort" || abiReturnKey == "builtin:bool");
    const bool preserveNoneMixedInt = abiReturnKey == "builtin:long" && abiArgumentKeys.size() == 3 &&
                                      abiArgumentKeys[0] == "builtin:long" && abiArgumentKeys[1] == "builtin:uint" &&
                                      abiArgumentKeys[2] == "builtin:float";
    const bool preserveNoneScalarConversions =
        abiArgumentKeys.size() == 1 && ((abiReturnKey == "builtin:int" && (abiArgumentKeys[0] == "builtin:short" ||
                                                                           abiArgumentKeys[0] == "builtin:float")) ||
                                        (abiReturnKey == "builtin:uint" && abiArgumentKeys[0] == "builtin:byte") ||
                                        (abiReturnKey == "builtin:long" && abiArgumentKeys[0] == "builtin:int") ||
                                        (abiReturnKey == "builtin:double" && abiArgumentKeys[0] == "builtin:float"));
    const auto* preserveNoneLayout = preserveNone ? findStructLayout(mirModel_, abiReturnKey) : nullptr;
    const bool preserveNoneRecord =
        preserveNoneLayout &&
        (regCallRecordRoundTrip || preserveNoneLayout->size == 8 || preserveNoneLayout->size == 12 ||
         preserveNoneLayout->size == 16 || preserveNoneLayout->size == 20 || preserveNoneLayout->size == 24 ||
         preserveNoneLayout->size == 28 || preserveNoneLayout->size == 32 || preserveNoneLayout->size == 40) &&
        abiArgumentKeys.size() == 1 && abiArgumentKeys[0] == abiReturnKey;
    if (preserveNone && (structuralFunction->variadic ||
                         (!preserveNoneMixed && !preserveNoneSingle && !preserveNoneMixedInt &&
                          !preserveNoneScalarConversions && !preserveNoneRecord && !regCallRecordRoundTrip)))
    {
        return failValue(error, "preserve_none function pointer signature is not yet supported");
    }
    const auto preserveArgument = [this](std::string_view key)
    {
        return key == "builtin:int" || key == "builtin:uint" || key == "builtin:long" || key == "builtin:ulong" ||
               key == "builtin:sbyte" || key == "builtin:byte" || key == "builtin:short" || key == "builtin:ushort" ||
               key == "builtin:bool" || key == "builtin:float" || key == "builtin:double" || key.ends_with('*') ||
               findStructLayout(mirModel_, key) != nullptr;
    };
    if ((preserveMost || preserveAll) &&
        (structuralFunction->variadic ||
         (abiReturnKey != "builtin:int" && abiReturnKey != "builtin:long" && abiReturnKey != "builtin:double" &&
          abiReturnKey != "builtin:void" && !abiReturnKey.ends_with('*') && abiReturnKey != "builtin:bool" &&
          abiReturnKey != "builtin:sbyte" && abiReturnKey != "builtin:byte" && abiReturnKey != "builtin:short" &&
          abiReturnKey != "builtin:ushort" && abiReturnKey != "builtin:uint" && abiReturnKey != "builtin:ulong" &&
          abiReturnKey != "builtin:float" && findStructLayout(mirModel_, abiReturnKey) == nullptr) ||
         std::any_of(abiArgumentKeys.begin(), abiArgumentKeys.end(),
                     [&](const std::string& key)
                     {
                         return !preserveArgument(key);
                     })))
    {
        return failValue(error, "preserve convention function pointer signature is not yet supported");
    }
    const auto regCallScalar = [](std::string_view key)
    {
        return key == "builtin:int" || key == "builtin:uint" || key == "builtin:long" || key == "builtin:ulong" ||
               key == "builtin:float" || key == "builtin:double" || key == "builtin:sbyte" || key == "builtin:byte" ||
               key == "builtin:short" || key == "builtin:ushort" || key == "builtin:bool";
    };
    if (regCall && (!structuralFunction || structuralFunction->variadic ||
                    (!regCallRecordRoundTrip && ((!regCallScalar(abiReturnKey) && abiReturnKey != "builtin:void" &&
                                                  !abiReturnKey.ends_with('*')) ||
                                                 std::any_of(abiArgumentKeys.begin(), abiArgumentKeys.end(),
                                                             [&](const std::string& key)
                                                             {
                                                                 return !regCallScalar(key) && !key.ends_with('*');
                                                             })))))
    {
        return failValue(error, "regcall function pointer signature is not yet supported");
    }
    const auto sysvScalar = [](std::string_view key)
    {
        return key == "builtin:int" || key == "builtin:uint" || key == "builtin:long" || key == "builtin:ulong" ||
               key == "builtin:float" || key == "builtin:double" || key == "builtin:sbyte" || key == "builtin:byte" ||
               key == "builtin:short" || key == "builtin:ushort" || key == "builtin:bool" || key.ends_with('*') ||
               // C5-07: Clang's direct `i128` under sysv_abi. / El `i128` directo de Clang con sysv_abi.
               key == "builtin:i128" || key == "builtin:u128";
    };
    if (sysvCall && ((abiReturnKey != "builtin:void" && !sysvScalar(abiReturnKey)) ||
                     std::any_of(abiArgumentKeys.begin(), abiArgumentKeys.end(),
                                 [&](const std::string& key)
                                 {
                                     return !sysvScalar(key);
                                 })))
    {
        return failValue(error, "sysv_abi function pointer signature is not yet supported");
    }
    const bool variadic = structuralFunction.has_value() && structuralFunction->variadic;
    const std::size_t fixedParameterCount = variadic ? structuralFunction->parameters.size() : argumentTypeKeys.size();
    if (fixedParameterCount > argumentTypeKeys.size())
    {
        return failValue(error, "variadic function pointer invocation lost a fixed argument");
    }
    if (sysvCall && variadic)
    {
        for (std::size_t index = fixedParameterCount; index < argumentTypeKeys.size(); ++index)
        {
            const auto& key = argumentTypeKeys[index];
            if (key != "builtin:int" && key != "builtin:uint" && key != "builtin:long" && key != "builtin:ulong" &&
                key != "builtin:double" && !key.ends_with('*'))
            {
                return failValue(error, "sysv_abi variadic function pointer argument is not yet supported");
            }
        }
    }
    const std::vector<VectorCallPassing> passing =
        vectorCall ? vectorCallPassing(argumentTypeKeys, fixedParameterCount) : std::vector<VectorCallPassing>{};
    std::vector<LLVMTypeRef> parameterTypes;
    if (!appendExternCDelegateParameterTypes(argumentTypeKeys, fixedParameterCount, sretReturn, passing, parameterTypes,
                                             error))
    {
        return nullptr;
    }
    const bool wideArguments = win64DefaultConvention && !vectorCall;
    if (wideArguments)
    {
        for (std::size_t index = 0; index < fixedParameterCount; ++index)
        {
            if (wideInteger(argumentTypeKeys[index]))
            {
                parameterTypes[index + (sretReturn ? 1U : 0U)] = LLVMPointerTypeInContext(context_, 0);
            }
            // C3-01: a `_Float16` argument goes in XMM. / Un argumento `_Float16` va en XMM.
            if (argumentTypeKeys[index] == interop::kCppHalfTypeKey)
            {
                parameterTypes[index + (sretReturn ? 1U : 0U)] = LLVMHalfTypeInContext(context_);
            }
            // C3-02: a narrow `_BitInt(N)` argument goes as `iN`. / Un argumento `_BitInt(N)` va como `iN`.
            if (index < returnConvention->parameterBitIntWidths.size() &&
                returnConvention->parameterBitIntWidths[index] != 0U &&
                returnConvention->parameterBitIntWidths[index] <= 64U)
            {
                parameterTypes[index + (sretReturn ? 1U : 0U)] =
                    LLVMIntTypeInContext(context_, returnConvention->parameterBitIntWidths[index]);
            }
        }
    }
    LLVMTypeRef functionType = LLVMFunctionType(returnType, parameterTypes.empty() ? nullptr : parameterTypes.data(),
                                                static_cast<unsigned>(parameterTypes.size()), variadic ? 1 : 0);
    std::vector<LLVMValueRef> callArguments;
    callArguments.reserve(argumentValues.size() + 1);
    if (sretSlot != nullptr)
    {
        callArguments.push_back(sretSlot);
    }
    for (std::size_t index = 0; index < argumentValues.size(); ++index)
    {
        LLVMValueRef value = argumentValues[index];
        // EN: the caller left vectors and HVAs as carriers; their passing decides the physical value.
        // ES: el llamador dejo los vectores y las HVA como portadores; su paso decide el valor fisico.
        if (vectorCall && index < passing.size() && vectorCallAbiType(argumentTypeKeys[index]) != nullptr)
        {
            value = vectorCallArgument(value, argumentTypeKeys[index], passing[index], error);
            if (value == nullptr)
            {
                return nullptr;
            }
        }
        // T19-044: a 128-bit integer by the address of an aligned copy. / Un entero de 128 bits por la
        //     direccion de una copia alineada.
        if (wideArguments && index < fixedParameterCount && argumentTypeKeys[index] == interop::kCppHalfTypeKey)
        {
            value = halfFromCarrier(value);
        }
        if (wideArguments && index < fixedParameterCount && index < returnConvention->parameterBitIntWidths.size() &&
            returnConvention->parameterBitIntWidths[index] != 0U)
        {
            const unsigned width = returnConvention->parameterBitIntWidths[index];
            value = LLVMBuildTrunc(builder_, value, LLVMIntTypeInContext(context_, width), "c.bitint.ptr.arg");
            // A wide one is stored extended to 128 bits, as Clang stores it. / Uno ancho se guarda extendido.
            if (width > 64U)
            {
                value = unsignedBitIntCarrier(argumentTypeKeys[index])
                            ? LLVMBuildZExt(builder_, value, LLVMIntTypeInContext(context_, 128), "c.bitint.ptr.zext")
                            : LLVMBuildSExt(builder_, value, LLVMIntTypeInContext(context_, 128), "c.bitint.ptr.sext");
            }
        }
        if (wideArguments && wideInteger(argumentTypeKeys[index]))
        {
            LLVMValueRef slot = entryBlockAlloca(LLVMIntTypeInContext(context_, 128), 16U, "c.i128.ptr.copy");
            LLVMValueRef store = LLVMBuildStore(builder_, value, slot);
            LLVMSetAlignment(store, 16U);
            value = slot;
        }
        callArguments.push_back(value);
    }
    LLVMValueRef call =
        LLVMBuildCall2(builder_, functionType, functionPointer, callArguments.empty() ? nullptr : callArguments.data(),
                       static_cast<unsigned>(callArguments.size()),
                       returnType == LLVMVoidTypeInContext(context_) ? "" : "cabi.callback.result");
    auto addBoolAttribute = [&](LLVMAttributeIndex index, LLVMAttributeRef attribute)
    {
        LLVMAddCallSiteAttribute(call, index, attribute);
    };
    const auto applySysVExtension = [&](std::string_view key, unsigned index)
    {
        const std::string_view name = key == "builtin:sbyte" || key == "builtin:short"   ? "signext"
                                      : key == "builtin:byte" || key == "builtin:ushort" ? "zeroext"
                                                                                         : "";
        if (name.empty())
        {
            return;
        }
        const unsigned kind = llvm_api::LLVMGetEnumAttributeKindForName(name.data(), name.size());
        if (kind == 0)
        {
            return;
        }
        const auto attribute = llvm_api::LLVMCreateEnumAttribute(context_, kind, 0);
        if (attribute != nullptr)
        {
            LLVMAddCallSiteAttribute(call, index, attribute);
        }
    };
    if (sysvCall)
    {
        applySysVExtension(abiReturnKey, 0);
    }
    if (returnTypeKey == "builtin:bool" && returnType == LLVMInt1TypeInContext(context_))
    {
        applyBoolZeroExtension(context_, 0, addBoolAttribute);
    }
    for (std::size_t index = 0; index < fixedParameterCount; ++index)
    {
        const std::size_t position = index + (sretReturn ? 1U : 0U);
        if (sysvCall)
        {
            applySysVExtension(abiArgumentKeys[index], static_cast<unsigned>(position + 1));
        }
        if (argumentTypeKeys[index] == "builtin:bool" &&
            LLVMTypeOf(callArguments[position]) == LLVMInt1TypeInContext(context_))
        {
            applyBoolZeroExtension(context_, static_cast<unsigned>(position + 1), addBoolAttribute);
        }
    }
    if (vectorCall)
    {
        LLVMSetInstructionCallConv(call, LLVMX86VectorCallCallConv);
    }
    if (sysvCall)
    {
        LLVMSetInstructionCallConv(call, LLVMX8664SysVCallConv);
    }
    if (regCall)
    {
        LLVMSetInstructionCallConv(call, LLVMX86RegCallCallConv);
    }
    if (preserveMost)
    {
        LLVMSetInstructionCallConv(call, LLVMPreserveMostCallConv);
    }
    if (preserveAll)
    {
        LLVMSetInstructionCallConv(call, LLVMPreserveAllCallConv);
    }
    if (preserveNone)
    {
        LLVMSetInstructionCallConv(call, LLVMPreserveNoneCallConv);
    }
    if (plannedConvention)
    {
        LLVMSetInstructionCallConv(call, plannedConvention);
    }
    if (vectorCall)
    {
        applyVectorCallInRegAttributes(
            [&](LLVMAttributeIndex attributeIndex, LLVMAttributeRef attribute)
            {
                LLVMAddCallSiteAttribute(call, attributeIndex, attribute);
            },
            sretReturn ? 1U : 0U, passing);
    }
    if (sretSlot != nullptr)
    {
        applySretAttributes(
            [&](LLVMAttributeIndex attributeIndex, LLVMAttributeRef attribute)
            {
                LLVMAddCallSiteAttribute(call, attributeIndex, attribute);
            },
            0U, returnTypeKey);
        LLVMTypeRef carrier = llvmType(returnTypeKey, error);
        if (carrier == nullptr)
        {
            return nullptr;
        }
        return LLVMBuildLoad2(builder_, carrier, sretSlot, "abi.sret.load");
    }
    if (vectorReturnType != nullptr)
    {
        return vectorCallAbiToCarrier(call, returnTypeKey, error);
    }
    // T19-044: XMM0 back to the 128-bit integer. / XMM0 de vuelta al entero de 128 bits.
    if (wideReturn)
    {
        return LLVMBuildBitCast(builder_, call, LLVMIntTypeInContext(context_, 128), "c.i128.result");
    }
    if (halfReturn)
    {
        return carrierFromHalf(call, error);
    }
    // C3-02: `iN` extends to its carrier by the carrier's signedness, as C converts it. / `iN` se extiende a su
    //     portador segun el signo del portador, como lo convierte C.
    if (bitIntReturn != 0U)
    {
        LLVMTypeRef carrier = llvmType(returnTypeKey, error);
        if (carrier == nullptr)
        {
            return nullptr;
        }
        return unsignedBitIntCarrier(returnTypeKey) ? LLVMBuildZExt(builder_, call, carrier, "c.bitint.ptr.result")
                                                    : LLVMBuildSExt(builder_, call, carrier, "c.bitint.ptr.result");
    }
    return call;
}

LLVMValueRef OopLlvmImplementation::lowerDelegateInvoke(const frontend::ProjectOopMirNode* node, std::string& error,
                                                        LLVMValueRef delegateOverride,
                                                        const std::vector<LLVMValueRef>* argumentOverrides)
{
    if (node->children.empty() || node->children.size() != node->argumentCount + 1)
    {
        return failValue(error, "Stage 42 delegate invocation has invalid MIR children");
    }
    LLVMValueRef delegateValue =
        delegateOverride != nullptr ? delegateOverride : lowerExpression(node->children.front().get(), error);
    if (delegateValue == nullptr)
    {
        return nullptr;
    }
    const bool externC = isExternCDelegateType(node->elementTypeKey);
    const bool vectorCall = externC && isVectorCallDelegateType(node->elementTypeKey);
    // T09-003: a reconciled C enum is a scalar passed as its underlying integer, not a record.
    const auto recordArgument = [&](std::string_view key)
    {
        return key.starts_with("type:") && !key.ends_with('*') && !frontend::cppEnumAbiScalarKey(&nameLookup_, key);
    };
    // EN: T09-003. The variadic SysV pointer plan below also lowers scoped C++ enums (checked there against
    //     the plan); they keep selecting it although the other paths read them as their integer.
    // ES: T09-003. El plan de punteros SysV variadicos de abajo tambien baja enums C++ con ambito (comprobados
    //     alli contra el plan); siguen eligiendolo aunque las demas rutas los lean como su entero.
    const auto variadicPlanArgument = [&](std::string_view key)
    {
        if (recordArgument(key))
        {
            return true;
        }
        if (!key.starts_with("type:") || key.ends_with('*'))
        {
            return false;
        }
        const auto ordinal = nameLookup_.typeOrdinalForIdentity(key.substr(5));
        const auto* imported = ordinal ? nameLookup_.cppImportedType(*ordinal) : nullptr;
        return imported && imported->origin == frontend::CppImportedTypeOrigin::CppEnum;
    };
    if (externC && node->cppVariadicCallPlan &&
        (node->typeKey == "builtin:int" || node->typeKey == "builtin:uint" || node->typeKey == "builtin:ulong" ||
         node->typeKey == "builtin:sbyte" || node->typeKey == "builtin:ushort" || node->typeKey == "builtin:byte" ||
         node->typeKey == "builtin:short" || node->typeKey == "builtin:long" || node->typeKey == "builtin:float" ||
         node->typeKey == "builtin:double" || node->typeKey == "builtin:void" || node->typeKey == "builtin:int*") &&
        node->argumentCount >= 2 && node->argumentCount <= 1025 &&
        node->argumentTypeKeys.size() == node->argumentCount &&
        std::any_of(node->argumentTypeKeys.begin(), node->argumentTypeKeys.end(), variadicPlanArgument) &&
        std::all_of(node->argumentTypeKeys.begin(), node->argumentTypeKeys.end(),
                    [&](const auto& key)
                    {
                        return variadicPlanArgument(key) || key == "builtin:int" || key == "builtin:double" ||
                               key == "builtin:int*" || key == "builtin:long" || key == "builtin:uint" ||
                               key == "builtin:ulong";
                    }))
    {
        using namespace interop::abi_plan;
        const auto& plan = *node->cppVariadicCallPlan;
        const auto signature = language::parseFunctionTypeIdentity(node->elementTypeKey);
        if (!signature || !signature->variadic || signature->callingConvention != language::CallingConvention::SysV ||
            signature->parameters.empty() || signature->parameters.size() >= node->argumentCount ||
            !interop::validateCppVariadicSysVCallPlan(plan, "__nsc_variadic_pointer_abi_probe",
                                                      signature->parameters.size()) ||
            plan.arguments.size() != node->argumentCount ||
            ((node->typeKey == "builtin:int" || node->typeKey == "builtin:uint") &&
             (plan.physicalReturn.kind != TypeKind::Integer || plan.physicalReturn.widthOrCount != 32)) ||
            ((node->typeKey == "builtin:ulong" || node->typeKey == "builtin:long") &&
             (plan.physicalReturn.kind != TypeKind::Integer || plan.physicalReturn.widthOrCount != 64)) ||
            (node->typeKey == "builtin:sbyte" &&
             (plan.physicalReturn.kind != TypeKind::Integer || plan.physicalReturn.widthOrCount != 8 ||
              !plan.returnSignExtend || plan.returnZeroExtend)) ||
            (node->typeKey == "builtin:short" &&
             (plan.physicalReturn.kind != TypeKind::Integer || plan.physicalReturn.widthOrCount != 16 ||
              !plan.returnSignExtend || plan.returnZeroExtend)) ||
            (node->typeKey == "builtin:byte" &&
             (plan.physicalReturn.kind != TypeKind::Integer || plan.physicalReturn.widthOrCount != 8 ||
              plan.returnSignExtend || !plan.returnZeroExtend)) ||
            (node->typeKey == "builtin:ushort" &&
             (plan.physicalReturn.kind != TypeKind::Integer || plan.physicalReturn.widthOrCount != 16 ||
              plan.returnSignExtend || !plan.returnZeroExtend)) ||
            (node->typeKey == "builtin:float" && plan.physicalReturn.kind != TypeKind::Float) ||
            (node->typeKey == "builtin:double" && plan.physicalReturn.kind != TypeKind::Double) ||
            (node->typeKey == "builtin:void" && plan.physicalReturn.kind != TypeKind::Void) ||
            (node->typeKey == "builtin:int*" && plan.physicalReturn.kind != TypeKind::Pointer))
        {
            return failValue(error, "sysv_abi variadic function pointer record plan is not supported");
        }
        std::vector<LLVMValueRef> arguments;
        std::vector<LLVMTypeRef> fixedTypes;

        struct VariadicByValue
        {
            unsigned ordinal;
            LLVMTypeRef carrier;
            unsigned alignment;
        };

        std::vector<VariadicByValue> byValues;
        for (std::size_t i = 0; i < node->argumentCount; ++i)
        {
            const auto& key = node->argumentTypeKeys[i];
            const auto& logical = plan.arguments[i];
            const auto physical = logical.firstPhysical;
            const auto enumOrdinal = key.starts_with("type:") && !key.ends_with('*')
                                         ? nameLookup_.typeOrdinalForIdentity(std::string_view(key).substr(5))
                                         : std::nullopt;
            const auto* enumType = enumOrdinal ? nameLookup_.cppImportedType(*enumOrdinal) : nullptr;
            if (enumType && enumType->origin == frontend::CppImportedTypeOrigin::CppEnum)
            {
                if (i < signature->parameters.size() || enumType->isIncomplete || !enumType->enumBase ||
                    !enumType->cppEnumScoped.value_or(false) || !enumType->deferredImportError.empty() ||
                    (logical.passing != Passing::Direct && logical.passing != Passing::Extend) ||
                    logical.physicalCount != 1 || physical != arguments.size() ||
                    physical >= plan.physicalParameters.size() ||
                    plan.physicalParameters[physical].type.kind != TypeKind::Integer)
                {
                    return failValue(error, "sysv_abi variadic function pointer enum plan is not supported");
                }
                auto* value =
                    argumentOverrides ? (*argumentOverrides)[i] : lowerExpression(node->children[i + 1].get(), error);
                if (!value || terminated())
                {
                    return value;
                }
                auto* expected = LLVMIntTypeInContext(
                    context_, static_cast<unsigned>(plan.physicalParameters[physical].type.widthOrCount));
                if (LLVMTypeOf(value) != expected)
                {
                    return failValue(error, "sysv_abi variadic function pointer enum does not match its plan");
                }
                arguments.push_back(value);
                continue;
            }
            if (key == "builtin:int" || key == "builtin:double" || key == "builtin:int*" || key == "builtin:long" ||
                key == "builtin:uint" || key == "builtin:ulong")
            {
                if (logical.passing != Passing::Direct || logical.physicalCount != 1 || physical != arguments.size() ||
                    physical >= plan.physicalParameters.size() ||
                    ((key == "builtin:int" || key == "builtin:uint") &&
                     (plan.physicalParameters[physical].type.kind != TypeKind::Integer ||
                      plan.physicalParameters[physical].type.widthOrCount != 32)) ||
                    (key == "builtin:double" && plan.physicalParameters[physical].type.kind != TypeKind::Double) ||
                    ((key == "builtin:long" || key == "builtin:ulong") &&
                     (plan.physicalParameters[physical].type.kind != TypeKind::Integer ||
                      plan.physicalParameters[physical].type.widthOrCount != 64)) ||
                    (key == "builtin:int*" && plan.physicalParameters[physical].type.kind != TypeKind::Pointer))
                {
                    return failValue(error, "sysv_abi variadic function pointer scalar plan is not supported");
                }
                LLVMValueRef value =
                    argumentOverrides ? (*argumentOverrides)[i] : lowerExpression(node->children[i + 1].get(), error);
                if (!value || terminated())
                {
                    return value;
                }
                LLVMTypeRef expected =
                    (key == "builtin:int" || key == "builtin:uint")     ? LLVMInt32TypeInContext(context_)
                    : (key == "builtin:long" || key == "builtin:ulong") ? LLVMInt64TypeInContext(context_)
                    : key == "builtin:double"                           ? LLVMDoubleTypeInContext(context_)
                                                                        : LLVMPointerTypeInContext(context_, 0);
                if (LLVMTypeOf(value) != expected)
                {
                    return failValue(error, "sysv_abi variadic function pointer scalar does not match its plan");
                }
                if (i < signature->parameters.size())
                {
                    if (signature->parameters[i] != key)
                    {
                        return failValue(
                            error, "sysv_abi variadic function pointer fixed argument does not match its signature");
                    }
                    fixedTypes.push_back(expected);
                }
                arguments.push_back(value);
                continue;
            }
            const bool fixedRecord = i < signature->parameters.size();
            if (fixedRecord && signature->parameters[i] != key)
            {
                return failValue(error, "sysv_abi variadic function pointer fixed record does not match its signature");
            }
            const auto* layout = findStructLayout(mirModel_, key);
            const auto ordinal = nameLookup_.typeOrdinalForIdentity(std::string_view(key).substr(5));
            const auto* imported = ordinal ? nameLookup_.cppImportedType(*ordinal) : nullptr;
            if (!layout || !imported || imported->isIncomplete || !imported->deferredImportError.empty() ||
                !imported->objectLayout ||
                (imported->origin != frontend::CppImportedTypeOrigin::CStruct &&
                 imported->origin != frontend::CppImportedTypeOrigin::CUnion &&
                 !(imported->origin == frontend::CppImportedTypeOrigin::CppRecord && imported->clangUsr &&
                   imported->cppValueTraits && imported->cppValueTraits->triviallyCopyable &&
                   imported->cppValueTraits->standardLayout && imported->cppValueTraits->trivialDestructor &&
                   !imported->cppValueTraits->hasNonLiteralOrVolatileFieldsOrBases)) ||
                imported->objectLayout->sizeBytes != layout->size ||
                imported->objectLayout->alignmentBytes != layout->alignment)
            {
                return failValue(error, "sysv_abi variadic function pointer record provenance or layout is invalid");
            }
            LLVMValueRef record =
                argumentOverrides ? (*argumentOverrides)[i] : lowerExpression(node->children[i + 1].get(), error);
            if (!record || terminated())
            {
                return record;
            }
            LLVMTypeRef carrier = llvmType(key, error);
            if (!carrier || LLVMTypeOf(record) != carrier)
            {
                return failValue(error, "sysv_abi variadic function pointer argument does not match its plan");
            }
            if (logical.passing == Passing::Indirect)
            {
                if (logical.physicalCount != 1 || physical != arguments.size() ||
                    physical >= plan.physicalParameters.size() ||
                    !((layout->size == 20 && layout->alignment == 4) ||
                      (layout->size == 16 && layout->alignment == 8)) ||
                    !plan.physicalParameters[physical].byValue || plan.physicalParameters[physical].alignment != 8)
                {
                    return failValue(error, "sysv_abi variadic function pointer byval plan is not supported");
                }
                LLVMValueRef slot = entryBlockAlloca(carrier, 8, "sysv.varptr.byval");
                LLVMValueRef store = LLVMBuildStore(builder_, record, slot);
                LLVMSetAlignment(store, 8);
                byValues.push_back({static_cast<unsigned>(arguments.size()), carrier, 8});
                if (fixedRecord)
                {
                    fixedTypes.push_back(LLVMPointerTypeInContext(context_, 0));
                }
                arguments.push_back(slot);
                continue;
            }
            if (logical.passing != Passing::Direct || logical.physicalCount < 1 || logical.physicalCount > 2 ||
                physical != arguments.size() || physical + logical.physicalCount > plan.physicalParameters.size() ||
                layout->alignment == 0 || layout->alignment > (1ULL << 29) ||
                (layout->alignment & (layout->alignment - 1)) != 0)
            {
                return failValue(error, "sysv_abi variadic function pointer record plan is not supported");
            }
            const auto alignment = static_cast<unsigned>(layout->alignment);
            LLVMValueRef slot = entryBlockAlloca(carrier, alignment, "sysv.varptr.record");
            LLVMValueRef store = LLVMBuildStore(builder_, record, slot);
            LLVMSetAlignment(store, alignment);
            for (std::size_t piece = 0; piece < logical.physicalCount; ++piece)
            {
                const auto& type = plan.physicalParameters[physical + piece].type;
                LLVMTypeRef llvmPiece = nullptr;
                std::uint64_t bytes = 0;
                if (type.kind == TypeKind::Integer)
                {
                    llvmPiece = LLVMIntTypeInContext(context_, static_cast<unsigned>(type.widthOrCount));
                    bytes = (type.widthOrCount + 7) / 8;
                }
                else if (type.kind == TypeKind::Float)
                {
                    llvmPiece = LLVMFloatTypeInContext(context_);
                    bytes = 4;
                }
                else if (type.kind == TypeKind::Double)
                {
                    llvmPiece = LLVMDoubleTypeInContext(context_);
                    bytes = 8;
                }
                else if (type.kind == TypeKind::Vector)
                {
                    llvmPiece = LLVMVectorType(LLVMFloatTypeInContext(context_), 2);
                    bytes = 8;
                }
                const std::uint64_t offset = piece * 8;
                if (!llvmPiece || bytes == 0 || offset > layout->size || bytes > layout->size - offset)
                {
                    return failValue(error, "sysv_abi variadic function pointer record piece exceeds its layout");
                }
                LLVMValueRef address = offset ? byteOffset(slot, offset, "sysv.varptr.piece.addr") : slot;
                LLVMValueRef value = LLVMBuildLoad2(builder_, llvmPiece, address, "sysv.varptr.piece");
                LLVMSetAlignment(value, alignment < 8 ? alignment : 8);
                if (fixedRecord)
                {
                    fixedTypes.push_back(llvmPiece);
                }
                arguments.push_back(value);
            }
        }
        if (arguments.size() != plan.physicalParameters.size())
        {
            return failValue(error, "sysv_abi variadic function pointer physical argument count is invalid");
        }
        releaseTransferredArguments(node);
        delegateValue = checkedReceiver(delegateValue, error);
        if (!delegateValue)
        {
            return nullptr;
        }
        LLVMTypeRef returnType =
            (node->typeKey == "builtin:int" || node->typeKey == "builtin:uint")       ? LLVMInt32TypeInContext(context_)
            : (node->typeKey == "builtin:sbyte" || node->typeKey == "builtin:byte")   ? LLVMInt8TypeInContext(context_)
            : (node->typeKey == "builtin:ushort" || node->typeKey == "builtin:short") ? LLVMInt16TypeInContext(context_)
            : (node->typeKey == "builtin:ulong" || node->typeKey == "builtin:long")   ? LLVMInt64TypeInContext(context_)
            : node->typeKey == "builtin:float"                                        ? LLVMFloatTypeInContext(context_)
            : node->typeKey == "builtin:double" ? LLVMDoubleTypeInContext(context_)
            : node->typeKey == "builtin:int*"   ? LLVMPointerTypeInContext(context_, 0)
                                                : LLVMVoidTypeInContext(context_);
        LLVMTypeRef functionType =
            LLVMFunctionType(returnType, fixedTypes.data(), static_cast<unsigned>(fixedTypes.size()), 1);
        LLVMValueRef call = LLVMBuildCall2(builder_, functionType, delegateValue, arguments.data(),
                                           static_cast<unsigned>(arguments.size()),
                                           node->typeKey == "builtin:void" ? "" : "sysv.varptr.result");
        LLVMSetInstructionCallConv(call, LLVMX8664SysVCallConv);
        if (plan.returnSignExtend || plan.returnZeroExtend)
        {
            const std::string_view name = plan.returnSignExtend ? "signext" : "zeroext";
            const auto kind = llvm_api::LLVMGetEnumAttributeKindForName(name.data(), name.size());
            if (!kind)
            {
                return failValue(error, "sysv_abi variadic function pointer return extension is unavailable");
            }
            const auto attribute = llvm_api::LLVMCreateEnumAttribute(context_, kind, 0);
            if (!attribute)
            {
                return failValue(error, "sysv_abi variadic function pointer return extension is unavailable");
            }
            LLVMAddCallSiteAttribute(call, 0, attribute);
        }
        for (std::size_t i = 0; i < plan.physicalParameters.size(); ++i)
        {
            const auto& parameter = plan.physicalParameters[i];
            if (!parameter.signExtend && !parameter.zeroExtend)
            {
                continue;
            }
            const std::string_view name = parameter.signExtend ? "signext" : "zeroext";
            const auto kind = llvm_api::LLVMGetEnumAttributeKindForName(name.data(), name.size());
            if (!kind)
            {
                return failValue(error, "sysv_abi variadic function pointer argument extension is unavailable");
            }
            const auto attribute = llvm_api::LLVMCreateEnumAttribute(context_, kind, 0);
            if (!attribute)
            {
                return failValue(error, "sysv_abi variadic function pointer argument extension is unavailable");
            }
            LLVMAddCallSiteAttribute(call, static_cast<LLVMAttributeIndex>(i + 1), attribute);
        }
        for (const auto& value : byValues)
        {
            applySysVRecordByValue(context_, value.carrier, value.alignment, value.ordinal,
                                   [&](LLVMAttributeIndex index, LLVMAttributeRef attribute)
                                   {
                                       LLVMAddCallSiteAttribute(call, index, attribute);
                                   });
        }
        return call;
    }
    const bool hasRecord = std::any_of(node->argumentTypeKeys.begin(), node->argumentTypeKeys.end(), recordArgument);
    const bool recordReturn = recordArgument(node->typeKey);
    // EN: T09-003. A non-variadic sysv_abi pointer whose records by value are all C structs follows
    //     the Clang plan of its alias piece by piece. Every record is reconciled with its imported
    //     layout and every piece must lie inside it; any other shape is rejected, not guessed.
    // ES: T09-003. Un puntero sysv_abi no variadico cuyos records por valor son structs C sigue el
    //     plan de Clang de su alias pieza por pieza; se concilia cada record con su layout importado.
    const auto cSysVRecord = [&](const std::string& key)
    {
        if (!recordArgument(key))
        {
            return false;
        }
        const auto ordinal = nameLookup_.typeOrdinalForIdentity(std::string_view(key).substr(5));
        const auto* imported = ordinal ? nameLookup_.cppImportedType(*ordinal) : nullptr;
        const auto* layout = findStructLayout(mirModel_, key);
        // T09-003: C unions by value follow the same plan pieces as C structs.
        return imported && layout &&
               (imported->origin == frontend::CppImportedTypeOrigin::CStruct ||
                imported->origin == frontend::CppImportedTypeOrigin::CUnion) &&
               !imported->isIncomplete && imported->deferredImportError.empty() && imported->objectLayout &&
               imported->objectLayout->sizeBytes == layout->size &&
               imported->objectLayout->alignmentBytes == layout->alignment && layout->size && layout->alignment &&
               layout->alignment <= 4096 && (layout->alignment & (layout->alignment - 1)) == 0;
    };
    const auto cSysVSignature = language::parseFunctionTypeIdentity(node->elementTypeKey);
    if (externC && node->cppFunctionPointerPlan && node->cppFunctionPointerPlan->callingConvention == 78 &&
        cSysVSignature && cSysVSignature->callingConvention == language::CallingConvention::SysV &&
        !cSysVSignature->variadic && cSysVSignature->result == node->typeKey &&
        cSysVSignature->parameters == node->argumentTypeKeys && node->argumentTypeKeys.size() == node->argumentCount &&
        node->children.size() == node->argumentCount + 1 && (hasRecord || recordReturn) &&
        (!recordReturn || cSysVRecord(node->typeKey)) &&
        std::all_of(node->argumentTypeKeys.begin(), node->argumentTypeKeys.end(),
                    [&](const std::string& key)
                    {
                        return !recordArgument(key) || cSysVRecord(key);
                    }))
    {
        using namespace interop::abi_plan;
        const auto& plan = *node->cppFunctionPointerPlan;
        if (!interop::validateCppSysVFunctionPointerPlan(plan) || plan.variadic ||
            plan.logicalParameters.size() != node->argumentCount ||
            (argumentOverrides && argumentOverrides->size() != node->argumentCount))
        {
            return failValue(error, "sysv_abi C function pointer plan is not supported");
        }
        const auto pieceType = [&](const Type& type) -> LLVMTypeRef
        {
            if (type.packed)
            {
                return nullptr;
            }
            if (type.kind == TypeKind::Vector)
            {
                return type.widthOrCount == 2 && type.elements.size() == 1 &&
                               type.elements[0].kind == TypeKind::Float && !type.elements[0].widthOrCount &&
                               type.elements[0].elements.empty()
                           ? LLVMVectorType(LLVMFloatTypeInContext(context_), 2)
                           : nullptr;
            }
            if (!type.elements.empty())
            {
                return nullptr;
            }
            if (type.kind == TypeKind::Integer)
            {
                return type.widthOrCount && type.widthOrCount <= 64
                           ? LLVMIntTypeInContext(context_, static_cast<unsigned>(type.widthOrCount))
                           : nullptr;
            }
            if (type.widthOrCount)
            {
                return nullptr;
            }
            if (type.kind == TypeKind::Float)
            {
                return LLVMFloatTypeInContext(context_);
            }
            if (type.kind == TypeKind::Double)
            {
                return LLVMDoubleTypeInContext(context_);
            }
            if (type.kind == TypeKind::Pointer)
            {
                return LLVMPointerTypeInContext(context_, 0);
            }
            return nullptr;
        };
        // Store size and natural alignment of one piece on the Win64 data layout.
        const auto pieceLayout = [](const Type& type) -> std::pair<std::uint64_t, std::uint64_t>
        {
            if (type.kind == TypeKind::Integer)
            {
                std::uint64_t alignment = 1;
                while (alignment * 8 < type.widthOrCount && alignment < 8)
                {
                    alignment *= 2;
                }
                return {(type.widthOrCount + 7) / 8, alignment};
            }
            if (type.kind == TypeKind::Float)
            {
                return {4, 4};
            }
            return {8, 8};
        };
        // Byte offsets of the pieces of a direct record: one piece at its offset, or the
        // elements of the coercion structure at their natural offsets.
        const auto recordPieces = [&](const Type& physical, const std::optional<Type>& coercion, std::uint64_t offset,
                                      std::uint64_t size, std::vector<std::pair<Type, std::uint64_t>>& pieces)
        {
            pieces.clear();
            const Type& shape = coercion ? *coercion : physical;
            if (shape.kind != TypeKind::Structure)
            {
                if (!pieceType(shape))
                {
                    return false;
                }
                pieces.push_back({shape, offset});
            }
            else
            {
                if (shape.packed || shape.widthOrCount || shape.elements.empty() || shape.elements.size() > 2)
                {
                    return false;
                }
                std::uint64_t at = offset;
                for (const auto& element : shape.elements)
                {
                    if (!pieceType(element))
                    {
                        return false;
                    }
                    const auto [bytes, alignment] = pieceLayout(element);
                    at = (at + alignment - 1) / alignment * alignment;
                    pieces.push_back({element, at});
                    at += bytes;
                }
            }
            for (const auto& [type, at] : pieces)
            {
                if (at > size || pieceLayout(type).first > size - at)
                {
                    return false;
                }
            }
            return true;
        };
        const auto sameType = [&](const auto& self, const Type& left, const Type& right) -> bool
        {
            if (left.kind != right.kind || left.widthOrCount != right.widthOrCount || left.packed != right.packed ||
                left.elements.size() != right.elements.size())
            {
                return false;
            }
            for (std::size_t i = 0; i < left.elements.size(); ++i)
            {
                if (!self(self, left.elements[i], right.elements[i]))
                {
                    return false;
                }
            }
            return true;
        };
        std::vector<LLVMValueRef> physical;
        std::vector<LLVMTypeRef> physicalTypes;

        struct ByValue
        {
            unsigned ordinal;
            LLVMTypeRef carrier;
            unsigned alignment;
        };

        std::vector<ByValue> byValues;
        LLVMTypeRef returnType = nullptr;
        LLVMTypeRef returnCarrier = nullptr;
        LLVMValueRef resultSlot = nullptr;
        unsigned resultAlignment = 0;
        std::vector<std::pair<Type, std::uint64_t>> returnPieces;
        const auto& result = plan.logicalReturn;
        if (recordReturn)
        {
            const auto* layout = findStructLayout(mirModel_, node->typeKey);
            returnCarrier = llvmType(node->typeKey, error);
            if (!returnCarrier)
            {
                return nullptr;
            }
            resultAlignment = static_cast<unsigned>(std::max<std::uint64_t>(layout->alignment, 8));
            resultSlot = entryBlockAlloca(returnCarrier, resultAlignment, "sysv.cptr.result");
            if (result.passing == Passing::Indirect)
            {
                if (plan.physicalReturn.kind != TypeKind::Void || plan.physicalParameters.empty() ||
                    !plan.physicalParameters[0].structureReturn ||
                    plan.physicalParameters[0].type.kind != TypeKind::Pointer || result.coercion || result.offset ||
                    plan.returnSignExtend || plan.returnZeroExtend)
                {
                    return failValue(error, "sysv_abi C function pointer record return is not supported");
                }
                returnType = LLVMVoidTypeInContext(context_);
                physical.push_back(resultSlot);
                physicalTypes.push_back(LLVMPointerTypeInContext(context_, 0));
            }
            else
            {
                if (result.passing != Passing::Direct || plan.returnSignExtend || plan.returnZeroExtend ||
                    !recordPieces(plan.physicalReturn, std::nullopt, result.offset, layout->size, returnPieces) ||
                    (result.coercion && !sameType(sameType, *result.coercion, plan.physicalReturn)))
                {
                    return failValue(error, "sysv_abi C function pointer record return is not supported");
                }
                std::vector<LLVMTypeRef> parts;
                for (const auto& [type, at] : returnPieces)
                {
                    parts.push_back(pieceType(type));
                }
                returnType =
                    plan.physicalReturn.kind == TypeKind::Structure
                        ? LLVMStructTypeInContext(context_, parts.data(), static_cast<unsigned>(parts.size()), 0)
                        : parts.front();
            }
        }
        else if (node->typeKey == "builtin:void")
        {
            if (result.passing != Passing::Ignore || plan.physicalReturn.kind != TypeKind::Void)
            {
                return failValue(error, "sysv_abi C function pointer return plan is not supported");
            }
            returnType = LLVMVoidTypeInContext(context_);
        }
        else
        {
            returnType = pieceType(plan.physicalReturn);
            LLVMTypeRef expected = llvmType(node->typeKey, error);
            if (!expected)
            {
                return nullptr;
            }
            if ((result.passing != Passing::Direct && result.passing != Passing::Extend) || !returnType ||
                returnType != expected || result.offset)
            {
                return failValue(error, "sysv_abi C function pointer return plan is not supported");
            }
        }
        for (std::size_t i = 0; i < node->argumentCount; ++i)
        {
            const auto& key = node->argumentTypeKeys[i];
            const auto& logical = plan.logicalParameters[i];
            if (logical.firstPhysical != physical.size() || logical.physicalCount < 1 ||
                logical.firstPhysical + logical.physicalCount > plan.physicalParameters.size())
            {
                return failValue(error, "sysv_abi C function pointer argument plan is not supported");
            }
            LLVMValueRef value =
                argumentOverrides ? (*argumentOverrides)[i] : lowerExpression(node->children[i + 1].get(), error);
            if (!value || terminated())
            {
                return value;
            }
            if (!recordArgument(key))
            {
                const auto& piece = plan.physicalParameters[logical.firstPhysical];
                LLVMTypeRef type = pieceType(piece.type);
                if ((logical.passing != Passing::Direct && logical.passing != Passing::Extend) ||
                    logical.physicalCount != 1 || logical.offset || !type || LLVMTypeOf(value) != type ||
                    piece.byValue || piece.structureReturn)
                {
                    return failValue(error, "sysv_abi C function pointer scalar plan is not supported");
                }
                physical.push_back(value);
                physicalTypes.push_back(type);
                continue;
            }
            const auto* layout = findStructLayout(mirModel_, key);
            LLVMTypeRef carrier = llvmType(key, error);
            if (!carrier)
            {
                return nullptr;
            }
            if (LLVMTypeOf(value) != carrier)
            {
                return failValue(error, "sysv_abi C function pointer record argument does not match its plan");
            }
            if (logical.passing == Passing::Indirect)
            {
                const auto& piece = plan.physicalParameters[logical.firstPhysical];
                if (logical.physicalCount != 1 || !logical.byValue || !piece.byValue || piece.structureReturn ||
                    piece.type.kind != TypeKind::Pointer || !piece.alignment || piece.alignment > 4096 ||
                    (piece.alignment & (piece.alignment - 1)) != 0)
                {
                    return failValue(error, "sysv_abi C function pointer byval plan is not supported");
                }
                const auto alignment =
                    static_cast<unsigned>(std::max<std::uint64_t>(piece.alignment, layout->alignment));
                LLVMValueRef slot = entryBlockAlloca(carrier, alignment, "sysv.cptr.byval");
                LLVMValueRef store = LLVMBuildStore(builder_, value, slot);
                LLVMSetAlignment(store, alignment);
                byValues.push_back(
                    {static_cast<unsigned>(physical.size()), carrier, static_cast<unsigned>(piece.alignment)});
                physical.push_back(slot);
                physicalTypes.push_back(LLVMPointerTypeInContext(context_, 0));
                continue;
            }
            std::vector<std::pair<Type, std::uint64_t>> pieces;
            if (logical.passing != Passing::Direct ||
                !recordPieces(plan.physicalParameters[logical.firstPhysical].type,
                              logical.physicalCount == 1 ? std::nullopt : logical.coercion, logical.offset,
                              layout->size, pieces) ||
                pieces.size() != logical.physicalCount)
            {
                return failValue(error, "sysv_abi C function pointer record plan is not supported");
            }
            for (std::size_t p = 0; p < pieces.size(); ++p)
            {
                const auto& declared = plan.physicalParameters[logical.firstPhysical + p];
                if (!sameType(sameType, declared.type, pieces[p].first) || declared.byValue ||
                    declared.structureReturn || declared.signExtend || declared.zeroExtend)
                {
                    return failValue(error, "sysv_abi C function pointer record plan is not supported");
                }
            }
            const auto alignment = static_cast<unsigned>(std::max<std::uint64_t>(layout->alignment, 8));
            LLVMValueRef slot = entryBlockAlloca(carrier, alignment, "sysv.cptr.record");
            LLVMValueRef store = LLVMBuildStore(builder_, value, slot);
            LLVMSetAlignment(store, alignment);
            for (const auto& [type, at] : pieces)
            {
                LLVMTypeRef llvmPiece = pieceType(type);
                LLVMValueRef address = at ? byteOffset(slot, at, "sysv.cptr.piece.addr") : slot;
                LLVMValueRef loaded = LLVMBuildLoad2(builder_, llvmPiece, address, "sysv.cptr.piece");
                LLVMSetAlignment(loaded, static_cast<unsigned>(
                                             std::min<std::uint64_t>(pieceLayout(type).second, layout->alignment)));
                physical.push_back(loaded);
                physicalTypes.push_back(llvmPiece);
            }
        }
        if (physical.size() != plan.physicalParameters.size())
        {
            return failValue(error, "sysv_abi C function pointer physical argument count is invalid");
        }
        releaseTransferredArguments(node);
        delegateValue = checkedReceiver(delegateValue, error);
        if (!delegateValue)
        {
            return nullptr;
        }
        LLVMTypeRef functionType =
            LLVMFunctionType(returnType, physicalTypes.data(), static_cast<unsigned>(physicalTypes.size()), 0);
        const bool voidCall = node->typeKey == "builtin:void" || (recordReturn && result.passing == Passing::Indirect);
        LLVMValueRef call = LLVMBuildCall2(builder_, functionType, delegateValue, physical.data(),
                                           static_cast<unsigned>(physical.size()), voidCall ? "" : "sysv.cptr.ret");
        LLVMSetInstructionCallConv(call, LLVMX8664SysVCallConv);
        const auto extension = [&](LLVMAttributeIndex index, bool signExtend, bool zeroExtend) -> bool
        {
            if (!signExtend && !zeroExtend)
            {
                return true;
            }
            const std::string_view name = signExtend ? "signext" : "zeroext";
            const auto kind = llvm_api::LLVMGetEnumAttributeKindForName(name.data(), name.size());
            const auto attribute = kind ? llvm_api::LLVMCreateEnumAttribute(context_, kind, 0) : nullptr;
            if (!attribute)
            {
                return false;
            }
            LLVMAddCallSiteAttribute(call, index, attribute);
            return true;
        };
        if (!extension(0, plan.returnSignExtend, plan.returnZeroExtend))
        {
            return failValue(error, "sysv_abi C function pointer return extension is unavailable");
        }
        for (std::size_t i = 0; i < plan.physicalParameters.size(); ++i)
        {
            if (!extension(static_cast<LLVMAttributeIndex>(i + 1), plan.physicalParameters[i].signExtend,
                           plan.physicalParameters[i].zeroExtend))
            {
                return failValue(error, "sysv_abi C function pointer argument extension is unavailable");
            }
        }
        for (const auto& value : byValues)
        {
            applySysVRecordByValue(context_, value.carrier, value.alignment, value.ordinal,
                                   [&](LLVMAttributeIndex index, LLVMAttributeRef attribute)
                                   {
                                       LLVMAddCallSiteAttribute(call, index, attribute);
                                   });
        }
        if (recordReturn)
        {
            if (result.passing == Passing::Indirect)
            {
                applySretAttributes(
                    [&](LLVMAttributeIndex index, LLVMAttributeRef attribute)
                    {
                        LLVMAddCallSiteAttribute(call, index, attribute);
                    },
                    0U, node->typeKey);
            }
            else if (plan.physicalReturn.kind == TypeKind::Structure)
            {
                for (std::size_t p = 0; p < returnPieces.size(); ++p)
                {
                    LLVMValueRef piece =
                        LLVMBuildExtractValue(builder_, call, static_cast<unsigned>(p), "sysv.cptr.result.piece");
                    LLVMValueRef address = returnPieces[p].second
                                               ? byteOffset(resultSlot, returnPieces[p].second, "sysv.cptr.result.addr")
                                               : resultSlot;
                    LLVMValueRef stored = LLVMBuildStore(builder_, piece, address);
                    LLVMSetAlignment(stored, static_cast<unsigned>(pieceLayout(returnPieces[p].first).second));
                }
            }
            else
            {
                LLVMValueRef address = returnPieces.front().second ? byteOffset(resultSlot, returnPieces.front().second,
                                                                                "sysv.cptr.result.addr")
                                                                   : resultSlot;
                LLVMValueRef stored = LLVMBuildStore(builder_, call, address);
                LLVMSetAlignment(stored, static_cast<unsigned>(pieceLayout(returnPieces.front().first).second));
            }
            LLVMValueRef loaded = LLVMBuildLoad2(builder_, returnCarrier, resultSlot, "sysv.cptr.result.value");
            LLVMSetAlignment(loaded, resultAlignment);
            return loaded;
        }
        return call;
    }
    if (externC && node->cppFunctionPointerPlan && recordReturn &&
        interop::abi_plan::isSysVSmallRecordRoundTrip(*node->cppFunctionPointerPlan, "__nsc_pointer_abi_probe") &&
        node->cppFunctionPointerPlan->physicalReturn.widthOrCount == 64 && node->argumentCount == 1 &&
        node->argumentTypeKeys.size() == 1 && node->argumentTypeKeys[0] == node->typeKey)
    {
        const auto signature = language::parseFunctionTypeIdentity(node->elementTypeKey);
        const auto* layout = findStructLayout(mirModel_, node->typeKey);
        const auto ordinal = nameLookup_.typeOrdinalForIdentity(std::string_view(node->typeKey).substr(5));
        const auto* imported = ordinal ? nameLookup_.cppImportedType(*ordinal) : nullptr;
        if (!signature || signature->callingConvention != language::CallingConvention::SysV || signature->variadic ||
            signature->parameters.size() != 1 || !layout || layout->size != 8 || layout->alignment != 4 || !ordinal ||
            !nameLookup_.cppTrivialValueEligible(*ordinal) || !imported ||
            imported->origin != frontend::CppImportedTypeOrigin::CppRecord || imported->isIncomplete ||
            !imported->deferredImportError.empty() || !imported->objectLayout ||
            imported->objectLayout->sizeBytes != layout->size ||
            imported->objectLayout->alignmentBytes != layout->alignment ||
            (argumentOverrides && argumentOverrides->size() != 1))
        {
            return failValue(error, "sysv_abi C++ function pointer record provenance is invalid");
        }
        LLVMValueRef value =
            argumentOverrides ? (*argumentOverrides)[0] : lowerExpression(node->children[1].get(), error);
        if (!value || terminated())
        {
            return value;
        }
        LLVMTypeRef carrier = llvmType(node->typeKey, error);
        if (!carrier || LLVMTypeOf(value) != carrier)
        {
            return failValue(error, "sysv_abi C++ function pointer record carrier is invalid");
        }
        LLVMValueRef slot = entryBlockAlloca(carrier, 4, "sysv.cpp.callback.record");
        LLVMValueRef stored = LLVMBuildStore(builder_, value, slot);
        LLVMSetAlignment(stored, 4);
        LLVMTypeRef physical = LLVMInt64TypeInContext(context_);
        LLVMValueRef argument = LLVMBuildLoad2(builder_, physical, slot, "sysv.cpp.callback.argument");
        LLVMSetAlignment(argument, 4);
        releaseTransferredArguments(node);
        delegateValue = checkedReceiver(delegateValue, error);
        if (!delegateValue)
        {
            return nullptr;
        }
        LLVMTypeRef functionType = LLVMFunctionType(physical, &physical, 1, 0);
        LLVMValueRef call =
            LLVMBuildCall2(builder_, functionType, delegateValue, &argument, 1, "sysv.cpp.callback.result");
        LLVMSetInstructionCallConv(call, LLVMX8664SysVCallConv);
        LLVMValueRef resultStore = LLVMBuildStore(builder_, call, slot);
        LLVMSetAlignment(resultStore, 4);
        LLVMValueRef result = LLVMBuildLoad2(builder_, carrier, slot, "sysv.cpp.callback.value");
        LLVMSetAlignment(result, 4);
        return result;
    }
    const bool cppScalarRecordReturn =
        !recordReturn &&
        std::any_of(node->argumentTypeKeys.begin(), node->argumentTypeKeys.end(),
                    [&](const auto& key)
                    {
                        if (!recordArgument(key))
                        {
                            return false;
                        }
                        const auto ordinal = nameLookup_.typeOrdinalForIdentity(std::string_view(key).substr(5));
                        const auto* imported = ordinal ? nameLookup_.cppImportedType(*ordinal) : nullptr;
                        return imported && imported->origin == frontend::CppImportedTypeOrigin::CppRecord;
                    });
    const auto cppScalarPointerKey = [](const auto& key)
    {
        return (key.starts_with("builtin:") || key.starts_with("type:")) && key.ends_with('*');
    };
    // EN: T09-003. An enum by value, C or C++, is passed by Clang as its underlying integer: the scalar
    //     checks of this record path read it as that integer.
    // ES: T09-003. Clang pasa un enum por valor, C o C++, como su entero subyacente: las comprobaciones
    //     escalares de esta ruta con records lo leen como ese entero.
    const std::string cppScalarReturnKey =
        frontend::cppEnumAbiScalarKey(&nameLookup_, node->typeKey).value_or(node->typeKey);
    if (externC && node->cppFunctionPointerPlan && node->cppFunctionPointerPlan->callingConvention != 92 &&
        node->cppFunctionPointerPlan->callingConvention != 21 && (hasRecord || recordReturn) &&
        (cppScalarReturnKey == "builtin:int" || recordReturn ||
         (cppScalarRecordReturn && (cppScalarReturnKey == "builtin:uint" || cppScalarReturnKey == "builtin:long" ||
                                    cppScalarReturnKey == "builtin:ulong" || cppScalarReturnKey == "builtin:float" ||
                                    cppScalarReturnKey == "builtin:double" || cppScalarReturnKey == "builtin:sbyte" ||
                                    cppScalarReturnKey == "builtin:byte" || cppScalarReturnKey == "builtin:short" ||
                                    cppScalarReturnKey == "builtin:ushort" || cppScalarReturnKey == "builtin:bool" ||
                                    cppScalarReturnKey == "builtin:void" || cppScalarPointerKey(cppScalarReturnKey)))))
    {
        using namespace interop::abi_plan;
        const auto& plan = *node->cppFunctionPointerPlan;
        bool cppFloatingPairRoundTrip = false;
        const auto signature = language::parseFunctionTypeIdentity(node->elementTypeKey);
        if (!interop::validateCppSysVFunctionPointerPlan(plan) || !signature ||
            signature->callingConvention != language::CallingConvention::SysV || signature->variadic ||
            signature->parameters.size() != node->argumentCount ||
            node->argumentTypeKeys.size() != node->argumentCount ||
            plan.logicalParameters.size() != node->argumentCount)
        {
            return failValue(error, "sysv_abi function pointer record plan is not supported");
        }
        LLVMTypeRef returnType = LLVMInt32TypeInContext(context_);
        LLVMTypeRef returnCarrier = nullptr;
        bool indirectReturn = false;
        bool cppRecordReturn = false;
        bool returnSignExtend = false, returnZeroExtend = false;
        unsigned returnAlignment = 4;
        if (recordReturn)
        {
            const auto* returnLayout = findStructLayout(mirModel_, node->typeKey);
            const auto ordinal = nameLookup_.typeOrdinalForIdentity(std::string_view(node->typeKey).substr(5));
            const auto* imported = ordinal ? nameLookup_.cppImportedType(*ordinal) : nullptr;
            const auto& physical = plan.physicalReturn;
            cppRecordReturn = imported && imported->origin == frontend::CppImportedTypeOrigin::CppRecord;
            cppFloatingPairRoundTrip =
                returnLayout && cppRecordReturn &&
                isSysVCppFloatingPairRoundTrip(plan, returnLayout->size * 8, returnLayout->alignment * 8);
            if (!returnLayout || (returnLayout->alignment != 4 && !(cppRecordReturn && returnLayout->alignment == 8)) ||
                !imported || imported->isIncomplete || !imported->deferredImportError.empty() ||
                !imported->objectLayout ||
                (imported->origin != frontend::CppImportedTypeOrigin::CStruct &&
                 imported->origin != frontend::CppImportedTypeOrigin::CUnion &&
                 !(imported->origin == frontend::CppImportedTypeOrigin::CppRecord && ordinal &&
                   nameLookup_.cppTrivialValueEligible(*ordinal) &&
                   (returnLayout->size == 12 || returnLayout->size == 16 ||
                    (returnLayout->size >= 20 && returnLayout->size % 4 == 0)) &&
                   (node->argumentCount >= 1 || cppFloatingPairRoundTrip) &&
                   ((returnLayout->size >= 20 &&
                     isSysVScalarIndirectRecordRoundTrip(plan, returnLayout->size * 8, returnLayout->alignment * 8)) ||
                    ((returnLayout->size == 12 || returnLayout->size == 16) &&
                     ((isSysVTwoIntegerRecordRoundTrip(plan, "__nsc_pointer_abi_probe") &&
                       plan.physicalReturn.elements[1].widthOrCount == (returnLayout->size == 12 ? 32 : 64)) ||
                      cppFloatingPairRoundTrip))))) ||
                imported->objectLayout->sizeBytes != returnLayout->size ||
                imported->objectLayout->alignmentBytes != returnLayout->alignment)
            {
                return failValue(error, "sysv_abi function pointer record return is not supported");
            }
            indirectReturn =
                (returnLayout->size == 20 ||
                 (returnLayout->size >= 20 && imported->origin == frontend::CppImportedTypeOrigin::CppRecord &&
                  isSysVScalarIndirectRecordRoundTrip(plan, returnLayout->size * 8, returnLayout->alignment * 8))) &&
                plan.logicalReturn.passing == Passing::Indirect &&
                plan.logicalReturn.alignment == returnLayout->alignment && physical.kind == TypeKind::Void;
            const bool directReturn =
                (returnLayout->alignment == 4 || cppFloatingPairRoundTrip) &&
                (returnLayout->size == 12 || returnLayout->size == 16) &&
                plan.logicalReturn.passing == Passing::Direct && physical.kind == TypeKind::Structure &&
                !physical.packed && physical.elements.size() == 2 &&
                ((physical.elements[0].kind == TypeKind::Integer && physical.elements[0].widthOrCount == 64 &&
                  physical.elements[1].kind == TypeKind::Integer &&
                  physical.elements[1].widthOrCount == (returnLayout->size == 12 ? 32 : 64)) ||
                 cppFloatingPairRoundTrip);
            if (!indirectReturn && !directReturn)
            {
                return failValue(error, "sysv_abi function pointer record return is not supported");
            }
            returnAlignment = static_cast<unsigned>(returnLayout->alignment);
            returnCarrier = llvmType(node->typeKey, error);
            if (!returnCarrier)
            {
                return nullptr;
            }
            const auto pieceType = [&](const Type& type)
            {
                return type.kind == TypeKind::Vector ? LLVMVectorType(LLVMFloatTypeInContext(context_), 2)
                       : type.kind == TypeKind::Integer
                           ? LLVMIntTypeInContext(context_, static_cast<unsigned>(type.widthOrCount))
                       : type.kind == TypeKind::Double ? LLVMDoubleTypeInContext(context_)
                                                       : LLVMFloatTypeInContext(context_);
            };
            LLVMTypeRef pieces[] = {
                cppFloatingPairRoundTrip ? pieceType(physical.elements[0]) : LLVMInt64TypeInContext(context_),
                cppFloatingPairRoundTrip
                    ? pieceType(physical.elements[1])
                    : (returnLayout->size == 16 ? LLVMInt64TypeInContext(context_) : LLVMInt32TypeInContext(context_))};
            returnType =
                indirectReturn ? LLVMVoidTypeInContext(context_) : LLVMStructTypeInContext(context_, pieces, 2, 0);
        }
        else
        {
            if (plan.logicalReturn.passing != Passing::Direct &&
                !(cppScalarRecordReturn && cppScalarReturnKey == "builtin:void" &&
                  plan.logicalReturn.passing == Passing::Ignore) &&
                !(cppScalarRecordReturn && plan.logicalReturn.passing == Passing::Extend))
            {
                return failValue(error, "sysv_abi function pointer return plan is not supported");
            }
            const auto& physical = plan.physicalReturn;
            if (cppScalarRecordReturn && plan.logicalReturn.passing == Passing::Extend)
            {
                const bool signedValue = cppScalarReturnKey == "builtin:sbyte" || cppScalarReturnKey == "builtin:short";
                const bool unsignedValue = cppScalarReturnKey == "builtin:byte" ||
                                           cppScalarReturnKey == "builtin:ushort" ||
                                           cppScalarReturnKey == "builtin:bool";
                const unsigned bits = cppScalarReturnKey == "builtin:bool" ? 1U
                                      : (cppScalarReturnKey == "builtin:sbyte" || cppScalarReturnKey == "builtin:byte")
                                          ? 8U
                                          : 16U;
                if ((!signedValue && !unsignedValue) || physical.kind != TypeKind::Integer ||
                    physical.widthOrCount != bits || plan.returnSignExtend != signedValue ||
                    plan.returnZeroExtend != unsignedValue)
                {
                    return failValue(error, "sysv_abi function pointer return extension is not supported");
                }
                returnType = LLVMIntTypeInContext(context_, bits);
                returnSignExtend = signedValue;
                returnZeroExtend = unsignedValue;
            }
            else if (cppScalarRecordReturn && cppScalarReturnKey == "builtin:void" && physical.kind == TypeKind::Void &&
                     physical.widthOrCount == 0)
            {
                returnType = LLVMVoidTypeInContext(context_);
            }
            else if (cppScalarRecordReturn && cppScalarPointerKey(cppScalarReturnKey) &&
                     physical.kind == TypeKind::Pointer && physical.widthOrCount == 0)
            {
                returnType = LLVMPointerTypeInContext(context_, 0);
            }
            else if ((cppScalarReturnKey == "builtin:int" ||
                      (cppScalarRecordReturn && cppScalarReturnKey == "builtin:uint")) &&
                     physical.kind == TypeKind::Integer && physical.widthOrCount == 32)
            {
                returnType = LLVMInt32TypeInContext(context_);
            }
            else if (cppScalarRecordReturn &&
                     (cppScalarReturnKey == "builtin:long" || cppScalarReturnKey == "builtin:ulong") &&
                     physical.kind == TypeKind::Integer && physical.widthOrCount == 64)
            {
                returnType = LLVMInt64TypeInContext(context_);
            }
            else if (cppScalarRecordReturn && cppScalarReturnKey == "builtin:float" &&
                     physical.kind == TypeKind::Float && physical.widthOrCount == 0)
            {
                returnType = LLVMFloatTypeInContext(context_);
            }
            else if (cppScalarRecordReturn && cppScalarReturnKey == "builtin:double" &&
                     physical.kind == TypeKind::Double && physical.widthOrCount == 0)
            {
                returnType = LLVMDoubleTypeInContext(context_);
            }
            else
            {
                return failValue(error, "sysv_abi function pointer return plan is not supported");
            }
        }
        const auto plain = [](const PhysicalParameter& p)
        {
            return !p.pointee && !p.structureReturn && !p.byValue && !p.signExtend && !p.zeroExtend && !p.inRegister &&
                   !p.noAlias;
        };
        const auto integer = [&](const PhysicalParameter& p, std::uint64_t width)
        {
            return plain(p) && p.type.kind == TypeKind::Integer && p.type.widthOrCount == width;
        };
        std::vector<LLVMValueRef> evaluated;
        evaluated.reserve(node->argumentCount);
        for (std::size_t i = 0; i < node->argumentCount; ++i)
        {
            LLVMValueRef value =
                argumentOverrides ? (*argumentOverrides)[i] : lowerExpression(node->children[i + 1].get(), error);
            if (!value || terminated())
            {
                return value;
            }
            evaluated.push_back(value);
        }
        std::vector<LLVMTypeRef> physicalTypes;
        std::vector<LLVMValueRef> physicalArguments;
        LLVMValueRef returnSlot = nullptr;
        if (indirectReturn)
        {
            returnSlot = entryBlockAlloca(returnCarrier, returnAlignment, "sysv.callback.sret");
            physicalTypes.push_back(LLVMPointerTypeInContext(context_, 0));
            physicalArguments.push_back(returnSlot);
        }

        struct ByValueAttribute
        {
            unsigned ordinal;
            LLVMTypeRef carrier;
            unsigned alignment;
        };

        std::vector<ByValueAttribute> byValues;
        std::vector<std::pair<unsigned, bool>> scalarExtensions;
        for (std::size_t i = 0; i < node->argumentCount; ++i)
        {
            const auto& key = node->argumentTypeKeys[i];
            const auto scalarKey = frontend::cppEnumAbiScalarKey(&nameLookup_, key).value_or(key);
            const auto& logical = plan.logicalParameters[i];
            if (logical.offset != 0)
            {
                return failValue(error, "sysv_abi function pointer argument plan is not supported");
            }
            if (!recordArgument(key))
            {
                if ((logical.passing != Passing::Direct && logical.passing != Passing::Extend) ||
                    logical.physicalCount != 1)
                {
                    return failValue(error, "sysv_abi function pointer scalar plan is not supported");
                }
                const auto& scalar = plan.physicalParameters[logical.firstPhysical];
                LLVMTypeRef scalarType = nullptr;
                if ((cppRecordReturn || cppScalarRecordReturn) && logical.passing == Passing::Extend)
                {
                    const bool signedValue = scalarKey == "builtin:sbyte" || scalarKey == "builtin:short";
                    const bool unsignedValue =
                        scalarKey == "builtin:byte" || scalarKey == "builtin:ushort" || scalarKey == "builtin:bool";
                    const unsigned bits = scalarKey == "builtin:bool"                                     ? 1U
                                          : (scalarKey == "builtin:sbyte" || scalarKey == "builtin:byte") ? 8U
                                                                                                          : 16U;
                    if ((!signedValue && !unsignedValue) || scalar.type.kind != TypeKind::Integer ||
                        scalar.type.widthOrCount != bits || scalar.pointee || scalar.structureReturn ||
                        scalar.byValue || scalar.inRegister || scalar.noAlias || scalar.signExtend != signedValue ||
                        scalar.zeroExtend != unsignedValue || logical.signExtend != signedValue ||
                        logical.zeroExtend != unsignedValue)
                    {
                        return failValue(error, "sysv_abi function pointer scalar extension is not supported");
                    }
                    scalarType = LLVMIntTypeInContext(context_, bits);
                    scalarExtensions.emplace_back(static_cast<unsigned>(physicalArguments.size()), signedValue);
                }
                else if ((scalarKey == "builtin:int" ||
                          ((cppRecordReturn || cppScalarRecordReturn) && scalarKey == "builtin:uint")) &&
                         integer(scalar, 32))
                {
                    scalarType = LLVMInt32TypeInContext(context_);
                }
                else if ((cppRecordReturn || cppScalarRecordReturn) &&
                         (scalarKey == "builtin:long" || scalarKey == "builtin:ulong") && integer(scalar, 64))
                {
                    scalarType = LLVMInt64TypeInContext(context_);
                }
                else if ((cppRecordReturn || cppScalarRecordReturn) && cppScalarPointerKey(scalarKey) &&
                         plain(scalar) && scalar.type.kind == TypeKind::Pointer && scalar.type.widthOrCount == 0)
                {
                    scalarType = LLVMPointerTypeInContext(context_, 0);
                }
                else if ((cppRecordReturn || cppScalarRecordReturn) && scalarKey == "builtin:float" && plain(scalar) &&
                         scalar.type.kind == TypeKind::Float && scalar.type.widthOrCount == 0)
                {
                    scalarType = LLVMFloatTypeInContext(context_);
                }
                else if ((cppRecordReturn || cppScalarRecordReturn) && scalarKey == "builtin:double" && plain(scalar) &&
                         scalar.type.kind == TypeKind::Double && scalar.type.widthOrCount == 0)
                {
                    scalarType = LLVMDoubleTypeInContext(context_);
                }
                if (!scalarType || LLVMTypeOf(evaluated[i]) != scalarType)
                {
                    return failValue(error, "sysv_abi function pointer scalar plan is not supported");
                }
                physicalTypes.push_back(scalarType);
                physicalArguments.push_back(evaluated[i]);
                continue;
            }
            const auto* layout = findStructLayout(mirModel_, key);
            const auto ordinal = nameLookup_.typeOrdinalForIdentity(std::string_view(key).substr(5));
            const auto* imported = ordinal ? nameLookup_.cppImportedType(*ordinal) : nullptr;
            if (!layout || !imported || imported->isIncomplete || !imported->deferredImportError.empty() ||
                !imported->objectLayout ||
                (imported->origin != frontend::CppImportedTypeOrigin::CStruct &&
                 imported->origin != frontend::CppImportedTypeOrigin::CUnion &&
                 !(imported->origin == frontend::CppImportedTypeOrigin::CppRecord && ordinal &&
                   nameLookup_.cppTrivialValueEligible(*ordinal) &&
                   (layout->size == 4 || layout->size == 8 || layout->size == 12 || layout->size == 16 ||
                    (layout->size >= 20 && layout->size % 4 == 0)) &&
                   node->argumentCount >= 1 &&
                   (((cppRecordReturn || !recordReturn) && layout->size >= 20 &&
                     (isSysVScalarIndirectRecordArgument(plan, i, layout->size * 8, layout->alignment * 8) ||
                      (cppRecordReturn && cppFloatingPairRoundTrip &&
                       isSysVCppNaturalIndirectRecordArgument(plan, i, layout->size * 8, layout->alignment * 8)))) ||
                    (cppScalarRecordReturn &&
                     isSysVCppDirectIntegerRecordArgument(plan, i, layout->size * 8, layout->alignment * 8)) ||
                    (cppScalarRecordReturn &&
                     isSysVCppDirectFloatingRecordArgument(plan, i, layout->size * 8, layout->alignment * 8)) ||
                    (cppRecordReturn && cppFloatingPairRoundTrip &&
                     (isSysVCppDirectFloatingRecordArgument(plan, i, layout->size * 8, layout->alignment * 8) ||
                      isSysVCppDirectIntegerRecordArgument(plan, i, layout->size * 8, layout->alignment * 8) ||
                      isSysVCppSpilledFloatFloatInt(plan, i, layout->size * 8, layout->alignment * 8))) ||
                    (key == node->typeKey && (layout->size == 12 || layout->size == 16) &&
                     ((isSysVTwoIntegerRecordRoundTrip(plan, "__nsc_pointer_abi_probe") &&
                       plan.physicalReturn.elements[1].widthOrCount == (layout->size == 12 ? 32 : 64)) ||
                      cppFloatingPairRoundTrip))))) ||
                imported->objectLayout->sizeBytes != layout->size ||
                imported->objectLayout->alignmentBytes != layout->alignment)
            {
                return failValue(error, "sysv_abi function pointer record provenance is invalid");
            }
            LLVMTypeRef carrier = llvmType(key, error);
            if (!carrier || LLVMTypeOf(evaluated[i]) != carrier)
            {
                return failValue(error, "sysv_abi function pointer record carrier does not match its plan");
            }
            if (logical.passing == Passing::Indirect)
            {
                if (logical.physicalCount != 1 ||
                    (layout->size != 20 &&
                     !(layout->size >= 20 && imported->origin == frontend::CppImportedTypeOrigin::CppRecord &&
                       (isSysVScalarIndirectRecordArgument(plan, i, layout->size * 8, layout->alignment * 8) ||
                        (cppRecordReturn && cppFloatingPairRoundTrip &&
                         isSysVCppNaturalIndirectRecordArgument(plan, i, layout->size * 8, layout->alignment * 8)))) &&
                     !(cppRecordReturn && cppFloatingPairRoundTrip &&
                       isSysVCppSpilledFloatFloatInt(plan, i, layout->size * 8, layout->alignment * 8))) ||
                    (layout->alignment != 4 &&
                     !((cppRecordReturn ||
                        (!recordReturn && imported->origin == frontend::CppImportedTypeOrigin::CppRecord)) &&
                       layout->alignment == 8)) ||
                    !plan.physicalParameters[logical.firstPhysical].byValue ||
                    plan.physicalParameters[logical.firstPhysical].alignment != 8)
                {
                    return failValue(error, "sysv_abi function pointer byval plan is not supported");
                }
                LLVMValueRef slot = entryBlockAlloca(carrier, 8, "sysv.callback.byval");
                LLVMValueRef store = LLVMBuildStore(builder_, evaluated[i], slot);
                LLVMSetAlignment(store, 8);
                byValues.push_back({static_cast<unsigned>(physicalArguments.size()), carrier, 8});
                physicalTypes.push_back(LLVMPointerTypeInContext(context_, 0));
                physicalArguments.push_back(slot);
                continue;
            }
            if ((cppScalarRecordReturn || (cppRecordReturn && cppFloatingPairRoundTrip)) &&
                logical.physicalCount == 1 &&
                (isSysVCppDirectIntegerRecordArgument(plan, i, layout->size * 8, layout->alignment * 8) ||
                 isSysVCppDirectFloatingRecordArgument(plan, i, layout->size * 8, layout->alignment * 8)))
            {
                const auto alignment = static_cast<unsigned>(layout->alignment);
                LLVMValueRef slot = entryBlockAlloca(carrier, alignment, "sysv.callback.record");
                LLVMValueRef store = LLVMBuildStore(builder_, evaluated[i], slot);
                LLVMSetAlignment(store, alignment);
                const auto& physical = plan.physicalParameters[logical.firstPhysical].type;
                LLVMTypeRef pieceType = physical.kind == TypeKind::Float    ? LLVMFloatTypeInContext(context_)
                                        : physical.kind == TypeKind::Double ? LLVMDoubleTypeInContext(context_)
                                        : physical.kind == TypeKind::Vector
                                            ? LLVMVectorType(LLVMFloatTypeInContext(context_), 2)
                                            : LLVMIntTypeInContext(context_, static_cast<unsigned>(layout->size * 8));
                LLVMValueRef piece = LLVMBuildLoad2(builder_, pieceType, slot, "sysv.callback.single");
                LLVMSetAlignment(piece, alignment);
                physicalTypes.push_back(pieceType);
                physicalArguments.push_back(piece);
                continue;
            }
            if (logical.passing != Passing::Direct || logical.physicalCount != 2)
            {
                return failValue(error, "sysv_abi function pointer record plan is not supported");
            }
            const auto& first = plan.physicalParameters[logical.firstPhysical];
            const auto& second = plan.physicalParameters[logical.firstPhysical + 1];
            if ((cppScalarRecordReturn || (cppRecordReturn && cppFloatingPairRoundTrip)) &&
                isSysVCppDirectFloatingRecordArgument(plan, i, layout->size * 8, layout->alignment * 8))
            {
                const auto alignment = static_cast<unsigned>(layout->alignment);
                LLVMValueRef slot = entryBlockAlloca(carrier, alignment, "sysv.callback.record");
                LLVMValueRef store = LLVMBuildStore(builder_, evaluated[i], slot);
                LLVMSetAlignment(store, alignment);
                const auto pieceType = [&](const Type& type)
                {
                    return type.kind == TypeKind::Vector ? LLVMVectorType(LLVMFloatTypeInContext(context_), 2)
                           : type.kind == TypeKind::Integer
                               ? LLVMIntTypeInContext(context_, static_cast<unsigned>(type.widthOrCount))
                           : type.kind == TypeKind::Double ? LLVMDoubleTypeInContext(context_)
                                                           : LLVMFloatTypeInContext(context_);
                };
                LLVMTypeRef types[] = {pieceType(first.type), pieceType(second.type)};
                LLVMValueRef pieces[] = {LLVMBuildLoad2(builder_, types[0], slot, "sysv.callback.first"),
                                         LLVMBuildLoad2(builder_, types[1],
                                                        byteOffset(slot, 8, "sysv.callback.second.addr"),
                                                        "sysv.callback.second")};
                LLVMSetAlignment(pieces[0], alignment);
                LLVMSetAlignment(pieces[1], alignment);
                physicalTypes.insert(physicalTypes.end(), std::begin(types), std::end(types));
                physicalArguments.insert(physicalArguments.end(), std::begin(pieces), std::end(pieces));
                continue;
            }
            const bool integerShape = layout->alignment == 4 && (layout->size == 12 || layout->size == 16) &&
                                      integer(first, 64) && integer(second, layout->size == 12 ? 32 : 64);
            const bool mixedShape = layout->alignment == 8 && layout->size == 16 && plain(first) &&
                                    first.type.kind == TypeKind::Double && integer(second, 32);
            if (!integerShape && !mixedShape)
            {
                return failValue(error, "sysv_abi function pointer record plan is not supported");
            }
            const auto alignment = static_cast<unsigned>(layout->alignment);
            LLVMValueRef slot = entryBlockAlloca(carrier, alignment, "sysv.callback.record");
            LLVMValueRef store = LLVMBuildStore(builder_, evaluated[i], slot);
            LLVMSetAlignment(store, alignment);
            LLVMTypeRef types[] = {mixedShape ? LLVMDoubleTypeInContext(context_) : LLVMInt64TypeInContext(context_),
                                   mixedShape || layout->size == 12 ? LLVMInt32TypeInContext(context_)
                                                                    : LLVMInt64TypeInContext(context_)};
            LLVMValueRef pieces[] = {LLVMBuildLoad2(builder_, types[0], slot, "sysv.callback.first"),
                                     LLVMBuildLoad2(builder_, types[1],
                                                    byteOffset(slot, 8, "sysv.callback.second.addr"),
                                                    "sysv.callback.second")};
            LLVMSetAlignment(pieces[0], alignment);
            LLVMSetAlignment(pieces[1], alignment);
            physicalTypes.insert(physicalTypes.end(), std::begin(types), std::end(types));
            physicalArguments.insert(physicalArguments.end(), std::begin(pieces), std::end(pieces));
        }
        if (physicalArguments.size() != plan.physicalParameters.size())
        {
            return failValue(error, "sysv_abi function pointer physical argument count is invalid");
        }
        releaseTransferredArguments(node);
        delegateValue = checkedReceiver(delegateValue, error);
        if (!delegateValue)
        {
            return nullptr;
        }
        LLVMTypeRef functionType =
            LLVMFunctionType(returnType, physicalTypes.data(), static_cast<unsigned>(physicalTypes.size()), 0);
        LLVMValueRef call =
            LLVMBuildCall2(builder_, functionType, delegateValue, physicalArguments.data(),
                           static_cast<unsigned>(physicalArguments.size()),
                           (indirectReturn || node->typeKey == "builtin:void") ? "" : "sysv.callback.result");
        LLVMSetInstructionCallConv(call, LLVMX8664SysVCallConv);
        if (returnSignExtend || returnZeroExtend)
        {
            const std::string_view name = returnSignExtend ? "signext" : "zeroext";
            const unsigned kind = LLVMGetEnumAttributeKindForName(name.data(), name.size());
            if (kind != 0)
            {
                LLVMAddCallSiteAttribute(call, 0, LLVMCreateEnumAttribute(context_, kind, 0));
            }
        }
        if (indirectReturn)
        {
            applySretAttributes(
                [&](LLVMAttributeIndex index, LLVMAttributeRef attribute)
                {
                    LLVMAddCallSiteAttribute(call, index, attribute);
                },
                0, node->typeKey);
        }
        for (const auto& value : byValues)
        {
            applySysVRecordByValue(context_, value.carrier, value.alignment, value.ordinal,
                                   [&](LLVMAttributeIndex index, LLVMAttributeRef attribute)
                                   {
                                       LLVMAddCallSiteAttribute(call, index, attribute);
                                   });
        }
        for (const auto& [ordinal, signedValue] : scalarExtensions)
        {
            const std::string_view name = signedValue ? "signext" : "zeroext";
            const unsigned kind = LLVMGetEnumAttributeKindForName(name.data(), name.size());
            if (kind != 0)
            {
                LLVMAddCallSiteAttribute(call, ordinal + 1U, LLVMCreateEnumAttribute(context_, kind, 0));
            }
        }
        if (recordReturn)
        {
            if (indirectReturn)
            {
                LLVMValueRef result = LLVMBuildLoad2(builder_, returnCarrier, returnSlot, "sysv.callback.sret.value");
                LLVMSetAlignment(result, returnAlignment);
                return result;
            }
            LLVMValueRef slot = entryBlockAlloca(returnCarrier, returnAlignment, "sysv.callback.return");
            LLVMValueRef first =
                LLVMBuildStore(builder_, LLVMBuildExtractValue(builder_, call, 0, "sysv.callback.return.first"), slot);
            LLVMValueRef second =
                LLVMBuildStore(builder_, LLVMBuildExtractValue(builder_, call, 1, "sysv.callback.return.second"),
                               byteOffset(slot, 8, "sysv.callback.return.second.addr"));
            LLVMSetAlignment(first, returnAlignment);
            LLVMSetAlignment(second, returnAlignment);
            LLVMValueRef result = LLVMBuildLoad2(builder_, returnCarrier, slot, "sysv.callback.return.value");
            LLVMSetAlignment(result, returnAlignment);
            return result;
        }
        return call;
    }
    const auto regCallSignature = language::parseFunctionTypeIdentity(node->elementTypeKey);
    const auto* regCallLayout = findStructLayout(mirModel_, node->typeKey);
    // T09-003: a reconciled enum result is read as its underlying integer by the gates below.
    const std::string regCallPointerResultKey =
        regCallLayout ? node->typeKey
                      : frontend::cppEnumAbiScalarKey(&nameLookup_, node->typeKey).value_or(node->typeKey);
    if (externC && regCallSignature && regCallSignature->callingConvention == language::CallingConvention::RegCall &&
        !regCallSignature->variadic && regCallSignature->result == node->typeKey &&
        node->argumentCount == regCallSignature->parameters.size() &&
        node->children.size() == node->argumentCount + 1 && node->argumentTypeKeys.size() == node->argumentCount &&
        std::equal(node->argumentTypeKeys.begin(), node->argumentTypeKeys.end(),
                   regCallSignature->parameters.begin()) &&
        node->cppFunctionPointerPlan &&
        ((regCallLayout && interop::abi_plan::isRegCallWin64NonExpandedRecordsReturningRecord(
                               *node->cppFunctionPointerPlan, "__regcall3____nsc_pointer_abi_probe",
                               regCallLayout->size, regCallLayout->alignment)) ||
         (!regCallLayout &&
          interop::abi_plan::regCallPhysicalReturnMatchesKey(
              node->cppFunctionPointerPlan->physicalReturn,
              frontend::cppEnumAbiScalarKey(&nameLookup_, node->typeKey).value_or(node->typeKey)) &&
          interop::abi_plan::isRegCallWin64NonExpandedRecordsReturningScalar(
              *node->cppFunctionPointerPlan, "__regcall3____nsc_pointer_abi_probe",
              std::any_of(regCallSignature->parameters.begin(), regCallSignature->parameters.end(),
                          [&](const std::string& key)
                          {
                              return findStructLayout(mirModel_, key) != nullptr;
                          }))) ||
         ((regCallPointerResultKey == "builtin:int" || regCallPointerResultKey == "builtin:uint") &&
          (interop::abi_plan::isRegCallWin64FloatRecordsReturningInt(*node->cppFunctionPointerPlan,
                                                                     "__regcall3____nsc_pointer_abi_probe") ||
           interop::abi_plan::isRegCallWin64IndirectRecordsReturningInt(*node->cppFunctionPointerPlan,
                                                                        "__regcall3____nsc_pointer_abi_probe"))) ||
         (regCallPointerResultKey == "builtin:bool" &&
          interop::abi_plan::isRegCallWin64FloatRecordsReturningBool(*node->cppFunctionPointerPlan,
                                                                     "__regcall3____nsc_pointer_abi_probe")) ||
         (regCallPointerResultKey.ends_with('*') &&
          interop::abi_plan::isRegCallWin64FloatRecordsReturningPointer(*node->cppFunctionPointerPlan,
                                                                        "__regcall3____nsc_pointer_abi_probe")) ||
         ((regCallPointerResultKey == "builtin:sbyte" || regCallPointerResultKey == "builtin:byte" ||
           regCallPointerResultKey == "builtin:short" || regCallPointerResultKey == "builtin:ushort") &&
          interop::abi_plan::isRegCallWin64FloatRecordsReturningNarrowInteger(*node->cppFunctionPointerPlan,
                                                                              "__regcall3____nsc_pointer_abi_probe")) ||
         ((regCallPointerResultKey == "builtin:long" || regCallPointerResultKey == "builtin:ulong") &&
          interop::abi_plan::isRegCallWin64FloatRecordsReturningInt64(*node->cppFunctionPointerPlan,
                                                                      "__regcall3____nsc_pointer_abi_probe")) ||
         (regCallPointerResultKey == "builtin:double" &&
          (interop::abi_plan::isRegCallWin64FloatRecordsReturningDouble(*node->cppFunctionPointerPlan,
                                                                        "__regcall3____nsc_pointer_abi_probe") ||
           interop::abi_plan::isRegCallWin64IndirectRecordsReturningDouble(*node->cppFunctionPointerPlan,
                                                                           "__regcall3____nsc_pointer_abi_probe"))) ||
         (regCallPointerResultKey == "builtin:float" &&
          interop::abi_plan::isRegCallWin64FloatRecordsReturningFloat(*node->cppFunctionPointerPlan,
                                                                      "__regcall3____nsc_pointer_abi_probe")) ||
         (regCallPointerResultKey == "builtin:void" &&
          (interop::abi_plan::isRegCallWin64FloatRecordsReturningVoid(*node->cppFunctionPointerPlan,
                                                                      "__regcall3____nsc_pointer_abi_probe") ||
           interop::abi_plan::isRegCallWin64IndirectRecordsReturningVoid(*node->cppFunctionPointerPlan,
                                                                         "__regcall3____nsc_pointer_abi_probe"))) ||
         (regCallLayout && (interop::abi_plan::isRegCallWin64FloatRecordInterleaved(
                                *node->cppFunctionPointerPlan, "__regcall3____nsc_pointer_abi_probe",
                                regCallLayout->size, regCallLayout->alignment) ||
                            (interop::abi_plan::isRegCallWin64DoubleRecordInterleaved(
                                 *node->cppFunctionPointerPlan, "__regcall3____nsc_pointer_abi_probe",
                                 regCallLayout->size, regCallLayout->alignment) ||
                             interop::abi_plan::isRegCallWin64HomogeneousRecordReturn(
                                 *node->cppFunctionPointerPlan, "__regcall3____nsc_pointer_abi_probe",
                                 regCallLayout->size, regCallLayout->alignment)) ||
                            interop::abi_plan::isRegCallWin64FloatRecordsReturningCompactRecord(
                                *node->cppFunctionPointerPlan, "__regcall3____nsc_pointer_abi_probe",
                                regCallLayout->size, regCallLayout->alignment) ||
                            interop::abi_plan::isRegCallWin64FloatRecordsReturningIndirectRecord(
                                *node->cppFunctionPointerPlan, "__regcall3____nsc_pointer_abi_probe",
                                regCallLayout->size, regCallLayout->alignment)))) &&
        node->cppFunctionPointerPlan->logicalParameters.size() == node->argumentCount &&
        [&]
        {
            for (std::size_t i = 0; i < node->argumentCount; ++i)
            {
                if (node->cppFunctionPointerPlan->logicalParameters[i].passing != interop::abi_plan::Passing::Expand)
                {
                    continue;
                }
                const auto* layout = findStructLayout(mirModel_, regCallSignature->parameters[i]);
                const auto& logical = node->cppFunctionPointerPlan->logicalParameters[i];
                const bool wide = node->cppFunctionPointerPlan->physicalParameters[logical.firstPhysical].type.kind ==
                                  interop::abi_plan::TypeKind::Double;
                const unsigned pieceSize = wide ? 8 : 4;
                if (!layout || layout->alignment != pieceSize || layout->size != logical.physicalCount * pieceSize)
                {
                    return false;
                }
            }
            return true;
        }())
    {
        if (argumentOverrides && argumentOverrides->size() != node->argumentCount)
        {
            return failValue(error, "regcall expanded function pointer has an invalid argument contract");
        }
        std::vector<LLVMValueRef> logical;
        for (std::size_t i = 0; i < node->argumentCount; ++i)
        {
            const auto& logicalPlan = node->cppFunctionPointerPlan->logicalParameters[i];
            const auto& physicalPlan = node->cppFunctionPointerPlan->physicalParameters[logicalPlan.firstPhysical];
            const auto& type = physicalPlan.type;
            // T09-003: the alias plan was reconciled with Clang's enum type; it travels as its integer.
            const std::string actual = findStructLayout(mirModel_, node->argumentTypeKeys[i])
                                           ? node->argumentTypeKeys[i]
                                           : frontend::cppEnumAbiScalarKey(&nameLookup_, node->argumentTypeKeys[i])
                                                 .value_or(node->argumentTypeKeys[i]);
            const auto* directRecordLayout = findStructLayout(mirModel_, actual);
            const bool compatible =
                node->cppFunctionPointerPlan->logicalParameters[i].passing == interop::abi_plan::Passing::Expand
                    ? actual == regCallSignature->parameters[i]
                : directRecordLayout ? actual == regCallSignature->parameters[i] && directRecordLayout->alignment &&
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
            if (!compatible)
            {
                return failValue(error, "regcall function pointer argument type is invalid");
            }
            LLVMValueRef integer =
                argumentOverrides ? (*argumentOverrides)[i] : lowerExpression(node->children[i + 1].get(), error);
            if (!integer)
            {
                return nullptr;
            }
            if (terminated())
            {
                return integer;
            }
            logical.push_back(integer);
        }
        LLVMTypeRef carrier =
            node->typeKey == "builtin:void" ? LLVMVoidTypeInContext(context_) : llvmType(node->typeKey, error);
        if (!carrier)
        {
            return nullptr;
        }
        std::vector<LLVMTypeRef> parts;
        std::vector<LLVMValueRef> physical;
        const bool indirectReturn =
            regCallLayout && (interop::abi_plan::isRegCallWin64FloatRecordsReturningIndirectRecord(
                                  *node->cppFunctionPointerPlan, "__regcall3____nsc_pointer_abi_probe",
                                  regCallLayout->size, regCallLayout->alignment) ||
                              (interop::abi_plan::isRegCallWin64NonExpandedRecordsReturningRecord(
                                   *node->cppFunctionPointerPlan, "__regcall3____nsc_pointer_abi_probe",
                                   regCallLayout->size, regCallLayout->alignment) &&
                               node->cppFunctionPointerPlan->physicalReturn.kind == interop::abi_plan::TypeKind::Void));
        LLVMValueRef resultSlot = nullptr;
        if (indirectReturn)
        {
            resultSlot =
                entryBlockAlloca(carrier, static_cast<unsigned>(regCallLayout->alignment), "regcall.callback.sret");
            parts.push_back(LLVMPointerTypeInContext(context_, 0));
            physical.push_back(resultSlot);
        }
        for (std::size_t record = 0; record < logical.size(); ++record)
        {
            if (node->cppFunctionPointerPlan->logicalParameters[record].passing != interop::abi_plan::Passing::Expand)
            {
                const auto& type =
                    node->cppFunctionPointerPlan
                        ->physicalParameters[node->cppFunctionPointerPlan->logicalParameters[record].firstPhysical]
                        .type;
                const auto kind = type.kind;
                parts.push_back(kind == interop::abi_plan::TypeKind::Float    ? LLVMFloatTypeInContext(context_)
                                : kind == interop::abi_plan::TypeKind::Double ? LLVMDoubleTypeInContext(context_)
                                : kind == interop::abi_plan::TypeKind::Pointer
                                    ? LLVMPointerTypeInContext(context_, 0)
                                    : LLVMIntTypeInContext(context_, static_cast<unsigned>(type.widthOrCount)));
                const auto* layout = findStructLayout(mirModel_, regCallSignature->parameters[record]);
                if (layout)
                {
                    LLVMTypeRef argumentCarrier = llvmType(regCallSignature->parameters[record], error);
                    if (!argumentCarrier)
                    {
                        return nullptr;
                    }
                    LLVMValueRef slot =
                        entryBlockAlloca(argumentCarrier, layout->alignment, "regcall.callback.direct.arg");
                    LLVMValueRef store = LLVMBuildStore(builder_, logical[record], slot);
                    LLVMSetAlignment(store, layout->alignment);
                    if (node->cppFunctionPointerPlan->logicalParameters[record].passing ==
                        interop::abi_plan::Passing::Indirect)
                    {
                        physical.push_back(slot);
                    }
                    else
                    {
                        LLVMValueRef bits = LLVMBuildLoad2(
                            builder_, LLVMIntTypeInContext(context_, static_cast<unsigned>(layout->size * 8)), slot,
                            "regcall.callback.direct.bits");
                        LLVMSetAlignment(bits, layout->alignment);
                        physical.push_back(bits);
                    }
                }
                else
                {
                    physical.push_back(logical[record]);
                }
                continue;
            }
            LLVMTypeRef argumentCarrier = llvmType(regCallSignature->parameters[record], error);
            if (!argumentCarrier)
            {
                return nullptr;
            }
            const auto& expanded = node->cppFunctionPointerPlan->logicalParameters[record];
            const bool wide = node->cppFunctionPointerPlan->physicalParameters[expanded.firstPhysical].type.kind ==
                              interop::abi_plan::TypeKind::Double;
            const unsigned pieceAlignment = wide ? 8 : 4;
            LLVMTypeRef partType = wide ? LLVMDoubleTypeInContext(context_) : LLVMFloatTypeInContext(context_);
            LLVMValueRef slot = entryBlockAlloca(argumentCarrier, pieceAlignment, "regcall.callback.arg");
            LLVMValueRef store = LLVMBuildStore(builder_, logical[record], slot);
            LLVMSetAlignment(store, pieceAlignment);
            for (const auto offset : node->cppFunctionPointerPlan->logicalParameters[record].expandedOffsets)
            {
                LLVMValueRef address = offset ? byteOffset(slot, offset, "regcall.callback.part.addr") : slot;
                LLVMValueRef part = LLVMBuildLoad2(builder_, partType, address, "regcall.callback.part");
                LLVMSetAlignment(part, pieceAlignment);
                physical.push_back(part);
                parts.push_back(partType);
            }
        }
        releaseTransferredArguments(node);
        delegateValue = checkedReceiver(delegateValue, error);
        if (!delegateValue)
        {
            return nullptr;
        }
        const auto count = static_cast<unsigned>(parts.size());
        LLVMTypeRef resultType =
            node->typeKey == "builtin:void" || indirectReturn                     ? LLVMVoidTypeInContext(context_)
            : (node->typeKey == "builtin:int" || node->typeKey == "builtin:uint") ? LLVMIntTypeInContext(context_, 32)
            : node->typeKey == "builtin:bool"                                     ? LLVMIntTypeInContext(context_, 1)
            : node->typeKey.ends_with('*') ? LLVMPointerTypeInContext(context_, 0)
            : (node->typeKey == "builtin:sbyte" || node->typeKey == "builtin:byte") ? LLVMIntTypeInContext(context_, 8)
            : (node->typeKey == "builtin:short" || node->typeKey == "builtin:ushort")
                ? LLVMIntTypeInContext(context_, 16)
            : (node->typeKey == "builtin:long" || node->typeKey == "builtin:ulong") ? LLVMIntTypeInContext(context_, 64)
            : node->typeKey == "builtin:float"                                      ? LLVMFloatTypeInContext(context_)
            : node->typeKey == "builtin:double"                                     ? LLVMDoubleTypeInContext(context_)
            : node->cppFunctionPointerPlan->physicalReturn.kind == interop::abi_plan::TypeKind::Integer
                ? LLVMIntTypeInContext(context_,
                                       static_cast<unsigned>(node->cppFunctionPointerPlan->physicalReturn.widthOrCount))
                : regCallFloatRecordType(context_, node->cppFunctionPointerPlan->physicalReturn);
        if (!resultType)
        {
            return failValue(error, "regcall function pointer record return is not supported");
        }
        LLVMTypeRef functionType = LLVMFunctionType(resultType, parts.data(), count, false);
        LLVMValueRef call =
            LLVMBuildCall2(builder_, functionType, delegateValue, physical.data(), count,
                           node->typeKey == "builtin:void" || indirectReturn ? "" : "regcall.callback.result");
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
        if (node->cppFunctionPointerPlan->returnZeroExtend)
        {
            applyBoolZeroExtension(context_, 0,
                                   [&](LLVMAttributeIndex index, LLVMAttributeRef attribute)
                                   {
                                       LLVMAddCallSiteAttribute(call, index, attribute);
                                   });
        }
        for (std::size_t i = 0; i < node->cppFunctionPointerPlan->physicalParameters.size(); ++i)
        {
            if (node->cppFunctionPointerPlan->physicalParameters[i].zeroExtend)
            {
                applyBoolZeroExtension(context_, static_cast<unsigned>(i + 1),
                                       [&](LLVMAttributeIndex index, LLVMAttributeRef attribute)
                                       {
                                           LLVMAddCallSiteAttribute(call, index, attribute);
                                       });
            }
        }
        if (indirectReturn)
        {
            LLVMValueRef result = LLVMBuildLoad2(builder_, carrier, resultSlot, "regcall.callback.sret.value");
            LLVMSetAlignment(result, static_cast<unsigned>(regCallLayout->alignment));
            return result;
        }
        if (node->typeKey == "builtin:void" || node->typeKey == "builtin:bool" || node->typeKey == "builtin:int" ||
            node->typeKey == "builtin:uint" || node->typeKey == "builtin:sbyte" || node->typeKey == "builtin:byte" ||
            node->typeKey == "builtin:short" || node->typeKey == "builtin:ushort" || node->typeKey.ends_with('*') ||
            node->typeKey == "builtin:long" || node->typeKey == "builtin:ulong" || node->typeKey == "builtin:double" ||
            node->typeKey == "builtin:float" || frontend::cppEnumAbiScalarKey(&nameLookup_, node->typeKey))
        {
            return call;
        }
        if (!regCallLayout)
        {
            return failValue(error, "regcall function pointer record result has no layout");
        }
        const unsigned resultAlignment = static_cast<unsigned>(regCallLayout->alignment);
        resultSlot = entryBlockAlloca(carrier, resultAlignment, "regcall.callback.return");
        LLVMValueRef resultStore = LLVMBuildStore(builder_, call, resultSlot);
        LLVMSetAlignment(resultStore, resultAlignment);
        LLVMValueRef result = LLVMBuildLoad2(builder_, carrier, resultSlot, "regcall.callback.value");
        LLVMSetAlignment(result, resultAlignment);
        return result;
    }
    std::vector<LLVMValueRef> arguments;
    arguments.reserve(node->argumentCount);
    for (std::size_t index = 1; index < node->children.size(); ++index)
    {
        LLVMValueRef value = argumentOverrides != nullptr ? (*argumentOverrides)[index - 1]
                                                          : lowerExpression(node->children[index].get(), error);
        if (value == nullptr)
        {
            return nullptr;
        }
        // LKF-440: an argument that never completes ends the block. / LKF-440: un argumento que
        // nunca termina cierra el bloque.
        if (terminated())
        {
            return value;
        }
        // Win64 aggregate ABI: indirect struct arguments cross ANY call boundary --
        // delegate targets included -- as pointers to per-call copies. Wrapped once here
        // so the static/instance/extern-C emitters all see ABI-ready values. Measured
        // before this existed: a delegate taking a 64-byte struct read garbage (1 at -O0,
        // 5 at -O2, for a fixture whose answer is 4).
        if (index - 1 < node->argumentTypeKeys.size())
        {
            const std::string& typeKey = node->argumentTypeKeys[index - 1];
            // A vectorcall vector/HVA remains a carrier until emitExternCDelegateCall turns
            // it into the direct external ABI value.  All other aggregates keep the normal
            // per-call pointer copy.
            if (!vectorCall || vectorCallAbiType(typeKey) == nullptr)
            {
                value = wrapIndirectArgument(value, typeKey, error);
            }
            if (value == nullptr)
            {
                return nullptr;
            }
        }
        arguments.push_back(value);
    }
    releaseTransferredArguments(node);
    if (externC)
    {
        const auto signature = language::parseFunctionTypeIdentity(node->elementTypeKey);
        const auto* recordLayout = findStructLayout(mirModel_, node->typeKey);
        const bool regCallRecordRoundTrip =
            signature && signature->callingConvention == language::CallingConvention::RegCall && !signature->variadic &&
            signature->parameters.size() == 1 && signature->result == node->typeKey &&
            signature->parameters[0] == node->typeKey && node->argumentCount == 1 &&
            node->argumentTypeKeys.size() == 1 && node->argumentTypeKeys[0] == node->typeKey &&
            node->cppFunctionPointerPlan && recordLayout &&
            interop::abi_plan::isRegCallWin64RecordRoundTrip(*node->cppFunctionPointerPlan,
                                                             "__regcall3____nsc_pointer_abi_probe", recordLayout->size,
                                                             recordLayout->alignment);
        const bool preserveNoneRecordRoundTrip =
            signature && signature->callingConvention == language::CallingConvention::PreserveNone &&
            !signature->variadic && signature->parameters.size() == 1 && signature->result == node->typeKey &&
            signature->parameters[0] == node->typeKey && node->argumentCount == 1 &&
            node->argumentTypeKeys.size() == 1 && node->argumentTypeKeys[0] == node->typeKey &&
            node->cppFunctionPointerPlan && recordLayout &&
            interop::abi_plan::isPreserveNoneWin64RecordRoundTrip(
                *node->cppFunctionPointerPlan, "__nsc_pointer_abi_probe", recordLayout->size, recordLayout->alignment);
        const bool preserveNonePlannedScalar = [&]
        {
            if (!signature || signature->callingConvention != language::CallingConvention::PreserveNone ||
                signature->variadic || signature->result != node->typeKey ||
                signature->parameters != node->argumentTypeKeys ||
                signature->parameters.size() != node->argumentCount || !node->cppFunctionPointerPlan)
            {
                return false;
            }
            auto physicalKeys = signature->parameters;
            auto physicalResult = signature->result;
            auto normalized = *node->cppFunctionPointerPlan;
            // T09-003: the alias plan was checked against Clang's enum types; a reconciled C enum is
            // compared here as its underlying integer.
            if (const auto mapped = frontend::cppEnumAbiScalarKey(&nameLookup_, physicalResult))
            {
                physicalResult = *mapped;
            }
            for (auto& key : physicalKeys)
            {
                if (const auto mapped = frontend::cppEnumAbiScalarKey(&nameLookup_, key))
                {
                    key = *mapped;
                }
            }
            if (physicalResult.starts_with("type:") && !physicalResult.ends_with('*'))
            {
                const auto* layout = findStructLayout(mirModel_, physicalResult);
                if (!layout || !layout->alignment || layout->alignment > layout->size ||
                    layout->size % layout->alignment != 0)
                {
                    return false;
                }
                if (layout->size == 1 || layout->size == 2 || layout->size == 4 || layout->size == 8)
                {
                    physicalResult = layout->size == 1   ? "builtin:byte"
                                     : layout->size == 2 ? "builtin:ushort"
                                     : layout->size == 4 ? "builtin:uint"
                                                         : "builtin:ulong";
                }
                else
                {
                    if (!isIndirectStructTypeKey(physicalResult) ||
                        !interop::abi_plan::normalizePreserveNoneIndirectResult(normalized, layout->size,
                                                                                layout->alignment))
                    {
                        return false;
                    }
                    physicalResult = "builtin:void";
                }
            }
            unsigned records = 0;
            for (std::size_t i = 0; i < physicalKeys.size(); ++i)
            {
                auto& key = physicalKeys[i];
                if (!key.starts_with("type:") || key.ends_with('*'))
                {
                    continue;
                }
                const auto* layout = findStructLayout(mirModel_, key);
                if (++records > 32 || !layout || !layout->alignment || layout->alignment > layout->size ||
                    layout->size % layout->alignment != 0 || i >= normalized.logicalParameters.size() ||
                    i >= normalized.physicalParameters.size())
                {
                    return false;
                }
                if (layout->size == 1 || layout->size == 2 || layout->size == 4 || layout->size == 8)
                {
                    key = layout->size == 1   ? "builtin:byte"
                          : layout->size == 2 ? "builtin:ushort"
                          : layout->size == 4 ? "builtin:uint"
                                              : "builtin:ulong";
                }
                else
                {
                    auto& logical = normalized.logicalParameters[i];
                    auto& physical = normalized.physicalParameters[i];
                    if (!isIndirectStructTypeKey(key) || logical.passing != interop::abi_plan::Passing::Indirect ||
                        logical.alignment != layout->alignment || logical.offset || logical.coercion ||
                        logical.byValue || logical.signExtend || logical.zeroExtend || logical.firstPhysical != i ||
                        logical.physicalCount != 1 || !logical.expandedOffsets.empty() ||
                        physical.type.kind != interop::abi_plan::TypeKind::Pointer || physical.type.widthOrCount ||
                        physical.pointee || physical.alignment != layout->alignment || physical.structureReturn ||
                        physical.byValue || physical.signExtend || physical.zeroExtend || physical.inRegister ||
                        physical.noAlias)
                    {
                        return false;
                    }
                    key = "builtin:int*";
                    logical.passing = interop::abi_plan::Passing::Direct;
                    logical.alignment = 0;
                    physical.alignment = 0;
                }
            }
            return interop::abi_plan::isPreserveNoneScalarPlanForTypeKeys(normalized, physicalResult, physicalKeys);
        }();
        return emitExternCDelegateCall(
            delegateValue, arguments, node->argumentTypeKeys, node->typeKey, node->elementTypeKey, vectorCall,
            regCallRecordRoundTrip || preserveNoneRecordRoundTrip || preserveNonePlannedScalar, error);
    }
    return emitDelegateCall(delegateValue, arguments, node->argumentTypeKeys, node->typeKey, error);
}

LLVMValueRef OopLlvmImplementation::delegateCellsEqual(LLVMValueRef left, LLVMValueRef right)
{
    LLVMTypeRef ptr = LLVMPointerTypeInContext(context_, 0);
    LLVMValueRef leftCode = LLVMBuildLoad2(builder_, ptr, left, "event.left.code");
    LLVMValueRef rightCode = LLVMBuildLoad2(builder_, ptr, right, "event.right.code");
    LLVMValueRef leftReceiver =
        LLVMBuildLoad2(builder_, ptr, byteOffset(left, 8, "event.left.receiver.addr"), "event.left.receiver");
    LLVMValueRef rightReceiver =
        LLVMBuildLoad2(builder_, ptr, byteOffset(right, 8, "event.right.receiver.addr"), "event.right.receiver");
    LLVMValueRef codeEqual = LLVMBuildICmp(builder_, LLVMIntEQ, leftCode, rightCode, "event.code.equal");
    LLVMValueRef receiverEqual =
        LLVMBuildICmp(builder_, LLVMIntEQ, leftReceiver, rightReceiver, "event.receiver.equal");
    return LLVMBuildAnd(builder_, codeEqual, receiverEqual, "event.handler.equal");
}

LLVMValueRef OopLlvmImplementation::lowerEventAdd(const frontend::ProjectOopMirNode* node, std::string& error)
{
    if (node->children.size() != 2)
    {
        return failValue(error, "Stage 42 event-add requires backing address and handler");
    }
    LLVMValueRef backingAddress = lowerExpression(node->children[0].get(), error);
    LLVMValueRef handler = backingAddress != nullptr ? lowerExpression(node->children[1].get(), error) : nullptr;
    if (backingAddress == nullptr || handler == nullptr)
    {
        return nullptr;
    }
    handler = checkedReceiver(handler, error);
    if (handler == nullptr)
    {
        return nullptr;
    }

    LLVMTypeRef ptr = LLVMPointerTypeInContext(context_, 0);
    LLVMValueRef bytes = LLVMConstInt(LLVMInt64TypeInContext(context_), 16, 0);
    LLVMValueRef allocArgs[] = {bytes};
    LLVMValueRef eventNode =
        buildNoUnwindCall(allocationFunctionType_, allocationFunction_, allocArgs, 1, "event.node");
    eventNode = checkedStage42Allocation(eventNode, "event.add.alloc", error);
    if (eventNode == nullptr)
    {
        return nullptr;
    }
    LLVMBuildStore(builder_, handler, eventNode);
    LLVMValueRef nextAddress = byteOffset(eventNode, 8, "event.next.addr");
    LLVMBuildStore(builder_, LLVMConstNull(ptr), nextAddress);

    // Event invocation order is subscription order. Keep a singly-linked FIFO list and
    // append the new node; removing then adding a handler naturally moves it to the tail.
    LLVMValueRef head = LLVMBuildLoad2(builder_, ptr, backingAddress, "event.head");
    LLVMBasicBlockRef preheader = LLVMGetInsertBlock(builder_);
    LLVMBasicBlockRef emptyBlock = appendBlock("event.add.empty");
    LLVMBasicBlockRef loopBlock = appendBlock("event.add.loop");
    LLVMBasicBlockRef appendBlockRef = appendBlock("event.add.append");
    LLVMBasicBlockRef doneBlock = appendBlock("event.add.done");
    LLVMValueRef empty = LLVMBuildICmp(builder_, LLVMIntEQ, head, LLVMConstNull(ptr), "event.add.is.empty");
    LLVMBuildCondBr(builder_, empty, emptyBlock, loopBlock);

    enterBlock(emptyBlock);
    LLVMBuildStore(builder_, eventNode, backingAddress);
    LLVMBuildBr(builder_, doneBlock);

    enterBlock(loopBlock);
    LLVMValueRef current = LLVMBuildPhi(builder_, ptr, "event.add.current");
    LLVMValueRef initialValues[] = {head};
    LLVMBasicBlockRef initialBlocks[] = {preheader};
    LLVMAddIncoming(current, initialValues, initialBlocks, 1);
    LLVMValueRef currentNextAddress = byteOffset(current, 8, "event.add.current.next.addr");
    LLVMValueRef currentNext = LLVMBuildLoad2(builder_, ptr, currentNextAddress, "event.add.current.next");
    LLVMValueRef atTail = LLVMBuildICmp(builder_, LLVMIntEQ, currentNext, LLVMConstNull(ptr), "event.add.at.tail");
    LLVMBasicBlockRef advanceBlock = appendBlock("event.add.advance");
    LLVMBuildCondBr(builder_, atTail, appendBlockRef, advanceBlock);

    enterBlock(advanceBlock);
    LLVMBuildBr(builder_, loopBlock);
    LLVMValueRef nextValues[] = {currentNext};
    LLVMBasicBlockRef nextBlocks[] = {advanceBlock};
    LLVMAddIncoming(current, nextValues, nextBlocks, 1);

    enterBlock(appendBlockRef);
    LLVMBuildStore(builder_, eventNode, currentNextAddress);
    LLVMBuildBr(builder_, doneBlock);

    enterBlock(doneBlock);
    return LLVMConstInt(LLVMInt1TypeInContext(context_), 0, 0);
}

LLVMValueRef OopLlvmImplementation::lowerEventRemove(const frontend::ProjectOopMirNode* node, std::string& error)
{
    if (node->children.size() != 2)
    {
        return failValue(error, "Stage 42 event-remove requires backing address and handler");
    }
    LLVMValueRef backingAddress = lowerExpression(node->children[0].get(), error);
    LLVMValueRef target = backingAddress != nullptr ? lowerExpression(node->children[1].get(), error) : nullptr;
    if (backingAddress == nullptr || target == nullptr)
    {
        return nullptr;
    }
    target = checkedReceiver(target, error);
    if (target == nullptr)
    {
        return nullptr;
    }

    LLVMTypeRef ptr = LLVMPointerTypeInContext(context_, 0);
    LLVMValueRef initial = LLVMBuildLoad2(builder_, ptr, backingAddress, "event.remove.head");
    LLVMBasicBlockRef preheader = LLVMGetInsertBlock(builder_);
    LLVMBasicBlockRef loopBlock = appendBlock("event.remove.loop");
    LLVMBasicBlockRef bodyBlock = appendBlock("event.remove.body");
    LLVMBasicBlockRef removeBlock = appendBlock("event.remove.match");
    LLVMBasicBlockRef advanceBlock = appendBlock("event.remove.advance");
    LLVMBasicBlockRef doneBlock = appendBlock("event.remove.done");
    LLVMBuildBr(builder_, loopBlock);

    enterBlock(loopBlock);
    LLVMValueRef currentPhi = LLVMBuildPhi(builder_, ptr, "event.remove.current");
    LLVMValueRef linkPhi = LLVMBuildPhi(builder_, ptr, "event.remove.link");
    LLVMValueRef initialValues[] = {initial};
    LLVMBasicBlockRef initialBlocks[] = {preheader};
    LLVMAddIncoming(currentPhi, initialValues, initialBlocks, 1);
    LLVMValueRef initialLinks[] = {backingAddress};
    LLVMAddIncoming(linkPhi, initialLinks, initialBlocks, 1);
    LLVMValueRef hasCurrent =
        LLVMBuildICmp(builder_, LLVMIntNE, currentPhi, LLVMConstNull(ptr), "event.remove.has.current");
    LLVMBuildCondBr(builder_, hasCurrent, bodyBlock, doneBlock);

    enterBlock(bodyBlock);
    LLVMValueRef currentHandler = LLVMBuildLoad2(builder_, ptr, currentPhi, "event.remove.handler");
    LLVMValueRef equal = delegateCellsEqual(currentHandler, target);
    LLVMBuildCondBr(builder_, equal, removeBlock, advanceBlock);

    enterBlock(removeBlock);
    LLVMValueRef removeNextAddress = byteOffset(currentPhi, 8, "event.remove.next.addr");
    LLVMValueRef removeNext = LLVMBuildLoad2(builder_, ptr, removeNextAddress, "event.remove.next");
    LLVMBuildStore(builder_, removeNext, linkPhi);
    LLVMValueRef freeArgs[] = {currentPhi};
    buildNoUnwindCall(deallocationFunctionType_, deallocationFunction_, freeArgs, 1, "");
    LLVMBuildBr(builder_, doneBlock);

    enterBlock(advanceBlock);
    LLVMValueRef nextAddress = byteOffset(currentPhi, 8, "event.advance.next.addr");
    LLVMValueRef next = LLVMBuildLoad2(builder_, ptr, nextAddress, "event.advance.next");
    LLVMBuildBr(builder_, loopBlock);
    LLVMValueRef nextValues[] = {next};
    LLVMBasicBlockRef advanceIncoming[] = {advanceBlock};
    LLVMAddIncoming(currentPhi, nextValues, advanceIncoming, 1);
    LLVMValueRef linkValues[] = {nextAddress};
    LLVMAddIncoming(linkPhi, linkValues, advanceIncoming, 1);

    enterBlock(doneBlock);
    return LLVMConstInt(LLVMInt1TypeInContext(context_), 0, 0);
}

LLVMValueRef OopLlvmImplementation::lowerEventInvoke(const frontend::ProjectOopMirNode* node, std::string& error,
                                                     LLVMValueRef headOverride,
                                                     const std::vector<LLVMValueRef>* argumentOverrides)
{
    if (node->children.empty() || node->children.size() != node->argumentCount + 1 || node->typeKey != "builtin:void")
    {
        return failValue(error, "Stage 42 event invocation requires void delegate semantics");
    }
    LLVMValueRef head = headOverride != nullptr ? headOverride : lowerExpression(node->children.front().get(), error);
    if (head == nullptr)
    {
        return nullptr;
    }
    std::vector<LLVMValueRef> arguments;
    arguments.reserve(node->argumentCount);
    for (std::size_t index = 1; index < node->children.size(); ++index)
    {
        LLVMValueRef value = argumentOverrides != nullptr ? (*argumentOverrides)[index - 1]
                                                          : lowerExpression(node->children[index].get(), error);
        if (value == nullptr)
        {
            return nullptr;
        }
        // LKF-440: an argument that never completes ends the block. / LKF-440: un argumento que
        // nunca termina cierra el bloque.
        if (terminated())
        {
            return value;
        }
        arguments.push_back(value);
    }

    LLVMTypeRef ptr = LLVMPointerTypeInContext(context_, 0);
    LLVMBasicBlockRef preheader = LLVMGetInsertBlock(builder_);
    LLVMBasicBlockRef loopBlock = appendBlock("event.invoke.loop");
    LLVMBasicBlockRef bodyBlock = appendBlock("event.invoke.body");
    LLVMBasicBlockRef doneBlock = appendBlock("event.invoke.done");
    LLVMBuildBr(builder_, loopBlock);
    enterBlock(loopBlock);
    LLVMValueRef currentPhi = LLVMBuildPhi(builder_, ptr, "event.invoke.current");
    LLVMValueRef initialValues[] = {head};
    LLVMBasicBlockRef initialBlocks[] = {preheader};
    LLVMAddIncoming(currentPhi, initialValues, initialBlocks, 1);
    LLVMValueRef hasCurrent =
        LLVMBuildICmp(builder_, LLVMIntNE, currentPhi, LLVMConstNull(ptr), "event.invoke.has.current");
    LLVMBuildCondBr(builder_, hasCurrent, bodyBlock, doneBlock);

    enterBlock(bodyBlock);
    LLVMValueRef handler = LLVMBuildLoad2(builder_, ptr, currentPhi, "event.invoke.handler");
    LLVMValueRef next =
        LLVMBuildLoad2(builder_, ptr, byteOffset(currentPhi, 8, "event.invoke.next.addr"), "event.invoke.next");
    // An event is a sequence of delegate calls. Apply the Win64 aggregate adaptation inside
    // the loop so every subscriber gets a fresh by-value copy, whether its target is static
    // or receives a hidden instance receiver.
    std::vector<LLVMValueRef> abiArguments;
    abiArguments.reserve(arguments.size());
    for (std::size_t index = 0; index < arguments.size(); ++index)
    {
        LLVMValueRef value = arguments[index];
        if (index < node->argumentTypeKeys.size())
        {
            value = wrapIndirectArgument(value, node->argumentTypeKeys[index], error);
            if (value == nullptr)
            {
                return nullptr;
            }
        }
        abiArguments.push_back(value);
    }
    if (emitDelegateCall(handler, abiArguments, node->argumentTypeKeys, "builtin:void", error) == nullptr)
    {
        return nullptr;
    }
    LLVMBasicBlockRef afterCall = LLVMGetInsertBlock(builder_);
    LLVMBuildBr(builder_, loopBlock);
    LLVMValueRef nextValues[] = {next};
    LLVMBasicBlockRef nextBlocks[] = {afterCall};
    LLVMAddIncoming(currentPhi, nextValues, nextBlocks, 1);

    enterBlock(doneBlock);
    return LLVMConstInt(LLVMInt1TypeInContext(context_), 0, 0);
}

} // namespace nativesharp::llvm_backend
