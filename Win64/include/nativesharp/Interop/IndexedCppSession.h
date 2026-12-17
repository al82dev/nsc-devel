#pragma once

#include "nativesharp/Basic/Sha256.h"
#include "nativesharp/Basic/TransparentStringHash.h"
#include "nativesharp/Interop/CppHeaderIndexReader.h"
#include "nativesharp/Interop/CppIncrementalTemplateCache.h"
#include "nativesharp/Interop/CppInteropSession.h"
#include "nativesharp/Interop/CppInteropSessionFactory.h"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace nativesharp::interop
{
// T15-01 / T15-03: CppInteropSession backed by a memory-mapped .nscppidx binary header index.
// Answers all declaration snapshots, value-operations, and implicit-lifetime queries directly
// from .nscppidx with clangSession_ == nullptr. Materializes a live ClangSession (reusing
// <key>.pch via -include-pch when available) lazily only for Sema/CodeGen operations.
class IndexedCppSession final : public CppInteropSession
{
public:
    IndexedCppSession(CppSessionOptions options, CppHeaderIndexReader reader, std::filesystem::path indexPath,
                      std::optional<std::filesystem::path> pchPath,
                      std::optional<std::filesystem::path> incrementalCachePath, basic::Sha256Digest configHash,
                      std::shared_ptr<CppInteropSessionFactory> fallbackFactory);

    // Cold-run recording constructor: wraps an already-open live ClangSession so specializations,
    // positive deductions, and describeRecordSpecialization answers are persisted on the first build too.
    IndexedCppSession(CppSessionOptions options, std::unique_ptr<CppInteropSession> liveSession,
                      std::filesystem::path indexPath, std::optional<std::filesystem::path> incrementalCachePath,
                      basic::Sha256Digest configHash);

    ~IndexedCppSession() override;

    const CppHeaderIndexReader& indexReader() const noexcept
    {
        return reader_;
    }

    bool isClangMaterialized() const noexcept;
    std::string activeSpecializationDigest() const override;

    // CppInteropSession interface
    CppSessionState state() const noexcept override;
    std::uint64_t astGeneration() const override;
    CppSessionOptions optionsSnapshot() const override;
    std::vector<CppSessionDiagnostic> diagnosticsSnapshot() const override;
    std::optional<bool> microsoftVolatileSemantics() const override;
    std::optional<std::size_t> topLevelDeclarationCount() const override;

    std::optional<std::vector<CppFunctionDeclaration>> freeFunctionsSnapshot() const override;
    std::shared_ptr<const std::vector<CppFunctionDeclaration>> freeFunctionsSnapshotShared() const override;

    std::optional<abi_plan::Plan> cFunctionAbiPlan(std::string_view name,
                                                   std::string_view canonicalType) const override;
    std::optional<abi_plan::Plan> cFunctionPointerAbiPlan(std::string_view name,
                                                          std::string_view canonicalType) const override;
    std::optional<abi_plan::Plan> cppFunctionPointerAbiPlan(std::string_view qualifiedName, std::string_view usr,
                                                            std::string_view canonicalPointerType) const override;
    std::optional<abi_plan::VariadicCallPlan>
    cVariadicCallAbiPlan(std::string_view name, std::string_view canonicalType,
                         const std::vector<CppType>& promotedArgs) const override;
    std::optional<abi_plan::VariadicCallPlan>
    cVariadicFunctionPointerCallAbiPlan(std::string_view name, std::string_view canonicalType,
                                        const std::vector<CppType>& promotedArgs) const override;

    std::optional<std::vector<CppRecordDeclaration>> recordsSnapshot() const override;
    std::shared_ptr<const std::vector<CppRecordDeclaration>> recordsSnapshotShared() const override;

    std::optional<bool> cRecordHasPlainReplaySyntax(std::string_view name) const override;
    std::optional<bool> cppRecordHasPlainReplaySyntax(std::string_view name) const override;
    std::optional<bool> cRecordHasPackedReplaySyntax(std::string_view name) const override;

    std::optional<std::vector<CppTypeAliasDeclaration>> typeAliasesSnapshot() const override;
    std::shared_ptr<const std::vector<CppTypeAliasDeclaration>> typeAliasesSnapshotShared() const override;

    std::optional<std::vector<CppEnumDeclaration>> enumsSnapshot() const override;
    std::shared_ptr<const std::vector<CppEnumDeclaration>> enumsSnapshotShared() const override;

    std::optional<std::vector<CppImplicitLifetimeDeclaration>>
    implicitLifetimeDeclarations(std::string_view name) const override;
    std::optional<CppRecordValueOperations> recordValueOperations(std::string_view name) const override;

    std::optional<std::string> emitImplicitLifetimeIR(std::string_view name,
                                                      CppImplicitLifetimeKind kind) const override;
    // AB0 S5 (T076): delegates to the materialized Clang session.
    std::optional<std::string>
    emitImplicitLifetimeIRBatch(std::span<const CppImplicitLifetimeIRRequest> requests) const override;
    std::optional<std::string> emitCTranslationUnitIR() const override;
    std::optional<std::string> emitCStaticInlineIR(const std::vector<CppCInlineIRExport>& functions,
                                                   const std::vector<CppCInlineIRExport>& globals) const override;
    std::optional<std::string> emitCppInlineIR(const std::vector<std::string>& symbols,
                                               std::vector<std::string>& emitted,
                                               CppDebugInformation debugInformation) const override;

    bool supportsBitcodeEmission() const noexcept override
    {
        return true;
    }

    bool emitCppInlineBitcodeChunks(const std::vector<std::string>& symbols, std::vector<std::string>& emitted,
                                    CppDebugInformation debugInformation, const CppBitcodeChunkCallback& callback,
                                    std::string& error, std::size_t maxSymbolsPerChunk) const override;
    bool emitCppMemberThunkBitcodeChunks(const std::vector<std::string>& symbols, std::vector<std::string>& emitted,
                                         bool allMembers, const CppBitcodeChunkCallback& callback, std::string& error,
                                         std::size_t maxSymbolsPerChunk) const override;

    std::vector<CppInstantiationFailure> cppInstantiationFailures() const override;
    std::vector<std::string> emitCppMemberThunkIR(const std::vector<std::string>& symbols,
                                                  std::vector<std::string>& emitted, bool allMembers) const override;
    std::optional<std::string> emitCppInterfaceAdapterIR(const CppInterfaceAdapterRequest& request,
                                                         std::string& error) const override;
    std::optional<std::vector<std::uint8_t>> emitCppInterfaceAdapterBitcode(const CppInterfaceAdapterRequest& request,
                                                                            std::string& error) const override;
    // AB0 V1 (C1): forwarded to the live session, which is materialized for it. The index cannot
    //     generate code.
    std::optional<std::vector<std::uint8_t>>
    emitCppInterfaceAdapterBatchBitcode(std::span<const CppInterfaceAdapterRequest> requests,
                                        std::string& error) const override;

    std::vector<CppTemplateName> templatesSnapshot() const override;
    bool recordHasMemberTemplates(std::string_view usr) const override;
    std::vector<CppNativeStructLayout> nativeStructLayoutsSnapshot() const override;
    std::vector<std::string> memberTemplateNames() const override;
    bool hasVariableTemplates() const override;
    bool functionTemplateHasUnboundPack(std::string_view name, std::size_t explicitCount) const override;
    std::vector<CppMacroName> macrosSnapshot() const override;
    std::optional<std::string> identifierMacroExpansion(std::string_view name) const override;
    std::optional<CppGlobalDeclaration> evaluateObjectMacroConstant(std::string_view name) const override;
    std::vector<std::optional<CppGlobalDeclaration>>
    evaluateObjectMacroConstantsBatch(std::span<const std::string> names) const override;
    std::optional<std::pair<std::uint64_t, bool>>
    evaluateIntegerConstantExpression(std::string_view expression) const override;
    std::optional<std::string> declareVariableTemplateAccessor(std::string_view expression) const override;

    std::optional<CppTemplateInstantiation>
    instantiateTemplate(std::string_view name, bool isFunction,
                        std::span<const CppTemplateArgument> arguments) const override;
    std::optional<CppTemplateInstantiation> instantiateMakeSharedClass(const CppNativeStruct& structure) const override;
    bool instantiateRecordAliasTarget(std::string_view aliasName) const override;
    std::optional<CppTemplateInstantiation>
    deduceClassTemplate(std::string_view name, std::span<const CppTemplateArgument> arguments) const override;
    std::optional<CppRecordSpecialization> describeRecordSpecialization(std::string_view usr) const override;
    std::optional<CppTemplateInstantiation>
    deduceFunctionTemplateCall(std::string_view name, std::span<const CppTemplateArgument> arguments) const override;
    std::optional<CppTemplateInstantiation>
    deduceFunctionTemplateCallWithExplicit(std::string_view name, std::span<const CppTemplateArgument> arguments,
                                           std::span<const CppTemplateArgument> explicitArguments) const override;
    std::optional<CppTemplateInstantiation> deduceFunctionMacroCall(std::string_view name,
                                                                    std::span<const CppTemplateArgument> arguments,
                                                                    const CppMacroCallSite& site) const override;
    std::vector<std::optional<CppTemplateInstantiation>>
    deduceFunctionMacroCallsBatch(std::span<const CppMacroCallRequest> requests) const override;

    std::optional<std::string> macroDefinitionProvenance(std::string_view name) const override;
    std::optional<std::string> functionTemplateProvenance(std::string_view name) const override;
    std::optional<bool> structurallyEquivalentRecord(const CppInteropSession& other,
                                                     std::string_view name) const override;
    std::optional<bool> structurallyEquivalentRecordFromIndex(const CppInteropSession& other,
                                                              std::string_view name) const override;
    std::optional<bool> declaresRecordUsr(std::string_view usr) const override;
    std::optional<std::string> cppExceptionTypeDescriptor(std::string_view usr) const override;

    std::optional<std::vector<CppGlobalDeclaration>> globalsSnapshot() const override;
    std::shared_ptr<const std::vector<CppGlobalDeclaration>> globalsSnapshotShared() const override;
    std::optional<std::vector<CppNamespaceDeclaration>> namespacesSnapshot() const override;
    std::optional<std::vector<std::filesystem::path>> sourceFilesSnapshot() const override;
    std::optional<std::vector<CppSourceFileContent>> sourceFileContentsSnapshot() const override;
    std::optional<basic::Sha256Digest> preprocessingFingerprint() const override;
    std::optional<std::string> preprocessedSourceWithMacros() const override;

    void releaseAst() override;
    CppSessionCloseResult close() override;

private:
    void ensureMetadataLoadedLocked() const;
    // AB0 S9 (T044): operation names the method that needs the live Clang session.
    CppInteropSession* ensureClangMaterializedLocked(std::string_view operation) const;
    // AB0 T189-T192: compares a record from this session's index against the other side's index or records
    // snapshot, without materializing Clang; nullopt sets `reason` to why Clang is needed.
    std::optional<bool> compareRecordFromIndex(const CppInteropSession& other, std::string_view name,
                                               std::string_view& reason) const;
    CppInteropSession* materializeForExternalComparison() const;
    void flushIncrementalCacheLocked() const;
    bool usrExistsInIndexLocked(std::string_view usr) const;

    struct DeferredReplayRequest
    {
        enum class Kind
        {
            Instantiate,
            InstantiateAlias,
            DeduceClass,
            DeduceFn,
            DeduceFnExplicit,
            DeduceMacro
        };
        Kind kind = Kind::Instantiate;
        std::string name;
        bool isFunction = false;
        std::vector<CppTemplateArgument> arguments;
        std::vector<CppTemplateArgument> explicitArguments;
        CppMacroCallSite site;
    };

    struct PendingLiveCapture
    {
        std::string key;
        bool captureRecords = false;
        bool captureFunctions = false;
        std::optional<CppTemplateInstantiation> inst;
        std::string requestName;
        MutationRecord mutation;
        std::vector<CppNativeStructLayout> newLayouts;
    };

    std::vector<CppNativeStructLayout> captureNewNativeLayoutsLocked(const CppInteropSession& clang,
                                                                     const CppTemplateInstantiation* inst) const;
    void recordPendingLiveCaptureLocked(std::string key, bool captureRecords, bool captureFunctions,
                                        const CppInteropSession& clang, const CppTemplateInstantiation* inst,
                                        std::string_view requestName, MutationRecord mutation) const;
    void materializePendingLiveCapturesLocked() const;
    void applyOverlayDeltaLocked(std::string_view key,
                                 const CppIncrementalTemplateCache::InstantiationDelta& delta) const;
    void replayDeferredRequestsLocked(CppInteropSession& clang) const;

    CppSessionOptions options_;
    CppHeaderIndexReader reader_;
    std::filesystem::path indexPath_;
    std::optional<std::filesystem::path> pchPath_;
    std::optional<std::filesystem::path> incrementalCachePath_;
    basic::Sha256Digest configHash_{};
    std::shared_ptr<CppInteropSessionFactory> fallbackFactory_;

    mutable std::mutex mutex_;
    CppSessionState state_ = CppSessionState::Ready;
    mutable std::unique_ptr<CppInteropSession> clangSession_;
    mutable bool materializationFailed_ = false;
    mutable std::uint64_t baseGeneration_ = 1;
    mutable CppIncrementalTemplateCache incrementalCache_;

    // Overlay state served from verified specializations.nscppinc deltas without materializing Clang.
    mutable std::vector<CppRecordDeclaration> overlayRecords_;
    mutable std::unordered_map<std::string, std::size_t, basic::TransparentStringHash, std::equal_to<>>
        overlayRecordByUsr_;
    mutable std::unordered_map<std::string, std::size_t, basic::TransparentStringHash, std::equal_to<>>
        overlayRecordByName_;
    mutable std::unordered_map<std::string, CppHeaderIndexRecordExtra, basic::TransparentStringHash, std::equal_to<>>
        overlayRecordExtras_;
    mutable std::vector<CppFunctionDeclaration> overlayFunctions_;
    mutable std::unordered_set<std::string, basic::TransparentStringHash, std::equal_to<>> overlayFunctionKeys_;
    mutable std::unordered_map<std::string, std::size_t, basic::TransparentStringHash, std::equal_to<>>
        overlayFunctionByUsr_;
    mutable std::vector<CppTypeAliasDeclaration> overlayTypeAliases_;
    mutable std::unordered_set<std::string, basic::TransparentStringHash, std::equal_to<>> overlayTypeAliasKeys_;
    mutable std::vector<CppNativeStructLayout> overlayNativeLayouts_;
    mutable std::unordered_map<std::string, std::size_t, basic::TransparentStringHash, std::equal_to<>>
        overlayNativeLayoutByName_;
    mutable std::unordered_map<std::string, CppRecordSpecialization, basic::TransparentStringHash, std::equal_to<>>
        overlayRecordSpecs_;
    mutable std::vector<DeferredReplayRequest> deferredReplays_;
    mutable std::vector<std::string> appliedDeltaKeys_;

    // Deferred delta captures recorded in O(mutated decls) on live Clang calls and materialized once at flush.
    mutable bool liveLayoutsBaselineInitialized_ = false;
    mutable std::unordered_set<std::string, basic::TransparentStringHash, std::equal_to<>> seenLiveNativeLayouts_;
    mutable std::vector<PendingLiveCapture> pendingLiveCaptures_;

    mutable bool metadataLoaded_ = false;
    mutable CppHeaderIndexSessionMetadata metadata_;
    mutable std::unordered_set<std::string, basic::TransparentStringHash, std::equal_to<>> memberTemplateUsrs_;
    mutable std::unordered_map<std::string, std::string, basic::TransparentStringHash, std::equal_to<>> idMacroMap_;
    mutable std::unordered_map<std::string, std::string, basic::TransparentStringHash, std::equal_to<>> macroProvMap_;
    mutable std::unordered_map<std::string, std::string, basic::TransparentStringHash, std::equal_to<>>
        fnTemplateProvMap_;

    mutable std::shared_ptr<const std::vector<CppFunctionDeclaration>> freeFunctionsCache_;
    mutable std::shared_ptr<const std::vector<CppRecordDeclaration>> recordsCache_;
    mutable std::shared_ptr<const std::vector<CppTypeAliasDeclaration>> typeAliasesCache_;
    mutable std::shared_ptr<const std::vector<CppEnumDeclaration>> enumsCache_;
    mutable std::shared_ptr<const std::vector<CppGlobalDeclaration>> globalsCache_;
    mutable std::optional<std::vector<CppNamespaceDeclaration>> namespacesCache_;
    mutable std::optional<std::vector<CppMacroName>> macrosCache_;
    mutable std::optional<std::vector<CppTemplateName>> templatesCache_;
    mutable std::optional<std::vector<CppSourceFileContent>> depsCache_;
};
} // namespace nativesharp::interop
