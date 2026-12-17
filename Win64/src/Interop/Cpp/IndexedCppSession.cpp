#include "nativesharp/Interop/IndexedCppSession.h"
#include "CppPathTokens.h"
#include "../../Basic/PhaseCounters.h"
#include "../../Basic/PhaseTraceLog.h"
#include "nativesharp/Basic/DiagnosticTrace.h"
#include "nativesharp/Basic/DiagnosticTraceScope.h"
#include "nativesharp/Interop/CppClangSessionFactory.h"

#include <algorithm>
#include <utility>

namespace nativesharp::interop
{
namespace
{
// AB0 S9 (T047): "trace cpp-index-miss <operation> <key> <reason> name=<name>". The reason is one of
// "no-consultada" (the operation never looks at the cache), "ausente" (looked up, not there) or "incompleta"
// (there, but without what was asked); the plan names them that way and the final-phase audit greps for them.
void traceIndexMiss(std::string_view operation, std::string_view key, std::string_view reason, std::string_view name)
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

std::string recordIdentityKey(const CppRecordDeclaration& r)
{
    if (r.clangUsr && !r.clangUsr->empty())
    {
        return *r.clangUsr;
    }
    return r.qualifiedName;
}

std::string functionIdentityKey(const CppFunctionDeclaration& fn)
{
    std::string k;
    k.reserve(fn.qualifiedName.size() + fn.canonicalFunctionType.size() + 64);
    k += fn.qualifiedName;
    k.push_back('|');
    k += fn.canonicalFunctionType;
    k.push_back('|');
    if (fn.externalSymbol)
    {
        k += *fn.externalSymbol;
    }
    k.push_back('|');
    k += fn.cMacroWrapper;
    k.push_back('|');
    if (fn.clangUsr)
    {
        k += *fn.clangUsr;
    }
    return k;
}

std::string nativeLayoutNameKey(const CppNativeStructLayout& l)
{
    std::string k = l.moduleName;
    for (const auto& seg : l.namespaceSegments)
    {
        k += "::";
        k += seg;
    }
    k += "::" + l.name;
    return k;
}

std::string nativeLayoutIdentityKey(const CppNativeStructLayout& l)
{
    std::string k = nativeLayoutNameKey(l);
    k += "|" + std::to_string(l.sizeBytes) + "|" + std::to_string(l.alignmentBytes);
    for (const auto off : l.fieldOffsets)
    {
        k += "," + std::to_string(off);
    }
    k += "|M";
    for (const auto& [mName, pCount, mSym, fileId, offset] : l.methodSymbols)
    {
        k += ";" + mName + ":" + std::to_string(pCount) + "=" + mSym + ":" + std::to_string(fileId) + ":" +
             std::to_string(offset);
    }
    return k;
}
} // namespace

IndexedCppSession::IndexedCppSession(CppSessionOptions options, CppHeaderIndexReader reader,
                                     std::filesystem::path indexPath, std::optional<std::filesystem::path> pchPath,
                                     std::optional<std::filesystem::path> incrementalCachePath,
                                     basic::Sha256Digest configHash,
                                     std::shared_ptr<CppInteropSessionFactory> fallbackFactory)
    : options_(std::move(options)), reader_(std::move(reader)), indexPath_(std::move(indexPath)),
      pchPath_(std::move(pchPath)), incrementalCachePath_(std::move(incrementalCachePath)), configHash_(configHash),
      fallbackFactory_(std::move(fallbackFactory))
{
    if (!fallbackFactory_)
    {
        fallbackFactory_ = std::make_shared<CppClangSessionFactory>();
    }
    incrementalCache_.reset(configHash_);
    if (incrementalCachePath_ && !incrementalCachePath_->empty())
    {
        std::string loadErr;
        (void)incrementalCache_.load(*incrementalCachePath_, configHash_, loadErr);
    }
}

IndexedCppSession::IndexedCppSession(CppSessionOptions options, std::unique_ptr<CppInteropSession> liveSession,
                                     std::filesystem::path indexPath,
                                     std::optional<std::filesystem::path> incrementalCachePath,
                                     basic::Sha256Digest configHash)
    : options_(std::move(options)), indexPath_(std::move(indexPath)),
      incrementalCachePath_(std::move(incrementalCachePath)), configHash_(configHash),
      clangSession_(std::move(liveSession))
{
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

std::string IndexedCppSession::activeSpecializationDigest() const
{
    std::lock_guard lock(mutex_);
    if (appliedDeltaKeys_.empty())
    {
        return {};
    }
    std::vector<std::string_view> sorted;
    sorted.reserve(appliedDeltaKeys_.size());
    for (const auto& k : appliedDeltaKeys_)
    {
        sorted.push_back(k);
    }
    std::sort(sorted.begin(), sorted.end());
    sorted.erase(std::unique(sorted.begin(), sorted.end()), sorted.end());
    std::vector<std::uint8_t> bytes;
    bytes.reserve(sorted.size() * 68 + 32);
    for (const auto k : sorted)
    {
        bytes.insert(bytes.end(), k.begin(), k.end());
        bytes.push_back('\n');
    }
    return basic::sha256Hex(basic::sha256(bytes));
}

std::vector<CppNativeStructLayout>
IndexedCppSession::captureNewNativeLayoutsLocked(const CppInteropSession& clang,
                                                 const CppTemplateInstantiation* inst) const
{
    if (!liveLayoutsBaselineInitialized_)
    {
        liveLayoutsBaselineInitialized_ = true;
        for (const auto& l : clang.nativeStructLayoutsSnapshot())
        {
            seenLiveNativeLayouts_.insert(nativeLayoutIdentityKey(l));
        }
    }
    std::vector<CppNativeStructLayout> result;
    for (const auto& l : clang.nativeStructLayoutsSnapshot())
    {
        const std::string key = nativeLayoutIdentityKey(l);
        if (seenLiveNativeLayouts_.insert(key).second)
        {
            result.push_back(l);
        }
    }
    if (inst)
    {
        for (const auto& l : inst->nativeLayouts)
        {
            const std::string key = nativeLayoutIdentityKey(l);
            const bool already = std::any_of(result.begin(), result.end(),
                                             [&](const auto& existing)
                                             {
                                                 return nativeLayoutIdentityKey(existing) == key;
                                             });
            if (!already)
            {
                seenLiveNativeLayouts_.insert(key);
                result.push_back(l);
            }
        }
    }
    return result;
}

void IndexedCppSession::recordPendingLiveCaptureLocked(std::string key, bool captureRecords, bool captureFunctions,
                                                       const CppInteropSession& clang,
                                                       const CppTemplateInstantiation* inst,
                                                       std::string_view requestName, MutationRecord mutation) const
{
    PendingLiveCapture entry;
    entry.key = std::move(key);
    entry.captureRecords = captureRecords;
    entry.captureFunctions = captureFunctions;
    if (inst)
    {
        entry.inst = *inst;
    }
    entry.requestName = std::string(requestName);
    entry.mutation = std::move(mutation);
    entry.newLayouts = captureNewNativeLayoutsLocked(clang, inst);
    pendingLiveCaptures_.push_back(std::move(entry));
}

void IndexedCppSession::materializePendingLiveCapturesLocked() const
{
    if (pendingLiveCaptures_.empty() || !clangSession_)
    {
        return;
    }
    auto pending = std::move(pendingLiveCaptures_);
    pendingLiveCaptures_.clear();

    bool needRecords = false;
    bool needFunctions = false;
    for (const auto& item : pending)
    {
        if (item.captureRecords || !item.mutation.recordUsrs.empty())
        {
            needRecords = true;
        }
        if (item.captureFunctions || !item.mutation.functionUsrs.empty() || !item.mutation.macroWrappers.empty())
        {
            needFunctions = true;
        }
    }

    const auto records = needRecords ? clangSession_->recordsSnapshotShared() : nullptr;
    const auto functions = needFunctions ? clangSession_->freeFunctionsSnapshotShared() : nullptr;
    const auto typeAliases = needRecords ? clangSession_->typeAliasesSnapshotShared() : nullptr;

    // Build O(N) lookup indices once for all pending captures in this session.
    std::unordered_map<std::string_view, const CppRecordDeclaration*, basic::TransparentStringHash, std::equal_to<>>
        recordByUsr;
    if (records)
    {
        recordByUsr.reserve(records->size() * 2 + 16);
        for (const auto& r : *records)
        {
            if (r.clangUsr && !r.clangUsr->empty())
            {
                recordByUsr.emplace(*r.clangUsr, &r);
            }
        }
    }
    std::unordered_map<std::string_view, std::vector<const CppTypeAliasDeclaration*>, basic::TransparentStringHash,
                       std::equal_to<>>
        aliasesByOwnerPrefix;
    if (typeAliases)
    {
        aliasesByOwnerPrefix.reserve(typeAliases->size() + 16);
        for (const auto& alias : *typeAliases)
        {
            const std::string_view qn = alias.qualifiedName;
            const auto sep = qn.rfind("::");
            if (sep != std::string_view::npos && sep > 0)
            {
                aliasesByOwnerPrefix[qn.substr(0, sep)].push_back(&alias);
            }
        }
    }

    std::unordered_map<std::string_view, std::vector<const CppFunctionDeclaration*>, basic::TransparentStringHash,
                       std::equal_to<>>
        funcsByUsr;
    std::unordered_map<std::string_view, std::vector<const CppFunctionDeclaration*>, basic::TransparentStringHash,
                       std::equal_to<>>
        funcsByBaseUsr;
    std::unordered_map<std::string_view, std::vector<const CppFunctionDeclaration*>, basic::TransparentStringHash,
                       std::equal_to<>>
        funcsByMacroWrapper;
    std::unordered_map<std::string_view, std::vector<const CppFunctionDeclaration*>, basic::TransparentStringHash,
                       std::equal_to<>>
        specialFuncsByName;
    std::unordered_map<std::string_view, std::vector<const CppFunctionDeclaration*>, basic::TransparentStringHash,
                       std::equal_to<>>
        memberFuncsByRecordUsr;
    if (functions)
    {
        funcsByUsr.reserve(functions->size() * 2 + 16);
        funcsByBaseUsr.reserve(functions->size() * 2 + 16);
        for (const auto& fn : *functions)
        {
            if (fn.clangUsr && !fn.clangUsr->empty())
            {
                const std::string_view usr = *fn.clangUsr;
                funcsByUsr[usr].push_back(&fn);
                if (const auto hashPos = usr.find('#'); hashPos != std::string_view::npos)
                {
                    funcsByBaseUsr[usr.substr(0, hashPos)].push_back(&fn);
                }
            }
            if (!fn.cMacroWrapper.empty())
            {
                funcsByMacroWrapper[fn.cMacroWrapper].push_back(&fn);
            }
            if (fn.templateSpecialization || fn.cppMemberTemplate || !fn.cMacroWrapper.empty())
            {
                if (!fn.name.empty())
                {
                    specialFuncsByName[fn.name].push_back(&fn);
                }
                if (!fn.qualifiedName.empty() && fn.qualifiedName != fn.name)
                {
                    specialFuncsByName[fn.qualifiedName].push_back(&fn);
                }
            }
            if (fn.cppMemberTemplateOwnerUsr && !fn.cppMemberTemplateOwnerUsr->empty())
            {
                memberFuncsByRecordUsr[*fn.cppMemberTemplateOwnerUsr].push_back(&fn);
            }
            else if (!fn.parameters.empty() && fn.parameters[0].name == "self" && fn.parameters[0].type.element &&
                     fn.parameters[0].type.element->recordIdentity &&
                     fn.parameters[0].type.element->recordIdentity->clangUsr &&
                     !fn.parameters[0].type.element->recordIdentity->clangUsr->empty())
            {
                memberFuncsByRecordUsr[*fn.parameters[0].type.element->recordIdentity->clangUsr].push_back(&fn);
            }
        }
    }

    // Deduplicate per-record extra and specialization queries across all pending captures.
    std::unordered_map<std::string, CppHeaderIndexRecordExtra, basic::TransparentStringHash, std::equal_to<>>
        extraByRecordKey;
    std::unordered_map<std::string, std::optional<CppRecordSpecialization>, basic::TransparentStringHash,
                       std::equal_to<>>
        specByUsr;

    const auto getExtra = [&](const CppRecordDeclaration& r) -> const CppHeaderIndexRecordExtra&
    {
        const std::string rKey = recordIdentityKey(r);
        if (const auto it = extraByRecordKey.find(rKey); it != extraByRecordKey.end())
        {
            return it->second;
        }
        CppHeaderIndexRecordExtra extra;
        extra.valueOperations = clangSession_->recordValueOperations(r.qualifiedName);
        extra.implicitLifetimeDeclarations = clangSession_->implicitLifetimeDeclarations(r.qualifiedName);
        extra.cPlainReplaySyntax = clangSession_->cRecordHasPlainReplaySyntax(r.qualifiedName);
        extra.cppPlainReplaySyntax = clangSession_->cppRecordHasPlainReplaySyntax(r.qualifiedName);
        extra.cPackedReplaySyntax = clangSession_->cRecordHasPackedReplaySyntax(r.qualifiedName);
        if (r.clangUsr && !r.clangUsr->empty())
        {
            extra.hasMemberTemplates = clangSession_->recordHasMemberTemplates(*r.clangUsr);
        }
        return extraByRecordKey.emplace(rKey, std::move(extra)).first->second;
    };

    const auto getSpec = [&](std::string_view usr) -> const std::optional<CppRecordSpecialization>&
    {
        if (const auto it = specByUsr.find(usr); it != specByUsr.end())
        {
            return it->second;
        }
        auto desc = clangSession_->describeRecordSpecialization(usr);
        if (desc)
        {
            incrementalCache_.recordRecordSpecialization(std::string(usr), desc);
        }
        return specByUsr.emplace(std::string(usr), std::move(desc)).first->second;
    };

    for (auto& item : pending)
    {
        CppIncrementalTemplateCache::InstantiationDelta delta;
        std::unordered_set<std::string, basic::TransparentStringHash, std::equal_to<>> addedRecKeys;
        std::unordered_set<std::string, basic::TransparentStringHash, std::equal_to<>> addedFnKeys;
        std::unordered_set<std::string, basic::TransparentStringHash, std::equal_to<>> addedAliasKeys;
        std::unordered_set<std::string, basic::TransparentStringHash, std::equal_to<>> addedSpecUsrs;

        const auto addFunction = [&](const CppFunctionDeclaration& fn)
        {
            if (addedFnKeys.insert(functionIdentityKey(fn)).second)
            {
                delta.freeFunctions.push_back(fn);
            }
        };
        const auto addNestedAliasesForOwner = [&](std::string_view ownerName)
        {
            if (ownerName.empty())
            {
                return;
            }
            const auto it = aliasesByOwnerPrefix.find(ownerName);
            if (it == aliasesByOwnerPrefix.end())
            {
                return;
            }
            for (const auto* alias : it->second)
            {
                if (addedAliasKeys.insert(alias->qualifiedName).second)
                {
                    delta.typeAliases.push_back(*alias);
                }
            }
        };

        const auto addRecordByUsr = [&](std::string_view usr)
        {
            if (usr.empty())
            {
                return;
            }
            const auto it = recordByUsr.find(usr);
            if (it == recordByUsr.end())
            {
                return;
            }
            const CppRecordDeclaration& r = *it->second;
            if (!addedRecKeys.insert(recordIdentityKey(r)).second)
            {
                return;
            }
            delta.records.push_back(r);
            delta.recordExtras.push_back(getExtra(r));
            addNestedAliasesForOwner(r.qualifiedName);
            if (!r.name.empty())
            {
                std::string nativeQualified;
                for (const auto& seg : r.namespaceSegments)
                {
                    if (!nativeQualified.empty())
                    {
                        nativeQualified += "::";
                    }
                    nativeQualified += seg;
                }
                for (const auto& enc : r.containingRecords)
                {
                    if (!nativeQualified.empty())
                    {
                        nativeQualified += "::";
                    }
                    nativeQualified += enc;
                }
                if (!nativeQualified.empty())
                {
                    nativeQualified += "::";
                }
                nativeQualified += r.name;
                if (nativeQualified != r.qualifiedName)
                {
                    addNestedAliasesForOwner(nativeQualified);
                }
            }
            if (r.clangUsr && !r.clangUsr->empty())
            {
                if (const auto& desc = getSpec(*r.clangUsr); desc && addedSpecUsrs.insert(*r.clangUsr).second)
                {
                    delta.recordSpecializations.emplace_back(*r.clangUsr, *desc);
                }
                if (item.captureFunctions)
                {
                    if (const auto mfIt = memberFuncsByRecordUsr.find(*r.clangUsr);
                        mfIt != memberFuncsByRecordUsr.end())
                    {
                        for (const auto* fn : mfIt->second)
                        {
                            addFunction(*fn);
                        }
                    }
                }
            }
        };

        if (item.captureRecords || !item.mutation.recordUsrs.empty())
        {
            for (const auto& usr : item.mutation.recordUsrs)
            {
                addRecordByUsr(usr);
            }
            if (item.inst && item.inst->clangUsr && !item.inst->clangUsr->empty())
            {
                addRecordByUsr(*item.inst->clangUsr);
            }
            if (item.captureRecords)
            {
                addNestedAliasesForOwner(item.requestName);
                if (item.inst && !item.inst->name.empty())
                {
                    addNestedAliasesForOwner(item.inst->name);
                }
            }
        }

        if (item.captureFunctions || !item.mutation.functionUsrs.empty() || !item.mutation.macroWrappers.empty())
        {
            const auto addFuncsByUsr = [&](std::string_view usr)
            {
                if (usr.empty())
                {
                    return;
                }
                if (const auto it = funcsByUsr.find(usr); it != funcsByUsr.end())
                {
                    for (const auto* fn : it->second)
                    {
                        addFunction(*fn);
                    }
                }
                if (const auto it = funcsByBaseUsr.find(usr); it != funcsByBaseUsr.end())
                {
                    for (const auto* fn : it->second)
                    {
                        addFunction(*fn);
                    }
                }
            };
            for (const auto& usr : item.mutation.functionUsrs)
            {
                addFuncsByUsr(usr);
            }
            if (item.inst && item.inst->clangUsr && !item.inst->clangUsr->empty())
            {
                addFuncsByUsr(*item.inst->clangUsr);
            }
            for (const auto& wrapper : item.mutation.macroWrappers)
            {
                if (const auto it = funcsByMacroWrapper.find(wrapper); it != funcsByMacroWrapper.end())
                {
                    for (const auto* fn : it->second)
                    {
                        addFunction(*fn);
                    }
                }
            }
            if (item.inst && !item.inst->cMacroWrapper.empty())
            {
                if (const auto it = funcsByMacroWrapper.find(item.inst->cMacroWrapper); it != funcsByMacroWrapper.end())
                {
                    for (const auto* fn : it->second)
                    {
                        addFunction(*fn);
                    }
                }
            }
            if (item.captureFunctions && item.inst && item.inst->instantiated)
            {
                const std::string_view lookupName =
                    !item.inst->name.empty() ? std::string_view(item.inst->name) : std::string_view(item.requestName);
                const bool captured = std::any_of(delta.freeFunctions.begin(), delta.freeFunctions.end(),
                                                  [&](const CppFunctionDeclaration& fn)
                                                  {
                                                      return !item.inst->cMacroWrapper.empty()
                                                                 ? fn.cMacroWrapper == item.inst->cMacroWrapper
                                                                 : fn.name == lookupName;
                                                  });
                if (!lookupName.empty() && !captured)
                {
                    if (const auto it = specialFuncsByName.find(lookupName); it != specialFuncsByName.end())
                    {
                        for (const auto* fn : it->second)
                        {
                            if (!item.inst->cMacroWrapper.empty())
                            {
                                if (fn->cMacroWrapper == item.inst->cMacroWrapper)
                                {
                                    addFunction(*fn);
                                }
                            }
                            else
                            {
                                addFunction(*fn);
                            }
                        }
                    }
                }
            }
        }

        delta.nativeStructLayouts = std::move(item.newLayouts);
        if (item.inst && item.inst->clangUsr && !item.inst->clangUsr->empty() &&
            !addedSpecUsrs.contains(*item.inst->clangUsr))
        {
            if (const auto& desc = getSpec(*item.inst->clangUsr))
            {
                delta.recordSpecializations.emplace_back(*item.inst->clangUsr, *desc);
            }
        }
        incrementalCache_.recordInstantiationDelta(item.key, std::move(delta));
    }
}

void IndexedCppSession::applyOverlayDeltaLocked(std::string_view key,
                                                const CppIncrementalTemplateCache::InstantiationDelta& delta) const
{
    bool changed = false;
    for (std::size_t i = 0; i < delta.records.size(); ++i)
    {
        const auto& rec = delta.records[i];
        std::optional<std::size_t> existingIdx;
        if (rec.clangUsr && !rec.clangUsr->empty())
        {
            if (const auto it = overlayRecordByUsr_.find(*rec.clangUsr); it != overlayRecordByUsr_.end())
            {
                existingIdx = it->second;
            }
        }
        if (!existingIdx && !rec.qualifiedName.empty())
        {
            if (const auto it = overlayRecordByName_.find(rec.qualifiedName); it != overlayRecordByName_.end())
            {
                existingIdx = it->second;
            }
        }
        std::size_t idx = 0;
        if (existingIdx)
        {
            idx = *existingIdx;
            overlayRecords_[idx] = rec;
        }
        else
        {
            idx = overlayRecords_.size();
            overlayRecords_.push_back(rec);
        }
        if (rec.clangUsr && !rec.clangUsr->empty())
        {
            overlayRecordByUsr_.insert_or_assign(*rec.clangUsr, idx);
        }
        if (!rec.qualifiedName.empty())
        {
            overlayRecordByName_.insert_or_assign(rec.qualifiedName, idx);
        }
        if (i < delta.recordExtras.size())
        {
            if (!rec.qualifiedName.empty())
            {
                overlayRecordExtras_.insert_or_assign(rec.qualifiedName, delta.recordExtras[i]);
            }
            if (rec.clangUsr && !rec.clangUsr->empty())
            {
                overlayRecordExtras_.insert_or_assign(*rec.clangUsr, delta.recordExtras[i]);
            }
            if (delta.recordExtras[i].hasMemberTemplates && rec.clangUsr && !rec.clangUsr->empty())
            {
                memberTemplateUsrs_.insert(*rec.clangUsr);
            }
        }
        changed = true;
    }
    for (const auto& fn : delta.freeFunctions)
    {
        const std::string fnKey = functionIdentityKey(fn);
        if (!overlayFunctionKeys_.insert(fnKey).second)
        {
            continue;
        }
        // Replace an earlier overlay entry sharing the same Clang USR (e.g. when a later template
        // instantiation resolves an unresolved noexcept specification on the same declaration).
        if (fn.clangUsr && !fn.clangUsr->empty() && fn.cMacroWrapper.empty())
        {
            if (const auto it = overlayFunctionByUsr_.find(*fn.clangUsr); it != overlayFunctionByUsr_.end())
            {
                overlayFunctions_[it->second] = fn;
                changed = true;
                continue;
            }
            overlayFunctionByUsr_.emplace(*fn.clangUsr, overlayFunctions_.size());
        }
        overlayFunctions_.push_back(fn);
        changed = true;
    }
    for (const auto& alias : delta.typeAliases)
    {
        if (!alias.qualifiedName.empty() && overlayTypeAliasKeys_.insert(alias.qualifiedName).second)
        {
            overlayTypeAliases_.push_back(alias);
            changed = true;
        }
    }
    for (const auto& l : delta.nativeStructLayouts)
    {
        const std::string nKey = nativeLayoutNameKey(l);
        const auto it = overlayNativeLayoutByName_.find(nKey);
        if (it == overlayNativeLayoutByName_.end())
        {
            overlayNativeLayoutByName_.emplace(nKey, overlayNativeLayouts_.size());
            overlayNativeLayouts_.push_back(l);
            changed = true;
        }
        else
        {
            auto& existing = overlayNativeLayouts_[it->second];
            if (nativeLayoutIdentityKey(existing) != nativeLayoutIdentityKey(l))
            {
                // Merge/upgrade existing mirror layout (e.g., when methodSymbols or complete fields were added).
                if (l.methodSymbols.size() >= existing.methodSymbols.size() &&
                    l.fieldOffsets.size() >= existing.fieldOffsets.size())
                {
                    existing = l;
                    changed = true;
                }
            }
        }
    }
    for (const auto& [usr, spec] : delta.recordSpecializations)
    {
        overlayRecordSpecs_.insert_or_assign(usr, spec);
    }

    appliedDeltaKeys_.emplace_back(key);
    if (changed)
    {
        ++baseGeneration_;
        recordsCache_.reset();
        freeFunctionsCache_.reset();
        typeAliasesCache_.reset();
    }
}

void IndexedCppSession::replayDeferredRequestsLocked(CppInteropSession& clang) const
{
    if (deferredReplays_.empty())
    {
        return;
    }
    auto replays = std::move(deferredReplays_);
    deferredReplays_.clear();
    std::vector<CppMacroCallRequest> macroBatch;
    const auto flushMacroBatch = [&]()
    {
        if (macroBatch.empty())
        {
            return;
        }
        (void)clang.deduceFunctionMacroCallsBatch(macroBatch);
        macroBatch.clear();
    };
    for (const auto& req : replays)
    {
        if (req.kind == DeferredReplayRequest::Kind::DeduceMacro)
        {
            macroBatch.push_back(CppMacroCallRequest{req.name, req.arguments, req.site});
            continue;
        }
        flushMacroBatch();
        switch (req.kind)
        {
        case DeferredReplayRequest::Kind::Instantiate:
            (void)clang.instantiateTemplate(req.name, req.isFunction, req.arguments);
            break;
        case DeferredReplayRequest::Kind::InstantiateAlias:
            (void)clang.instantiateRecordAliasTarget(req.name);
            break;
        case DeferredReplayRequest::Kind::DeduceClass:
            (void)clang.deduceClassTemplate(req.name, req.arguments);
            break;
        case DeferredReplayRequest::Kind::DeduceFn:
            (void)clang.deduceFunctionTemplateCall(req.name, req.arguments);
            break;
        case DeferredReplayRequest::Kind::DeduceFnExplicit:
            (void)clang.deduceFunctionTemplateCallWithExplicit(req.name, req.arguments, req.explicitArguments);
            break;
        case DeferredReplayRequest::Kind::DeduceMacro:
            break;
        }
    }
    flushMacroBatch();
    liveLayoutsBaselineInitialized_ = false;
}

void IndexedCppSession::ensureMetadataLoadedLocked() const
{
    if (metadataLoaded_ || !reader_.isOpen())
    {
        return;
    }
    metadataLoaded_ = true;
    if (!reader_.readSessionMetadata(metadata_))
    {
        return;
    }
    for (const auto& usr : metadata_.recordsWithMemberTemplates)
    {
        memberTemplateUsrs_.insert(usr);
    }
    for (const auto& [k, v] : metadata_.identifierMacroExpansions)
    {
        idMacroMap_.emplace(k, v);
    }
    for (const auto& [k, v] : metadata_.macroProvenances)
    {
        macroProvMap_.emplace(k, v);
    }
    for (const auto& [k, v] : metadata_.functionTemplateProvenances)
    {
        fnTemplateProvMap_.emplace(k, v);
    }
}

void IndexedCppSession::flushIncrementalCacheLocked() const
{
    materializePendingLiveCapturesLocked();
    if (!incrementalCachePath_ || incrementalCachePath_->empty() || !incrementalCache_.isDirty())
    {
        return;
    }
    std::string saveErr;
    if (incrementalCache_.saveAtomic(*incrementalCachePath_, saveErr))
    {
        incrementalCache_.markClean();
        if (const auto id = cacheIdentity())
        {
            CppInteropProjectCache::updateManifestIncremental(*id, incrementalCache_);
        }
    }
}

bool IndexedCppSession::usrExistsInIndexLocked(std::string_view usr) const
{
    if (usr.empty() || !reader_.isOpen())
    {
        return false;
    }
    return reader_.findUniqueRecordIndex(usr).has_value();
}

// AB0 S9 (T044): operation is the name of the IndexedCppSession method that needs Clang, so the audit can say
// which operation forced the slow path.
CppInteropSession* IndexedCppSession::ensureClangMaterializedLocked(std::string_view operation) const
{
    if (state_ != CppSessionState::Ready)
    {
        return nullptr;
    }
    if (clangSession_)
    {
        return clangSession_.get();
    }
    if (materializationFailed_ || !fallbackFactory_)
    {
        return nullptr;
    }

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
        {
            baseDir = f->path.parent_path();
        }
        else if (const auto* b = std::get_if<CppBufferInput>(&options_.input))
        {
            baseDir = b->virtualPath.parent_path();
        }
        const char* consumerName =
            options_.language == CppLanguageMode::C ? "__nsc_pch_consumer.c" : "__nsc_pch_consumer.cpp";
        pchOpts.input = CppBufferInput{baseDir / consumerName, ""};
        basic::PhaseCounters::add("cpp.session.pch-attempt");
        auto opened = fallbackFactory_->open(std::move(pchOpts), CppCancellationToken{});
        if (auto* sessionPtr = std::get_if<std::unique_ptr<CppInteropSession>>(&opened); sessionPtr && *sessionPtr)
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
        if (auto* sessionPtr = std::get_if<std::unique_ptr<CppInteropSession>>(&opened); sessionPtr && *sessionPtr)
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
    basic::PhaseCounters::add(usedPch ? "cpp.session.opened-pch" : "cpp.session.reparsed-headers");
    // AB0 S9 (T046): one counter per operation, printed with the others ("cpp.materialize.by-operation.<name>").
    basic::PhaseCounters::add("cpp.materialize.by-operation." + std::string(operation));
    // AB0 S9 (T045): which session (its index key) and which operation forced it. Reached only on a real
    // materialization: the early returns above cover an already live session and a failed one.
    const auto sessionStem = indexPath_.stem().u8string();
    const std::string sessionName(reinterpret_cast<const char*>(sessionStem.data()), sessionStem.size());
    if (basic::PhaseTraceLog::enabled())
    {
        basic::PhaseTraceLog::record("cpp-materialize " + sessionName + " " + std::string(operation) +
                                     " library=" + CppInteropProjectCache::deriveLibraryName(options_) +
                                     (usedPch ? " from=pch" : " from=headers"));
    }
    // AB0 V1 (B2): the same fact, written as it happens. The PhaseTraceLog line above is only printed at
    //     the end of the --time report, so a run that dies during a materialization loses it, and a
    //     materialization is one of the longest single things the compiler does.
    basic::DiagnosticTrace::write(basic::DiagnosticTrace::Channel::Session,
                                  "materialize " + sessionName + " for=" + std::string(operation) +
                                      " from=" + (usedPch ? "pch" : "headers"));

    // Replay any positive specializations/deductions previously served from the incremental overlay
    // so the live Clang AST is 100% consistent with what the frontend already observed.
    replayDeferredRequestsLocked(*clangSession_);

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
    if (clangSession_)
    {
        return baseGeneration_ + clangSession_->astGeneration();
    }
    return baseGeneration_;
}

CppSessionOptions IndexedCppSession::optionsSnapshot() const
{
    return options_;
}

std::vector<CppSessionDiagnostic> IndexedCppSession::diagnosticsSnapshot() const
{
    std::lock_guard lock(mutex_);
    if (clangSession_)
    {
        return clangSession_->diagnosticsSnapshot();
    }
    ensureMetadataLoadedLocked();
    return metadata_.diagnostics;
}

std::optional<bool> IndexedCppSession::microsoftVolatileSemantics() const
{
    std::lock_guard lock(mutex_);
    if (state_ != CppSessionState::Ready)
    {
        return std::nullopt;
    }
    if (clangSession_)
    {
        return clangSession_->microsoftVolatileSemantics();
    }
    ensureMetadataLoadedLocked();
    return metadata_.microsoftVolatileSemantics;
}

std::optional<std::size_t> IndexedCppSession::topLevelDeclarationCount() const
{
    std::lock_guard lock(mutex_);
    if (state_ != CppSessionState::Ready)
    {
        return std::nullopt;
    }
    if (clangSession_)
    {
        return clangSession_->topLevelDeclarationCount();
    }
    ensureMetadataLoadedLocked();
    return metadata_.topLevelDeclarationCount;
}

std::shared_ptr<const std::vector<CppFunctionDeclaration>> IndexedCppSession::freeFunctionsSnapshotShared() const
{
    std::lock_guard lock(mutex_);
    if (state_ != CppSessionState::Ready)
    {
        return nullptr;
    }
    if (clangSession_)
    {
        return clangSession_->freeFunctionsSnapshotShared();
    }
    if (!freeFunctionsCache_)
    {
        auto merged = reader_.readAllFreeFunctions();
        if (!overlayFunctions_.empty())
        {
            std::unordered_set<std::string, basic::TransparentStringHash, std::equal_to<>> seen;
            std::unordered_map<std::string, std::size_t, basic::TransparentStringHash, std::equal_to<>> indexByUsr;
            seen.reserve(merged.size() * 2 + overlayFunctions_.size());
            indexByUsr.reserve(merged.size() * 2 + overlayFunctions_.size());
            for (std::size_t idx = 0; idx < merged.size(); ++idx)
            {
                const auto& fn = merged[idx];
                seen.insert(functionIdentityKey(fn));
                if (fn.clangUsr && !fn.clangUsr->empty() && fn.cMacroWrapper.empty())
                {
                    indexByUsr.emplace(*fn.clangUsr, idx);
                }
            }
            for (const auto& fn : overlayFunctions_)
            {
                if (!seen.insert(functionIdentityKey(fn)).second)
                {
                    continue;
                }
                // A post-instantiation delta may resolve a declaration's noexcept specification without
                // changing its Clang USR; upgrade the base index entry in place rather than duplicating it.
                if (fn.clangUsr && !fn.clangUsr->empty() && fn.cMacroWrapper.empty())
                {
                    if (const auto it = indexByUsr.find(*fn.clangUsr); it != indexByUsr.end())
                    {
                        merged[it->second] = fn;
                        continue;
                    }
                    indexByUsr.emplace(*fn.clangUsr, merged.size());
                }
                merged.push_back(fn);
            }
        }
        freeFunctionsCache_ = std::make_shared<const std::vector<CppFunctionDeclaration>>(std::move(merged));
    }
    return freeFunctionsCache_;
}

std::optional<std::vector<CppFunctionDeclaration>> IndexedCppSession::freeFunctionsSnapshot() const
{
    const auto shared = freeFunctionsSnapshotShared();
    if (!shared)
    {
        return std::nullopt;
    }
    return *shared;
}

std::shared_ptr<const std::vector<CppRecordDeclaration>> IndexedCppSession::recordsSnapshotShared() const
{
    std::lock_guard lock(mutex_);
    if (state_ != CppSessionState::Ready)
    {
        return nullptr;
    }
    if (clangSession_)
    {
        return clangSession_->recordsSnapshotShared();
    }
    if (!recordsCache_)
    {
        auto merged = reader_.readAllRecords();
        if (!overlayRecords_.empty())
        {
            std::unordered_map<std::string, std::size_t, basic::TransparentStringHash, std::equal_to<>> idxByUsr;
            std::unordered_map<std::string, std::size_t, basic::TransparentStringHash, std::equal_to<>> idxByName;
            idxByUsr.reserve(merged.size() * 2 + 16);
            idxByName.reserve(merged.size() * 2 + 16);
            for (std::size_t i = 0; i < merged.size(); ++i)
            {
                if (merged[i].clangUsr && !merged[i].clangUsr->empty())
                {
                    idxByUsr.emplace(*merged[i].clangUsr, i);
                }
                if (!merged[i].qualifiedName.empty())
                {
                    idxByName.emplace(merged[i].qualifiedName, i);
                }
            }
            for (const auto& rec : overlayRecords_)
            {
                std::optional<std::size_t> pos;
                if (rec.clangUsr && !rec.clangUsr->empty())
                {
                    if (const auto it = idxByUsr.find(*rec.clangUsr); it != idxByUsr.end())
                    {
                        pos = it->second;
                    }
                }
                if (!pos && !rec.qualifiedName.empty())
                {
                    if (const auto it = idxByName.find(rec.qualifiedName); it != idxByName.end())
                    {
                        pos = it->second;
                    }
                }
                if (pos)
                {
                    merged[*pos] = rec;
                }
                else
                {
                    const std::size_t newPos = merged.size();
                    merged.push_back(rec);
                    if (rec.clangUsr && !rec.clangUsr->empty())
                    {
                        idxByUsr.emplace(*rec.clangUsr, newPos);
                    }
                    if (!rec.qualifiedName.empty())
                    {
                        idxByName.emplace(rec.qualifiedName, newPos);
                    }
                }
            }
        }
        recordsCache_ = std::make_shared<const std::vector<CppRecordDeclaration>>(std::move(merged));
    }
    return recordsCache_;
}

std::optional<std::vector<CppRecordDeclaration>> IndexedCppSession::recordsSnapshot() const
{
    const auto shared = recordsSnapshotShared();
    if (!shared)
    {
        return std::nullopt;
    }
    return *shared;
}

std::shared_ptr<const std::vector<CppTypeAliasDeclaration>> IndexedCppSession::typeAliasesSnapshotShared() const
{
    std::lock_guard lock(mutex_);
    if (state_ != CppSessionState::Ready)
    {
        return nullptr;
    }
    if (clangSession_)
    {
        return clangSession_->typeAliasesSnapshotShared();
    }
    if (!typeAliasesCache_)
    {
        auto merged = reader_.readAllTypeAliases();
        if (!overlayTypeAliases_.empty())
        {
            std::unordered_set<std::string, basic::TransparentStringHash, std::equal_to<>> seen;
            seen.reserve(merged.size() * 2 + overlayTypeAliases_.size());
            for (const auto& alias : merged)
            {
                seen.insert(alias.qualifiedName);
            }
            for (const auto& alias : overlayTypeAliases_)
            {
                if (seen.insert(alias.qualifiedName).second)
                {
                    merged.push_back(alias);
                }
            }
        }
        typeAliasesCache_ = std::make_shared<const std::vector<CppTypeAliasDeclaration>>(std::move(merged));
    }
    return typeAliasesCache_;
}

std::optional<std::vector<CppTypeAliasDeclaration>> IndexedCppSession::typeAliasesSnapshot() const
{
    const auto shared = typeAliasesSnapshotShared();
    if (!shared)
    {
        return std::nullopt;
    }
    return *shared;
}

std::shared_ptr<const std::vector<CppEnumDeclaration>> IndexedCppSession::enumsSnapshotShared() const
{
    std::lock_guard lock(mutex_);
    if (state_ != CppSessionState::Ready)
    {
        return nullptr;
    }
    if (clangSession_)
    {
        return clangSession_->enumsSnapshotShared();
    }
    if (!enumsCache_)
    {
        enumsCache_ = std::make_shared<const std::vector<CppEnumDeclaration>>(reader_.readAllEnums());
    }
    return enumsCache_;
}

std::optional<std::vector<CppEnumDeclaration>> IndexedCppSession::enumsSnapshot() const
{
    const auto shared = enumsSnapshotShared();
    if (!shared)
    {
        return std::nullopt;
    }
    return *shared;
}

std::shared_ptr<const std::vector<CppGlobalDeclaration>> IndexedCppSession::globalsSnapshotShared() const
{
    std::lock_guard lock(mutex_);
    if (state_ != CppSessionState::Ready)
    {
        return nullptr;
    }
    if (clangSession_)
    {
        return clangSession_->globalsSnapshotShared();
    }
    if (!globalsCache_)
    {
        globalsCache_ = std::make_shared<const std::vector<CppGlobalDeclaration>>(reader_.readAllGlobals());
    }
    return globalsCache_;
}

std::optional<std::vector<CppGlobalDeclaration>> IndexedCppSession::globalsSnapshot() const
{
    const auto shared = globalsSnapshotShared();
    if (!shared)
    {
        return std::nullopt;
    }
    return *shared;
}

std::optional<std::vector<CppNamespaceDeclaration>> IndexedCppSession::namespacesSnapshot() const
{
    std::lock_guard lock(mutex_);
    if (state_ != CppSessionState::Ready)
    {
        return std::nullopt;
    }
    if (clangSession_)
    {
        return clangSession_->namespacesSnapshot();
    }
    if (!namespacesCache_)
    {
        namespacesCache_ = reader_.readAllNamespaces();
    }
    return namespacesCache_;
}

std::optional<std::vector<std::filesystem::path>> IndexedCppSession::sourceFilesSnapshot() const
{
    std::lock_guard lock(mutex_);
    if (state_ != CppSessionState::Ready)
    {
        return std::nullopt;
    }
    if (!reader_.isOpen() && clangSession_)
    {
        return clangSession_->sourceFilesSnapshot();
    }
    return reader_.readSourceFiles();
}

std::optional<std::vector<CppSourceFileContent>> IndexedCppSession::sourceFileContentsSnapshot() const
{
    std::lock_guard lock(mutex_);
    if (state_ != CppSessionState::Ready)
    {
        return std::nullopt;
    }
    if (!reader_.isOpen() && clangSession_)
    {
        return clangSession_->sourceFileContentsSnapshot();
    }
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
    if (state_ != CppSessionState::Ready)
    {
        return std::nullopt;
    }
    // AB0 S1 (T043): the fingerprint of the header parse is the one stored in the index. A session materialized
    // through the .pch parses an empty consumer buffer with -include-pch, so its own fingerprint describes that
    // buffer, not the headers, and would change the .cppdeps sidecar depending on when materialization happened.
    // The live session's value is used only when the index has none (an entry written without capture).
    ensureMetadataLoadedLocked();
    if (metadata_.preprocessingFingerprint)
    {
        return metadata_.preprocessingFingerprint;
    }
    if (clangSession_)
    {
        return clangSession_->preprocessingFingerprint();
    }
    return metadata_.preprocessingFingerprint;
}

std::vector<CppTemplateName> IndexedCppSession::templatesSnapshot() const
{
    std::lock_guard lock(mutex_);
    if (state_ != CppSessionState::Ready)
    {
        return {};
    }
    if (clangSession_)
    {
        return clangSession_->templatesSnapshot();
    }
    if (!templatesCache_)
    {
        templatesCache_ = reader_.readAllTemplates();
    }
    return *templatesCache_;
}

std::vector<CppMacroName> IndexedCppSession::macrosSnapshot() const
{
    std::lock_guard lock(mutex_);
    if (state_ != CppSessionState::Ready)
    {
        return {};
    }
    if (clangSession_)
    {
        return clangSession_->macrosSnapshot();
    }
    if (!macrosCache_)
    {
        macrosCache_ = reader_.readAllMacros();
    }
    return *macrosCache_;
}

bool IndexedCppSession::recordHasMemberTemplates(std::string_view usr) const
{
    std::lock_guard lock(mutex_);
    if (state_ != CppSessionState::Ready)
    {
        return false;
    }
    if (clangSession_)
    {
        return clangSession_->recordHasMemberTemplates(usr);
    }
    ensureMetadataLoadedLocked();
    return memberTemplateUsrs_.contains(usr);
}

std::vector<std::string> IndexedCppSession::memberTemplateNames() const
{
    std::lock_guard lock(mutex_);
    if (state_ != CppSessionState::Ready)
    {
        return {};
    }
    if (clangSession_)
    {
        return clangSession_->memberTemplateNames();
    }
    ensureMetadataLoadedLocked();
    return metadata_.memberTemplateNames;
}

bool IndexedCppSession::hasVariableTemplates() const
{
    std::lock_guard lock(mutex_);
    if (state_ != CppSessionState::Ready)
    {
        return false;
    }
    if (clangSession_)
    {
        return clangSession_->hasVariableTemplates();
    }
    ensureMetadataLoadedLocked();
    return metadata_.hasVariableTemplates;
}

std::optional<std::string> IndexedCppSession::identifierMacroExpansion(std::string_view name) const
{
    std::lock_guard lock(mutex_);
    if (state_ != CppSessionState::Ready)
    {
        return std::nullopt;
    }
    if (clangSession_)
    {
        return clangSession_->identifierMacroExpansion(name);
    }
    ensureMetadataLoadedLocked();
    if (const auto it = idMacroMap_.find(name); it != idMacroMap_.end())
    {
        return it->second;
    }
    // AB0 S9 (T049): served from the index and not found there.
    traceIndexMiss("identifierMacroExpansion", name, "ausente", name);
    return std::nullopt;
}

std::optional<std::string> IndexedCppSession::macroDefinitionProvenance(std::string_view name) const
{
    std::lock_guard lock(mutex_);
    if (state_ != CppSessionState::Ready)
    {
        return std::nullopt;
    }
    if (clangSession_)
    {
        return clangSession_->macroDefinitionProvenance(name);
    }
    ensureMetadataLoadedLocked();
    if (const auto it = macroProvMap_.find(name); it != macroProvMap_.end())
    {
        return it->second;
    }
    // AB0 S9 (T049): served from the index and not found there.
    traceIndexMiss("macroDefinitionProvenance", name, "ausente", name);
    return std::nullopt;
}

std::optional<std::string> IndexedCppSession::functionTemplateProvenance(std::string_view name) const
{
    std::lock_guard lock(mutex_);
    if (state_ != CppSessionState::Ready)
    {
        return std::nullopt;
    }
    if (clangSession_)
    {
        return clangSession_->functionTemplateProvenance(name);
    }
    ensureMetadataLoadedLocked();
    if (const auto it = fnTemplateProvMap_.find(name); it != fnTemplateProvMap_.end())
    {
        return it->second;
    }
    // AB0 S9 (T049): served from the index and not found there.
    traceIndexMiss("functionTemplateProvenance", name, "ausente", name);
    return std::nullopt;
}

std::optional<CppRecordValueOperations> IndexedCppSession::recordValueOperations(std::string_view name) const
{
    std::lock_guard lock(mutex_);
    if (state_ != CppSessionState::Ready || name.empty())
    {
        return std::nullopt;
    }
    if (clangSession_)
    {
        return clangSession_->recordValueOperations(name);
    }
    if (const auto it = overlayRecordExtras_.find(name); it != overlayRecordExtras_.end())
    {
        return it->second.valueOperations;
    }
    if (const auto idx = reader_.findUniqueRecordIndex(name))
    {
        CppHeaderRecordDetail detail;
        if (reader_.readRecordDetail(*idx, detail))
        {
            return detail.extra.valueOperations;
        }
        // AB0 S9 (T049): the record is in the index, but its detail is unreadable or lacks this answer.
        traceIndexMiss("recordValueOperations", name, "incompleta", name);
        return std::nullopt;
    }
    // AB0 S9 (T049): no unique record of that name in the index.
    traceIndexMiss("recordValueOperations", name, "ausente", name);
    return std::nullopt;
}

std::optional<std::vector<CppImplicitLifetimeDeclaration>>
IndexedCppSession::implicitLifetimeDeclarations(std::string_view name) const
{
    std::lock_guard lock(mutex_);
    if (state_ != CppSessionState::Ready || name.empty())
    {
        return std::nullopt;
    }
    if (clangSession_)
    {
        return clangSession_->implicitLifetimeDeclarations(name);
    }
    if (const auto it = overlayRecordExtras_.find(name); it != overlayRecordExtras_.end())
    {
        return it->second.implicitLifetimeDeclarations;
    }
    if (const auto idx = reader_.findUniqueRecordIndex(name))
    {
        CppHeaderRecordDetail detail;
        if (reader_.readRecordDetail(*idx, detail))
        {
            return detail.extra.implicitLifetimeDeclarations;
        }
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
    if (state_ != CppSessionState::Ready || name.empty())
    {
        return std::nullopt;
    }
    if (clangSession_)
    {
        return clangSession_->cRecordHasPlainReplaySyntax(name);
    }
    if (const auto it = overlayRecordExtras_.find(name);
        it != overlayRecordExtras_.end() && it->second.cPlainReplaySyntax)
    {
        return it->second.cPlainReplaySyntax;
    }
    if (const auto idx = reader_.findUniqueRecordIndex(name))
    {
        CppHeaderRecordDetail detail;
        if (reader_.readRecordDetail(*idx, detail) && detail.extra.cPlainReplaySyntax)
        {
            return detail.extra.cPlainReplaySyntax;
        }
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
    if (state_ != CppSessionState::Ready || name.empty())
    {
        return std::nullopt;
    }
    if (clangSession_)
    {
        return clangSession_->cppRecordHasPlainReplaySyntax(name);
    }
    if (const auto it = overlayRecordExtras_.find(name);
        it != overlayRecordExtras_.end() && it->second.cppPlainReplaySyntax)
    {
        return it->second.cppPlainReplaySyntax;
    }
    if (const auto idx = reader_.findUniqueRecordIndex(name))
    {
        CppHeaderRecordDetail detail;
        if (reader_.readRecordDetail(*idx, detail) && detail.extra.cppPlainReplaySyntax)
        {
            return detail.extra.cppPlainReplaySyntax;
        }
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
    if (state_ != CppSessionState::Ready || name.empty())
    {
        return std::nullopt;
    }
    if (clangSession_)
    {
        return clangSession_->cRecordHasPackedReplaySyntax(name);
    }
    if (const auto idx = reader_.findUniqueRecordIndex(name))
    {
        CppHeaderRecordDetail detail;
        if (reader_.readRecordDetail(*idx, detail) && detail.extra.cPackedReplaySyntax)
        {
            return detail.extra.cPackedReplaySyntax;
        }
        // AB0 S9 (T049): the record is in the index, but its detail is unreadable or lacks this answer.
        traceIndexMiss("cRecordHasPackedReplaySyntax", name, "incompleta", name);
        return std::nullopt;
    }
    // AB0 S9 (T049): no unique record of that name in the index.
    traceIndexMiss("cRecordHasPackedReplaySyntax", name, "ausente", name);
    return std::nullopt;
}

// --- Lazy-materialized Sema / ABI / CodeGen operations ---

std::optional<abi_plan::Plan> IndexedCppSession::cFunctionAbiPlan(std::string_view name,
                                                                  std::string_view canonicalType) const
{
    std::lock_guard lock(mutex_);
    auto* clang = ensureClangMaterializedLocked("cFunctionAbiPlan");
    return clang ? clang->cFunctionAbiPlan(name, canonicalType) : std::nullopt;
}

std::optional<abi_plan::Plan> IndexedCppSession::cFunctionPointerAbiPlan(std::string_view name,
                                                                         std::string_view canonicalType) const
{
    std::lock_guard lock(mutex_);
    auto* clang = ensureClangMaterializedLocked("cFunctionPointerAbiPlan");
    return clang ? clang->cFunctionPointerAbiPlan(name, canonicalType) : std::nullopt;
}

std::optional<abi_plan::Plan> IndexedCppSession::cppFunctionPointerAbiPlan(std::string_view qualifiedName,
                                                                           std::string_view usr,
                                                                           std::string_view canonicalPointerType) const
{
    std::lock_guard lock(mutex_);
    auto* clang = ensureClangMaterializedLocked("cppFunctionPointerAbiPlan");
    return clang ? clang->cppFunctionPointerAbiPlan(qualifiedName, usr, canonicalPointerType) : std::nullopt;
}

std::optional<abi_plan::VariadicCallPlan>
IndexedCppSession::cVariadicCallAbiPlan(std::string_view name, std::string_view canonicalType,
                                        const std::vector<CppType>& promotedArgs) const
{
    std::lock_guard lock(mutex_);
    auto* clang = ensureClangMaterializedLocked("cVariadicCallAbiPlan");
    return clang ? clang->cVariadicCallAbiPlan(name, canonicalType, promotedArgs) : std::nullopt;
}

std::optional<abi_plan::VariadicCallPlan>
IndexedCppSession::cVariadicFunctionPointerCallAbiPlan(std::string_view name, std::string_view canonicalType,
                                                       const std::vector<CppType>& promotedArgs) const
{
    std::lock_guard lock(mutex_);
    auto* clang = ensureClangMaterializedLocked("cVariadicFunctionPointerCallAbiPlan");
    return clang ? clang->cVariadicFunctionPointerCallAbiPlan(name, canonicalType, promotedArgs) : std::nullopt;
}

std::optional<std::string> IndexedCppSession::emitImplicitLifetimeIR(std::string_view name,
                                                                     CppImplicitLifetimeKind kind) const
{
    std::lock_guard lock(mutex_);
    auto* clang = ensureClangMaterializedLocked("emitImplicitLifetimeIR");
    return clang ? clang->emitImplicitLifetimeIR(name, kind) : std::nullopt;
}

std::optional<std::string>
IndexedCppSession::emitImplicitLifetimeIRBatch(std::span<const CppImplicitLifetimeIRRequest> requests) const
{
    std::lock_guard lock(mutex_);
    if (requests.empty())
    {
        return std::nullopt;
    }
    auto* clang = ensureClangMaterializedLocked("emitImplicitLifetimeIRBatch");
    return clang ? clang->emitImplicitLifetimeIRBatch(requests) : std::nullopt;
}

std::optional<std::string> IndexedCppSession::emitCTranslationUnitIR() const
{
    std::lock_guard lock(mutex_);
    auto* clang = ensureClangMaterializedLocked("emitCTranslationUnitIR");
    return clang ? clang->emitCTranslationUnitIR() : std::nullopt;
}

std::optional<std::string> IndexedCppSession::emitCStaticInlineIR(const std::vector<CppCInlineIRExport>& functions,
                                                                  const std::vector<CppCInlineIRExport>& globals) const
{
    std::lock_guard lock(mutex_);
    auto* clang = ensureClangMaterializedLocked("emitCStaticInlineIR");
    return clang ? clang->emitCStaticInlineIR(functions, globals) : std::nullopt;
}

std::optional<std::string> IndexedCppSession::emitCppInlineIR(const std::vector<std::string>& symbols,
                                                              std::vector<std::string>& emitted,
                                                              CppDebugInformation debugInformation) const
{
    std::lock_guard lock(mutex_);
    if (symbols.empty())
    {
        emitted.clear();
        return std::nullopt;
    }
    auto* clang = ensureClangMaterializedLocked("emitCppInlineIR");
    if (!clang)
    {
        emitted.clear();
        return std::nullopt;
    }
    return clang->emitCppInlineIR(symbols, emitted, debugInformation);
}

bool IndexedCppSession::emitCppInlineBitcodeChunks(const std::vector<std::string>& symbols,
                                                   std::vector<std::string>& emitted,
                                                   CppDebugInformation debugInformation,
                                                   const CppBitcodeChunkCallback& callback, std::string& error,
                                                   std::size_t maxSymbolsPerChunk) const
{
    std::lock_guard lock(mutex_);
    if (symbols.empty())
    {
        emitted.clear();
        error.clear();
        return true;
    }
    auto* clang = ensureClangMaterializedLocked("emitCppInlineBitcodeChunks");
    if (!clang)
    {
        emitted.clear();
        error = "failed to materialize Clang session for inline bitcode emission";
        return false;
    }
    return clang->emitCppInlineBitcodeChunks(symbols, emitted, debugInformation, callback, error, maxSymbolsPerChunk);
}

bool IndexedCppSession::emitCppMemberThunkBitcodeChunks(const std::vector<std::string>& symbols,
                                                        std::vector<std::string>& emitted, bool allMembers,
                                                        const CppBitcodeChunkCallback& callback, std::string& error,
                                                        std::size_t maxSymbolsPerChunk) const
{
    std::lock_guard lock(mutex_);
    if (symbols.empty() && !allMembers)
    {
        emitted.clear();
        error.clear();
        return true;
    }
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

std::vector<std::string> IndexedCppSession::emitCppMemberThunkIR(const std::vector<std::string>& symbols,
                                                                 std::vector<std::string>& emitted,
                                                                 bool allMembers) const
{
    std::lock_guard lock(mutex_);
    if (symbols.empty() && !allMembers)
    {
        emitted.clear();
        return {};
    }
    auto* clang = ensureClangMaterializedLocked("emitCppMemberThunkIR");
    if (!clang)
    {
        emitted.clear();
        return {};
    }
    return clang->emitCppMemberThunkIR(symbols, emitted, allMembers);
}

std::optional<std::string> IndexedCppSession::emitCppInterfaceAdapterIR(const CppInterfaceAdapterRequest& request,
                                                                        std::string& error) const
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

std::optional<std::vector<std::uint8_t>>
IndexedCppSession::emitCppInterfaceAdapterBitcode(const CppInterfaceAdapterRequest& request, std::string& error) const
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
std::optional<std::vector<std::uint8_t>>
IndexedCppSession::emitCppInterfaceAdapterBatchBitcode(std::span<const CppInterfaceAdapterRequest> requests,
                                                       std::string& error) const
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
    return clangSession_ ? clangSession_->nativeStructLayoutsSnapshot() : overlayNativeLayouts_;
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
    if (state_ != CppSessionState::Ready)
    {
        return std::nullopt;
    }
    // AB0 S11 (T073): a constant (or "not a constant") Clang already gave for this macro in a build of the same
    // headers (the .nscppinc identity carries the index's dependency digest, T055) is served without Clang.
    if (const auto cached = incrementalCache_.findObjectMacroConstant(name))
    {
        basic::PhaseCounters::add("cpp.incremental.macro-constant-hit");
        return *cached;
    }
    traceIndexMiss("evaluateObjectMacroConstant", name, "ausente", name);
    auto* clang = ensureClangMaterializedLocked("evaluateObjectMacroConstant");
    if (!clang)
    {
        return std::nullopt;
    }
    auto result = clang->evaluateObjectMacroConstant(name);
    incrementalCache_.recordObjectMacroConstant(std::string(name), result);
    return result;
}

std::vector<std::optional<CppGlobalDeclaration>>
IndexedCppSession::evaluateObjectMacroConstantsBatch(std::span<const std::string> names) const
{
    std::lock_guard lock(mutex_);
    if (names.empty())
    {
        return {};
    }
    std::vector<std::optional<CppGlobalDeclaration>> results(names.size(), std::nullopt);
    if (state_ != CppSessionState::Ready)
    {
        return results;
    }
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
    if (pending.empty())
    {
        return results;
    }
    auto* clang = ensureClangMaterializedLocked("evaluateObjectMacroConstantsBatch");
    if (!clang)
    {
        return results;
    }
    auto fresh = clang->evaluateObjectMacroConstantsBatch(pendingNames);
    for (std::size_t j = 0; j < pending.size() && j < fresh.size(); ++j)
    {
        incrementalCache_.recordObjectMacroConstant(pendingNames[j], fresh[j]);
        results[pending[j]] = std::move(fresh[j]);
    }
    return results;
}

std::optional<std::pair<std::uint64_t, bool>>
IndexedCppSession::evaluateIntegerConstantExpression(std::string_view expression) const
{
    std::lock_guard lock(mutex_);
    if (state_ != CppSessionState::Ready)
    {
        return std::nullopt;
    }
    if (const auto cached = incrementalCache_.findIntegerConstExpr(expression))
    {
        return *cached;
    }
    // AB0 S9 (T048): looked up in the incremental cache and not found. The key is the expression itself.
    traceIndexMiss("evaluateIntegerConstantExpression", expression, "ausente", expression);
    auto* clang = ensureClangMaterializedLocked("evaluateIntegerConstantExpression");
    if (!clang)
    {
        return std::nullopt;
    }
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

std::optional<CppTemplateInstantiation>
IndexedCppSession::instantiateTemplate(std::string_view name, bool isFunction,
                                       std::span<const CppTemplateArgument> arguments) const
{
    std::lock_guard lock(mutex_);
    if (state_ != CppSessionState::Ready)
    {
        return std::nullopt;
    }
    if (options_.language != CppLanguageMode::Cpp || options_.macroExpansionOnly)
    {
        return std::nullopt;
    }
    const auto key = CppIncrementalTemplateCache::makeTemplateKey("inst", name, isFunction, arguments);
    if (!clangSession_)
    {
        if (incrementalCache_.isInstantiationAbsent(key))
        {
            basic::PhaseCounters::add("cpp.incremental.absent-hit");
            return std::nullopt;
        }
        if (const auto cached = incrementalCache_.findInstantiation(key))
        {
            if (const auto* delta = incrementalCache_.findInstantiationDelta(key))
            {
                applyOverlayDeltaLocked(key, *delta);
                deferredReplays_.push_back(
                    DeferredReplayRequest{DeferredReplayRequest::Kind::Instantiate,
                                          std::string(name),
                                          isFunction,
                                          std::vector<CppTemplateArgument>(arguments.begin(), arguments.end()),
                                          {},
                                          {}});
                basic::PhaseCounters::add("cpp.incremental.positive-hit");
                return cached;
            }
            if (cached->aliasTarget.has_value() || (cached->clangUsr && usrExistsInIndexLocked(*cached->clangUsr)))
            {
                appliedDeltaKeys_.push_back(key);
                basic::PhaseCounters::add("cpp.incremental.positive-hit");
                return cached;
            }
            // AB0 S9 (T048): stored, but its semantic delta/USR is absent, so Clang must materialize.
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
    if (!clang)
    {
        return std::nullopt;
    }
    auto result = clang->instantiateTemplate(name, isFunction, arguments);
    if (!result)
    {
        incrementalCache_.recordInstantiationAbsent(key);
    }
    else if (result->instantiated && !result->nonCacheable)
    {
        auto mutation = clang->takeLastMutationRecord();
        incrementalCache_.recordInstantiation(key, *result);
        const bool touchesRecords = !isFunction || !mutation.recordUsrs.empty();
        recordPendingLiveCaptureLocked(key, touchesRecords, true, *clang, &*result, name, std::move(mutation));
        appliedDeltaKeys_.push_back(key);
    }
    return result;
}

std::optional<CppTemplateInstantiation>
IndexedCppSession::instantiateMakeSharedClass(const CppNativeStruct& structure) const
{
    std::lock_guard lock(mutex_);
    if (state_ != CppSessionState::Ready)
    {
        return std::nullopt;
    }
    if (options_.language != CppLanguageMode::Cpp || options_.macroExpansionOnly)
    {
        return std::nullopt;
    }
    auto* clang = ensureClangMaterializedLocked("instantiateMakeSharedClass");
    return clang ? clang->instantiateMakeSharedClass(structure) : std::nullopt;
}

bool IndexedCppSession::instantiateRecordAliasTarget(std::string_view aliasName) const
{
    std::lock_guard lock(mutex_);
    if (state_ != CppSessionState::Ready || aliasName.empty())
    {
        return false;
    }
    if (options_.language != CppLanguageMode::Cpp || options_.macroExpansionOnly)
    {
        return false;
    }
    const auto key = CppIncrementalTemplateCache::makeTemplateKey("alias", aliasName, false, {});
    if (!clangSession_)
    {
        if (incrementalCache_.isInstantiationAbsent(key))
        {
            basic::PhaseCounters::add("cpp.incremental.absent-hit");
            return false;
        }
        if (const auto cached = incrementalCache_.findInstantiation(key))
        {
            if (!cached->instantiated)
            {
                basic::PhaseCounters::add("cpp.incremental.negative-hit");
                return false;
            }
            if (const auto* delta = incrementalCache_.findInstantiationDelta(key))
            {
                applyOverlayDeltaLocked(key, *delta);
                deferredReplays_.push_back(DeferredReplayRequest{
                    DeferredReplayRequest::Kind::InstantiateAlias, std::string(aliasName), false, {}, {}, {}});
                basic::PhaseCounters::add("cpp.incremental.positive-hit");
                return true;
            }
            traceIndexMiss("instantiateRecordAliasTarget", key, "incompleta", aliasName);
        }
        else
        {
            traceIndexMiss("instantiateRecordAliasTarget", key, "ausente", aliasName);
        }
    }
    auto* clang = ensureClangMaterializedLocked("instantiateRecordAliasTarget");
    if (!clang)
    {
        return false;
    }
    const bool ok = clang->instantiateRecordAliasTarget(aliasName);
    if (!ok)
    {
        incrementalCache_.recordInstantiationAbsent(key);
    }
    else
    {
        auto mutation = clang->takeLastMutationRecord();
        CppTemplateInstantiation inst;
        inst.instantiated = true;
        inst.name = std::string(aliasName);
        incrementalCache_.recordInstantiation(key, inst);
        recordPendingLiveCaptureLocked(key, true, true, *clang, &inst, aliasName, std::move(mutation));
        appliedDeltaKeys_.push_back(key);
    }
    return ok;
}

std::optional<CppTemplateInstantiation>
IndexedCppSession::deduceClassTemplate(std::string_view name, std::span<const CppTemplateArgument> arguments) const
{
    std::lock_guard lock(mutex_);
    if (state_ != CppSessionState::Ready)
    {
        return std::nullopt;
    }
    if (options_.language != CppLanguageMode::Cpp || options_.macroExpansionOnly)
    {
        return std::nullopt;
    }
    const auto key = CppIncrementalTemplateCache::makeTemplateKey("ctad", name, false, arguments);
    if (!clangSession_)
    {
        if (incrementalCache_.isInstantiationAbsent(key))
        {
            basic::PhaseCounters::add("cpp.incremental.absent-hit");
            return std::nullopt;
        }
        if (const auto cached = incrementalCache_.findInstantiation(key))
        {
            if (const auto* delta = incrementalCache_.findInstantiationDelta(key))
            {
                applyOverlayDeltaLocked(key, *delta);
                deferredReplays_.push_back(
                    DeferredReplayRequest{DeferredReplayRequest::Kind::DeduceClass,
                                          std::string(name),
                                          false,
                                          std::vector<CppTemplateArgument>(arguments.begin(), arguments.end()),
                                          {},
                                          {}});
                basic::PhaseCounters::add("cpp.incremental.positive-hit");
                return cached;
            }
            if (cached->clangUsr && usrExistsInIndexLocked(*cached->clangUsr))
            {
                appliedDeltaKeys_.push_back(key);
                basic::PhaseCounters::add("cpp.incremental.positive-hit");
                return cached;
            }
            traceIndexMiss("deduceClassTemplate", key, "incompleta", name);
        }
        else
        {
            traceIndexMiss("deduceClassTemplate", key, "ausente", name);
        }
    }
    else
    {
        traceIndexMiss("deduceClassTemplate", key, "no-consultada", name);
    }
    auto* clang = ensureClangMaterializedLocked("deduceClassTemplate");
    if (!clang)
    {
        return std::nullopt;
    }
    auto result = clang->deduceClassTemplate(name, arguments);
    if (!result)
    {
        incrementalCache_.recordInstantiationAbsent(key);
    }
    else if (result->instantiated && !result->nonCacheable)
    {
        auto mutation = clang->takeLastMutationRecord();
        incrementalCache_.recordInstantiation(key, *result);
        recordPendingLiveCaptureLocked(key, true, true, *clang, &*result, name, std::move(mutation));
        appliedDeltaKeys_.push_back(key);
    }
    return result;
}

std::optional<CppRecordSpecialization> IndexedCppSession::describeRecordSpecialization(std::string_view usr) const
{
    std::lock_guard lock(mutex_);
    if (state_ != CppSessionState::Ready || usr.empty())
    {
        return std::nullopt;
    }
    if (options_.language != CppLanguageMode::Cpp || options_.macroExpansionOnly)
    {
        return std::nullopt;
    }
    if (const auto it = overlayRecordSpecs_.find(usr); it != overlayRecordSpecs_.end())
    {
        basic::PhaseCounters::add("cpp.incremental.describe-spec-hit");
        return it->second;
    }
    if (const auto cached = incrementalCache_.findRecordSpecialization(usr))
    {
        basic::PhaseCounters::add("cpp.incremental.describe-spec-hit");
        return *cached;
    }
    if (!clangSession_ && !usrExistsInIndexLocked(usr) && !overlayRecordByUsr_.contains(usr))
    {
        basic::PhaseCounters::add("cpp.incremental.describe-spec-absent");
        return std::nullopt;
    }
    auto* clang = ensureClangMaterializedLocked("describeRecordSpecialization");
    if (!clang)
    {
        return std::nullopt;
    }
    auto desc = clang->describeRecordSpecialization(usr);
    incrementalCache_.recordRecordSpecialization(std::string(usr), desc);
    return desc;
}

std::optional<CppTemplateInstantiation>
IndexedCppSession::deduceFunctionTemplateCall(std::string_view name,
                                              std::span<const CppTemplateArgument> arguments) const
{
    std::lock_guard lock(mutex_);
    if (state_ != CppSessionState::Ready)
    {
        return std::nullopt;
    }
    const auto key = CppIncrementalTemplateCache::makeTemplateKey("fn", name, true, arguments);
    if (!clangSession_)
    {
        if (incrementalCache_.isInstantiationAbsent(key))
        {
            basic::PhaseCounters::add("cpp.incremental.absent-hit");
            return std::nullopt;
        }
        if (const auto cached = incrementalCache_.findInstantiation(key))
        {
            if (!cached->instantiated)
            {
                basic::PhaseCounters::add("cpp.incremental.negative-hit");
                return cached;
            }
            if (const auto* delta = incrementalCache_.findInstantiationDelta(key))
            {
                applyOverlayDeltaLocked(key, *delta);
                deferredReplays_.push_back(
                    DeferredReplayRequest{DeferredReplayRequest::Kind::DeduceFn,
                                          std::string(name),
                                          true,
                                          std::vector<CppTemplateArgument>(arguments.begin(), arguments.end()),
                                          {},
                                          {}});
                basic::PhaseCounters::add("cpp.incremental.positive-hit");
                return cached;
            }
            traceIndexMiss("deduceFunctionTemplateCall", key, "incompleta", name);
        }
        else
        {
            traceIndexMiss("deduceFunctionTemplateCall", key, "ausente", name);
        }
    }
    else if (auto served = servableDeduction(incrementalCache_, "deduceFunctionTemplateCall", key, name))
    {
        return served;
    }
    auto* clang = ensureClangMaterializedLocked("deduceFunctionTemplateCall");
    if (!clang)
    {
        return std::nullopt;
    }
    auto result = clang->deduceFunctionTemplateCall(name, arguments);
    if (!result)
    {
        incrementalCache_.recordInstantiationAbsent(key);
    }
    else if (!result->nonCacheable)
    {
        auto mutation = clang->takeLastMutationRecord();
        incrementalCache_.recordInstantiation(key, *result);
        if (result->instantiated)
        {
            const bool touchesRecords = !mutation.recordUsrs.empty() || result->memberNamespace.has_value();
            recordPendingLiveCaptureLocked(key, touchesRecords, true, *clang, &*result, name, std::move(mutation));
            appliedDeltaKeys_.push_back(key);
        }
    }
    return result;
}

std::optional<CppTemplateInstantiation>
IndexedCppSession::deduceFunctionTemplateCallWithExplicit(std::string_view name,
                                                          std::span<const CppTemplateArgument> arguments,
                                                          std::span<const CppTemplateArgument> explicitArguments) const
{
    std::lock_guard lock(mutex_);
    if (state_ != CppSessionState::Ready)
    {
        return std::nullopt;
    }
    if (options_.language != CppLanguageMode::Cpp || options_.macroExpansionOnly)
    {
        return std::nullopt;
    }
    const auto key = CppIncrementalTemplateCache::makeTemplateKey("fn-exp", name, true, arguments, explicitArguments);
    if (!clangSession_)
    {
        if (incrementalCache_.isInstantiationAbsent(key))
        {
            basic::PhaseCounters::add("cpp.incremental.absent-hit");
            return std::nullopt;
        }
        if (const auto cached = incrementalCache_.findInstantiation(key))
        {
            if (!cached->instantiated)
            {
                basic::PhaseCounters::add("cpp.incremental.negative-hit");
                return cached;
            }
            if (const auto* delta = incrementalCache_.findInstantiationDelta(key))
            {
                applyOverlayDeltaLocked(key, *delta);
                deferredReplays_.push_back(DeferredReplayRequest{
                    DeferredReplayRequest::Kind::DeduceFnExplicit,
                    std::string(name),
                    true,
                    std::vector<CppTemplateArgument>(arguments.begin(), arguments.end()),
                    std::vector<CppTemplateArgument>(explicitArguments.begin(), explicitArguments.end()),
                    {}});
                basic::PhaseCounters::add("cpp.incremental.positive-hit");
                return cached;
            }
            traceIndexMiss("deduceFunctionTemplateCallWithExplicit", key, "incompleta", name);
        }
        else
        {
            traceIndexMiss("deduceFunctionTemplateCallWithExplicit", key, "ausente", name);
        }
    }
    else if (auto served = servableDeduction(incrementalCache_, "deduceFunctionTemplateCallWithExplicit", key, name))
    {
        return served;
    }
    auto* clang = ensureClangMaterializedLocked("deduceFunctionTemplateCallWithExplicit");
    if (!clang)
    {
        return std::nullopt;
    }
    auto result = clang->deduceFunctionTemplateCallWithExplicit(name, arguments, explicitArguments);
    if (!result)
    {
        incrementalCache_.recordInstantiationAbsent(key);
    }
    else if (!result->nonCacheable)
    {
        auto mutation = clang->takeLastMutationRecord();
        incrementalCache_.recordInstantiation(key, *result);
        if (result->instantiated)
        {
            const bool touchesRecords = !mutation.recordUsrs.empty() || result->memberNamespace.has_value();
            recordPendingLiveCaptureLocked(key, touchesRecords, true, *clang, &*result, name, std::move(mutation));
            appliedDeltaKeys_.push_back(key);
        }
    }
    return result;
}

std::optional<CppTemplateInstantiation>
IndexedCppSession::deduceFunctionMacroCall(std::string_view name, std::span<const CppTemplateArgument> arguments,
                                           const CppMacroCallSite& site) const
{
    std::lock_guard lock(mutex_);
    if (state_ != CppSessionState::Ready)
    {
        return std::nullopt;
    }
    const auto key = CppIncrementalTemplateCache::makeTemplateKey("macro", name, true, arguments, {}, &site);
    if (!clangSession_)
    {
        if (incrementalCache_.isInstantiationAbsent(key))
        {
            basic::PhaseCounters::add("cpp.incremental.absent-hit");
            return std::nullopt;
        }
        if (const auto cached = incrementalCache_.findInstantiation(key))
        {
            if (!cached->instantiated)
            {
                basic::PhaseCounters::add("cpp.incremental.negative-hit");
                return cached;
            }
            if (const auto* delta = incrementalCache_.findInstantiationDelta(key))
            {
                applyOverlayDeltaLocked(key, *delta);
                deferredReplays_.push_back(
                    DeferredReplayRequest{DeferredReplayRequest::Kind::DeduceMacro,
                                          std::string(name),
                                          true,
                                          std::vector<CppTemplateArgument>(arguments.begin(), arguments.end()),
                                          {},
                                          site});
                basic::PhaseCounters::add("cpp.incremental.positive-hit");
                return cached;
            }
            traceIndexMiss("deduceFunctionMacroCall", key, "incompleta", name);
        }
        else
        {
            traceIndexMiss("deduceFunctionMacroCall", key, "ausente", name);
        }
    }
    else if (auto served = servableDeduction(incrementalCache_, "deduceFunctionMacroCall", key, name))
    {
        return served;
    }
    auto* clang = ensureClangMaterializedLocked("deduceFunctionMacroCall");
    if (!clang)
    {
        return std::nullopt;
    }
    auto result = clang->deduceFunctionMacroCall(name, arguments, site);
    if (!result)
    {
        incrementalCache_.recordInstantiationAbsent(key);
    }
    else if (!result->nonCacheable)
    {
        auto mutation = clang->takeLastMutationRecord();
        incrementalCache_.recordInstantiation(key, *result);
        if (result->instantiated)
        {
            const bool touchesRecords = !mutation.recordUsrs.empty();
            recordPendingLiveCaptureLocked(key, touchesRecords, true, *clang, &*result, name, std::move(mutation));
            appliedDeltaKeys_.push_back(key);
        }
    }
    return result;
}

std::vector<std::optional<CppTemplateInstantiation>>
IndexedCppSession::deduceFunctionMacroCallsBatch(std::span<const CppMacroCallRequest> requests) const
{
    std::lock_guard lock(mutex_);
    if (requests.empty())
    {
        return {};
    }
    std::vector<std::optional<CppTemplateInstantiation>> results(requests.size(), std::nullopt);
    if (state_ != CppSessionState::Ready)
    {
        return results;
    }
    std::vector<std::string> keys;
    std::vector<std::size_t> pending;
    std::vector<CppMacroCallRequest> pendingRequests;
    keys.reserve(requests.size());
    for (std::size_t i = 0; i < requests.size(); ++i)
    {
        keys.push_back(CppIncrementalTemplateCache::makeTemplateKey("macro", requests[i].name, true,
                                                                    requests[i].arguments, {}, &requests[i].site));
        if (!clangSession_)
        {
            if (incrementalCache_.isInstantiationAbsent(keys.back()))
            {
                basic::PhaseCounters::add("cpp.incremental.absent-hit");
                continue;
            }
            if (const auto cached = incrementalCache_.findInstantiation(keys.back()))
            {
                if (!cached->instantiated)
                {
                    basic::PhaseCounters::add("cpp.incremental.negative-hit");
                    results[i] = *cached;
                    continue;
                }
                if (const auto* delta = incrementalCache_.findInstantiationDelta(keys.back()))
                {
                    applyOverlayDeltaLocked(keys.back(), *delta);
                    deferredReplays_.push_back(DeferredReplayRequest{DeferredReplayRequest::Kind::DeduceMacro,
                                                                     requests[i].name,
                                                                     true,
                                                                     requests[i].arguments,
                                                                     {},
                                                                     requests[i].site});
                    basic::PhaseCounters::add("cpp.incremental.positive-hit");
                    results[i] = *cached;
                    continue;
                }
                traceIndexMiss("deduceFunctionMacroCallsBatch", keys.back(), "incompleta", requests[i].name);
            }
            else
            {
                traceIndexMiss("deduceFunctionMacroCallsBatch", keys.back(), "ausente", requests[i].name);
            }
        }
        else if (auto served = servableDeduction(incrementalCache_, "deduceFunctionMacroCallsBatch", keys.back(),
                                                 requests[i].name))
        {
            results[i] = std::move(served);
            continue;
        }
        pending.push_back(i);
        pendingRequests.push_back(requests[i]);
    }
    if (pending.empty())
    {
        return results;
    }
    auto* clang = ensureClangMaterializedLocked("deduceFunctionMacroCallsBatch");
    if (!clang)
    {
        return results;
    }
    auto fresh = clang->deduceFunctionMacroCallsBatch(pendingRequests);
    const auto batchMutation = clang->takeLastMutationRecord();
    for (std::size_t j = 0; j < pending.size() && j < fresh.size(); ++j)
    {
        const std::size_t i = pending[j];
        if (!fresh[j])
        {
            incrementalCache_.recordInstantiationAbsent(keys[i]);
        }
        else if (!fresh[j]->nonCacheable)
        {
            incrementalCache_.recordInstantiation(keys[i], *fresh[j]);
            if (fresh[j]->instantiated)
            {
                MutationRecord itemMutation;
                if (!fresh[j]->cMacroWrapper.empty())
                {
                    itemMutation.macroWrappers.push_back(fresh[j]->cMacroWrapper);
                }
                else
                {
                    if (fresh[j]->clangUsr && !fresh[j]->clangUsr->empty())
                    {
                        itemMutation.functionUsrs.push_back(*fresh[j]->clangUsr);
                    }
                    itemMutation.recordUsrs = batchMutation.recordUsrs;
                }
                const bool touchesRecords = !itemMutation.recordUsrs.empty();
                recordPendingLiveCaptureLocked(keys[i], touchesRecords, true, *clang, &*fresh[j], requests[i].name,
                                               std::move(itemMutation));
                appliedDeltaKeys_.push_back(keys[i]);
            }
        }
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
    if (*other.odrHash != *self.odrHash)
    {
        return false;
    }
    // T190: the same ODR hash with a different size or alignment is still a different record.
    if (other.sizeBits != self.sizeBits || other.alignmentBits != self.alignmentBits)
    {
        return false;
    }
    if (other.sourceProvenance == self.sourceProvenance)
    {
        return true;
    }
    reason = kRecordCompareProvenanceDiffers;
    return std::nullopt;
}
} // namespace

std::optional<bool> IndexedCppSession::compareRecordFromIndex(const CppInteropSession& other, std::string_view name,
                                                              std::string_view& reason) const
{
    reason = kRecordCompareUnreadableDetail;
    // ODR hashes cannot establish equivalence across language modes or standards.
    // Leave the decision to the structural comparison of the materialized ASTs.
    const auto selfOptions = optionsSnapshot();
    const auto otherOptions = other.optionsSnapshot();
    if (selfOptions.targetTriple != otherOptions.targetTriple || selfOptions.language != otherOptions.language ||
        selfOptions.languageStandard != otherOptions.languageStandard)
    {
        return std::nullopt;
    }
    std::optional<CppHeaderRecordDetail> selfDetail;
    {
        std::lock_guard lock(mutex_);
        if (state_ != CppSessionState::Ready)
        {
            return std::nullopt;
        }
        if (clangSession_)
        {
            reason = kRecordCompareAlreadyLive;
            return std::nullopt;
        }
        if (const auto ov = overlayRecordByName_.find(name); ov != overlayRecordByName_.end())
        {
            CppHeaderRecordDetail detail;
            detail.record = overlayRecords_[ov->second];
            selfDetail = std::move(detail);
        }
        else
        {
            const auto idx = reader_.findUniqueRecordIndex(name);
            if (!idx)
            {
                return std::nullopt;
            }
            CppHeaderRecordDetail detail;
            if (!reader_.readRecordDetail(*idx, detail))
            {
                return std::nullopt;
            }
            selfDetail = std::move(detail);
        }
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
            if (const auto ov = otherIndexed->overlayRecordByName_.find(name);
                ov != otherIndexed->overlayRecordByName_.end())
            {
                otherRead = true;
                answer = compareIndexedRecords(selfDetail->record, otherIndexed->overlayRecords_[ov->second], reason);
            }
            else if (const auto otherIdx = otherIndexed->reader_.findUniqueRecordIndex(name))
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
        {
            for (const auto& record : *snapshot)
            {
                if (record.qualifiedName == name)
                {
                    match = &record;
                    ++matches;
                }
            }
        }
        if (matches != 1)
        {
            reason = kRecordCompareOtherNotIndexed;
            return std::nullopt;
        }
        answer = compareIndexedRecords(selfDetail->record, *match, reason);
    }
    // T192: one count per comparison answered without Clang.
    if (answer)
    {
        basic::PhaseCounters::add("cpp.record-compare.index-hit");
    }
    if (basic::DiagnosticTrace::enabled(basic::DiagnosticTrace::Channel::Compare))
    {
        basic::DiagnosticTrace::write(basic::DiagnosticTrace::Channel::Compare,
                                      "index " + std::string(name) +
                                          " answer=" + (answer ? (*answer ? "equal" : "different") : "none") +
                                          (reason.empty() ? std::string() : " reason=" + std::string(reason)));
    }
    return answer;
}

std::optional<std::string> IndexedCppSession::cppExceptionTypeDescriptor(std::string_view usr) const
{
    std::lock_guard lock(mutex_);
    if (usr.empty())
    {
        return std::nullopt;
    }
    auto* clang = ensureClangMaterializedLocked("cppExceptionTypeDescriptor");
    return clang ? clang->cppExceptionTypeDescriptor(usr) : std::nullopt;
}

// AB0 IA1: from the index while Clang is not materialized; once it is, the live AST answers.
std::optional<bool> IndexedCppSession::declaresRecordUsr(std::string_view usr) const
{
    std::lock_guard lock(mutex_);
    if (state_ != CppSessionState::Ready || usr.empty())
    {
        return std::nullopt;
    }
    if (clangSession_)
    {
        return clangSession_->declaresRecordUsr(usr);
    }
    if (overlayRecordByUsr_.contains(usr))
    {
        return true;
    }
    if (!reader_.isOpen())
    {
        return std::nullopt;
    }
    return usrExistsInIndexLocked(usr);
}

std::optional<bool> IndexedCppSession::structurallyEquivalentRecordFromIndex(const CppInteropSession& other,
                                                                             std::string_view name) const
{
    if (&other == this)
    {
        return true;
    }
    std::string_view reason;
    return compareRecordFromIndex(other, name, reason);
}

std::optional<bool> IndexedCppSession::structurallyEquivalentRecord(const CppInteropSession& other,
                                                                    std::string_view name) const
{
    if (&other == this)
    {
        return true;
    }

    // AB0 T189-T191: the index answers first (equal, and now also different); Clang only when it cannot.
    std::string_view reason;
    if (const auto answer = compareRecordFromIndex(other, name, reason))
    {
        return answer;
    }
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
    if (!selfClang)
    {
        return std::nullopt;
    }

    const CppInteropSession* otherTarget = &other;
    if (const auto* otherIndexed = dynamic_cast<const IndexedCppSession*>(&other))
    {
        auto* otherClang = otherIndexed->materializeForExternalComparison();
        if (!otherClang)
        {
            return std::nullopt;
        }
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
    if (clangSession_)
    {
        clangSession_->releaseAst();
    }
}

CppSessionCloseResult IndexedCppSession::close()
{
    std::lock_guard lock(mutex_);
    if (state_ == CppSessionState::Closed)
    {
        return {};
    }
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
} // namespace nativesharp::interop
