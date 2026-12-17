#include "../Internal/OopLlvmImplementation.h"
#include "../Internal/DropCase.h"
#include "../Internal/LlvmExpressionFrame.h"
#include "../Internal/MatchValuePop.h"
#include "OopLlvmSupport.h"

#include <string_view>
#include <vector>

namespace nativesharp::llvm_backend
{
using namespace llvm_api;

bool OopLlvmImplementation::collectTryHandlers(const frontend::ProjectOopMirNode* node,
                                               std::vector<const frontend::ProjectOopMirNode*>& catchNodes,
                                               const frontend::ProjectOopMirNode*& finallyNode, std::string& error)
{
    bool sawCatchAll = false;
    for (std::size_t index = 1; index < node->children.size(); ++index)
    {
        const frontend::ProjectOopMirNode* child = node->children[index].get();
        if (child == nullptr)
        {
            continue;
        }
        if (child->kind == frontend::ProjectOopMirNodeKind::FinallyRegion)
        {
            if (finallyNode != nullptr)
            {
                return fail(error, "Stage 45.11 try MIR has duplicate finally regions");
            }
            finallyNode = child;
            continue;
        }
        if (child->kind != frontend::ProjectOopMirNodeKind::CatchRegion)
        {
            return fail(error, "Stage 45.11 try MIR contains an unexpected child region");
        }
        if (sawCatchAll)
        {
            return fail(error, "Stage 45.11 catch-all handler must remain terminal");
        }
        const std::size_t expectedChildren = child->catchHasFilter ? 2U : 1U;
        if (child->children.size() != expectedChildren || std::ranges::any_of(child->children,
                                                                              [](const auto& value)
                                                                              {
                                                                                  return value == nullptr;
                                                                              }))
        {
            return fail(error, "Stage 45.11 catch MIR handler body is incomplete");
        }
        if (child->catchAll)
        {
            if (child->exceptionTypeOrdinal.has_value())
            {
                return fail(error, "Stage 45.11 catch-all unexpectedly carries a typed RTTI ordinal");
            }
            if (!child->catchHasFilter)
            {
                sawCatchAll = true;
            }
        }
        else
        {
            if (!child->exceptionTypeOrdinal.has_value())
            {
                return fail(error, "Stage 45.11 typed catch has no exception type ordinal");
            }
            const auto* imported = nameLookup_.cppImportedType(*child->exceptionTypeOrdinal);
            if (imported && imported->origin == frontend::CppImportedTypeOrigin::CppRecord)
            {
                catchNodes.push_back(child);
                continue;
            }
            if (!typedCatchFilters_.contains(*child->exceptionTypeOrdinal))
            {
                return fail(error, "Stage 45.11 typed catch cannot resolve its RTTI filter");
            }
        }
        catchNodes.push_back(child);
    }
    return true;
}

void OopLlvmImplementation::createTryHandlerBlocks(
    std::size_t catchCount, bool hasFinally, LLVMBasicBlockRef& continueBlock, LLVMBasicBlockRef& normalFinallyBlock,
    LLVMBasicBlockRef& dispatchBlock, std::vector<LLVMBasicBlockRef>& clauseTestBlocks,
    std::vector<LLVMBasicBlockRef>& catchBlocks, std::vector<LLVMBasicBlockRef>& handlerBlocks,
    std::vector<LLVMBasicBlockRef>& handledBlocks)
{
    continueBlock = appendBlock("eh.try.cont");
    normalFinallyBlock = hasFinally ? appendBlock("eh.finally.normal") : nullptr;
    dispatchBlock = catchCount != 0U ? appendBlock("eh.catch.dispatch") : nullptr;
    clauseTestBlocks.reserve(catchCount);
    catchBlocks.reserve(catchCount);
    handlerBlocks.reserve(catchCount);
    handledBlocks.reserve(catchCount);
    for (std::size_t index = 0; index < catchCount; ++index)
    {
        clauseTestBlocks.push_back(appendBlock("eh.catch.test." + std::to_string(index)));
        catchBlocks.push_back(appendBlock("eh.catch." + std::to_string(index)));
        handlerBlocks.push_back(appendBlock("eh.catch.body." + std::to_string(index)));
        handledBlocks.push_back(appendBlock("eh.catch.handled." + std::to_string(index)));
    }
}

bool OopLlvmImplementation::lowerTryProtectedBody(const frontend::ProjectOopMirNode* node, bool hasFinally,
                                                  LLVMBasicBlockRef normalFinallyBlock, LLVMBasicBlockRef continueBlock,
                                                  LLVMBasicBlockRef dispatchBlock, bool hasCatches, std::string& error)
{
    if (hasCatches)
    {
        exceptionDispatchBlocks_[*node->mirRegionOrdinal] = dispatchBlock;
        exceptionHandlerStack_.push_back(ExceptionHandlerContext{*node->mirRegionOrdinal, dispatchBlock,
                                                                 activeCleanupRegions_.size(), funcletStack_.size()});
    }
    const bool protectedOk = lowerStatement(node->children.front().get(), error);
    if (hasCatches)
    {
        exceptionHandlerStack_.pop_back();
        exceptionDispatchBlocks_.erase(*node->mirRegionOrdinal);
    }
    if (!protectedOk)
    {
        if (hasFinally)
        {
            activeCleanupRegions_.pop_back();
        }
        return false;
    }
    if (!terminated())
    {
        LLVMBuildBr(builder_, hasFinally ? normalFinallyBlock : continueBlock);
    }
    return true;
}

bool OopLlvmImplementation::beginTryCatchDispatch(LLVMBasicBlockRef dispatchBlock, bool hasFinally,
                                                  LLVMValueRef& caughtException, LLVMBasicBlockRef& unmatchedBlock,
                                                  std::string& error)
{
    enterBlock(dispatchBlock);
    LLVMValueRef catchSwitch = LLVMBuildCatchSwitch(builder_, activeFuncletPad(), nullptr, 1, "eh.catchswitch");
    if (catchSwitch == nullptr)
    {
        if (hasFinally)
        {
            activeCleanupRegions_.pop_back();
        }
        return fail(error, "Stage 45.11 failed to create catchswitch");
    }
    LLVMBasicBlockRef padBlock = appendBlock("eh.catchpad.entry");
    LLVMAddHandler(catchSwitch, padBlock);
    LLVMBasicBlockRef selectBlock = appendBlock("eh.catch.select");
    enterBlock(padBlock);
    LLVMValueRef catchArguments[] = {ehFilterFunction_};
    LLVMValueRef catchPad = LLVMBuildCatchPad(builder_, catchSwitch, catchArguments, 1, "eh.catchpad");
    if (catchPad == nullptr)
    {
        if (hasFinally)
        {
            activeCleanupRegions_.pop_back();
        }
        return fail(error, "Stage 45.11 failed to create catchpad");
    }
    LLVMBuildCatchRet(builder_, catchPad, selectBlock);
    enterBlock(selectBlock);
    caughtException =
        buildNoUnwindCall(exceptionCurrentFunctionType_, exceptionCurrentFunction_, nullptr, 0, "eh.caught.exception");
    if (caughtException == nullptr)
    {
        if (hasFinally)
        {
            activeCleanupRegions_.pop_back();
        }
        return fail(error, "Stage 45.11 could not read the caught exception object");
    }
    unmatchedBlock = appendBlock("eh.catch.unmatched");
    return true;
}

bool OopLlvmImplementation::emitTryCatchClauseTests(const std::vector<const frontend::ProjectOopMirNode*>& catchNodes,
                                                    const std::vector<LLVMBasicBlockRef>& clauseTestBlocks,
                                                    const std::vector<LLVMBasicBlockRef>& catchBlocks,
                                                    LLVMValueRef caughtException, LLVMBasicBlockRef unmatchedBlock,
                                                    bool hasFinally, std::string& error)
{
    LLVMTypeRef i64 = LLVMInt64TypeInContext(context_);
    LLVMBuildBr(builder_, clauseTestBlocks.front());
    for (std::size_t index = 0; index < catchNodes.size(); ++index)
    {
        const frontend::ProjectOopMirNode* catchNode = catchNodes[index];
        enterBlock(clauseTestBlocks[index]);
        LLVMBasicBlockRef nextTest = index + 1U < catchNodes.size() ? clauseTestBlocks[index + 1U] : unmatchedBlock;
        if (catchNode->catchAll)
        {
            LLVMBuildBr(builder_, catchBlocks[index]);
            continue;
        }
        const auto typeIdFound = typedCatchTypeIds_.find(*catchNode->exceptionTypeOrdinal);
        if (typeIdFound == typedCatchTypeIds_.end())
        {
            if (hasFinally)
            {
                activeCleanupRegions_.pop_back();
            }
            return fail(error, "Stage 45.11 lost a typed catch RTTI type id during lowering");
        }
        LLVMValueRef arguments[] = {caughtException, LLVMConstInt(i64, typeIdFound->second, 0)};
        LLVMValueRef matches =
            buildNoUnwindCall(rttiTestFunctionType_, rttiClassTestFunction_, arguments, 2, "eh.catch.matches");
        if (matches == nullptr)
        {
            if (hasFinally)
            {
                activeCleanupRegions_.pop_back();
            }
            return fail(error, "Stage 45.11 failed to emit a catch clause RTTI test");
        }
        LLVMBuildCondBr(builder_, matches, catchBlocks[index], nextTest);
    }
    return true;
}

bool OopLlvmImplementation::emitUnmatchedTryCatch(LLVMValueRef caughtException, LLVMBasicBlockRef unmatchedBlock,
                                                  bool hasFinally, std::string& error)
{
    enterBlock(unmatchedBlock);
    // EN: LKF-446: an exception no clause matched was re-raised with a plain call after running
    //     every active cleanup of the function, so it left the function even when an enclosing
    //     `try` of the same function had a matching `catch` (`try { try { throw B; } catch (A)
    //     { } } catch (B) { }` reached the caller). With an enclosing handler in the same funclet,
    //     only the cleanups inside that handler's `try` run and the re-raise unwinds to it.
    // ES: LKF-446: una excepción que ninguna cláusula atrapaba se relanzaba con una llamada simple
    //     tras ejecutar todas las limpiezas activas de la función, así que salía de la función
    //     aunque un `try` contenedor de la misma función tuviera un `catch` que coincidía. Con un
    //     manejador contenedor en el mismo funclet, solo corren las limpiezas dentro de su `try` y
    //     el relanzamiento se desenrolla hacia él.
    const ExceptionHandlerContext* enclosing =
        !exceptionHandlerStack_.empty() && exceptionHandlerStack_.back().funcletDepthAtEntry == funcletStack_.size() &&
                exceptionHandlerStack_.back().retainedCleanupDepth <= activeCleanupRegions_.size()
            ? &exceptionHandlerStack_.back()
            : nullptr;
    const std::size_t retainedDepth = enclosing != nullptr ? enclosing->retainedCleanupDepth : 0U;
    const LLVMBasicBlockRef enclosingDispatch = enclosing != nullptr ? enclosing->dispatchBlock : nullptr;
    const std::vector<std::size_t> unmatchedCleanupPath(
        activeCleanupRegions_.begin() + static_cast<std::ptrdiff_t>(retainedDepth), activeCleanupRegions_.end());
    for (auto ordinal = unmatchedCleanupPath.rbegin(); ordinal != unmatchedCleanupPath.rend(); ++ordinal)
    {
        if (emitCleanupAction(*ordinal, error))
        {
            continue;
        }
        if (hasFinally)
        {
            activeCleanupRegions_.pop_back();
        }
        return false;
    }
    // A cleanup that leaves (a `finally` that throws) already ended the block.
    // Una limpieza que sale (un `finally` que lanza) ya cerró el bloque.
    if (terminated())
    {
        return true;
    }
    LLVMValueRef arguments[] = {caughtException};
    if (enclosingDispatch != nullptr)
    {
        LLVMBasicBlockRef normalBlock = appendBlock("eh.rethrow.unreachable");
        LLVMValueRef invoke = buildInvokeInCurrentFunclet(nativeThrowFunctionType_, nativeThrowFunction_, arguments, 1,
                                                          normalBlock, enclosingDispatch, "");
        if (invoke == nullptr)
        {
            if (hasFinally)
            {
                activeCleanupRegions_.pop_back();
            }
            return fail(error, "LKF-446 failed to re-raise an unmatched exception to its enclosing handler");
        }
        enterBlock(normalBlock);
        emitThrowReturnedTrap();
        return true;
    }
    buildNoUnwindCall(nativeThrowFunctionType_, nativeThrowFunction_, arguments, 1, "");
    LLVMBuildUnreachable(builder_);
    return true;
}

bool OopLlvmImplementation::emitTryCatchBodies(const std::vector<const frontend::ProjectOopMirNode*>& catchNodes,
                                               const std::vector<LLVMBasicBlockRef>& clauseTestBlocks,
                                               const std::vector<LLVMBasicBlockRef>& catchBlocks,
                                               const std::vector<LLVMBasicBlockRef>& handlerBlocks,
                                               const std::vector<LLVMBasicBlockRef>& handledBlocks,
                                               LLVMValueRef caughtException, LLVMBasicBlockRef unmatchedBlock,
                                               LLVMBasicBlockRef normalFinallyBlock, LLVMBasicBlockRef continueBlock,
                                               bool hasFinally, std::string& error)
{
    for (std::size_t index = 0; index < catchNodes.size(); ++index)
    {
        if (!emitOneTryCatchBody(catchNodes[index], index, clauseTestBlocks, catchBlocks[index], handlerBlocks[index],
                                 handledBlocks[index], caughtException, unmatchedBlock, normalFinallyBlock,
                                 continueBlock, hasFinally, error))
        {
            return false;
        }
    }
    return true;
}

bool OopLlvmImplementation::emitOneTryCatchBody(const frontend::ProjectOopMirNode* catchNode, std::size_t index,
                                                const std::vector<LLVMBasicBlockRef>& clauseTestBlocks,
                                                LLVMBasicBlockRef catchBlock, LLVMBasicBlockRef handlerBlock,
                                                LLVMBasicBlockRef handledBlock, LLVMValueRef caughtException,
                                                LLVMBasicBlockRef unmatchedBlock, LLVMBasicBlockRef normalFinallyBlock,
                                                LLVMBasicBlockRef continueBlock, bool hasFinally, std::string& error)
{
    enterBlock(catchBlock);
    LLVMMetadataRef catchScope = createDebugLexicalScope(catchNode, currentDebugScope_);
    ScopedDebugScope scopedCatchDebugScope(currentDebugScope_, catchScope);
    if (catchNode->localOrdinal.has_value())
    {
        const auto localFound = localStorage_.find(*catchNode->localOrdinal);
        if (localFound == localStorage_.end() || localFound->second == nullptr)
        {
            if (hasFinally)
            {
                activeCleanupRegions_.pop_back();
            }
            return fail(error, "Stage 45.11 typed catch local has no LLVM storage");
        }
        LLVMBuildStore(builder_, caughtException, localFound->second);
        if (!emitDebugCatchParameter(catchNode, localFound->second, error))
        {
            if (hasFinally)
            {
                activeCleanupRegions_.pop_back();
            }
            return false;
        }
    }
    if (catchNode->catchHasFilter)
    {
        LLVMValueRef filter = lowerExpression(catchNode->children.front().get(), error);
        if (filter == nullptr)
        {
            if (hasFinally)
            {
                activeCleanupRegions_.pop_back();
            }
            return false;
        }
        LLVMBasicBlockRef nextTest =
            index + 1U < clauseTestBlocks.size() ? clauseTestBlocks[index + 1U] : unmatchedBlock;
        LLVMBuildCondBr(builder_, filter, handlerBlock, nextTest);
    }
    else
    {
        LLVMBuildBr(builder_, handlerBlock);
    }
    enterBlock(handlerBlock);
    // `rethrow` inside this body used to find its exception by walking funcletStack_ for
    // an active catch funclet. The body is ordinary parent code now, so it looks here.
    // CC1 EH-001: loopStack_.size() is recorded HERE, before the body is lowered, so
    // a `break`/`continue` inside it can tell "leaves this catch" from "leaves a loop
    // or switch opened inside this catch".
    // EN: Freeze C-01: the owner slot makes this catch the owner of the exception.
    // ES: Congelamiento C-01: el slot de dueno hace a este catch dueno de la excepcion.
    LLVMValueRef ownerSlot = nullptr;
    if (coroutine_.active)
    {
        const auto found = coroutine_.catchOwnerSlots.find(catchNode);
        if (found == coroutine_.catchOwnerSlots.end())
        {
            return fail(error, "coroutine catch has no owner slot");
        }
        ownerSlot = found->second;
    }
    else
    {
        ownerSlot = entryBlockAlloca(LLVMPointerTypeInContext(context_, 0), 8U, "eh.catch.owner");
    }
    LLVMBuildStore(builder_, caughtException, ownerSlot);
    activeCatchExceptions_.push_back(ActiveCatchBody{caughtException, loopStack_.size(), ownerSlot,
                                                     exceptionHandlerStack_.size(), activeCleanupRegions_.size()});
    const std::size_t bodyIndex = catchNode->catchHasFilter ? 1U : 0U;
    const bool handlerOk = lowerStatement(catchNode->children[bodyIndex].get(), error);
    const bool handlerTerminated = terminated();
    activeCatchExceptions_.pop_back();
    if (!handlerOk)
    {
        if (hasFinally)
        {
            activeCleanupRegions_.pop_back();
        }
        return false;
    }
    if (!handlerTerminated)
    {
        LLVMBuildBr(builder_, handledBlock);
    }
    enterBlock(handledBlock);
    // The O0 SEH legalization pass has to run mem2reg on this whole function (see
    // LlvmOptimizer.cpp).  A catch-local assignment can consequently disappear into
    // a PHI and leave the machine block with only this mandatory exception-clear
    // call.  Without an explicit source location on that surviving instruction,
    // CodeView inherited the enclosing `try` location and the catch body had no
    // stoppable line at all.  Attribute the handler-completion block to its first
    // source statement (or to `catch` for an empty body).  Instructions that survive
    // from the body keep their more precise nested locations; this is only the stable
    // anchor that mem2reg cannot erase.
    //
    // ES: Actualización (2026-10-24): esa legalización se retiró y el cuerpo conserva sus
    // propias líneas. Atribuir la llamada a la primera sentencia del cuerpo creaba, después
    // de la última, un segundo tramo de esa línea en la tabla de líneas: el depurador volvía a
    // detenerse en la primera sentencia al salir del `catch`. La llamada pertenece ahora a la
    // llave de cierre del cuerpo (o al `catch`, si el cuerpo no tiene sintaxis).
    // EN: Update (2026-10-24): that legalization was retired and the body keeps its own lines.
    // Attributing the call to the body's first statement created, after the last one, a second
    // run of that line in the line table: the debugger stopped on the first statement again
    // when leaving the `catch`. The call now belongs to the body's closing brace (or to the
    // `catch` when the body has no syntax).
    const frontend::ProjectOopMirNode* catchBody = catchNode->children[bodyIndex].get();
    LLVMMetadataRef catchEnd = debugEndLocation(catchBody);
    ScopedDebugLocation catchCompletionLocation(builder_, catchEnd != nullptr ? catchEnd : debugLocation(catchNode));
    buildNoUnwindCall(exceptionClearFunctionType_, exceptionClearFunction_, nullptr, 0, "");
    // EN: Freeze C-01: the handled catch destroys the exception it owns. After the clear,
    //     so a destructor that throws publishes its own exception.
    // ES: Congelamiento C-01: el catch manejado destruye la excepcion que posee. Despues
    //     del clear, para que un destructor que lanza publique su propia excepcion.
    if (!emitCaughtExceptionRelease(ownerSlot, error))
    {
        if (hasFinally)
        {
            activeCleanupRegions_.pop_back();
        }
        return false;
    }
    if (!terminated())
    {
        LLVMBuildBr(builder_, hasFinally ? normalFinallyBlock : continueBlock);
    }
    return true;
}

bool OopLlvmImplementation::lowerTryRegion(const frontend::ProjectOopMirNode* node, std::string& error)
{
    if (node == nullptr || node->children.empty() || node->children.front() == nullptr)
    {
        return fail(error, "Stage 45.11 try MIR region is incomplete");
    }

    std::vector<const frontend::ProjectOopMirNode*> catchNodes;
    const frontend::ProjectOopMirNode* finallyNode = nullptr;
    if (!collectTryHandlers(node, catchNodes, finallyNode, error))
    {
        return false;
    }

    const bool hasFinally = node->cleanupRegionOrdinal.has_value();
    bool hasCppCatch = false;
    for (const auto* handler : catchNodes)
    {
        if (!handler->exceptionTypeOrdinal)
        {
            continue;
        }
        const auto* imported = nameLookup_.cppImportedType(*handler->exceptionTypeOrdinal);
        hasCppCatch |= imported && imported->origin == frontend::CppImportedTypeOrigin::CppRecord;
    }
    if (hasCppCatch)
    {
        // Do not emit incompatible Windows EH personalities within one function.
        // Mixed-language handling and finally still need their own ABI lowering.
        bool unsupported = coroutine_.active || hasFinally || !currentMirFunction_;
        auto inspect = [&](auto&& self, const frontend::ProjectOopMirNode* part) -> void
        {
            if (!part)
            {
                return;
            }
            using K = frontend::ProjectOopMirNodeKind;
            if (part->kind == K::Throw)
            {
                const auto* type =
                    part->exceptionTypeOrdinal ? nameLookup_.cppImportedType(*part->exceptionTypeOrdinal) : nullptr;
                if (!type || type->origin != frontend::CppImportedTypeOrigin::CppRecord || part->calleeName.empty())
                {
                    unsupported = true;
                }
            }
            if (part->kind == K::Rethrow || part->kind == K::FinallyRegion)
            {
                unsupported = true;
            }
            if (part->kind == K::CatchRegion)
            {
                const auto* type =
                    part->exceptionTypeOrdinal ? nameLookup_.cppImportedType(*part->exceptionTypeOrdinal) : nullptr;
                const bool catchAll = part->catchAll && !part->exceptionTypeOrdinal && !part->localOrdinal;
                if (part->catchHasFilter ||
                    (!catchAll && (!type || type->origin != frontend::CppImportedTypeOrigin::CppRecord ||
                                   !part->localOrdinal || part->calleeName.empty())))
                {
                    unsupported = true;
                }
            }
            for (const auto& child : part->children)
            {
                self(self, child.get());
            }
        };
        if (currentMirFunction_)
        {
            inspect(inspect, currentMirFunction_->body.get());
        }
        const bool unsupportedFunclet = std::ranges::any_of(funcletStack_,
                                                            [](const auto& context)
                                                            {
                                                                return context.kind != FuncletKind::CppCatch;
                                                            });
        if (unsupported || !node->mirRegionOrdinal || unsupportedFunclet)
        {
            return fail(error, "C++ exception handling with filters, finally, coroutines or NativeSharp exceptions is "
                               "not implemented");
        }

        LLVMTypeRef personalityType = LLVMFunctionType(LLVMInt32TypeInContext(context_), nullptr, 0, 1);
        LLVMValueRef personality = LLVMGetNamedFunction(module_, "__CxxFrameHandler3");
        if (!personality)
        {
            personality = LLVMAddFunction(module_, "__CxxFrameHandler3", personalityType);
        }
        if (!personality)
        {
            return fail(error, "cannot declare the C++ exception personality");
        }
        cppPersonalityOwner_ = currentFunction_;
        cppPersonalityFunction_ = personality;
        LLVMSetPersonalityFn(currentFunction_, personality);
        LLVMBasicBlockRef cont = appendBlock("cpp.eh.cont");
        LLVMBasicBlockRef dispatch = appendBlock("cpp.eh.dispatch");
        if (!lowerTryProtectedBody(node, false, nullptr, cont, dispatch, true, error))
        {
            return false;
        }
        enterBlock(dispatch);
        // An unmatched exception leaves every cleanup scope between this try
        // and its enclosing handler before reaching that handler.
        LLVMBasicBlockRef enclosingDispatch = buildCurrentUnwindDestination(error);
        if (!error.empty())
        {
            return false;
        }
        LLVMValueRef catches = LLVMBuildCatchSwitch(builder_, activeFuncletPad(), enclosingDispatch,
                                                    static_cast<unsigned>(catchNodes.size()), "cpp.eh.switch");
        if (!catches)
        {
            return fail(error, "cannot create C++ exception switch");
        }
        for (std::size_t index = 0; index < catchNodes.size(); ++index)
        {
            const auto* handler = catchNodes[index];
            const bool catchAll = handler->catchAll && !handler->exceptionTypeOrdinal && !handler->localOrdinal;
            LLVMTypeRef pointer = LLVMPointerTypeInContext(context_, 0);
            LLVMValueRef descriptor = LLVMConstNull(pointer);
            LLVMValueRef storage = LLVMConstNull(pointer);
            if (!catchAll)
            {
                const auto local = localStorage_.find(*handler->localOrdinal);
                if (local == localStorage_.end() || !local->second)
                {
                    return fail(error, "C++ catch reference has no storage");
                }
                storage = local->second;
                descriptor = LLVMGetNamedGlobal(module_, handler->calleeName.c_str());
                if (!descriptor)
                {
                    descriptor = LLVMAddGlobal(module_, LLVMInt8TypeInContext(context_), handler->calleeName.c_str());
                }
                if (!descriptor)
                {
                    return fail(error, "cannot declare C++ exception type descriptor");
                }
            }
            LLVMBasicBlockRef block = appendBlock("cpp.eh.catch." + std::to_string(index));
            LLVMAddHandler(catches, block);
            enterBlock(block);
            LLVMValueRef args[] = {descriptor, LLVMConstInt(LLVMInt32TypeInContext(context_), catchAll ? 64 : 8, 0),
                                   storage};
            LLVMValueRef pad = LLVMBuildCatchPad(builder_, catches, args, 3, "cpp.eh.pad");
            if (!pad)
            {
                return fail(error, "cannot create C++ exception catch pad");
            }
            funcletStack_.push_back(
                FuncletContext{pad, FuncletKind::CppCatch, activeCleanupRegions_.size(), nullptr, enclosingDispatch});
            if (!catchAll && !emitDebugCatchParameter(handler, storage, error))
            {
                funcletStack_.pop_back();
                return false;
            }
            const bool ok = lowerStatement(handler->children.front().get(), error);
            if (!ok)
            {
                funcletStack_.pop_back();
                return false;
            }
            if (!terminated())
            {
                LLVMBuildCatchRet(builder_, pad, cont);
            }
            funcletStack_.pop_back();
        }
        if (LLVMGetPersonalityFn(currentFunction_) != personality)
        {
            return fail(error, "C++ exception personality was replaced during lowering");
        }
        enterBlock(cont);
        return true;
    }
    if (hasFinally != (finallyNode != nullptr))
    {
        return fail(error, "Stage 45.11 try/finally MIR cleanup identity is inconsistent");
    }
    if (catchNodes.empty() && finallyNode == nullptr)
    {
        return fail(error, "Stage 45.11 try region has neither catch nor finally");
    }
    if (!catchNodes.empty() && !node->mirRegionOrdinal.has_value())
    {
        return fail(error, "Stage 45.11 catch-bearing try has no MIR region identity");
    }

    // EN: NSC-NEW-005: inside the foreign-exception cleanup funclet nothing can be caught (an SEH
    //     cleanup funclet cannot hold a catchswitch, and its calls are nounwind), so a nested try
    //     runs its protected body and then its finally.
    // ES: NSC-NEW-005: dentro del funclet de limpieza de excepciones ajenas no se puede atrapar
    //     nada (un funclet de limpieza SEH no admite catchswitch y sus llamadas son nounwind), así
    //     que un try anidado ejecuta su cuerpo protegido y después su finally.
    if (foreignFinallyFallback_)
    {
        if (hasFinally)
        {
            activeCleanupRegions_.push_back(*node->cleanupRegionOrdinal);
        }
        const bool protectedOk = lowerStatement(node->children.front().get(), error);
        if (hasFinally)
        {
            activeCleanupRegions_.pop_back();
        }
        if (!protectedOk)
        {
            return false;
        }
        if (hasFinally && !terminated() && !emitCleanupAction(*node->cleanupRegionOrdinal, error))
        {
            return false;
        }
        return true;
    }

    LLVMSetPersonalityFn(currentFunction_, currentExceptionPersonality());

    LLVMBasicBlockRef continueBlock = nullptr;
    LLVMBasicBlockRef normalFinallyBlock = nullptr;
    LLVMBasicBlockRef dispatchBlock = nullptr;
    std::vector<LLVMBasicBlockRef> clauseTestBlocks;
    std::vector<LLVMBasicBlockRef> catchBlocks;
    std::vector<LLVMBasicBlockRef> handlerBlocks;
    std::vector<LLVMBasicBlockRef> handledBlocks;
    createTryHandlerBlocks(catchNodes.size(), hasFinally, continueBlock, normalFinallyBlock, dispatchBlock,
                           clauseTestBlocks, catchBlocks, handlerBlocks, handledBlocks);

    if (hasFinally)
    {
        activeCleanupRegions_.push_back(*node->cleanupRegionOrdinal);
    }

    if (!lowerTryProtectedBody(node, hasFinally, normalFinallyBlock, continueBlock, dispatchBlock, !catchNodes.empty(),
                               error))
    {
        return false;
    }

    if (!catchNodes.empty())
    {
        enterBlock(dispatchBlock);
        // NOTE: no buildCurrentUnwindDestination() call here any more. The catchswitch below
        // deliberately unwinds to caller, and the enclosing cleanups are run explicitly on the
        // "no clause matched" path instead -- see the long comment on the catchswitch for why.
        // Building the chain here as well would only emit unreachable cleanuppad blocks.
        // Bugs B-006/B-007 (silent premature destruction -- and therefore use-after-free -- of
        // any cleanup-owning local whose scope ENCLOSES a try whose catch actually catches; see
        // BUGS_ENCONTRADOS/bug_eh_raii_doble_destruccion_tras_catch_o0.md) AND the multi-catch
        // bug found while fixing them (a second `catch` clause never matched at all) share one
        // root and are fixed together here. Three facts drive this shape:
        //
        // 1. `__C_specific_handler` -- the Windows x64 personality this compiler targets -- runs
        //    an ENCLOSING cleanup while unwinding to a catch in the SAME frame. LLVM lowers a
        //    catchswitch's unwind edge to a __finally scope-table entry covering the TRY's
        //    instruction range, and the personality runs every such entry whose range contains
        //    the throw IP but not the unwind target IP; the catch handler always lands outside
        //    the try's range, so an enclosing cleanup is indistinguishable from one genuinely
        //    being exited. It therefore destroyed and freed objects that were still in scope.
        //    This is the personality's documented IP-range behaviour, NOT bad IR from this
        //    compiler: compiling the analogous C construct
        //    (`__try { __try {raise} __except {...} } __finally {cleanup}`) with clang and
        //    running it under this same Wine double-runs clang's own __finally identically. So
        //    the fix cannot be "shape the scope table better" -- it has to stop depending on
        //    that edge, which means the catchswitch unwinds TO CALLER.
        // 2. SEH honours exactly ONE handler per catchswitch. LLVM's SEH state numbering emits
        //    a scope-table entry for the first handler only -- verified on the emitted table.
        //    Everything past the first `catch` clause was therefore dead code, and a program
        //    whose matching clause was not the first one simply let the exception escape. That
        //    was a pre-existing P0 bug, independent of the two above, and it also rules out
        //    "just add a synthetic catch-all clause" as a way to solve point 1.
        // 3. A catch clause body does not need to live inside the funclet at all.
        //
        // Hence: ONE catchpad, whose filter is the generic "is this one of ours" filter, that
        // does nothing but `catchret` straight out to ordinary parent code. That parent code
        // re-tests the caught object against each clause's RTTI type IN SOURCE ORDER and jumps
        // to the matching clause body -- so every clause works, not just the first -- and when
        // no clause matches it runs the enclosing cleanups explicitly and re-raises. Because
        // the clause bodies are now ordinary parent blocks rather than funclet interiors, an
        // exception thrown inside a catch body is lowered by the normal machinery and unwinds
        // through the enclosing cleanups exactly like any other code in this scope, with none
        // of the funclet-parentage constraints that previously forced compromises here.
        // __nativesharp_eh_filter accepts any exception carrying this compiler's own exception
        // code -- exactly the set a NativeSharp `catch` could ever handle. A foreign SEH
        // exception (an access violation, say) is still declined here and propagates untouched.
        LLVMValueRef caughtException = nullptr;
        LLVMBasicBlockRef unmatchedBlock = nullptr;
        if (!beginTryCatchDispatch(dispatchBlock, hasFinally, caughtException, unmatchedBlock, error))
        {
            return false;
        }

        // Clause selection, in source order. A catch-all clause terminates the chain; anything
        // after an unfiltered catch-all was already rejected up front. A filtered catch-all can
        // decline the exception and therefore legitimately precedes another clause.
        if (!emitTryCatchClauseTests(catchNodes, clauseTestBlocks, catchBlocks, caughtException, unmatchedBlock,
                                     hasFinally, error))
        {
            return false;
        }

        // No clause matched: this exception really is leaving the try, so the enclosing cleanup
        // regions must run -- innermost first, the order a real unwind would have used. They are
        // emitted as the same ordinary, guarded destroy sequences the normal scope-exit path
        // uses, so the exactly-once guard in emitRaiiDestroy/emitOwnedParameterDestroy covers
        // this path too. activeCleanupRegions_ still holds this try's own `finally` region here
        // (it is popped further below), which is correct: a `finally` must run before an
        // unmatched exception leaves its try.
        // Snapshot the path before lowering any cleanup. A finally body can contain another
        // cleanup region, and lowering that nested region grows activeCleanupRegions_. Walking
        // the live vector with reverse iterators would then retain an iterator across a
        // possible reallocation (debug MSVC diagnoses this as "can't decrement invalidated
        // vector iterator"; release builds have undefined behaviour).
        // Re-raise the very same exception object, so outer frames' typed filters still see the
        // type they would have seen had this frame never intervened. A plain call, not an
        // invoke: every cleanup this frame owns has just run above, so there is nothing left
        // for an unwind edge here to do.
        if (!emitUnmatchedTryCatch(caughtException, unmatchedBlock, hasFinally, error) ||
            !emitTryCatchBodies(catchNodes, clauseTestBlocks, catchBlocks, handlerBlocks, handledBlocks,
                                caughtException, unmatchedBlock, normalFinallyBlock, continueBlock, hasFinally, error))
        {
            return false;
        }
    }

    if (hasFinally)
    {
        activeCleanupRegions_.pop_back();
        enterBlock(normalFinallyBlock);
        if (!emitCleanupAction(*node->cleanupRegionOrdinal, error))
        {
            return false;
        }
        if (!terminated())
        {
            LLVMBuildBr(builder_, continueBlock);
        }
    }

    enterBlock(continueBlock);
    return true;
}

bool OopLlvmImplementation::lowerThrow(const frontend::ProjectOopMirNode* node, std::string& error)
{
    if (node->children.size() != 1 || node->children.front() == nullptr)
    {
        return fail(error, "Stage 45.10 throw MIR requires one exception object value");
    }
    LLVMValueRef exception = lowerExpression(node->children.front().get(), error);
    if (exception == nullptr)
    {
        return false;
    }
    if (terminated())
    {
        return true;
    }
    if (!node->calleeName.empty() && node->exceptionTypeOrdinal)
    {
        const auto* imported = nameLookup_.cppImportedType(*node->exceptionTypeOrdinal);
        if (imported && imported->origin == frontend::CppImportedTypeOrigin::CppRecord)
        {
            if (coroutine_.active || foreignFinallyFallback_)
            {
                return fail(error, "C++ throw values in coroutines or foreign cleanup are not implemented");
            }
            LLVMTypeRef pointer = LLVMPointerTypeInContext(context_, 0);
            if (LLVMTypeOf(exception) != pointer)
            {
                return fail(error, "C++ throw value requires an addressable object");
            }
            LLVMTypeRef parameters[] = {pointer};
            LLVMTypeRef functionType = LLVMFunctionType(LLVMVoidTypeInContext(context_), parameters, 1, 0);
            LLVMValueRef function = LLVMGetNamedFunction(module_, node->calleeName.c_str());
            if (!function)
            {
                function = LLVMAddFunction(module_, node->calleeName.c_str(), functionType);
            }
            LLVMValueRef arguments[] = {exception};
            if (buildPotentiallyThrowingCall(functionType, function, arguments, 1, "", error, node) == nullptr)
            {
                return false;
            }
            emitThrowReturnedTrap();
            return true;
        }
    }
    return lowerExceptionalTransfer(exception, node, error);
}

bool OopLlvmImplementation::lowerIf(const frontend::ProjectOopMirNode* node, std::string& error)
{
    if (node->children.size() < 2)
    {
        return fail(error, "Stage 34 if MIR is incomplete");
    }
    LLVMValueRef condition = lowerExpression(node->children[0].get(), error);
    if (condition == nullptr)
    {
        return false;
    }
    if (terminated())
    {
        return true;
    }
    LLVMBasicBlockRef thenBlock = appendBlock("if.then");
    LLVMBasicBlockRef elseBlock = node->children.size() >= 3 ? appendBlock("if.else") : nullptr;
    LLVMBasicBlockRef endBlock = appendBlock("if.end");
    LLVMBuildCondBr(builder_, condition, thenBlock, elseBlock != nullptr ? elseBlock : endBlock);

    enterBlock(thenBlock);
    if (!lowerStatement(node->children[1].get(), error))
    {
        return false;
    }
    if (!terminated())
    {
        LLVMBuildBr(builder_, endBlock);
    }

    if (elseBlock != nullptr)
    {
        enterBlock(elseBlock);
        if (!lowerStatement(node->children[2].get(), error))
        {
            return false;
        }
        if (!terminated())
        {
            LLVMBuildBr(builder_, endBlock);
        }
    }
    enterBlock(endBlock);
    return true;
}

LLVMValueRef OopLlvmImplementation::beginLoopStackScope(const frontend::ProjectOopMirNode* body)
{
    // EN: LKF-332: without this a VLA in a loop body grew the stack on every iteration and a long
    //     loop overflowed it at O0 (0xC00000FD). Only VLA storage (marked by HIR) is scoped:
    //     `stackalloc` keeps its function lifetime. Coroutines and funclets keep the old shape.
    // ES: LKF-332: sin esto un VLA en el cuerpo de un bucle hacía crecer la pila en cada iteración y
    //     un bucle largo la desbordaba en O0 (0xC00000FD). Solo se acota el almacenamiento VLA
    //     (marcado por HIR): `stackalloc` conserva la vida de la función. Corrutinas y funclets
    //     conservan la forma anterior.
    if (body == nullptr || coroutine_.active || !funcletStack_.empty())
    {
        return nullptr;
    }
    std::vector<const frontend::ProjectOopMirNode*> pending{body};
    bool scoped = false;
    while (!pending.empty() && !scoped)
    {
        const frontend::ProjectOopMirNode* current = pending.back();
        pending.pop_back();
        if (current == nullptr)
        {
            continue;
        }
        if (current->kind == frontend::ProjectOopMirNodeKind::StackAllocation && current->booleanValue)
        {
            scoped = true;
        }
        // CS1: the NUL-terminated string copy of a pointer local is stack storage of the iteration too.
        if (isCStringArgument(current))
        {
            scoped = true;
        }
        for (const auto& child : current->children)
        {
            pending.push_back(child.get());
        }
    }
    if (!scoped)
    {
        return nullptr;
    }
    LLVMTypeRef ptr = LLVMPointerTypeInContext(context_, 0);
    LLVMValueRef slot = entryBlockAlloca(ptr, 8U, "loop.stack.slot");
    static constexpr std::string_view saveName = "llvm.stacksave";
    LLVMValueRef save =
        LLVMGetIntrinsicDeclaration(module_, LLVMLookupIntrinsicID(saveName.data(), saveName.size()), &ptr, 1U);
    LLVMValueRef saved = LLVMBuildCall2(builder_, LLVMGlobalGetValueType(save), save, nullptr, 0U, "loop.stack.saved");
    LLVMBuildStore(builder_, saved, slot);
    return slot;
}

void OopLlvmImplementation::restoreLoopStack(LLVMValueRef slot)
{
    if (slot == nullptr || terminated())
    {
        return;
    }
    LLVMTypeRef ptr = LLVMPointerTypeInContext(context_, 0);
    static constexpr std::string_view restoreName = "llvm.stackrestore";
    LLVMValueRef restore =
        LLVMGetIntrinsicDeclaration(module_, LLVMLookupIntrinsicID(restoreName.data(), restoreName.size()), &ptr, 1U);
    LLVMValueRef arguments[] = {LLVMBuildLoad2(builder_, ptr, slot, "loop.stack.saved.value")};
    LLVMBuildCall2(builder_, LLVMGlobalGetValueType(restore), restore, arguments, 1U, "");
}

bool OopLlvmImplementation::lowerWhile(const frontend::ProjectOopMirNode* node, std::string& error)
{
    if (node->children.size() != 2)
    {
        return fail(error, "Stage 34 while MIR is incomplete");
    }
    LLVMBasicBlockRef condBlock = appendBlock("while.cond");
    LLVMBasicBlockRef bodyBlock = appendBlock("while.body");
    LLVMBasicBlockRef endBlock = appendBlock("while.end");
    LLVMValueRef stackSlot = beginLoopStackScope(node->children[1].get());
    LLVMBuildBr(builder_, condBlock);
    enterBlock(condBlock);
    restoreLoopStack(stackSlot);
    LLVMValueRef condition = lowerExpression(node->children[0].get(), error);
    if (condition == nullptr)
    {
        return false;
    }
    if (terminated())
    {
        enterBlock(endBlock);
        return true;
    }
    LLVMBuildCondBr(builder_, condition, bodyBlock, endBlock);
    loopStack_.push_back({endBlock, condBlock, funcletStack_.size(), funcletStack_.size(), {}, nullptr});
    enterBlock(bodyBlock);
    const bool ok = lowerStatement(node->children[1].get(), error);
    if (ok && !terminated())
    {
        LLVMBuildBr(builder_, condBlock);
    }
    loopStack_.pop_back();
    if (!ok)
    {
        return false;
    }
    enterBlock(endBlock);
    restoreLoopStack(stackSlot);
    return true;
}

LLVMValueRef OopLlvmImplementation::lowerLoopExpression(const frontend::ProjectOopMirNode* node, std::string& error)
{
    if (node->children.size() != 1 || node->children.front() == nullptr ||
        node->children.front()->kind != frontend::ProjectOopMirNodeKind::Block)
    {
        return failValue(error, "T07-F05 loop expression MIR requires one block body");
    }

    LLVMValueRef resultStorage = nullptr;
    LLVMTypeRef resultType = nullptr;
    if (node->typeKey != "builtin:never" && node->typeKey != "builtin:void")
    {
        resultType = llvmType(node->typeKey, error);
        if (resultType == nullptr)
        {
            return nullptr;
        }
        // EN: Freeze (plan item 117): the result slot lives in the entry block. In a coroutine poll the
        //     resume of an await inside the loop enters the body without passing through this point.
        // ES: Congelamiento (elemento 117 del plan): el slot del resultado vive en el bloque de entrada. En
        //     el poll de una corrutina, la reanudación de un await dentro del loop entra al cuerpo sin pasar por
        //     este punto.
        resultStorage = entryBlockAlloca(resultType, 0, "loop.result.addr");
    }

    LLVMBasicBlockRef bodyBlock = appendBlock("loop.body");
    LLVMBasicBlockRef endBlock = appendBlock("loop.end");
    LLVMValueRef stackSlot = beginLoopStackScope(node->children.front().get());
    LLVMValueRef reentry = beginLoopResumeScope(node, bodyBlock);
    enterBlock(bodyBlock);
    restoreLoopStack(stackSlot);
    loopStack_.push_back(
        {endBlock, bodyBlock, funcletStack_.size(), funcletStack_.size(), node->stringValue, resultStorage});
    const bool ok = lowerStatement(node->children.front().get(), error);
    if (ok && !terminated())
    {
        LLVMBuildBr(builder_, bodyBlock);
    }
    loopStack_.pop_back();
    finishLoopResumeScope(reentry);
    if (!ok)
    {
        return nullptr;
    }

    enterBlock(endBlock);
    restoreLoopStack(stackSlot);
    if (node->typeKey == "builtin:never")
    {
        LLVMBuildUnreachable(builder_);
        return LLVMConstInt(LLVMInt1TypeInContext(context_), 0, 0);
    }
    if (node->typeKey == "builtin:void")
    {
        return LLVMConstInt(LLVMInt1TypeInContext(context_), 0, 0);
    }
    return LLVMBuildLoad2(builder_, resultType, resultStorage, "loop.result");
}

bool OopLlvmImplementation::lowerDoWhile(const frontend::ProjectOopMirNode* node, std::string& error)
{
    if (node->children.size() != 2)
    {
        return fail(error, "do-while MIR is incomplete");
    }
    LLVMBasicBlockRef bodyBlock = appendBlock("dowhile.body");
    LLVMBasicBlockRef condBlock = appendBlock("dowhile.cond");
    LLVMBasicBlockRef endBlock = appendBlock("dowhile.end");
    LLVMValueRef stackSlot = beginLoopStackScope(node->children[1].get());
    LLVMBuildBr(builder_, bodyBlock);
    enterBlock(bodyBlock);
    restoreLoopStack(stackSlot);
    loopStack_.push_back({endBlock, condBlock, funcletStack_.size(), funcletStack_.size(), {}, nullptr});
    const bool ok = lowerStatement(node->children[1].get(), error);
    if (ok && !terminated())
    {
        LLVMBuildBr(builder_, condBlock);
    }
    loopStack_.pop_back();
    if (!ok)
    {
        return false;
    }
    enterBlock(condBlock);
    // EN: Freeze D-01: an await in the condition resumes there, not at the body.
    // ES: Congelamiento D-01: un await en la condicion reanuda ahi, no en el cuerpo.
    enterCoroutineResumeTarget(node->children[0].get());
    LLVMValueRef condition = lowerExpression(node->children[0].get(), error);
    if (condition == nullptr)
    {
        return false;
    }
    if (!terminated())
    {
        LLVMBuildCondBr(builder_, condition, bodyBlock, endBlock);
    }
    enterBlock(endBlock);
    restoreLoopStack(stackSlot);
    return true;
}

bool OopLlvmImplementation::lowerSwitch(const frontend::ProjectOopMirNode* node, std::string& error)
{
    if (node->children.empty())
    {
        return fail(error, "switch MIR is incomplete");
    }

    LLVMValueRef governing = lowerExpression(node->children[0].get(), error);
    if (governing == nullptr)
    {
        return false;
    }
    if (terminated())
    {
        return true;
    }
    const std::string& governingTypeKey = node->children[0]->typeKey;
    LLVMTypeRef governingType = llvmType(governingTypeKey, error);
    if (governingType == nullptr)
    {
        return false;
    }
    // The frontend already rejected anything that is not integral or an enum, and llvmType maps
    // exactly those two to an integer carrier. Restating the rule here -- in type-key terms
    // rather than by probing the LLVM type -- keeps the backend honest if that ever changes,
    // and needs no new entry in LlvmCApi.h.
    if (!isEnumTypeKey(nameLookup_, governingTypeKey) && !frontend::ProjectTypeConversion::isIntegral(governingTypeKey))
    {
        return fail(error, "switch governing value is not integral or an enum: " + governingTypeKey);
    }
    // EL SIGNO DE LAS CONSTANTES DE `case` es el del tipo que gobierna: el subyacente si es un
    // enum, y el suyo propio en cualquier otro caso. Es la misma regla que usa la bajada de
    // campos `const`, asi que una constante de `case` y el valor con el que se compara no
    // pueden discrepar de signo. Un `switch` sobre un `enum : byte` con un miembro en 200
    // dependia de esto: con signo, la constante se emitia como -56.
    const frontend::builtins::IntegerTypeInfo* governingEnum = findEnumUnderlyingInfo(nameLookup_, governingTypeKey);
    const LLVMBool signExtend =
        (governingEnum != nullptr ? governingEnum->isSigned : isSignedInteger(governingTypeKey)) ? 1 : 0;

    const std::size_t sectionCount = node->children.size() - 1;
    std::vector<LLVMBasicBlockRef> sectionBlocks;
    sectionBlocks.reserve(sectionCount);
    for (std::size_t index = 0; index < sectionCount; ++index)
    {
        sectionBlocks.push_back(appendBlock("switch.case"));
    }
    LLVMBasicBlockRef endBlock = appendBlock("switch.end");

    LLVMBasicBlockRef defaultBlock = endBlock;
    unsigned caseCount = 0;
    for (std::size_t index = 0; index < sectionCount; ++index)
    {
        const frontend::ProjectOopMirNode* section = node->children[index + 1].get();
        if (section == nullptr || section->kind != frontend::ProjectOopMirNodeKind::SwitchSection)
        {
            return fail(error, "a switch MIR child is not a section");
        }
        if (section->switchHasDefault)
        {
            defaultBlock = sectionBlocks[index];
        }
        caseCount += static_cast<unsigned>(section->switchLabels.size());
    }

    LLVMValueRef instruction = LLVMBuildSwitch(builder_, governing, defaultBlock, caseCount);
    for (std::size_t index = 0; index < sectionCount; ++index)
    {
        const frontend::ProjectOopMirNode* section = node->children[index + 1].get();
        for (const std::int64_t label : section->switchLabels)
        {
            LLVMAddCase(instruction, LLVMConstInt(governingType, static_cast<unsigned long long>(label), signExtend),
                        sectionBlocks[index]);
        }
    }

    // The frame that makes `break` mean "leave the switch". Its continue target is INHERITED
    // from the enclosing loop, if there is one, so `continue` inside a case continues that loop
    // -- the body model already proved there is one to continue.
    const LLVMBasicBlockRef enclosingContinue = loopStack_.empty() ? nullptr : loopStack_.back().continueTarget;
    const std::size_t enclosingContinueDepth = loopStack_.empty() ? 0 : loopStack_.back().continueFuncletDepth;
    loopStack_.push_back({endBlock, enclosingContinue, funcletStack_.size(), enclosingContinueDepth, {}, nullptr});

    bool ok = true;
    for (std::size_t index = 0; index < sectionCount && ok; ++index)
    {
        const frontend::ProjectOopMirNode* section = node->children[index + 1].get();
        enterBlock(sectionBlocks[index]);
        if (section->children.empty() || section->children.front() == nullptr)
        {
            // Labels with no statements. Legal, and it means "match these values and do
            // nothing" -- never "fall into the next section".
            LLVMBuildBr(builder_, endBlock);
            continue;
        }
        ok = lowerStatement(section->children.front().get(), error);
        if (ok && !terminated())
        {
            LLVMBuildBr(builder_, endBlock);
        }
    }
    loopStack_.pop_back();
    if (!ok)
    {
        return false;
    }

    enterBlock(endBlock);
    return true;
}

bool OopLlvmImplementation::lowerFor(const frontend::ProjectOopMirNode* node, std::string& error)
{
    if (node->children.size() != 4)
    {
        return fail(error, "Stage 34 for MIR is incomplete");
    }
    // The initializer local belongs to the `for`, not to the surrounding brace. Without a
    // loop scope, two sequential `for (int i...)` declarations become sibling S_LOCAL records
    // with one identical function-wide S_DEFRANGE, and a debugger may show the dead `i`.
    LLVMMetadataRef lexicalScope = createDebugLexicalScope(node, currentDebugScope_);
    ScopedDebugScope scopedDebugScope(currentDebugScope_, lexicalScope);
    const std::size_t cleanupDepthAtEntry = activeCleanupRegions_.size();
    if (node->children[0] != nullptr)
    {
        if (node->children[0]->kind == frontend::ProjectOopMirNodeKind::LocalDeclaration ||
            node->children[0]->kind == frontend::ProjectOopMirNodeKind::Block)
        {
            if (!lowerStatement(node->children[0].get(), error))
            {
                return false;
            }
            if (node->children[0]->cleanupRegionOrdinal.has_value())
            {
                activeCleanupRegions_.push_back(*node->children[0]->cleanupRegionOrdinal);
            }
        }
        else if (lowerExpression(node->children[0].get(), error) == nullptr)
        {
            return false;
        }
        if (terminated())
        {
            return true;
        }
    }
    LLVMBasicBlockRef condBlock = appendBlock("for.cond");
    LLVMBasicBlockRef bodyBlock = appendBlock("for.body");
    LLVMBasicBlockRef incBlock = appendBlock("for.inc");
    LLVMBasicBlockRef endBlock = appendBlock("for.end");
    LLVMValueRef stackSlot = beginLoopStackScope(node->children[3].get());
    LLVMBuildBr(builder_, condBlock);
    enterBlock(condBlock);
    restoreLoopStack(stackSlot);
    // EN: Freeze D-01: an await in the condition or the step resumes there; resuming at
    //     the `for` would run its initializer again.
    // ES: Congelamiento D-01: un await en la condicion o el paso reanuda ahi; reanudar en
    //     el `for` volveria a correr su inicializador.
    enterCoroutineResumeTarget(node->children[1].get());
    if (node->children[1] != nullptr)
    {
        LLVMValueRef condition = lowerExpression(node->children[1].get(), error);
        if (condition == nullptr)
        {
            return false;
        }
        if (!terminated())
        {
            LLVMBuildCondBr(builder_, condition, bodyBlock, endBlock);
        }
    }
    else
    {
        LLVMBuildBr(builder_, bodyBlock);
    }

    loopStack_.push_back({endBlock, incBlock, funcletStack_.size(), funcletStack_.size(), {}, nullptr});
    enterBlock(bodyBlock);
    const bool bodyOk = lowerStatement(node->children[3].get(), error);
    if (bodyOk && !terminated())
    {
        LLVMBuildBr(builder_, incBlock);
    }
    loopStack_.pop_back();
    if (!bodyOk)
    {
        return false;
    }

    enterBlock(incBlock);
    if (node->children[2] != nullptr)
    {
        if (node->children[2]->kind != frontend::ProjectOopMirNodeKind::Block)
        {
            enterCoroutineResumeTarget(node->children[2].get());
        }
        if (node->children[2]->kind == frontend::ProjectOopMirNodeKind::Block)
        {
            if (!lowerStatement(node->children[2].get(), error))
            {
                return false;
            }
        }
        else if (lowerExpression(node->children[2].get(), error) == nullptr)
        {
            return false;
        }
    }
    if (!terminated())
    {
        LLVMBuildBr(builder_, condBlock);
    }
    enterBlock(endBlock);
    restoreLoopStack(stackSlot);
    if (!terminated())
    {
        while (activeCleanupRegions_.size() > cleanupDepthAtEntry)
        {
            const std::size_t ordinal = activeCleanupRegions_.back();
            activeCleanupRegions_.pop_back();
            if (!emitCleanupAction(ordinal, error))
            {
                activeCleanupRegions_.resize(cleanupDepthAtEntry);
                return false;
            }
        }
    }
    activeCleanupRegions_.resize(cleanupDepthAtEntry);
    return true;
}

} // namespace nativesharp::llvm_backend
