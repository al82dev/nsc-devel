#include "nativesharp/Interop/IndexedCppSession.h"
#include "CppPathTokens.h"
#include "../../Basic/PhaseCounters.h"
#include "../../Basic/PhaseTraceLog.h"
#include "nativesharp/Basic/DiagnosticTrace.h"
#include "nativesharp/Basic/DiagnosticTraceScope.h"
#include "nativesharp/Interop/CppClangSessionFactory.h"

#include <utility>

namespace nativesharp::interop
{
namespace
{
// AB0 S9 (T047): "trace cpp-index-miss <operation> <key> <reason> name=<name>". The reason is one of
// "no-consultada" (the operation never looks at the cache), "ausente" (looked up, not there) or "incompleta"
// (there, but without what was asked); the plan names them that way and the final-phase audit greps for them.
void traceIndexMiss(std::string_view operation, std::string_view key, std::string_view reason,
                    std::string_view name)
{
    if (!basic::PhaseTraceLog::enabled())
    {
        return;
    }
    std::string line = "cpp-index-miss ";
    line += operation;
    line += ' ';
    line += key;
    line += ' ';
    line += reason;
    line += " name=";
    line += name;
    basic::PhaseTraceLog::record(line);
}

// AB0 S10 (T069-T072): the stored result of a deduction that may be served without Clang, or nothing.
// Only a NEGATIVE result (instantiated == false) qualifies: its consumers read `instantiated` and `diagnostics`
// alone, and a failed deduction creates nothing in the session. A positive one is not served, because the
// deduction is what creates, inside the Clang session, the specialization or the C wrapper that later snapshots
// and emission use (afterburner\reuse-identity.md, D-S10 T060). Each outcome is traced for the audit.
std::optional<CppTemplateInstantiation> servableDeduction(const CppIncrementalTemplateCache& cache,
                                                          std::string_view operation, std::string_view key,
                                                          std::string_view name)
{
    const auto cached = cache.findInstantiation(key);
    if (!cached)
    {
        traceIndexMiss(operation, key, "ausente", name);
        return std::nullopt;
    }
    if (cached->instantiated)
    {
        // Stored, but a positive result needs the session's own deduction (see above).
        traceIndexMiss(operation, key, "incompleta", name);
        return std::nullopt;
    }
    basic::PhaseCounters::add("cpp.incremental.negative-hit");
    return cached;
}
} // namespace

IndexedCppSession::IndexedCppSession(CppSessionOptions options,
                                     CppHeaderIndexReader reader,
                                     std::filesystem::path indexPath,
                                     std::optional<std::filesystem::path> pchPath,
                                     std::optional<std::filesystem::path> incrementalCachePath,
                                     basic::Sha256Digest configHash,
                                     std::shared_ptr<CppInteropSessionFactory> fallbackFactory)
    : options_(std::move(options)),
      reader_(std::move(reader)),
      indexPath_(std::move(indexPath)),
      pchPath_(std::move(pchPath)),
      incrementalCachePath_(std::move(incrementalCachePath)),
      configHash_(configHash),
      fallbackFactory_(std::move(fallbackFactory))
{
    if (!fallbackFactory_)
        fallbackFactory_ = std::make_shared<CppClangSessionFactory>();
    incrementalCache_.reset(configHash_);
    if (incrementalCachePath_ && !incrementalCachePath_->empty())
    {
        std::string loadErr;
        (void)incrementalCache_.load(*incrementalCachePath_, configHash_, loadErr);
    }
}

IndexedCppSession::~IndexedCppSession()
{
    close();
}

bool IndexedCppSession::isClangMaterialized() const noexcept
{
    std::lock_guard lock(mutex_);
    return clangSession_ != nullptr;
}

void IndexedCppSession::ensureMetadataLoadedLocked() const
{
    if (metadataLoaded_ || !reader_.isOpen()) return;
    metadataLoaded_ = true;
    if (!reader_.readSessionMetadata(metadata_)) return;
    for (const auto& usr : metadata_.recordsWithMemberTemplates)
        memberTemplateUsrs_.insert(usr);
    for (const auto& [k, v] : metadata_.identifierMacroExpansions)
        idMacroMap_.emplace(k, v);
    for (const auto& [k, v] : metadata_.macroProvenances)
        macroProvMap_.emplace(k, v);
    for (const auto& [k, v] : metadata_.functionTemplateProvenances)
        fnTemplateProvMap_.emplace(k, v);
}

void IndexedCppSession::flushIncrementalCacheLocked() const
{
    if (!incrementalCachePath_ || incrementalCachePath_->empty() || !incrementalCache_.isDirty())
        return;
    std::string saveErr;
    if (incrementalCache_.saveAtomic(*incrementalCachePath_, saveErr))
    {
        incrementalCache_.markClean();
        if (const auto id = cacheIdentity())
            CppInteropProjectCache::updateManifestIncremental(*id, incrementalCache_);
    }
}

bool IndexedCppSession::usrExistsInIndexLocked(std::string_view usr) const
{
    if (usr.empty() || !reader_.isOpen()) return false;
    return reader_.findUniqueRecordIndex(usr).has_value();
}

// AB0 S9 (T044): operation is the name of the IndexedCppSession method that needs Clang, so the audit can say
// which operation forced the slow path.
CppInteropSession* IndexedCppSession::ensureClangMaterializedLocked(std::string_view operation) const
{
    if (state_ != CppSessionState::Ready) return nullptr;
    if (clangSession_) return clangSession_.get();
    if (materializationFailed_ || !fallbackFactory_) return nullptr;

    // AB0 V1 (B2): whether the live session came up from the .pch or by reading the headers again.
    //     The two cost very different amounts of time and the counters could not tell them apart.
    bool usedPch = false;
    const basic::DiagnosticTraceScope materializeScope(basic::DiagnosticTrace::Channel::Session,
        "materialize-open " + std::string(operation));

    // Fast path: reuse <key>.pch via -include-pch with an empty virtual consumer unit so Clang
    // loads the header AST lazily from the PCH instead of re-parsing the header tree.
    std::error_code ec;
    if (pchPath_ && !pchPath_->empty() && std::filesystem::is_regular_file(*pchPath_, ec) && !ec)
    {
        CppSessionOptions pchOpts = options_;
        pchOpts.precompiledHeaderPath = *pchPath_;
        std::filesystem::path baseDir;
        if (const auto* f = std::get_if<CppFileInput>(&options_.input))
            baseDir = f->path.parent_path();
        else if (const auto* b = std::get_if<CppBufferInput>(&options_.input))
            baseDir = b->virtualPath.parent_path();
        const char* consumerName = options_.language == CppLanguageMode::C
            ? "__nsc_pch_consumer.c"
            : "__nsc_pch_consumer.cpp";
        pchOpts.input = CppBufferInput{baseDir / consumerName, ""};
        auto opened = fallbackFactory_->open(std::move(pchOpts), CppCancellationToken{});
        if (auto* sessionPtr = std::get_if<std::unique_ptr<CppInteropSession>>(&opened);
            sessionPtr && *sessionPtr)
        {
            clangSession_ = std::move(*sessionPtr);
            usedPch = true;
        }
    }

    // Fallback: open Clang directly on original options without PCH.
    if (!clangSession_)
    {
        CppSessionOptions directOpts = options_;
        directOpts.precompiledHeaderPath.reset();
        auto opened = fallbackFactory_->open(std::move(directOpts), CppCancellationToken{});
        if (auto* sessionPtr = std::get_if<std::unique_ptr<CppInteropSession>>(&opened);
            sessionPtr && *sessionPtr)
        {
            clangSession_ = std::move(*sessionPtr);
        }
    }

    if (!clangSession_)
    {
        materializationFailed_ = true;
        return nullptr;
    }

    // AB0 S0 (T017): the indexed session had to bring up a live Clang session (from the .pch or directly).
    basic::PhaseCounters::add("cpp.session.pch-materialize");
    // AB0 S9 (T046): one counter per operation, printed with the others ("cpp.materialize.by-operation.<name>").
    basic::PhaseCounters::add("cpp.materialize.by-operation." + std::string(operation));
    // AB0 S9 (T045): which session (its index key) and which operation forced it. Reached only on a real
    // materialization: the early returns above cover an already live session and a failed one.
    const auto sessionStem = indexPath_.stem().u8string();
    const std::string sessionName(reinterpret_cast<const char*>(sessionStem.data()), sessionStem.size());
    if (basic::PhaseTraceLog::enabled())
        basic::PhaseTraceLog::record("cpp-materialize " + sessionName + " " + std::string(operation));
    // AB0 V1 (B2): the same fact, written as it happens. The PhaseTraceLog line above is only printed at
    //     the end of the --time report, so a run that dies during a materialization loses it, and a
    //     materialization is one of the longest single things the compiler does.
    basic::DiagnosticTrace::write(basic::DiagnosticTrace::Channel::Session,
        "materialize " + sessionName + " for=" + std::string(operation) +
        " from=" + (usedPch ? "pch" : "headers"));

    // Advance generation and invalidate cached index-only snapshots so live Clang mutations
    // (such as newly instantiated templates) become immediately visible.
    ++baseGeneration_;
    freeFunctionsCache_.reset();
    recordsCache_.reset();
    typeAliasesCache_.reset();
    enumsCache_.reset();
    globalsCache_.reset();
    namespacesCache_.reset();
    macrosCache_.reset();
    templatesCache_.reset();
    return clangSession_.get();
}

CppInteropSession* IndexedCppSession::materializeForExternalComparison() const
{
    std::lock_guard lock(mutex_);
    return ensureClangMaterializedLocked("materializeForExternalComparison");
}

CppSessionState IndexedCppSession::state() const noexcept
{
    std::lock_guard lock(mutex_);
    return state_;
}

std::uint64_t IndexedCppSession::astGeneration() const
{
    std::lock_guard lock(mutex_);
    if (clangSession_) return baseGeneration_ + clangSession_->astGeneration();
    return baseGeneration_;
}

CppSessionOptions IndexedCppSession::optionsSnapshot() const
{
    return options_;
}

std::vector<CppSessionDiagnostic> IndexedCppSession::diagnosticsSnapshot() const
{
    std::lock_guard lock(mutex_);
    if (clangSession_) return clangSession_->diagnosticsSnapshot();
    ensureMetadataLoadedLocked();
    return metadata_.diagnostics;
}

std::optional<bool> IndexedCppSession::microsoftVolatileSemantics() const
{
    std::lock_guard lock(mutex_);
    if (state_ != CppSessionState::Ready) return std::nullopt;
    if (clangSession_) return clangSession_->microsoftVolatileSemantics();
    ensureMetadataLoadedLocked();
    return metadata_.microsoftVolatileSemantics;
}

std::optional<std::size_t> IndexedCppSession::topLevelDeclarationCount() const
{
    std::lock_guard lock(mutex_);
    if (state_ != CppSessionState::Ready) return std::nullopt;
    if (clangSession_) return clangSession_->topLevelDeclarationCount();
    ensureMetadataLoadedLocked();
    return metadata_.topLevelDeclarationCount;
}

std::shared_ptr<const std::vector<CppFunctionDeclaration>> IndexedCppSession::freeFunctionsSnapshotShared() const
{
    std::lock_guard lock(mutex_);
    if (state_ != CppSessionState::Ready) return nullptr;
    if (clangSession_) return clangSession_->freeFunctionsSnapshotShared();
    if (!freeFunctionsCache_)
        freeFunctionsCache_ = std::make_shared<const std::vector<CppFunctionDeclaration>>(reader_.readAllFreeFunctions());
    return freeFunctionsCache_;
}

std::optional<std::vector<CppFunctionDeclaration>> IndexedCppSession::freeFunctionsSnapshot() const
{
    const auto shared = freeFunctionsSnapshotShared();
    if (!shared) return std::nullopt;
    return *shared;
}

std::shared_ptr<const std::vector<CppRecordDeclaration>> IndexedCppSession::recordsSnapshotShared() const
{
    std::lock_guard lock(mutex_);
    if (state_ != CppSessionState::Ready) return nullptr;
    if (clangSession_) return clangSession_->recordsSnapshotShared();
    if (!recordsCache_)
        recordsCache_ = std::make_shared<const std::vector<CppRecordDeclaration>>(reader_.readAllRecords());
    return recordsCache_;
}

std::optional<std::vector<CppRecordDeclaration>> IndexedCppSession::recordsSnapshot() const
{
    const auto shared = recordsSnapshotShared();
    if (!shared) return std::nullopt;
    return *shared;
}

std::shared_ptr<const std::vector<CppTypeAliasDeclaration>> IndexedCppSession::typeAliasesSnapshotShared() const
{
    std::lock_guard lock(mutex_);
    if (state_ != CppSessionState::Ready) return nullptr;
    if (clangSession_) return clangSession_->typeAliasesSnapshotShared();
    if (!typeAliasesCache_)
        typeAliasesCache_ = std::make_shared<const std::vector<CppTypeAliasDeclaration>>(reader_.readAllTypeAliases());
    return typeAliasesCache_;
}

std::optional<std::vector<CppTypeAliasDeclaration>> IndexedCppSession::typeAliasesSnapshot() const
{
    const auto shared = typeAliasesSnapshotShared();
    if (!shared) return std::nullopt;
    return *shared;
}

std::shared_ptr<const std::vector<CppEnumDeclaration>> IndexedCppSession::enumsSnapshotShared() const
{
    std::lock_guard lock(mutex_);
    if (state_ != CppSessionState::Ready) return nullptr;
    if (clangSession_) return clangSession_->enumsSnapshotShared();
    if (!enumsCache_)
        enumsCache_ = std::make_shared<const std::vector<CppEnumDeclaration>>(reader_.readAllEnums());
    return enumsCache_;
}

std::optional<std::vector<CppEnumDeclaration>> IndexedCppSession::enumsSnapshot() const
{
    const auto shared = enumsSnapshotShared();
    if (!shared) return std::nullopt;
    return *shared;
}

std::shared_ptr<const std::vector<CppGlobalDeclaration>> IndexedCppSession::globalsSnapshotShared() const
{
    std::lock_guard lock(mutex_);
    if (state_ != CppSessionState::Ready) return nullptr;
    if (clangSession_) return clangSession_->globalsSnapshotShared();
    if (!globalsCache_)
        globalsCache_ = std::make_shared<const std::vector<CppGlobalDeclaration>>(reader_.readAllGlobals());
    return globalsCache_;
}

std::optional<std::vector<CppGlobalDeclaration>> IndexedCppSession::globalsSnapshot() const
{
    const auto shared = globalsSnapshotShared();
    if (!shared) return std::nullopt;
    return *shared;
}

std::optional<std::vector<CppNamespaceDeclaration>> IndexedCppSession::namespacesSnapshot() const
{
    std::lock_guard lock(mutex_);
    if (state_ != CppSessionState::Ready) return std::nullopt;
    if (clangSession_) return clangSession_->namespacesSnapshot();
    if (!namespacesCache_) namespacesCache_ = reader_.readAllNamespaces();
    return namespacesCache_;
}

std::optional<std::vector<std::filesystem::path>> IndexedCppSession::sourceFilesSnapshot() const
{
    std::lock_guard lock(mutex_);
    if (state_ != CppSessionState::Ready) return std::nullopt;
    return reader_.readSourceFiles();
}

std::optional<std::vector<CppSourceFileContent>> IndexedCppSession::sourceFileContentsSnapshot() const
{
    std::lock_guard lock(mutex_);
    if (state_ != CppSessionState::Ready) return std::nullopt;
    // AB0 I3 (T151): the consumers (.cppdeps, the index writer) receive this machine's paths.
    if (!depsCache_)
    {
        const CppPathTokens tokens = CppPathTokens::fromSessionOptions(options_);
        depsCache_ = reader_.readDependencies(&tokens);
    }
    return depsCache_;
}

std::optional<basic::Sha256Digest> IndexedCppSession::preprocessingFingerprint() const
{
    std::lock_guard lock(mutex_);
    if (state_ != CppSessionState::Ready) return std::nullopt;
    // AB0 S1 (T043): the fingerprint of the header parse is the one stored in the index. A session materialized
    // through the .pch parses an empty consumer buffer with -include-pch, so its own fingerprint describes that
    // buffer, not the headers, and would change the .cppdeps sidecar depending on when materialization happened.
    // The live session's value is used only when the index has none (an entry written without capture).
    ensureMetadataLoadedLocked();
    if (metadata_.preprocessingFingerprint) return metadata_.preprocessingFingerprint;
    if (clangSession_) return clangSession_->preprocessingFingerprint();
    return metadata_.preprocessingFingerprint;
}

std::vector<CppTemplateName> IndexedCppSession::templatesSnapshot() const
{
    std::lock_guard lock(mutex_);
    if (state_ != CppSessionState::Ready) return {};
    if (clangSession_) return clangSession_->templatesSnapshot();
    if (!templatesCache_) templatesCache_ = reader_.readAllTemplates();
    return *templatesCache_;
}

std::vector<CppMacroName> IndexedCppSession::macrosSnapshot() const
{
    std::lock_guard lock(mutex_);
    if (state_ != CppSessionState::Ready) return {};
    if (clangSession_) return clangSession_->macrosSnapshot();
    if (!macrosCache_) macrosCache_ = reader_.readAllMacros();
    return *macrosCache_;
}

bool IndexedCppSession::recordHasMemberTemplates(std::string_view usr) const
{
    std::lock_guard lock(mutex_);
    if (state_ != CppSessionState::Ready) return false;
    if (clangSession_) return clangSession_->recordHasMemberTemplates(usr);
    ensureMetadataLoadedLocked();
    return memberTemplateUsrs_.contains(usr);
}

std::vector<std::string> IndexedCppSession::memberTemplateNames() const
{
    std::lock_guard lock(mutex_);
    if (state_ != CppSessionState::Ready) return {};
    if (clangSession_) return clangSession_->memberTemplateNames();
    ensureMetadataLoadedLocked();
    return metadata_.memberTemplateNames;
}

bool IndexedCppSession::hasVariableTemplates() const
{
    std::lock_guard lock(mutex_);
    if (state_ != CppSessionState::Ready) return false;
    if (clangSession_) return clangSession_->hasVariableTemplates();
    ensureMetadataLoadedLocked();
    return metadata_.hasVariableTemplates;
}

std::optional<std::string> IndexedCppSession::identifierMacroExpansion(std::string_view name) const
{
    std::lock_guard lock(mutex_);
    if (state_ != CppSessionState::Ready) return std::nullopt;
    if (clangSession_) return clangSession_->identifierMacroExpansion(name);
    ensureMetadataLoadedLocked();
    if (const auto it = idMacroMap_.find(name); it != idMacroMap_.end())
        return it->second;
    // AB0 S9 (T049): served from the index and not found there.
    traceIndexMiss("identifierMacroExpansion", name, "ausente", name);
    return std::nullopt;
}

std::optional<std::string> IndexedCppSession::macroDefinitionProvenance(std::string_view name) const
{
    std::lock_guard lock(mutex_);
    if (state_ != CppSessionState::Ready) return std::nullopt;
    if (clangSession_) return clangSession_->macroDefinitionProvenance(name);
    ensureMetadataLoadedLocked();
    if (const auto it = macroProvMap_.find(name); it != macroProvMap_.end())
        return it->second;
    // AB0 S9 (T049): served from the index and not found there.
    traceIndexMiss("macroDefinitionProvenance", name, "ausente", name);
    return std::nullopt;
}

std::optional<std::string> IndexedCppSession::functionTemplateProvenance(std::string_view name) const
{
    std::lock_guard lock(mutex_);
    if (state_ != CppSessionState::Ready) return std::nullopt;
    if (clangSession_) return clangSession_->functionTemplateProvenance(name);
    ensureMetadataLoadedLocked();
    if (const auto it = fnTemplateProvMap_.find(name); it != fnTemplateProvMap_.end())
        return it->second;
    // AB0 S9 (T049): served from the index and not found there.
    traceIndexMiss("functionTemplateProvenance", name, "ausente", name);
    return std::nullopt;
}

std::optional<CppRecordValueOperations> IndexedCppSession::recordValueOperations(std::string_view name) const
{
    std::lock_guard lock(mutex_);
    if (state_ != CppSessionState::Ready || name.empty()) return std::nullopt;
    if (clangSession_) return clangSession_->recordValueOperations(name);
    if (const auto idx = reader_.findUniqueRecordIndex(name))
    {
        CppHeaderRecordDetail detail;
        if (reader_.readRecordDetail(*idx, detail))
            return detail.extra.valueOperations;
        // AB0 S9 (T049): the record is in the index, but its detail is unreadable or lacks this answer.
        traceIndexMiss("recordValueOperations", name, "incompleta", name);
        return std::nullopt;
    }
    // AB0 S9 (T049): no unique record of that name in the index.
    traceIndexMiss("recordValueOperations", name, "ausente", name);
    return std::nullopt;
}

std::optional<std::vector<CppImplicitLifetimeDeclaration>> IndexedCppSession::implicitLifetimeDeclarations(
    std::string_view name) const
{
    std::lock_guard lock(mutex_);
    if (state_ != CppSessionState::Ready || name.empty()) return std::nullopt;
    if (clangSession_) return clangSession_->implicitLifetimeDeclarations(name);
    if (const auto idx = reader_.findUniqueRecordIndex(name))
    {
        CppHeaderRecordDetail detail;
        if (reader_.readRecordDetail(*idx, detail))
            return detail.extra.implicitLifetimeDeclarations;
        // AB0 S9 (T049): the record is in the index, but its detail is unreadable or lacks this answer.
        traceIndexMiss("implicitLifetimeDeclarations", name, "incompleta", name);
        return std::nullopt;
    }
    // AB0 S9 (T049): no unique record of that name in the index.
    traceIndexMiss("implicitLifetimeDeclarations", name, "ausente", name);
    return std::nullopt;
}

std::optional<bool> IndexedCppSession::cRecordHasPlainReplaySyntax(std::string_view name) const
{
    std::lock_guard lock(mutex_);
    if (state_ != CppSessionState::Ready || name.empty()) return std::nullopt;
    if (clangSession_) return clangSession_->cRecordHasPlainReplaySyntax(name);
    if (const auto idx = reader_.findUniqueRecordIndex(name))
    {
        CppHeaderRecordDetail detail;
        if (reader_.readRecordDetail(*idx, detail) && detail.extra.cPlainReplaySyntax)
            return detail.extra.cPlainReplaySyntax;
        // AB0 S9 (T049): the record is in the index, but its detail is unreadable or lacks this answer.
        traceIndexMiss("cRecordHasPlainReplaySyntax", name, "incompleta", name);
        return std::nullopt;
    }
    // AB0 S9 (T049): no unique record of that name in the index.
    traceIndexMiss("cRecordHasPlainReplaySyntax", name, "ausente", name);
    return std::nullopt;
}

std::optional<bool> IndexedCppSession::cppRecordHasPlainReplaySyntax(std::string_view name) const
{
    std::lock_guard lock(mutex_);
    if (state_ != CppSessionState::Ready || name.empty()) return std::nullopt;
    if (clangSession_) return clangSession_->cppRecordHasPlainReplaySyntax(name);
    if (const auto idx = reader_.findUniqueRecordIndex(name))
    {
        CppHeaderRecordDetail detail;
        if (reader_.readRecordDetail(*idx, detail) && detail.extra.cppPlainReplaySyntax)
            return detail.extra.cppPlainReplaySyntax;
        // AB0 S9 (T049): the record is in the index, but its detail is unreadable or lacks this answer.
        traceIndexMiss("cppRecordHasPlainReplaySyntax", name, "incompleta", name);
        return std::nullopt;
    }
    // AB0 S9 (T049): no unique record of that name in the index.
    traceIndexMiss("cppRecordHasPlainReplaySyntax", name, "ausente", name);
    return std::nullopt;
}

std::optional<bool> IndexedCppSession::cRecordHasPackedReplaySyntax(std::string_view name) const
{
    std::lock_guard lock(mutex_);
    if (state_ != CppSessionState::Ready || name.empty()) return std::nullopt;
    if (clangSession_) return clangSession_->cRecordHasPackedReplaySyntax(name);
    if (const auto idx = reader_.findUniqueRecordIndex(name))
    {
        CppHeaderRecordDetail detail;
        if (reader_.readRecordDetail(*idx, detail) && detail.extra.cPackedReplaySyntax)
            return detail.extra.cPackedReplaySyntax;
        // AB0 S9 (T049): the record is in the index, but its detail is unreadable or lacks this answer.
        traceIndexMiss("cRecordHasPackedReplaySyntax", name, "incompleta", name);
        return std::nullopt;
    }
    // AB0 S9 (T049): no unique record of that name in the index.
    traceIndexMiss("cRecordHasPackedReplaySyntax", name, "ausente", name);
    return std::nullopt;
}

// --- Lazy-materialized Sema / ABI / CodeGen operations ---

std::optional<abi_plan::Plan> IndexedCppSession::cFunctionAbiPlan(
    std::string_view name, std::string_view canonicalType) const
{
    std::lock_guard lock(mutex_);
    auto* clang = ensureClangMaterializedLocked("cFunctionAbiPlan");
    return clang ? clang->cFunctionAbiPlan(name, canonicalType) : std::nullopt;
}

std::optional<abi_plan::Plan> IndexedCppSession::cFunctionPointerAbiPlan(
    std::string_view name, std::string_view canonicalType) const
{
    std::lock_guard lock(mutex_);
    auto* clang = ensureClangMaterializedLocked("cFunctionPointerAbiPlan");
    return clang ? clang->cFunctionPointerAbiPlan(name, canonicalType) : std::nullopt;
}

std::optional<abi_plan::Plan> IndexedCppSession::cppFunctionPointerAbiPlan(
    std::string_view qualifiedName, std::string_view usr, std::string_view canonicalPointerType) const
{
    std::lock_guard lock(mutex_);
    auto* clang = ensureClangMaterializedLocked("cppFunctionPointerAbiPlan");
    return clang ? clang->cppFunctionPointerAbiPlan(qualifiedName, usr, canonicalPointerType) : std::nullopt;
}

std::optional<abi_plan::VariadicCallPlan> IndexedCppSession::cVariadicCallAbiPlan(
    std::string_view name, std::string_view canonicalType, const std::vector<CppType>& promotedArgs) const
{
    std::lock_guard lock(mutex_);
    auto* clang = ensureClangMaterializedLocked("cVariadicCallAbiPlan");
    return clang ? clang->cVariadicCallAbiPlan(name, canonicalType, promotedArgs) : std::nullopt;
}

std::optional<abi_plan::VariadicCallPlan> IndexedCppSession::cVariadicFunctionPointerCallAbiPlan(
    std::string_view name, std::string_view canonicalType, const std::vector<CppType>& promotedArgs) const
{
    std::lock_guard lock(mutex_);
    auto* clang = ensureClangMaterializedLocked("cVariadicFunctionPointerCallAbiPlan");
    return clang ? clang->cVariadicFunctionPointerCallAbiPlan(name, canonicalType, promotedArgs) : std::nullopt;
}

std::optional<std::string> IndexedCppSession::emitImplicitLifetimeIR(
    std::string_view name, CppImplicitLifetimeKind kind) const
{
    std::lock_guard lock(mutex_);
    auto* clang = ensureClangMaterializedLocked("emitImplicitLifetimeIR");
    return clang ? clang->emitImplicitLifetimeIR(name, kind) : std::nullopt;
}

std::optional<std::string> IndexedCppSession::emitImplicitLifetimeIRBatch(
    std::span<const CppImplicitLifetimeIRRequest> requests) const
{
    std::lock_guard lock(mutex_);
    if (requests.empty()) return std::nullopt;
    auto* clang = ensureClangMaterializedLocked("emitImplicitLifetimeIRBatch");
    return clang ? clang->emitImplicitLifetimeIRBatch(requests) : std::nullopt;
}

std::optional<std::string> IndexedCppSession::emitCTranslationUnitIR() const
{
    std::lock_guard lock(mutex_);
    auto* clang = ensureClangMaterializedLocked("emitCTranslationUnitIR");
    return clang ? clang->emitCTranslationUnitIR() : std::nullopt;
}

std::optional<std::string> IndexedCppSession::emitCStaticInlineIR(
    const std::vector<CppCInlineIRExport>& functions,
    const std::vector<CppCInlineIRExport>& globals) const
{
    std::lock_guard lock(mutex_);
    auto* clang = ensureClangMaterializedLocked("emitCStaticInlineIR");
    return clang ? clang->emitCStaticInlineIR(functions, globals) : std::nullopt;
}

std::optional<std::string> IndexedCppSession::emitCppInlineIR(
    const std::vector<std::string>& symbols, std::vector<std::string>& emitted,
    CppDebugInformation debugInformation) const
{
    std::lock_guard lock(mutex_);
    if (symbols.empty()) { emitted.clear(); return std::nullopt; }
    auto* clang = ensureClangMaterializedLocked("emitCppInlineIR");
    if (!clang) { emitted.clear(); return std::nullopt; }
    return clang->emitCppInlineIR(symbols, emitted, debugInformation);
}

bool IndexedCppSession::emitCppInlineBitcodeChunks(
    const std::vector<std::string>& symbols, std::vector<std::string>& emitted,
    CppDebugInformation debugInformation, const CppBitcodeChunkCallback& callback,
    std::string& error, std::size_t maxSymbolsPerChunk) const
{
    std::lock_guard lock(mutex_);
    if (symbols.empty()) { emitted.clear(); error.clear(); return true; }
    auto* clang = ensureClangMaterializedLocked("emitCppInlineBitcodeChunks");
    if (!clang)
    {
        emitted.clear();
        error = "failed to materialize Clang session for inline bitcode emission";
        return false;
    }
    return clang->emitCppInlineBitcodeChunks(symbols, emitted, debugInformation, callback, error, maxSymbolsPerChunk);
}

bool IndexedCppSession::emitCppMemberThunkBitcodeChunks(
    const std::vector<std::string>& symbols, std::vector<std::string>& emitted, bool allMembers,
    const CppBitcodeChunkCallback& callback, std::string& error, std::size_t maxSymbolsPerChunk) const
{
    std::lock_guard lock(mutex_);
    if (symbols.empty() && !allMembers) { emitted.clear(); error.clear(); return true; }
    auto* clang = ensureClangMaterializedLocked("emitCppMemberThunkBitcodeChunks");
    if (!clang)
    {
        emitted.clear();
        error = "failed to materialize Clang session for member thunk bitcode emission";
        return false;
    }
    return clang->emitCppMemberThunkBitcodeChunks(symbols, emitted, allMembers, callback, error, maxSymbolsPerChunk);
}

std::vector<CppInteropSession::CppInstantiationFailure> IndexedCppSession::cppInstantiationFailures() const
{
    std::lock_guard lock(mutex_);
    return clangSession_ ? clangSession_->cppInstantiationFailures() : std::vector<CppInstantiationFailure>{};
}

std::vector<std::string> IndexedCppSession::emitCppMemberThunkIR(
    const std::vector<std::string>& symbols, std::vector<std::string>& emitted, bool allMembers) const
{
    std::lock_guard lock(mutex_);
    if (symbols.empty() && !allMembers) { emitted.clear(); return {}; }
    auto* clang = ensureClangMaterializedLocked("emitCppMemberThunkIR");
    if (!clang) { emitted.clear(); return {}; }
    return clang->emitCppMemberThunkIR(symbols, emitted, allMembers);
}

std::optional<std::string> IndexedCppSession::emitCppInterfaceAdapterIR(
    const CppInterfaceAdapterRequest& request, std::string& error) const
{
    std::lock_guard lock(mutex_);
    auto* clang = ensureClangMaterializedLocked("emitCppInterfaceAdapterIR");
    if (!clang)
    {
        error = "failed to materialize Clang session for C++ interface adapter";
        return std::nullopt;
    }
    return clang->emitCppInterfaceAdapterIR(request, error);
}

std::optional<std::vector<std::uint8_t>> IndexedCppSession::emitCppInterfaceAdapterBitcode(
    const CppInterfaceAdapterRequest& request, std::string& error) const
{
    std::lock_guard lock(mutex_);
    auto* clang = ensureClangMaterializedLocked("emitCppInterfaceAdapterBitcode");
    if (!clang)
    {
        error = "failed to materialize Clang session for C++ interface adapter bitcode";
        return std::nullopt;
    }
    return clang->emitCppInterfaceAdapterBitcode(request, error);
}

// AB0 V1 (C1): every adapter of this session in one object. The index holds no code, so the live session is
// materialized exactly as for a single adapter; the saving is in the one translation unit, not in avoiding it.
std::optional<std::vector<std::uint8_t>> IndexedCppSession::emitCppInterfaceAdapterBatchBitcode(
    std::span<const CppInterfaceAdapterRequest> requests, std::string& error) const
{
    std::lock_guard lock(mutex_);
    auto* clang = ensureClangMaterializedLocked("emitCppInterfaceAdapterBatchBitcode");
    if (!clang)
    {
        error = "failed to materialize Clang session for a batch of C++ interface adapters";
        return std::nullopt;
    }
    return clang->emitCppInterfaceAdapterBatchBitcode(requests, error);
}

std::vector<CppNativeStructLayout> IndexedCppSession::nativeStructLayoutsSnapshot() const
{
    std::lock_guard lock(mutex_);
    return clangSession_ ? clangSession_->nativeStructLayoutsSnapshot() : std::vector<CppNativeStructLayout>{};
}

bool IndexedCppSession::functionTemplateHasUnboundPack(std::string_view name, std::size_t explicitCount) const
{
    std::lock_guard lock(mutex_);
    auto* clang = ensureClangMaterializedLocked("functionTemplateHasUnboundPack");
    return clang ? clang->functionTemplateHasUnboundPack(name, explicitCount) : false;
}

std::optional<CppGlobalDeclaration> IndexedCppSession::evaluateObjectMacroConstant(std::string_view name) const
{
    std::lock_guard lock(mutex_);
    if (state_ != CppSessionState::Ready) return std::nullopt;
    // AB0 S11 (T073): a constant (or "not a constant") Clang already gave for this macro in a build of the same
    // headers (the .nscppinc identity carries the index's dependency digest, T055) is served without Clang.
    if (const auto cached = incrementalCache_.findObjectMacroConstant(name))
    {
        basic::PhaseCounters::add("cpp.incremental.macro-constant-hit");
        return *cached;
    }
    traceIndexMiss("evaluateObjectMacroConstant", name, "ausente", name);
    auto* clang = ensureClangMaterializedLocked("evaluateObjectMacroConstant");
    if (!clang) return std::nullopt;
    auto result = clang->evaluateObjectMacroConstant(name);
    incrementalCache_.recordObjectMacroConstant(std::string(name), result);
    return result;
}

std::vector<std::optional<CppGlobalDeclaration>> IndexedCppSession::evaluateObjectMacroConstantsBatch(
    std::span<const std::string> names) const
{
    std::lock_guard lock(mutex_);
    if (names.empty()) return {};
    std::vector<std::optional<CppGlobalDeclaration>> results(names.size(), std::nullopt);
    if (state_ != CppSessionState::Ready) return results;
    // AB0 S11 (T073): as evaluateObjectMacroConstant, per name; only the names not cached go to Clang, in one
    // batch and in their original order.
    std::vector<std::size_t> pending;
    std::vector<std::string> pendingNames;
    for (std::size_t i = 0; i < names.size(); ++i)
    {
        if (const auto cached = incrementalCache_.findObjectMacroConstant(names[i]))
        {
            basic::PhaseCounters::add("cpp.incremental.macro-constant-hit");
            results[i] = *cached;
            continue;
        }
        traceIndexMiss("evaluateObjectMacroConstantsBatch", names[i], "ausente", names[i]);
        pending.push_back(i);
        pendingNames.push_back(names[i]);
    }
    if (pending.empty()) return results;
    auto* clang = ensureClangMaterializedLocked("evaluateObjectMacroConstantsBatch");
    if (!clang) return results;
    auto fresh = clang->evaluateObjectMacroConstantsBatch(pendingNames);
    for (std::size_t j = 0; j < pending.size() && j < fresh.size(); ++j)
    {
        incrementalCache_.recordObjectMacroConstant(pendingNames[j], fresh[j]);
        results[pending[j]] = std::move(fresh[j]);
    }
    return results;
}

std::optional<std::pair<std::uint64_t, bool>> IndexedCppSession::evaluateIntegerConstantExpression(
    std::string_view expression) const
{
    std::lock_guard lock(mutex_);
    if (state_ != CppSessionState::Ready) return std::nullopt;
    if (const auto cached = incrementalCache_.findIntegerConstExpr(expression))
        return *cached;
    // AB0 S9 (T048): looked up in the incremental cache and not found. The key is the expression itself.
    traceIndexMiss("evaluateIntegerConstantExpression", expression, "ausente", expression);
    auto* clang = ensureClangMaterializedLocked("evaluateIntegerConstantExpression");
    if (!clang) return std::nullopt;
    auto result = clang->evaluateIntegerConstantExpression(expression);
    incrementalCache_.recordIntegerConstExpr(std::string(expression), result);
    return result;
}

std::optional<std::string> IndexedCppSession::declareVariableTemplateAccessor(std::string_view expression) const
{
    std::lock_guard lock(mutex_);
    auto* clang = ensureClangMaterializedLocked("declareVariableTemplateAccessor");
    return clang ? clang->declareVariableTemplateAccessor(expression) : std::nullopt;
}

std::optional<CppTemplateInstantiation> IndexedCppSession::instantiateTemplate(
    std::string_view name, bool isFunction, std::span<const CppTemplateArgument> arguments) const
{
    std::lock_guard lock(mutex_);
    if (state_ != CppSessionState::Ready) return std::nullopt;
    const auto key = CppIncrementalTemplateCache::makeTemplateKey("inst", name, isFunction, arguments);
    if (!clangSession_)
    {
        if (const auto cached = incrementalCache_.findInstantiation(key))
        {
            if (cached->aliasTarget.has_value() ||
                (cached->clangUsr && usrExistsInIndexLocked(*cached->clangUsr)))
                return cached;
            // AB0 S9 (T048): stored, but its USR is not in the header index, so it cannot be served.
            traceIndexMiss("instantiateTemplate", key, "incompleta", name);
        }
        else
        {
            // AB0 S9 (T048): looked up and not found.
            traceIndexMiss("instantiateTemplate", key, "ausente", name);
        }
    }
    else
    {
        // AB0 S9 (T048): with Clang already live the lookup is skipped.
        traceIndexMiss("instantiateTemplate", key, "no-consultada", name);
    }
    auto* clang = ensureClangMaterializedLocked("instantiateTemplate");
    if (!clang) return std::nullopt;
    auto result = clang->instantiateTemplate(name, isFunction, arguments);
    if (result && result->instantiated)
        incrementalCache_.recordInstantiation(key, *result);
    return result;
}

bool IndexedCppSession::instantiateRecordAliasTarget(std::string_view aliasName) const
{
    std::lock_guard lock(mutex_);
    auto* clang = ensureClangMaterializedLocked("instantiateRecordAliasTarget");
    return clang ? clang->instantiateRecordAliasTarget(aliasName) : false;
}

std::optional<CppTemplateInstantiation> IndexedCppSession::deduceClassTemplate(
    std::string_view name, std::span<const CppTemplateArgument> arguments) const
{
    std::lock_guard lock(mutex_);
    if (state_ != CppSessionState::Ready) return std::nullopt;
    const auto key = CppIncrementalTemplateCache::makeTemplateKey("ctad", name, false, arguments);
    if (!clangSession_)
    {
        if (const auto cached = incrementalCache_.findInstantiation(key))
        {
            if (cached->clangUsr && usrExistsInIndexLocked(*cached->clangUsr))
                return cached;
            // AB0 S9 (T048): stored, but its USR is not in the header index, so it cannot be served.
            traceIndexMiss("deduceClassTemplate", key, "incompleta", name);
        }
        else
        {
            // AB0 S9 (T048): looked up and not found.
            traceIndexMiss("deduceClassTemplate", key, "ausente", name);
        }
    }
    else
    {
        // AB0 S9 (T048): with Clang already live the lookup is skipped.
        traceIndexMiss("deduceClassTemplate", key, "no-consultada", name);
    }
    auto* clang = ensureClangMaterializedLocked("deduceClassTemplate");
    if (!clang) return std::nullopt;
    auto result = clang->deduceClassTemplate(name, arguments);
    if (result && result->instantiated)
        incrementalCache_.recordInstantiation(key, *result);
    return result;
}

std::optional<CppRecordSpecialization> IndexedCppSession::describeRecordSpecialization(std::string_view usr) const
{
    std::lock_guard lock(mutex_);
    auto* clang = ensureClangMaterializedLocked("describeRecordSpecialization");
    return clang ? clang->describeRecordSpecialization(usr) : std::nullopt;
}

std::optional<CppTemplateInstantiation> IndexedCppSession::deduceFunctionTemplateCall(
    std::string_view name, std::span<const CppTemplateArgument> arguments) const
{
    std::lock_guard lock(mutex_);
    if (state_ != CppSessionState::Ready) return std::nullopt;
    // AB0 S10 (T069): the key is built before Clang and the cache is consulted first (the T047 trace
    // "no-consultada" is replaced by the outcome of the lookup). Only a stored negative result is served.
    const auto key = CppIncrementalTemplateCache::makeTemplateKey("fn", name, true, arguments);
    if (auto served = servableDeduction(incrementalCache_, "deduceFunctionTemplateCall", key, name))
        return served;
    auto* clang = ensureClangMaterializedLocked("deduceFunctionTemplateCall");
    if (!clang) return std::nullopt;
    auto result = clang->deduceFunctionTemplateCall(name, arguments);
    // AB0 S10 (T069): negative results are recorded too, so a later build can serve them.
    if (result)
        incrementalCache_.recordInstantiation(key, *result);
    return result;
}

std::optional<CppTemplateInstantiation> IndexedCppSession::deduceFunctionTemplateCallWithExplicit(
    std::string_view name, std::span<const CppTemplateArgument> arguments,
    std::span<const CppTemplateArgument> explicitArguments) const
{
    std::lock_guard lock(mutex_);
    if (state_ != CppSessionState::Ready) return std::nullopt;
    // AB0 S10 (T070): as in deduceFunctionTemplateCall (T069): consult first, serve only a stored negative result.
    const auto key = CppIncrementalTemplateCache::makeTemplateKey("fn-exp", name, true, arguments, explicitArguments);
    if (auto served = servableDeduction(incrementalCache_, "deduceFunctionTemplateCallWithExplicit", key, name))
        return served;
    auto* clang = ensureClangMaterializedLocked("deduceFunctionTemplateCallWithExplicit");
    if (!clang) return std::nullopt;
    auto result = clang->deduceFunctionTemplateCallWithExplicit(name, arguments, explicitArguments);
    // AB0 S10 (T070): negative results are recorded too.
    if (result)
        incrementalCache_.recordInstantiation(key, *result);
    return result;
}

std::optional<CppTemplateInstantiation> IndexedCppSession::deduceFunctionMacroCall(
    std::string_view name, std::span<const CppTemplateArgument> arguments,
    const CppMacroCallSite& site) const
{
    std::lock_guard lock(mutex_);
    if (state_ != CppSessionState::Ready) return std::nullopt;
    // AB0 S10 (T071): consult first, serve only a stored negative result. A location-sensitive macro (T058) is
    // never served positive (no positive is); its negative results come from the macro's shape (it names the
    // enclosing function, the call has no location, the argument count, # or ## on variable arguments, the type
    // of the expansion), none of which depends on the value __DATE__, __TIME__ or __COUNTER__ would take.
    const auto key = CppIncrementalTemplateCache::makeTemplateKey("macro", name, true, arguments, {}, &site);
    if (auto served = servableDeduction(incrementalCache_, "deduceFunctionMacroCall", key, name))
        return served;
    auto* clang = ensureClangMaterializedLocked("deduceFunctionMacroCall");
    if (!clang) return std::nullopt;
    auto result = clang->deduceFunctionMacroCall(name, arguments, site);
    // AB0 S10 (T071): negative results are recorded too.
    if (result)
        incrementalCache_.recordInstantiation(key, *result);
    return result;
}

std::vector<std::optional<CppTemplateInstantiation>> IndexedCppSession::deduceFunctionMacroCallsBatch(
    std::span<const CppMacroCallRequest> requests) const
{
    std::lock_guard lock(mutex_);
    if (requests.empty()) return {};
    std::vector<std::optional<CppTemplateInstantiation>> results(requests.size(), std::nullopt);
    if (state_ != CppSessionState::Ready) return results;
    // AB0 S10 (T072): each element is looked up first, as in deduceFunctionMacroCall (T071); only stored negative
    // results are served, and only the elements left over go to Clang, in one batch and in their original order.
    std::vector<std::string> keys;
    std::vector<std::size_t> pending;
    std::vector<CppMacroCallRequest> pendingRequests;
    keys.reserve(requests.size());
    for (std::size_t i = 0; i < requests.size(); ++i)
    {
        keys.push_back(CppIncrementalTemplateCache::makeTemplateKey(
            "macro", requests[i].name, true, requests[i].arguments, {}, &requests[i].site));
        if (auto served = servableDeduction(incrementalCache_, "deduceFunctionMacroCallsBatch", keys.back(),
                                            requests[i].name))
        {
            results[i] = std::move(served);
            continue;
        }
        pending.push_back(i);
        pendingRequests.push_back(requests[i]);
    }
    if (pending.empty()) return results;
    auto* clang = ensureClangMaterializedLocked("deduceFunctionMacroCallsBatch");
    if (!clang) return results;
    auto fresh = clang->deduceFunctionMacroCallsBatch(pendingRequests);
    for (std::size_t j = 0; j < pending.size() && j < fresh.size(); ++j)
    {
        const std::size_t i = pending[j];
        // AB0 S10 (T072): negative results are recorded too.
        if (fresh[j])
            incrementalCache_.recordInstantiation(keys[i], *fresh[j]);
        results[i] = std::move(fresh[j]);
    }
    return results;
}

namespace
{
// AB0 T192: why a record comparison could not be answered from the index and went to Clang.
constexpr std::string_view kRecordCompareIncomplete = "incomplete";
constexpr std::string_view kRecordCompareNoProvenance = "no-provenance";
constexpr std::string_view kRecordCompareOtherNotIndexed = "other-not-indexed";
constexpr std::string_view kRecordCompareUnreadableDetail = "unreadable-detail";
// Not in the item's list: the comparison needs Clang although both sides read (same ODR hash, size and alignment
// but different provenance), or this session already holds a live Clang session.
constexpr std::string_view kRecordCompareProvenanceDiffers = "provenance-differs";
constexpr std::string_view kRecordCompareAlreadyLive = "already-live";

// AB0 T189-T191: the index answer for two complete records that both carry an ODR hash and a provenance.
std::optional<bool> compareIndexedRecords(const CppRecordDeclaration& self, const CppRecordDeclaration& other,
                                          std::string_view& reason)
{
    if (!other.complete)
    {
        reason = kRecordCompareIncomplete;
        return std::nullopt;
    }
    if (!other.odrHash || !other.sourceProvenance)
    {
        reason = kRecordCompareNoProvenance;
        return std::nullopt;
    }
    // T189: a different ODR hash means a different definition; Clang is not asked.
    if (*other.odrHash != *self.odrHash) return false;
    // T190: the same ODR hash with a different size or alignment is still a different record.
    if (other.sizeBits != self.sizeBits || other.alignmentBits != self.alignmentBits) return false;
    if (other.sourceProvenance == self.sourceProvenance) return true;
    reason = kRecordCompareProvenanceDiffers;
    return std::nullopt;
}
}

std::optional<bool> IndexedCppSession::compareRecordFromIndex(
    const CppInteropSession& other, std::string_view name, std::string_view& reason) const
{
    reason = kRecordCompareUnreadableDetail;
    std::optional<CppHeaderRecordDetail> selfDetail;
    {
        std::lock_guard lock(mutex_);
        if (state_ != CppSessionState::Ready) return std::nullopt;
        if (clangSession_)
        {
            reason = kRecordCompareAlreadyLive;
            return std::nullopt;
        }
        const auto idx = reader_.findUniqueRecordIndex(name);
        if (!idx) return std::nullopt;
        CppHeaderRecordDetail detail;
        if (!reader_.readRecordDetail(*idx, detail)) return std::nullopt;
        selfDetail = std::move(detail);
    }
    if (!selfDetail->record.complete)
    {
        reason = kRecordCompareIncomplete;
        return std::nullopt;
    }
    if (!selfDetail->record.odrHash || !selfDetail->record.sourceProvenance)
    {
        reason = kRecordCompareNoProvenance;
        return std::nullopt;
    }

    std::optional<bool> answer;
    bool otherRead = false;
    if (const auto* otherIndexed = dynamic_cast<const IndexedCppSession*>(&other))
    {
        // The self lock is released above: the two sessions are never locked together.
        std::lock_guard otherLock(otherIndexed->mutex_);
        if (otherIndexed->state_ == CppSessionState::Ready && !otherIndexed->clangSession_)
        {
            if (const auto otherIdx = otherIndexed->reader_.findUniqueRecordIndex(name))
            {
                CppHeaderRecordDetail otherDetail;
                if (otherIndexed->reader_.readRecordDetail(*otherIdx, otherDetail))
                {
                    otherRead = true;
                    answer = compareIndexedRecords(selfDetail->record, otherDetail.record, reason);
                }
            }
        }
    }
    if (!otherRead)
    {
        // T191: the other side is not an index (or already materialized): its records snapshot, which a live
        // ClangSession keeps shared, before materializing this session.
        const auto snapshot = other.recordsSnapshotShared();
        const CppRecordDeclaration* match = nullptr;
        std::size_t matches = 0;
        if (snapshot)
            for (const auto& record : *snapshot)
                if (record.qualifiedName == name)
                {
                    match = &record;
                    ++matches;
                }
        if (matches != 1)
        {
            reason = kRecordCompareOtherNotIndexed;
            return std::nullopt;
        }
        answer = compareIndexedRecords(selfDetail->record, *match, reason);
    }
    // T192: one count per comparison answered without Clang.
    if (answer) basic::PhaseCounters::add("cpp.record-compare.index-hit");
    if (basic::DiagnosticTrace::enabled(basic::DiagnosticTrace::Channel::Compare))
        basic::DiagnosticTrace::write(basic::DiagnosticTrace::Channel::Compare,
            "index " + std::string(name) + " answer=" +
            (answer ? (*answer ? "equal" : "different") : "none") +
            (reason.empty() ? std::string() : " reason=" + std::string(reason)));
    return answer;
}

// AB0 IA1: from the index while Clang is not materialized; once it is, the live AST answers.
std::optional<bool> IndexedCppSession::declaresRecordUsr(std::string_view usr) const
{
    std::lock_guard lock(mutex_);
    if (state_ != CppSessionState::Ready || usr.empty()) return std::nullopt;
    if (clangSession_) return clangSession_->declaresRecordUsr(usr);
    if (!reader_.isOpen()) return std::nullopt;
    return usrExistsInIndexLocked(usr);
}

std::optional<bool> IndexedCppSession::structurallyEquivalentRecordFromIndex(
    const CppInteropSession& other, std::string_view name) const
{
    if (&other == this) return true;
    std::string_view reason;
    return compareRecordFromIndex(other, name, reason);
}

std::optional<bool> IndexedCppSession::structurallyEquivalentRecord(
    const CppInteropSession& other, std::string_view name) const
{
    if (&other == this) return true;

    // AB0 T189-T191: the index answers first (equal, and now also different); Clang only when it cannot.
    std::string_view reason;
    if (const auto answer = compareRecordFromIndex(other, name, reason)) return answer;
    // AB0 T192: every comparison that falls to Clang, with its reason.
    if (reason == kRecordCompareAlreadyLive)
    {
        basic::PhaseCounters::add("cpp.record-compare.live");
    }
    else
    {
        basic::PhaseCounters::add("cpp.record-compare.materialize");
        basic::PhaseCounters::add(std::string("cpp.record-compare.materialize.") + std::string(reason));
    }

    CppInteropSession* selfClang = nullptr;
    {
        std::lock_guard lock(mutex_);
        selfClang = ensureClangMaterializedLocked("structurallyEquivalentRecord");
    }
    if (!selfClang) return std::nullopt;

    const CppInteropSession* otherTarget = &other;
    if (const auto* otherIndexed = dynamic_cast<const IndexedCppSession*>(&other))
    {
        auto* otherClang = otherIndexed->materializeForExternalComparison();
        if (!otherClang) return std::nullopt;
        otherTarget = otherClang;
    }
    return selfClang->structurallyEquivalentRecord(*otherTarget, name);
}

std::optional<std::string> IndexedCppSession::preprocessedSourceWithMacros() const
{
    std::lock_guard lock(mutex_);
    auto* clang = ensureClangMaterializedLocked("preprocessedSourceWithMacros");
    return clang ? clang->preprocessedSourceWithMacros() : std::nullopt;
}

void IndexedCppSession::releaseAst()
{
    std::lock_guard lock(mutex_);
    flushIncrementalCacheLocked();
    if (clangSession_) clangSession_->releaseAst();
}

CppSessionCloseResult IndexedCppSession::close()
{
    std::lock_guard lock(mutex_);
    if (state_ == CppSessionState::Closed) return {};
    state_ = CppSessionState::Closing;
    flushIncrementalCacheLocked();
    CppSessionCloseResult result;
    if (clangSession_)
    {
        result = clangSession_->close();
        clangSession_.reset();
    }
    reader_.close();
    freeFunctionsCache_.reset();
    recordsCache_.reset();
    typeAliasesCache_.reset();
    enumsCache_.reset();
    globalsCache_.reset();
    namespacesCache_.reset();
    macrosCache_.reset();
    templatesCache_.reset();
    depsCache_.reset();
    state_ = CppSessionState::Closed;
    return result;
}
}
