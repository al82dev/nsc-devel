#include "nativesharp/Frontend/ProjectCompilation.h"
#include "nativesharp/Frontend/CppMemberProjectionCache.h"
#include "nativesharp/Basic/DiagnosticTrace.h"

#include "Internal/ProjectPhaseTimer.h"
#include "../Basic/PhaseCounters.h"
#include "CppProviderMemo.h"
#include "nativesharp/Basic/ScopedSubPhaseTimer.h"
#include "Snapshot/PrecompiledSnapshotValidation.h"

#include "nativesharp/Compilation/PrecompiledSemanticSnapshotCodec.h"
#include "nativesharp/Frontend/ArrayReferenceLatePathProof.h"

#include <string>
#include <algorithm>
#include <cctype>
#include <iterator>
#include <map>
#include <system_error>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace nativesharp::frontend
{
namespace
{
using TemplateParents = std::unordered_map<const ast::AstNode*, const ast::AstNode*>;

TemplateParents templateParents(const ast::AstNode* root)
{
    TemplateParents parents;
    if (!root)
    {
        return parents;
    }
    std::vector<const ast::AstNode*> pending{root};
    parents.emplace(root, nullptr);
    while (!pending.empty())
    {
        const auto* node = pending.back();
        pending.pop_back();
        const auto add = [&](const ast::AstNode* child)
        {
            if (child && parents.emplace(child, node).second)
            {
                pending.push_back(child);
            }
        };
        add(node->first());
        add(node->second());
        add(node->third());
        for (const auto* child : node->children())
        {
            add(child);
        }
    }
    return parents;
}

bool earlierBlockLocal(const ast::AstNode* statement, std::string_view name)
{
    if (!statement)
    {
        return false;
    }
    if (statement->kind() == ast::AstNodeKind::VariableDeclarationStatement)
    {
        return statement->text() == name;
    }
    if (statement->kind() == ast::AstNodeKind::DeconstructionDeclarationStatement)
    {
        std::vector<const ast::AstNode*> pending(statement->children().begin(), statement->children().end());
        while (!pending.empty())
        {
            const auto* binding = pending.back();
            pending.pop_back();
            if (!binding)
            {
                continue;
            }
            if (binding->kind() == ast::AstNodeKind::IdentifierExpression)
            {
                if (binding->text() != "_" && binding->text() == name)
                {
                    return true;
                }
            }
            else if (binding->kind() == ast::AstNodeKind::TupleExpression)
            {
                pending.insert(pending.end(), binding->children().begin(), binding->children().end());
            }
        }
        return false;
    }
    if (statement->kind() != ast::AstNodeKind::BlockStatement || statement->auxiliaryText() != "declaration-list")
    {
        return false;
    }
    for (const auto* declaration : statement->children())
    {
        if (declaration && declaration->kind() == ast::AstNodeKind::VariableDeclarationStatement &&
            declaration->text() == name)
        {
            return true;
        }
    }
    return false;
}

// A candidate is removed only when an earlier declaration in an enclosing
// block proves that this unqualified use denotes a local. Other forms remain
// candidates until their own binding rules can be established.
bool provenLocal(const TemplateParents& parents, const CppFunctionDemand& demand)
{
    const auto* expression = demand.syntax;
    if (!expression)
    {
        return false;
    }
    if (demand.directCall)
    {
        if (expression->kind() != ast::AstNodeKind::CallExpression)
        {
            return false;
        }
        expression = expression->first();
    }
    if (!expression || expression->kind() != ast::AstNodeKind::IdentifierExpression ||
        expression->text() != demand.writtenName)
    {
        return false;
    }

    const auto* child = demand.syntax;
    auto current = parents.find(child);
    if (current == parents.end())
    {
        return false;
    }
    while (current->second)
    {
        const auto* parent = current->second;
        if (parent->kind() == ast::AstNodeKind::BlockStatement)
        {
            const auto& statements = parent->children();
            const auto position = std::find(statements.begin(), statements.end(), child);
            if (position != statements.end())
            {
                for (auto it = statements.begin(); it != position; ++it)
                {
                    if (earlierBlockLocal(*it, demand.writtenName))
                    {
                        return true;
                    }
                }
            }
        }
        else if (parent->kind() == ast::AstNodeKind::ForStatement && child != parent->first())
        {
            // The loop variable is in scope in the condition, increment and
            // body, but not before it has been declared in the initializer.
            if (earlierBlockLocal(parent->first(), demand.writtenName))
            {
                return true;
            }
        }
        else if (parent->kind() == ast::AstNodeKind::DeconstructionDeclarationStatement && child != parent->first())
        {
            // Pattern identifiers declare locals or discards; only the initializer is an expression.
            return true;
        }
        else if (parent->kind() == ast::AstNodeKind::CatchClause &&
                 (child == parent->first() || child == parent->second()) && parent->text() == demand.writtenName)
        {
            // The exception variable is visible in both the handler and its filter.
            return true;
        }
        else if ((parent->kind() == ast::AstNodeKind::MethodDeclaration ||
                  parent->kind() == ast::AstNodeKind::FunctionDeclaration ||
                  parent->kind() == ast::AstNodeKind::LambdaExpression) &&
                 child == parent->first())
        {
            // Parameters are children; only the callable or lambda body is their scope.
            for (const auto* parameter : parent->children())
            {
                if (parameter && parameter->kind() == ast::AstNodeKind::ParameterDeclaration &&
                    parameter->text() == demand.writtenName)
                {
                    return true;
                }
            }
        }
        child = parent;
        current = parents.find(parent);
        if (current == parents.end())
        {
            break;
        }
    }
    return false;
}

// AB0 S3a (T084): the memo keys of the demands of one provider call (CppProviderMemo.h). The sessions of each
// project are found as deduceCppTemplateCalls finds them (equivalent project files), once per call.
std::vector<CppProviderMemoDemandKey> cppProviderMemoKeys(const compilation::ProjectGraph& graph,
                                                          std::span<const interop::CppProjectSessions> sessions,
                                                          std::span<const CppFunctionDemand> demands,
                                                          const std::set<const ast::AstNode*>& deducedCalls)
{
    std::vector<std::vector<std::pair<const void*, std::uint64_t>>> generations(graph.projects().size());
    for (std::size_t project = 0; project < graph.projects().size(); ++project)
    {
        for (const auto& group : sessions)
        {
            std::error_code equivalentError;
            if (!std::filesystem::equivalent(group.projectFile, graph.projects()[project].projectFile(),
                                             equivalentError) ||
                equivalentError)
            {
                continue;
            }
            for (const auto& session : group.sessions)
            {
                generations[project].emplace_back(session.get(), session ? session->astGeneration() : 0);
            }
        }
    }
    std::vector<CppProviderMemoDemandKey> keys;
    keys.reserve(demands.size());
    for (const auto& demand : demands)
    {
        CppProviderMemoDemandKey key;
        key.projectOrdinal = demand.projectOrdinal;
        key.syntax = demand.syntax;
        key.writtenName = demand.writtenName;
        key.lookupName = demand.lookupName;
        key.lookupNamespaces = demand.lookupNamespaces;
        key.lexicalNamespace = demand.lexicalNamespace;
        key.importedNamespaces = demand.importedNamespaces;
        key.aliases.assign(demand.aliases.begin(), demand.aliases.end());
        std::sort(key.aliases.begin(), key.aliases.end());
        key.visibleProjects = demand.visibleProjects;
        key.directCall = demand.directCall;
        key.deduced = deducedCalls.contains(demand.syntax);
        key.fileId = demand.fileId.value();
        for (const auto project : demand.visibleProjects)
        {
            if (project < generations.size())
            {
                key.sessionGenerations.insert(key.sessionGenerations.end(), generations[project].begin(),
                                              generations[project].end());
            }
        }
        keys.push_back(std::move(key));
    }
    return keys;
}
} // namespace

std::span<const ProjectCompilation::CppTemplateDemand> ProjectCompilation::cppTemplateDemands() const noexcept
{
    return cppTemplateDemands_;
}

void ProjectCompilation::setReportSink(std::function<void(std::string_view)> sink)
{
    reportSink_ = std::move(sink);
}

std::span<const PrecompiledSnapshotUnit> ProjectCompilation::precompiledSnapshots() const noexcept
{
    return precompiledSnapshots_;
}

std::span<const PrecompiledSyntaxModule> ProjectCompilation::precompiledModules() const noexcept
{
    return precompiledModules_;
}

void ProjectCompilation::setPrecompiledSnapshotCaptureModule(std::string moduleName)
{
    precompiledSnapshotCaptureModule_ = std::move(moduleName);
}

const PrecompiledSnapshotUnit* ProjectCompilation::precompiledSnapshotCapture() const noexcept
{
    return precompiledSnapshotCapture_.has_value() ? &*precompiledSnapshotCapture_ : nullptr;
}

const compilation::ProjectLoadOptions& ProjectCompilation::projectLoadOptions() const noexcept
{
    return projectLoadOptions_;
}

std::size_t ProjectCompilation::compilationJobs() const noexcept
{
    return compilationJobs_;
}

// EN: Plan item 1.7 (subphase `precompiled-snapshot`). For each precompiled module with a restored
//     public API unit: decode its snapshot, check it against the loaded dependencies and the
//     restored tree, and keep it when it passes. A module without a usable snapshot takes today's
//     path, without a diagnostic. With --time the report line gives the loaded and fallback counts
//     and the reason of every fallback.
// ES: Punto 1.7 del plan (subfase `precompiled-snapshot`). Para cada módulo precompilado con una
//     unidad de API pública restaurada: decodifica su snapshot, lo comprueba contra las
//     dependencias cargadas y el árbol restaurado, y lo conserva si pasa. Un módulo sin snapshot
//     utilizable va por la ruta de hoy, sin diagnóstico. Con --time la línea de reporte da las
//     cuentas de cargados y de respaldos y la razón de cada respaldo.
void ProjectCompilation::loadPrecompiledSnapshots()
{
    const internal::ProjectPhaseTimer timing(phaseTimingSink_, progressSink_, startedPhase_, "precompiled-snapshot");
    precompiledSnapshots_.clear();
    precompiledSnapshotCapture_.reset();
    std::vector<compilation::PrecompiledSnapshotDependency> loadedDependencies;
    loadedDependencies.reserve(precompiledModules_.size());
    for (const PrecompiledSyntaxModule& module : precompiledModules_)
    {
        loadedDependencies.push_back({module.moduleName, module.metadataDigest});
    }
    std::size_t fallbacks = 0;
    std::string fallbackReasons;
    for (std::size_t moduleIndex = 0; moduleIndex < precompiledModules_.size(); ++moduleIndex)
    {
        if (moduleIndex >= precompiledApiUnits_.size() || !precompiledApiUnits_[moduleIndex].has_value())
        {
            continue;
        }
        const PrecompiledSyntaxModule& module = precompiledModules_[moduleIndex];
        if (!precompiledSnapshotCaptureModule_.empty() && module.moduleName == precompiledSnapshotCaptureModule_)
        {
            PrecompiledSnapshotUnit& capture = precompiledSnapshotCapture_.emplace();
            capture.unitOrdinal = *precompiledApiUnits_[moduleIndex];
            capture.fileId = units_[capture.unitOrdinal]->fileId();
            capture.moduleName = module.moduleName;
            capture.index.build(units_[capture.unitOrdinal]->syntaxTree());
        }
        std::string reason;
        if (loadPrecompiledSnapshot(module, *precompiledApiUnits_[moduleIndex], loadedDependencies, reason))
        {
            continue;
        }
        ++fallbacks;
        fallbackReasons += " " + module.moduleName + "=" + reason;
    }
    if (reportSink_)
    {
        reportSink_("precompiled-snapshot: loaded=" + std::to_string(precompiledSnapshots_.size()) +
                    " fallback=" + std::to_string(fallbacks) + fallbackReasons);
    }
}

bool ProjectCompilation::loadPrecompiledSnapshot(
    const PrecompiledSyntaxModule& module, std::size_t unitOrdinal,
    std::span<const compilation::PrecompiledSnapshotDependency> loadedDependencies, std::string& reason)
{
    if (!projectLoadOptions_.usePrecompiledSnapshots)
    {
        reason = "disabled";
        return false;
    }
    if (module.surfacePruned)
    {
        reason = "pruned";
        return false;
    }
    if (module.publicApiSnapshot.empty())
    {
        reason = "absent";
        return false;
    }
    PrecompiledSnapshotUnit accepted;
    accepted.unitOrdinal = unitOrdinal;
    accepted.fileId = units_[unitOrdinal]->fileId();
    accepted.moduleName = module.moduleName;
    std::string decodeError;
    if (!compilation::PrecompiledSemanticSnapshotCodec::decode(module.publicApiSnapshot, accepted.snapshot,
                                                               decodeError))
    {
        reason = "decode";
        return false;
    }
    accepted.index.build(units_[unitOrdinal]->syntaxTree());
    if (!validatePrecompiledSnapshot(accepted.snapshot, loadedDependencies, accepted.index, reason))
    {
        return false;
    }
    precompiledSnapshots_.push_back(std::move(accepted));
    return true;
}

std::shared_ptr<void>*& ProjectCompilation::activeCppRecordInventoryCacheSlotRef() noexcept
{
    thread_local std::shared_ptr<void>* slot = nullptr;
    return slot;
}

const ProjectCompilation::CppMemberProjectionSessionScope*&
ProjectCompilation::activeCppMemberProjectionScopeRef() noexcept
{
    thread_local const CppMemberProjectionSessionScope* scope = nullptr;
    return scope;
}

bool ProjectCompilation::projectCppMembersPerLibrary(std::uint8_t activeMask, CppMemberProjectionBundle& outBundle,
                                                     std::string& error)
{
    outBundle = {};
    if (activeMask == 0)
    {
        return true;
    }

    const auto runProviders = [&](CppMemberProjectionBundle& dst) -> bool
    {
        if ((activeMask & 1U) && experimentalCppLifetimeMethodProvider_ &&
            !experimentalCppLifetimeMethodProvider_(*projectGraph_, cppProjectSessions_, *nameLookup_,
                                                    dst.lifetimeMethods, error))
        {
            return false;
        }
        if ((activeMask & 2U) && experimentalCppInstanceMethodProvider_ &&
            !experimentalCppInstanceMethodProvider_(*projectGraph_, cppProjectSessions_, *nameLookup_,
                                                    dst.instanceMethods, error))
        {
            return false;
        }
        if ((activeMask & 4U) && experimentalCppInstanceFieldProvider_ &&
            !experimentalCppInstanceFieldProvider_(*projectGraph_, cppProjectSessions_, *nameLookup_,
                                                   dst.instanceFields, error))
        {
            return false;
        }
        if ((activeMask & 8U) && experimentalCppStaticMethodProvider_ &&
            !experimentalCppStaticMethodProvider_(*projectGraph_, cppProjectSessions_, *nameLookup_, dst.staticMethods,
                                                  error))
        {
            return false;
        }
        if ((activeMask & 16U) && experimentalCppStaticFieldProvider_ &&
            !experimentalCppStaticFieldProvider_(*projectGraph_, cppProjectSessions_, *nameLookup_, dst.staticFields,
                                                 error))
        {
            return false;
        }
        return true;
    };

    bool hasPrecompiledCCatalog = false;
    for (const auto& mod : precompiledModules_)
    {
        if (!mod.cppCTypeCatalog.empty())
        {
            hasPrecompiledCCatalog = true;
            break;
        }
    }

    // Build flat ordered list of (projectOrdinal, referenceIndex, session, key) for all C++ sessions.
    struct LibrarySlot
    {
        std::size_t projectOrdinal = 0;
        std::size_t referenceIndex = 0;
        const interop::CppInteropSession* session = nullptr;
        CppLibraryMemberProjectionKey key;
        std::optional<CppLibraryMemberProjectionEntry> cached;
    };

    std::vector<LibrarySlot> slots;
    bool canUsePerLibrary = !hasPrecompiledCCatalog && !cppProjectSessions_.empty();
    if (canUsePerLibrary)
    {
        for (const auto& group : cppProjectSessions_)
        {
            std::optional<std::size_t> projOrd;
            for (std::size_t p = 0; p < projectGraph_->projects().size(); ++p)
            {
                std::error_code ec;
                if (std::filesystem::equivalent(group.projectFile, projectGraph_->projects()[p].projectFile(), ec) &&
                    !ec)
                {
                    projOrd = p;
                    break;
                }
            }
            if (!projOrd)
            {
                canUsePerLibrary = false;
                break;
            }
            for (std::size_t refIdx = 0; refIdx < group.sessions.size(); ++refIdx)
            {
                const auto& session = group.sessions[refIdx];
                if (!session)
                {
                    canUsePerLibrary = false;
                    break;
                }
                const auto libKey =
                    CppMemberProjectionCache::computeLibraryKey(*projectGraph_, *projOrd, refIdx, *session, activeMask);
                if (!libKey)
                {
                    canUsePerLibrary = false;
                    break;
                }
                slots.push_back(LibrarySlot{*projOrd, refIdx, session.get(), *libKey, std::nullopt});
            }
            if (!canUsePerLibrary)
            {
                break;
            }
        }
    }

    if (!canUsePerLibrary || slots.empty())
    {
        // Safe fallback: whole-project cache (or uncached when persistent cache is disabled).
        const auto cacheKey =
            !hasPrecompiledCCatalog
                ? CppMemberProjectionCache::computeKey(*projectGraph_, cppProjectSessions_, *nameLookup_, activeMask)
                : std::nullopt;
        if (cacheKey && CppMemberProjectionCache::lookup(*cacheKey, outBundle))
        {
            return true;
        }
        if (!runProviders(outBundle))
        {
            return false;
        }
        if (cacheKey)
        {
            CppMemberProjectionCache::store(*cacheKey, outBundle);
        }
        return true;
    }

    const auto typeDigests = CppMemberProjectionCache::computeImportedTypeDigests(*nameLookup_);
    std::set<std::pair<std::size_t, std::size_t>> missedSessions;
    for (auto& slot : slots)
    {
        CppLibraryMemberProjectionEntry entry;
        if (CppMemberProjectionCache::lookupLibrary(slot.key, typeDigests, entry))
        {
            slot.cached = std::move(entry);
        }
        else
        {
            missedSessions.emplace(slot.projectOrdinal, slot.referenceIndex);
        }
    }

    // Demand-set soundness check: if a warm .ns edit starts referencing a C++ record that was not
    // demanded when a library's member projection was cached, its key will not appear in any hit
    // slot's ownedTypeKeys. Invalidate only the hit slot(s) of that project that declare it so its
    // members are projected cleanly without causing false misses on unrelated libraries.
    {
        std::unordered_set<std::string> coveredOwnedKeys;
        for (const auto& slot : slots)
        {
            if (slot.cached)
            {
                coveredOwnedKeys.insert(slot.cached->ownedTypeKeys.begin(), slot.cached->ownedTypeKeys.end());
            }
        }
        std::map<std::size_t, std::vector<std::string>> uncoveredByProject;
        for (const auto& imported : nameLookup_->cppImportedTypes())
        {
            if (imported.isIncomplete || imported.origin != CppImportedTypeOrigin::CppRecord)
            {
                continue;
            }
            const std::string key = imported.identity.key();
            if (!coveredOwnedKeys.contains(key))
            {
                uncoveredByProject[imported.projectOrdinal].push_back(imported.identity.fullyQualifiedName());
            }
        }
        if (!uncoveredByProject.empty())
        {
            for (auto& slot : slots)
            {
                if (!slot.cached || !slot.session)
                {
                    continue;
                }
                const auto it = uncoveredByProject.find(slot.projectOrdinal);
                if (it == uncoveredByProject.end())
                {
                    continue;
                }
                bool declaresUncovered = false;
                if (const auto recs = slot.session->recordsSnapshotShared())
                {
                    std::unordered_set<std::string> wanted;
                    for (const auto& fqn : it->second)
                    {
                        std::string cppName = fqn;
                        for (std::size_t pos = 0; (pos = cppName.find('.', pos)) != std::string::npos; pos += 2)
                        {
                            cppName.replace(pos, 1, "::");
                        }
                        wanted.insert(std::move(cppName));
                    }
                    for (const auto& r : *recs)
                    {
                        if (r.complete && wanted.contains(r.qualifiedName))
                        {
                            declaresUncovered = true;
                            break;
                        }
                    }
                }
                if (declaresUncovered)
                {
                    slot.cached.reset();
                    missedSessions.emplace(slot.projectOrdinal, slot.referenceIndex);
                }
            }
        }
    }

    // Cross-session peer validation: if any library missed, check ONLY whether a missed session
    // actually modified a record shared with a HIT library (by exact peer record digest).
    // Unchanged shared CRT structs (e.g., _iobuf in stb_image_write.h vs Bullet) stay valid!
    if (!missedSessions.empty())
    {
        bool changed = true;
        while (changed)
        {
            changed = false;
            std::map<std::pair<std::size_t, std::size_t>, std::unordered_map<std::string, std::uint64_t>>
                missedRecordDigests;
            for (const auto& slot : slots)
            {
                const std::pair<std::size_t, std::size_t> sess{slot.projectOrdinal, slot.referenceIndex};
                if (!missedSessions.contains(sess) || !slot.session)
                {
                    continue;
                }
                auto& digestMap = missedRecordDigests[sess];
                const auto vol = slot.session->microsoftVolatileSemantics();
                if (const auto recs = slot.session->recordsSnapshotShared())
                {
                    digestMap.reserve(recs->size() * 2 + 8);
                    for (const auto& r : *recs)
                    {
                        const std::uint64_t d = CppMemberProjectionCache::computeRecordPeerDigest(r, vol);
                        // Combine digests if a session has forward + complete declarations of the same name.
                        auto [it, ins] = digestMap.emplace(r.qualifiedName, d);
                        if (!ins && r.complete)
                        {
                            it->second = d;
                        }
                    }
                }
            }
            for (auto& slot : slots)
            {
                if (!slot.cached)
                {
                    continue;
                }
                bool invalidated = false;
                for (const auto& peer : slot.cached->sharedRecordPeers)
                {
                    const std::pair<std::size_t, std::size_t> peerSess{peer.peerProjectOrdinal,
                                                                       peer.peerReferenceIndex};
                    if (!missedSessions.contains(peerSess))
                    {
                        continue;
                    }
                    const auto sessIt = missedRecordDigests.find(peerSess);
                    if (sessIt == missedRecordDigests.end())
                    {
                        invalidated = true;
                        break;
                    }
                    const auto recIt = sessIt->second.find(peer.qualifiedName);
                    if (recIt == sessIt->second.end() || recIt->second != peer.digest)
                    {
                        invalidated = true;
                        break;
                    }
                }
                if (invalidated)
                {
                    slot.cached.reset();
                    missedSessions.emplace(slot.projectOrdinal, slot.referenceIndex);
                    changed = true;
                }
            }
        }
    }

    const std::size_t hitCount = slots.size() - missedSessions.size();
    const std::size_t missCount = missedSessions.size();
    if (hitCount > 0)
    {
        basic::PhaseCounters::add("cpp.member-projection.library-hit", hitCount);
    }
    if (missCount > 0)
    {
        basic::PhaseCounters::add("cpp.member-projection.library-miss", missCount);
    }

    if (missCount == 0)
    {
        basic::PhaseCounters::add("cpp.member-projection.disk-hit");
    }
    else
    {
        basic::PhaseCounters::add("cpp.member-projection.miss");
        std::unordered_map<std::string, std::pair<std::size_t, std::size_t>> ownerToSession;
        std::vector<CppSharedRecordPeerObservation> sharedRecordPeers;
        std::vector<std::pair<std::size_t, std::size_t>> lifetimeMethodSessions;

        CppMemberProjectionSessionScope scope;
        scope.includedSessions = (hitCount > 0) ? &missedSessions : nullptr;
        scope.ownerToSession = &ownerToSession;
        scope.sharedRecordPeers = &sharedRecordPeers;
        scope.lifetimeMethodSessions = &lifetimeMethodSessions;

        CppMemberProjectionBundle freshBundle;
        {
            const ScopedCppMemberProjectionScope scopeGuard(&scope);
            if (!runProviders(freshBundle))
            {
                return false;
            }
        }

        // Partition freshly projected members back into their owning libraries.
        std::map<std::pair<std::size_t, std::size_t>, CppMemberProjectionBundle> freshBySession;
        bool partitionValid = true;
        if ((activeMask & 1U) && experimentalCppLifetimeMethodProvider_)
        {
            if (lifetimeMethodSessions.size() != freshBundle.lifetimeMethods.size())
            {
                partitionValid = false;
            }
            else
            {
                for (std::size_t i = 0; i < freshBundle.lifetimeMethods.size(); ++i)
                {
                    freshBySession[lifetimeMethodSessions[i]].lifetimeMethods.push_back(
                        std::move(freshBundle.lifetimeMethods[i]));
                }
            }
        }
        const auto partitionByOwner = [&](auto& vec, auto memberPtr)
        {
            for (auto& item : vec)
            {
                const auto it = ownerToSession.find(item.ownerIdentityKey);
                if (it == ownerToSession.end())
                {
                    partitionValid = false;
                    return;
                }
                (freshBySession[it->second].*memberPtr).push_back(std::move(item));
            }
        };
        if (partitionValid)
        {
            partitionByOwner(freshBundle.instanceMethods, &CppMemberProjectionBundle::instanceMethods);
        }
        if (partitionValid)
        {
            partitionByOwner(freshBundle.instanceFields, &CppMemberProjectionBundle::instanceFields);
        }
        if (partitionValid)
        {
            partitionByOwner(freshBundle.staticMethods, &CppMemberProjectionBundle::staticMethods);
        }
        if (partitionValid)
        {
            partitionByOwner(freshBundle.staticFields, &CppMemberProjectionBundle::staticFields);
        }

        if (!partitionValid)
        {
            // Custom/unattributed test provider fallback: re-run unfiltered and skip per-library store.
            outBundle = {};
            return runProviders(outBundle);
        }

        std::map<std::pair<std::size_t, std::size_t>, std::vector<std::string>> ownedKeysBySession;
        for (const auto& [ownerKey, sess] : ownerToSession)
        {
            ownedKeysBySession[sess].push_back(ownerKey);
        }

        std::map<std::pair<std::size_t, std::size_t>, std::vector<CppSharedRecordPeerDigest>> peersBySession;
        std::set<std::tuple<std::size_t, std::size_t, std::size_t, std::size_t, std::string>> seenPeers;
        for (const auto& obs : sharedRecordPeers)
        {
            const auto ownerIt = ownerToSession.find(obs.ownerIdentityKey);
            if (ownerIt == ownerToSession.end())
            {
                continue;
            }
            const auto& ownerSess = ownerIt->second;
            if (!seenPeers
                     .emplace(ownerSess.first, ownerSess.second, obs.peerProjectOrdinal, obs.peerReferenceIndex,
                              obs.qualifiedName)
                     .second)
            {
                continue;
            }
            peersBySession[ownerSess].push_back(CppSharedRecordPeerDigest{
                obs.peerProjectOrdinal, obs.peerReferenceIndex, obs.qualifiedName, obs.digest});
        }

        for (auto& slot : slots)
        {
            if (slot.cached)
            {
                continue;
            }
            const std::pair<std::size_t, std::size_t> sess{slot.projectOrdinal, slot.referenceIndex};
            CppLibraryMemberProjectionEntry entry;
            if (const auto it = freshBySession.find(sess); it != freshBySession.end())
            {
                entry.bundle = std::move(it->second);
            }
            const auto& ownedKeys = ownedKeysBySession[sess];
            entry.ownedTypeKeys = ownedKeys;
            entry.referencedTypeDigests =
                CppMemberProjectionCache::collectReferencedTypeDigests(entry.bundle, ownedKeys, typeDigests);
            if (const auto pit = peersBySession.find(sess); pit != peersBySession.end())
            {
                entry.sharedRecordPeers = std::move(pit->second);
            }
            CppMemberProjectionCache::storeLibrary(slot.key, entry);
            slot.cached = std::move(entry);
        }
    }

    // Merge all libraries' bundles in deterministic (projectOrdinal, referenceIndex) order.
    std::size_t nLife = 0, nInstM = 0, nInstF = 0, nStatM = 0, nStatF = 0;
    for (const auto& slot : slots)
    {
        if (!slot.cached)
        {
            continue;
        }
        nLife += slot.cached->bundle.lifetimeMethods.size();
        nInstM += slot.cached->bundle.instanceMethods.size();
        nInstF += slot.cached->bundle.instanceFields.size();
        nStatM += slot.cached->bundle.staticMethods.size();
        nStatF += slot.cached->bundle.staticFields.size();
    }
    outBundle.lifetimeMethods.reserve(nLife);
    outBundle.instanceMethods.reserve(nInstM);
    outBundle.instanceFields.reserve(nInstF);
    outBundle.staticMethods.reserve(nStatM);
    outBundle.staticFields.reserve(nStatF);
    for (auto& slot : slots)
    {
        if (!slot.cached)
        {
            continue;
        }
        auto& b = slot.cached->bundle;
        outBundle.lifetimeMethods.insert(outBundle.lifetimeMethods.end(),
                                         std::make_move_iterator(b.lifetimeMethods.begin()),
                                         std::make_move_iterator(b.lifetimeMethods.end()));
        outBundle.instanceMethods.insert(outBundle.instanceMethods.end(),
                                         std::make_move_iterator(b.instanceMethods.begin()),
                                         std::make_move_iterator(b.instanceMethods.end()));
        outBundle.instanceFields.insert(outBundle.instanceFields.end(),
                                        std::make_move_iterator(b.instanceFields.begin()),
                                        std::make_move_iterator(b.instanceFields.end()));
        outBundle.staticMethods.insert(outBundle.staticMethods.end(), std::make_move_iterator(b.staticMethods.begin()),
                                       std::make_move_iterator(b.staticMethods.end()));
        outBundle.staticFields.insert(outBundle.staticFields.end(), std::make_move_iterator(b.staticFields.begin()),
                                      std::make_move_iterator(b.staticFields.end()));
    }
    return true;
}

// EN: Builds the member model with the accepted snapshots (plan 3.3) and, in the reference
//     compilation of a producer, with the FileId of the captured API unit.
// ES: Construye el modelo de miembros con los snapshots aceptados (plan 3.3) y, en la compilación
//     de referencia de un productor, con el FileId de la unidad de API capturada.
bool ProjectCompilation::buildMemberModel(std::string& error)
{
    const ScopedCppRecordInventoryCacheSlot recordCacheScope(*this);
    memberModel_ = std::make_unique<ProjectMemberModel>(lifetime_->indexes());
    {
        const basic::ScopedSubPhaseTimer providersTimer(phaseTimingSink_, "members.cpp-providers");
        const std::uint8_t activeMask =
            (experimentalCppLifetimeMethodProvider_ ? 1U : 0U) | (experimentalCppInstanceMethodProvider_ ? 2U : 0U) |
            (experimentalCppInstanceFieldProvider_ ? 4U : 0U) | (experimentalCppStaticMethodProvider_ ? 8U : 0U) |
            (experimentalCppStaticFieldProvider_ ? 16U : 0U);
        CppMemberProjectionBundle bundle;
        if (!projectCppMembersPerLibrary(activeMask, bundle, error))
        {
            return false;
        }
        if (experimentalCppLifetimeMethodProvider_ &&
            !memberModel_->setExperimentalCppLifetimeMethods(std::move(bundle.lifetimeMethods), error))
        {
            return false;
        }
        if (experimentalCppInstanceMethodProvider_ &&
            !memberModel_->setExperimentalCppInstanceMethods(std::move(bundle.instanceMethods), error))
        {
            return false;
        }
        if (experimentalCppInstanceFieldProvider_ &&
            !memberModel_->setExperimentalCppInstanceFields(std::move(bundle.instanceFields), error))
        {
            return false;
        }
        if (experimentalCppStaticMethodProvider_ &&
            !memberModel_->setExperimentalCppStaticMethods(std::move(bundle.staticMethods), error))
        {
            return false;
        }
        if (experimentalCppStaticFieldProvider_ &&
            !memberModel_->setExperimentalCppStaticFields(std::move(bundle.staticFields), error))
        {
            return false;
        }
    }
    // T10-05: re-enable .nsmeta member snapshots for precompiled modules whose project/namespaces
    // receive no C++ imported types or C++ namespaces (such as NativeSharp.Core).
    if (!precompiledSnapshots_.empty())
    {
        const bool hasAnyCppMemberProvider = static_cast<bool>(experimentalCppLifetimeMethodProvider_) ||
                                             static_cast<bool>(experimentalCppInstanceMethodProvider_) ||
                                             static_cast<bool>(experimentalCppInstanceFieldProvider_) ||
                                             static_cast<bool>(experimentalCppStaticMethodProvider_) ||
                                             static_cast<bool>(experimentalCppStaticFieldProvider_);
        if (!hasAnyCppMemberProvider)
        {
            memberModel_->setPrecompiledSnapshots(precompiledSnapshots_);
        }
        else
        {
            std::unordered_set<std::size_t> projectsWithCppTypes;
            for (const auto& imported : nameLookup_->cppImportedTypes())
            {
                projectsWithCppTypes.insert(imported.projectOrdinal);
            }
            std::unordered_set<std::size_t> projectsWithCppNamespaces;
            for (const auto& [projOrdinal, ns] : nameLookup_->importedNamespaces())
            {
                if (!ns.empty())
                {
                    projectsWithCppNamespaces.insert(projOrdinal);
                }
            }
            std::vector<PrecompiledSnapshotUnit> safeSnapshots;
            safeSnapshots.reserve(precompiledSnapshots_.size());
            for (const auto& snap : precompiledSnapshots_)
            {
                if (snap.unitOrdinal >= units_.size() || !units_[snap.unitOrdinal])
                {
                    continue;
                }
                const std::size_t projOrdinal = units_[snap.unitOrdinal]->projectOrdinal();
                if (!projectsWithCppTypes.contains(projOrdinal) && !projectsWithCppNamespaces.contains(projOrdinal))
                {
                    safeSnapshots.push_back(snap);
                }
            }
            if (!safeSnapshots.empty())
            {
                memberModel_->setPrecompiledSnapshots(safeSnapshots);
            }
        }
    }
    if (!experimentalCppLifetimeMethodProvider_ && !experimentalCppInstanceMethodProvider_ &&
        !experimentalCppInstanceFieldProvider_ && !experimentalCppStaticMethodProvider_ &&
        !experimentalCppStaticFieldProvider_ && precompiledSnapshotCapture_.has_value())
    {
        memberModel_->setPrecompiledSnapshotCaptureFile(units_[precompiledSnapshotCapture_->unitOrdinal]->fileId());
    }
    {
        const basic::ScopedSubPhaseTimer buildTimer(phaseTimingSink_, "members.member-model-build");
        if (!memberModel_->build(*nameLookup_, units_, diagnostics_, genericModel_.get()))
        {
            return false;
        }
    }
    if (reportSink_ && !precompiledSnapshots_.empty())
    {
        reportSink_("precompiled-snapshot-install: members=" +
                    std::to_string(memberModel_->installedSnapshotMemberCount()));
    }
    return true;
}

// EN: Builds the namespace function model with the accepted snapshots (plan 3.4) and, in the
//     reference compilation of a producer, with the FileId of the captured API unit.
// ES: Construye el modelo de funciones de namespace con los snapshots aceptados (plan 3.4) y, en la
//     compilación de referencia de un productor, con el FileId de la unidad de API capturada.
bool ProjectCompilation::buildNamespaceFunctionModel(std::string& error)
{
    const ScopedCppRecordInventoryCacheSlot recordCacheScope(*this);
    // AB0 V1 (B4): the namespace function model is rebuilt whole on every deduction round too; the trace
    //     names each rebuild so the rounds can be counted against the time the phase took.
    basic::DiagnosticTrace::write(basic::DiagnosticTrace::Channel::Model, "rebuild namespace-function-model");
    namespaceFunctionModel_ = std::make_unique<ProjectNamespaceFunctionModel>();
    cppTemplateDemands_.clear();
    namespaceDiagnosticsBegin_ = diagnostics_.diagnostics().size();
    std::vector<NamespaceStateSymbol> importedStates = experimentalCppImportedStates_;
    if (cppFunctionProvider_ || cppGlobalProvider_)
    {
        // AB0 S3b (T088): the observer pass walks every unit; between deduction rounds its inputs are the same
        // unless the member model or the generic model grew, so its demands are reused (cppObserverDemands_).
        const std::vector<std::uintptr_t> observerKey{
            reinterpret_cast<std::uintptr_t>(nameLookup_.get()),
            reinterpret_cast<std::uintptr_t>(memberModel_.get()),
            memberModel_ ? memberModel_->members().size() : 0,
            reinterpret_cast<std::uintptr_t>(genericModel_.get()),
            genericModel_ ? genericModel_->templates().size() : 0,
            genericModel_ ? genericModel_->specializations().size() : 0,
            units_.size(),
            precompiledSnapshots_.size(),
            precompiledSnapshotCapture_ ? precompiledSnapshotCapture_->unitOrdinal + 1 : 0};
        const bool observerReused = cppObserverDemands_ && cppObserverDemands_->key == observerKey;
        if (observerReused)
        {
            basic::PhaseCounters::add("cpp.ns-model.observer-reused");
        }
        else
        {
            ProjectNamespaceFunctionModel observer;
            observer.setCaptureCppFunctionDemands(true);
            observer.setPrecompiledSnapshots(precompiledSnapshots_);
            if (precompiledSnapshotCapture_.has_value())
            {
                observer.setPrecompiledSnapshotCaptureFile(units_[precompiledSnapshotCapture_->unitOrdinal]->fileId());
            }
            diagnostics::DiagnosticEngine observerDiagnostics;
            bool observerBuilt = false;
            {
                const basic::ScopedSubPhaseTimer observerTimer(phaseTimingSink_, "members.ns-observer");
                observerBuilt =
                    observer.build(*nameLookup_, *memberModel_, units_, observerDiagnostics, genericModel_.get());
            }
            if (!observerBuilt)
            {
                cppObserverDemands_.reset();
                namespaceFunctionModel_->setPrecompiledSnapshots(precompiledSnapshots_);
                if (precompiledSnapshotCapture_.has_value())
                {
                    namespaceFunctionModel_->setPrecompiledSnapshotCaptureFile(
                        units_[precompiledSnapshotCapture_->unitOrdinal]->fileId());
                }
                namespaceFunctionModel_->build(*nameLookup_, *memberModel_, units_, diagnostics_, genericModel_.get());
                return false;
            }
            cppObserverDemands_.emplace();
            cppObserverDemands_->key = observerKey;
            const auto captured = observer.cppFunctionDemands();
            cppObserverDemands_->demands.assign(captured.begin(), captured.end());
        }
        const std::span<const CppFunctionDemand> observedDemands = cppObserverDemands_->demands;
        std::vector<CppFunctionDemand> effectiveDemands(observedDemands.begin(), observedDemands.end());
        // X2: the deduced member function template specializations. / Las especializaciones deducidas.
        effectiveDemands.insert(effectiveDemands.end(), cppMemberTemplateDemands_.begin(),
                                cppMemberTemplateDemands_.end());
        if (!cppProjectSessions_.empty() && genericModel_)
        {
            std::unordered_multimap<const ast::AstNode*, const GenericTemplateRecord*> owners;
            std::unordered_map<const GenericTemplateRecord*, TemplateParents> parentIndexes;
            for (const auto& record : genericModel_->templates())
            {
                parentIndexes.emplace(&record, templateParents(record.syntax));
                for (const auto& candidate : record.foreignReferenceCandidates)
                {
                    if (candidate.syntax && !candidate.typeSyntax)
                    {
                        owners.emplace(candidate.syntax, &record);
                    }
                }
            }
            effectiveDemands.erase(std::remove_if(effectiveDemands.begin(), effectiveDemands.end(),
                                                  [&](const CppFunctionDemand& demand)
                                                  {
                                                      const auto [first, last] = owners.equal_range(demand.syntax);
                                                      bool hasOwner = false;
                                                      for (auto owner = first; owner != last; ++owner)
                                                      {
                                                          if (owner->second->projectOrdinal != demand.projectOrdinal)
                                                          {
                                                              continue;
                                                          }
                                                          hasOwner = true;
                                                          if (!provenLocal(parentIndexes.at(owner->second), demand))
                                                          {
                                                              return false;
                                                          }
                                                      }
                                                      return hasOwner;
                                                  }),
                                   effectiveDemands.end());
            for (const auto& demand : effectiveDemands)
            {
                const auto [first, last] = owners.equal_range(demand.syntax);
                for (auto owner = first; owner != last; ++owner)
                {
                    if (owner->second->projectOrdinal == demand.projectOrdinal)
                    {
                        cppTemplateDemands_.push_back({owner->second->canonicalKey, demand});
                    }
                }
                // EN: T10-016. An operator expression is not a foreign name of the template, so the template
                //     whose body contains it owns its operator demand.
                // ES: T10-016. Una expresion de operador no es un nombre externo de la plantilla; la plantilla
                //     cuyo cuerpo la contiene es duena de su demanda de operador.
                const auto& name = demand.lookupName;
                if (first != last || !demand.syntax || name.size() <= 8 || !name.starts_with("operator") ||
                    std::isalnum(static_cast<unsigned char>(name[8])) || name[8] == '_')
                {
                    continue;
                }
                for (const auto& record : genericModel_->templates())
                {
                    if (record.projectOrdinal == demand.projectOrdinal &&
                        parentIndexes.at(&record).contains(demand.syntax))
                    {
                        cppTemplateDemands_.push_back({record.canonicalKey, demand});
                    }
                }
            }
        }
        // EN: L-120. An assignment in an instantiated generic can target a C++ record supplied
        //     by its consumer. Discover the imported records already bound inside each closed
        //     specialization, and request the assignment-operator inventory of their owning projects.
        //     This does not add consumer projects to the template's ordinary lookup environment.
        // ES: L-120. Una asignacion en un generico instanciado puede usar un record C++ del
        //     consumidor. Descubre los records importados ya resueltos dentro de cada especializacion
        //     y solicita el inventario de asignacion de sus proyectos duenos. No agrega los
        //     proyectos consumidores al entorno ordinario de busqueda de la plantilla.
        if (nameLookup_ != nullptr && genericModel_ != nullptr)
        {
            std::unordered_map<std::string, std::vector<std::size_t>> ownersByTemplate;
            for (const auto& specialization : genericModel_->specializations())
            {
                if (specialization.specializedSyntax == nullptr)
                {
                    continue;
                }
                std::vector<const ast::AstNode*> pending{specialization.specializedSyntax};
                std::unordered_set<const ast::AstNode*> visited;
                while (!pending.empty())
                {
                    const auto* node = pending.back();
                    pending.pop_back();
                    if (node == nullptr || !visited.insert(node).second)
                    {
                        continue;
                    }
                    if (const auto* type = node->typeSyntax())
                    {
                        const auto ordinal = nameLookup_->resolvedTypeOrdinal(type);
                        const auto* imported = ordinal ? nameLookup_->cppImportedType(*ordinal) : nullptr;
                        if (imported != nullptr && imported->origin == CppImportedTypeOrigin::CppRecord)
                        {
                            auto& owners = ownersByTemplate[specialization.templateKey];
                            if (std::find(owners.begin(), owners.end(), imported->projectOrdinal) == owners.end())
                            {
                                owners.push_back(imported->projectOrdinal);
                            }
                        }
                    }
                    pending.push_back(node->first());
                    pending.push_back(node->second());
                    pending.push_back(node->third());
                    for (const auto* child : node->children())
                    {
                        pending.push_back(child);
                    }
                }
            }
            std::vector<CppFunctionDemand> instantiatedAssignments;
            for (const auto& request : cppTemplateDemands_)
            {
                if (request.demand.lookupName != "operator=")
                {
                    continue;
                }
                const auto owners = ownersByTemplate.find(request.templateKey);
                if (owners == ownersByTemplate.end())
                {
                    continue;
                }
                for (const auto owner : owners->second)
                {
                    CppFunctionDemand demand = request.demand;
                    demand.visibleProjects = {owner};
                    instantiatedAssignments.push_back(std::move(demand));
                }
            }
            effectiveDemands.insert(effectiveDemands.end(), instantiatedAssignments.begin(),
                                    instantiatedAssignments.end());
        }
        // EN: T13-005. A direct call whose lookup reaches a C++ function template of a visible project, before
        //     its template arguments are deduced.
        // ES: T13-005. Una llamada directa cuya busqueda alcanza una plantilla de funcion C++ de un proyecto
        //     visible, antes de deducir sus argumentos de plantilla.
        if ((cppTemplateDeductionRound_ < kCppTemplateDeductionRounds &&
             (!cppFunctionTemplates_.empty() || !cppFunctionMacros_.empty())) ||
            !cppUnimportedMacros_.empty())
        {
            std::unordered_map<const ast::AstNode*, CppTemplateCallSite> sites;
            for (const auto& demand : effectiveDemands)
            {
                if (!demand.directCall || !demand.syntax || demand.lookupName.empty())
                {
                    continue;
                }
                // T14-003: a macro is a name of the global scope of the translation unit. / Una macro es global.
                bool macro = false;
                if (std::find(demand.lookupNamespaces.begin(), demand.lookupNamespaces.end(), "") !=
                    demand.lookupNamespaces.end())
                {
                    for (const auto project : demand.visibleProjects)
                    {
                        if (const auto macros = cppUnimportedMacros_.find(project);
                            macros != cppUnimportedMacros_.end())
                        {
                            if (const auto found = macros->second.find(demand.lookupName);
                                found != macros->second.end())
                            {
                                sites.emplace(demand.syntax,
                                              CppTemplateCallSite{project, {demand.lookupName}, found->second});
                                macro = true;
                                break;
                            }
                        }
                    }
                }
                // EN: T19-003. Before the expansion, a call to a C function-like macro records its argument types like
                //     a call to a function template; afterwards it calls the wrappers imported under the macro's name.
                // ES: T19-003. Antes de la expansion, una llamada a una macro de funcion C registra los tipos de sus
                //     argumentos como una llamada a una plantilla; despues llama a los envoltorios con el nombre de la
                //     macro.
                if (!macro && std::find(demand.lookupNamespaces.begin(), demand.lookupNamespaces.end(), "") !=
                                  demand.lookupNamespaces.end())
                {
                    for (const auto project : demand.visibleProjects)
                    {
                        if (const auto macros = cppFunctionMacros_.find(project);
                            macros != cppFunctionMacros_.end() && macros->second.contains(demand.lookupName))
                        {
                            if (cppTemplateCallPending(demand.syntax))
                            {
                                CppTemplateCallSite site{project, {demand.lookupName}, {}, true, {}};
                                if (const auto tokens = cppFunctionMacroTokens_.find(project);
                                    tokens != cppFunctionMacroTokens_.end())
                                {
                                    if (const auto found = tokens->second.find(demand.lookupName);
                                        found != tokens->second.end())
                                    {
                                        site.tokenParameters = found->second;
                                    }
                                }
                                sites.emplace(demand.syntax, std::move(site));
                            }
                            macro = true;
                            break;
                        }
                    }
                }
                if (macro || !cppTemplateCallPending(demand.syntax))
                {
                    continue;
                }
                for (const auto project : demand.visibleProjects)
                {
                    const auto templates = cppFunctionTemplates_.find(project);
                    if (templates == cppFunctionTemplates_.end())
                    {
                        continue;
                    }
                    CppTemplateCallSite site;
                    site.projectOrdinal = project;
                    for (const auto& ns : demand.lookupNamespaces)
                    {
                        std::string qualified;
                        for (const char c : ns)
                        {
                            qualified += c == '.' ? std::string("::") : std::string(1, c);
                        }
                        if (!qualified.empty())
                        {
                            qualified += "::";
                        }
                        qualified += demand.lookupName;
                        if (templates->second.contains(qualified) &&
                            std::find(site.qualifiedNames.begin(), site.qualifiedNames.end(), qualified) ==
                                site.qualifiedNames.end())
                        {
                            site.qualifiedNames.push_back(std::move(qualified));
                        }
                    }
                    if (!site.qualifiedNames.empty())
                    {
                        sites.emplace(demand.syntax, std::move(site));
                        break;
                    }
                }
            }
            namespaceFunctionModel_->setCppTemplateCallSites(std::move(sites));
        }
        // AB0 T204: the demands the providers project against the distinct ones among them (same project,
        //     call kind, visible projects, lookup namespaces and name): the repeats within one round.
        {
            std::unordered_set<std::string> distinctDemands;
            std::string demandKey;
            for (const auto& demand : effectiveDemands)
            {
                demandKey = std::to_string(demand.projectOrdinal) + (demand.directCall ? "|d|" : "|n|");
                for (const auto project : demand.visibleProjects)
                {
                    demandKey += std::to_string(project) + ",";
                }
                demandKey += '';
                for (const auto& ns : demand.lookupNamespaces)
                {
                    demandKey += ns + '';
                }
                demandKey += '';
                demandKey += demand.lookupName;
                distinctDemands.insert(demandKey);
            }
            basic::PhaseCounters::add("cpp.demands.projected", effectiveDemands.size());
            basic::PhaseCounters::add("cpp.demands.distinct", distinctDemands.size());
        }
        // T19-040: the calls that call their own macro wrapper. / Las llamadas que llaman su propio envoltorio.
        namespaceFunctionModel_->setCppMacroCallWrappers(cppMacroCallWrappers_);
        namespaceFunctionModel_->setCppMemberTemplateSelections(cppMemberTemplateSelections_);
        if (cppFunctionProvider_)
        {
            const basic::ScopedSubPhaseTimer funcsTimer(phaseTimingSink_, "members.cpp-functions-provider");
            // AB0 S0 (T019): one count per demand that goes through the C/C++ function provider in this build.
            basic::PhaseCounters::add("cpp.ns-model.function-provider", effectiveDemands.size());
            std::vector<NamespaceFunctionSymbol> functions;
            std::vector<interop::CppDeferredFunctionCandidate> deferred;
            // AB0 S3a (T084): the previous round's answer for exactly these demands and session generations is
            // served from the memo; otherwise consult persistent CppMemberProjectionCache, or incrementally
            // project only newly deduced demands against the previous round's base.
            if (!cppProviderMemo_)
            {
                cppProviderMemo_ = std::make_shared<CppProviderMemo>();
            }
            const auto functionKey = CppProviderMemo::callKey(
                cppProviderMemoKeys(*projectGraph_, cppProjectSessions_, effectiveDemands, cppDeducedTemplateCalls_));
            const auto fnCacheKey = CppMemberProjectionCache::computeFunctionsKey(
                *projectGraph_, cppProjectSessions_, *nameLookup_, precompiledModules_, effectiveDemands);
            bool usedPersistentHit = false;
            if (const auto* memo = cppProviderMemo_->findFunctions(functionKey))
            {
                functions = memo->functions;
                deferred = memo->deferred;
                usedPersistentHit = true;
            }
            else if (fnCacheKey &&
                     CppMemberProjectionCache::lookupFunctions(*fnCacheKey, effectiveDemands, functions, deferred))
            {
                usedPersistentHit = true;
            }
            else
            {
                bool mergedIncrementally = false;
                if (cppHasLastDeductionRound_)
                {
                    if (const auto* base = cppProviderMemo_->incrementalFunctionBase();
                        base && base->nameLookup == nameLookup_.get())
                    {
                        std::unordered_set<std::string_view> baseSigSet;
                        baseSigSet.reserve(base->demandSignatures.size() * 2 + 8);
                        for (const auto& s : base->demandSignatures)
                        {
                            baseSigSet.insert(s);
                        }

                        std::vector<CppFunctionDemand> deltaDemands;
                        std::unordered_set<const ast::AstNode*> deltaSyntaxes;
                        std::unordered_set<std::string> touchedNames = cppLastRoundDeducedFunctionNames_;
                        for (const auto& d : effectiveDemands)
                        {
                            if (d.lookupName.empty())
                            {
                                continue;
                            }
                            const bool touched =
                                touchedNames.contains(d.lookupName) ||
                                (cppLastRoundDeducedOperators_ &&
                                 CppMemberProjectionCache::isCppOperatorDemandName(d.lookupName)) ||
                                !baseSigSet.contains(CppMemberProjectionCache::canonicalFunctionDemandSignature(d));
                            if (touched)
                            {
                                deltaDemands.push_back(d);
                                if (d.syntax)
                                {
                                    deltaSyntaxes.insert(d.syntax);
                                }
                                touchedNames.insert(d.lookupName);
                            }
                        }

                        if (deltaDemands.empty())
                        {
                            functions = base->result.functions;
                            deferred = base->result.deferred;
                            mergedIncrementally = true;
                            basic::PhaseCounters::add("cpp.function-projection.incremental-reuse");
                        }
                        else if (deltaDemands.size() * 2U < effectiveDemands.size())
                        {
                            std::vector<NamespaceFunctionSymbol> deltaFunctions;
                            std::vector<interop::CppDeferredFunctionCandidate> deltaDeferred;
                            if (!cppFunctionProvider_(*projectGraph_, cppProjectSessions_, units_, deltaDemands,
                                                      deltaFunctions, deltaDeferred, error))
                            {
                                return false;
                            }

                            const auto isNameTouched = [&](std::string_view rawName)
                            {
                                if (rawName.starts_with("__nsc_cpp_byvalue_direct_"))
                                {
                                    rawName.remove_prefix(25);
                                }
                                if (touchedNames.contains(std::string(rawName)))
                                {
                                    return true;
                                }
                                if (cppLastRoundDeducedOperators_ &&
                                    CppMemberProjectionCache::isCppOperatorDemandName(rawName))
                                {
                                    return true;
                                }
                                return false;
                            };

                            functions.reserve(base->result.functions.size() + deltaFunctions.size());
                            std::set<std::tuple<std::size_t, std::string, std::string, std::string>> seenFn;
                            for (const auto& fn : base->result.functions)
                            {
                                if (isNameTouched(fn.name))
                                {
                                    continue;
                                }
                                if (seenFn.emplace(fn.projectOrdinal, fn.namespaceName, fn.name, fn.mangledName).second)
                                {
                                    functions.push_back(fn);
                                }
                            }
                            for (auto& fn : deltaFunctions)
                            {
                                if (seenFn.emplace(fn.projectOrdinal, fn.namespaceName, fn.name, fn.mangledName).second)
                                {
                                    functions.push_back(std::move(fn));
                                }
                            }

                            deferred.reserve(base->result.deferred.size() + deltaDeferred.size());
                            for (const auto& cand : base->result.deferred)
                            {
                                if (deltaSyntaxes.contains(cand.syntax))
                                {
                                    continue;
                                }
                                if (cand.declaration && isNameTouched(cand.declaration->name))
                                {
                                    continue;
                                }
                                deferred.push_back(cand);
                            }
                            for (auto& cand : deltaDeferred)
                            {
                                deferred.push_back(std::move(cand));
                            }

                            mergedIncrementally = true;
                            basic::PhaseCounters::add("cpp.function-projection.incremental-merge");
                        }
                    }
                }
                if (!mergedIncrementally)
                {
                    if (!cppFunctionProvider_(*projectGraph_, cppProjectSessions_, units_, effectiveDemands, functions,
                                              deferred, error))
                    {
                        return false;
                    }
                }
            }
            cppHasLastDeductionRound_ = false;
            cppLastRoundDeducedOperators_ = false;
            cppLastRoundDeducedFunctionNames_.clear();
            // PF2: There is a deferred candidate per call site. Each one is checked against the demands of its own
            //     call syntax, and each declaring reference is checked once, instead of scanning every demand and
            //     querying the file system again for every candidate.
            std::unordered_multimap<const ast::AstNode*, const CppFunctionDemand*> demandsBySyntax;
            for (const auto& item : effectiveDemands)
            {
                demandsBySyntax.emplace(item.syntax, &item);
            }
            std::map<std::tuple<std::size_t, std::filesystem::path, std::size_t>, bool> checkedReferences;
            for (const auto& candidate : deferred)
            {
                const auto belongs = [&](const CppFunctionDemand& item)
                {
                    if (item.syntax != candidate.syntax || item.projectOrdinal != candidate.consumerProject ||
                        item.directCall != candidate.directCall ||
                        std::find(item.visibleProjects.begin(), item.visibleProjects.end(),
                                  candidate.declarationProject) == item.visibleProjects.end())
                    {
                        return false;
                    }
                    // T10-016: an operator demand is looked up in the namespaces associated with its operands,
                    // which the C++ provider adds; the declaration only has to be that operator.
                    const auto& name = item.lookupName;
                    if (name.size() > 8 && name.starts_with("operator") &&
                        !std::isalnum(static_cast<unsigned char>(name[8])) && name[8] != '_')
                    {
                        return candidate.declaration->name == name;
                    }
                    for (const auto& ns : item.lookupNamespaces)
                    {
                        std::string qualified;
                        for (const char c : ns)
                        {
                            qualified += c == '.' ? "::" : std::string(1, c);
                        }
                        if (!qualified.empty())
                        {
                            qualified += "::";
                        }
                        qualified += item.lookupName;
                        if (qualified == candidate.declaration->qualifiedName)
                        {
                            return true;
                        }
                    }
                    return false;
                };
                bool demandFound = false;
                const auto sameSyntax = demandsBySyntax.equal_range(candidate.syntax);
                for (auto item = sameSyntax.first; item != sameSyntax.second && !demandFound; ++item)
                {
                    demandFound = belongs(*item->second);
                }
                const auto validReference =
                    [&](std::size_t project, const std::filesystem::path& file, std::size_t reference)
                {
                    const auto key = std::make_tuple(project, file, reference);
                    const auto checked = checkedReferences.find(key);
                    if (checked != checkedReferences.end())
                    {
                        return checked->second;
                    }
                    bool valid = false;
                    if (project < projectGraph_->projects().size())
                    {
                        std::error_code ownerError;
                        const auto& owner = projectGraph_->projects()[project].projectFile();
                        if (std::filesystem::equivalent(file, owner, ownerError) && !ownerError)
                        {
                            for (const auto& group : cppProjectSessions_)
                            {
                                std::error_code groupError;
                                if (std::filesystem::equivalent(group.projectFile, owner, groupError) && !groupError &&
                                    reference < group.sessions.size())
                                {
                                    valid = true;
                                    break;
                                }
                            }
                        }
                    }
                    checkedReferences.emplace(key, valid);
                    return valid;
                };
                bool validOrigins = validReference(candidate.declarationProject, candidate.declarationProjectFile,
                                                   candidate.referenceIndex);
                for (const auto& origin : candidate.conflictingOrigins)
                {
                    if (origin.declarationProject != candidate.declarationProject ||
                        origin.declaration.qualifiedName.empty() || origin.declaration.canonicalFunctionType.empty() ||
                        !validReference(origin.declarationProject, origin.declarationProjectFile,
                                        origin.referenceIndex))
                    {
                        validOrigins = false;
                    }
                }
                if (!demandFound || !validOrigins)
                {
                    error = "deferred C/C++ function does not belong to a visible demand";
                    return false;
                }
            }
            if (!usedPersistentHit && fnCacheKey)
            {
                CppMemberProjectionCache::storeFunctions(*fnCacheKey, effectiveDemands, functions, deferred);
            }
            {
                std::vector<std::string> baseSigs;
                baseSigs.reserve(effectiveDemands.size());
                for (const auto& d : effectiveDemands)
                {
                    if (!d.lookupName.empty())
                    {
                        baseSigs.push_back(CppMemberProjectionCache::canonicalFunctionDemandSignature(d));
                    }
                }
                std::sort(baseSigs.begin(), baseSigs.end());
                baseSigs.erase(std::unique(baseSigs.begin(), baseSigs.end()), baseSigs.end());
                cppProviderMemo_->storeIncrementalFunctionBase(CppProviderMemo::IncrementalFunctionBase{
                    nameLookup_.get(), std::move(baseSigs), CppProviderMemo::FunctionResult{functions, deferred}});
            }
            cppProviderMemo_->storeFunctions(functionKey, CppProviderMemo::FunctionResult{functions, deferred});
            if (!namespaceFunctionModel_->setCppImportedFunctions(std::move(functions), error))
            {
                return false;
            }
            if (!namespaceFunctionModel_->setCppDeferredFunctions(std::move(deferred), error))
            {
                return false;
            }
        }
        else if (!cppImportedFunctions_.empty() &&
                 !namespaceFunctionModel_->setCppImportedFunctions(cppImportedFunctions_, error))
        {
            return false;
        }
        if (cppGlobalProvider_)
        {
            const basic::ScopedSubPhaseTimer globalsTimer(phaseTimingSink_, "members.cpp-globals-provider");
            // AB0 S0 (T020): one count per demand that goes through the C/C++ global provider in this build.
            basic::PhaseCounters::add("cpp.ns-model.global-provider", effectiveDemands.size());
            std::vector<NamespaceStateSymbol> globals;
            // AB0 S3a (T085): reuse across deduction rounds in memory and across builds via CppMemberProjectionCache.
            if (!cppProviderMemo_)
            {
                cppProviderMemo_ = std::make_shared<CppProviderMemo>();
            }
            const auto glCacheKey = CppMemberProjectionCache::computeGlobalsKey(
                *projectGraph_, cppProjectSessions_, *nameLookup_, precompiledModules_, effectiveDemands);
            const std::string globalMemoKey =
                glCacheKey ? ("gl:" + glCacheKey->digestHex)
                           : CppProviderMemo::callKey(cppProviderMemoKeys(*projectGraph_, cppProjectSessions_,
                                                                          effectiveDemands, cppDeducedTemplateCalls_));
            if (const auto* memo = cppProviderMemo_->findGlobals(globalMemoKey))
            {
                globals = *memo;
            }
            else if (glCacheKey && CppMemberProjectionCache::lookupGlobals(*glCacheKey, globals))
            {
                cppProviderMemo_->storeGlobals(globalMemoKey, globals);
            }
            else
            {
                if (!cppGlobalProvider_(*projectGraph_, cppProjectSessions_, effectiveDemands, globals, error))
                {
                    return false;
                }
                if (glCacheKey)
                {
                    CppMemberProjectionCache::storeGlobals(*glCacheKey, globals);
                }
                cppProviderMemo_->storeGlobals(globalMemoKey, globals);
            }
            importedStates.insert(importedStates.end(), std::make_move_iterator(globals.begin()),
                                  std::make_move_iterator(globals.end()));
        }
    }
    else if (!cppImportedFunctions_.empty())
    {
        if (!namespaceFunctionModel_->setCppImportedFunctions(cppImportedFunctions_, error))
        {
            return false;
        }
    }
    if (!namespaceFunctionModel_->setCppImportedStates(std::move(importedStates), error))
    {
        return false;
    }
    namespaceFunctionModel_->setPrecompiledSnapshots(precompiledSnapshots_);
    if (precompiledSnapshotCapture_.has_value())
    {
        namespaceFunctionModel_->setPrecompiledSnapshotCaptureFile(
            units_[precompiledSnapshotCapture_->unitOrdinal]->fileId());
    }
    {
        const basic::ScopedSubPhaseTimer nsBuildTimer(phaseTimingSink_, "members.ns-model-build");
        if (!namespaceFunctionModel_->build(*nameLookup_, *memberModel_, units_, diagnostics_, genericModel_.get()))
        {
            return false;
        }
    }
    namespaceDiagnosticsEnd_ = diagnostics_.diagnostics().size();
    if (reportSink_ && !precompiledSnapshots_.empty())
    {
        reportSink_("precompiled-snapshot-install: namespace-functions=" +
                    std::to_string(namespaceFunctionModel_->installedSnapshotFunctionCount()) +
                    " namespace-states=" + std::to_string(namespaceFunctionModel_->installedSnapshotStateCount()));
    }
    return true;
}

// EN: Builds the inheritance model with the accepted snapshots (plan 3.6) and, in the reference
//     compilation of a producer, with the FileId of the captured API unit.
// ES: Construye el modelo de herencia con los snapshots aceptados (plan 3.6) y, en la compilación
//     de referencia de un productor, con el FileId de la unidad de API capturada.
bool ProjectCompilation::buildInheritanceModel()
{
    inheritanceModel_ = std::make_unique<ProjectInheritanceModel>();
    inheritanceModel_->setPrecompiledSnapshots(precompiledSnapshots_);
    inheritanceModel_->setStructBaseNodes(structBaseNodes_);
    if (precompiledSnapshotCapture_.has_value())
    {
        inheritanceModel_->setPrecompiledSnapshotCaptureFile(precompiledSnapshotCapture_->fileId);
    }
    const bool built = inheritanceModel_->build(*nameLookup_, diagnostics_);
    if (reportSink_ && !precompiledSnapshots_.empty())
    {
        reportSink_("precompiled-snapshot-install: classes=" +
                    std::to_string(inheritanceModel_->installedSnapshotClassCount()));
    }
    // EN: X3-04. A class that implements an abstract C++ interface declares, for each pure virtual method, one public
    //     instance method of that name with the NativeSharp signature of the imported C++ method.
    // ES: X3-04. Una clase que implementa una interfaz C++ abstracta declara, por cada metodo virtual puro, un metodo
    //     publico de instancia con ese nombre y la firma NativeSharp del metodo C++ importado.
    bool implemented = true;
    if (memberModel_ != nullptr)
    {
        for (const auto& field : memberModel_->members())
        {
            if (!field.cppInterfaceTypeOrdinal || field.name != "__nsc_cpp_interface_vptr")
            {
                continue;
            }
            const auto* interface = nameLookup_->cppImportedType(*field.cppInterfaceTypeOrdinal);
            const auto& owner = nameLookup_->namedTypes()[field.declaringTypeOrdinal];
            // NSMeta X4-06: its producer checked a precompiled class. / El productor ya comprobo una clase
            // precompilada.
            if (owner.isPrecompiled)
            {
                continue;
            }
            const auto range = owner.parts.empty() || owner.parts.front().syntax == nullptr
                                   ? SourceRange{}
                                   : owner.parts.front().syntax->range();
            const auto report = [&](const std::string& message)
            {
                diagnostics_.report(diagnostics::DiagnosticId::InvalidBaseType, diagnostics::DiagnosticSeverity::Error,
                                    range,
                                    "class '" + owner.identity.key() + "' implements the C++ interface '" +
                                        interface->identity.fullyQualifiedName() + "': " + message);
                implemented = false;
            };
            // X3-01: without a default constructor the C++ object is built by `base(args)` only. / Sin constructor
            //     por defecto, el objeto C++ solo lo construye `base(args)`.
            if (!interface->cppInterfaceDefaultConstructible)
            {
                bool constructors = false;
                for (const auto ordinal : memberModel_->membersOfType(field.declaringTypeOrdinal))
                {
                    const auto& member = memberModel_->members()[ordinal];
                    if (member.kind != ClassMemberKind::Constructor || member.isStatic)
                    {
                        continue;
                    }
                    constructors = true;
                    const auto* initializer = member.syntax != nullptr ? member.syntax->second() : nullptr;
                    if (initializer == nullptr || initializer->kind() != ast::AstNodeKind::BaseConstructorInitializer)
                    {
                        report("its constructor '" + member.signatureKey +
                               "' must call base(...): the C++ class has no "
                               "accessible default constructor");
                    }
                }
                if (!constructors)
                {
                    report(
                        "it must declare a constructor that calls base(...): the C++ class has no accessible default "
                        "constructor");
                }
            }
            // EN: Each C++ overload of a name is matched by its NativeSharp signature; a pure one must be implemented,
            //     a NativeSharp method of that name must implement one of them.
            // ES: Cada sobrecarga C++ de un nombre se empareja por su firma NativeSharp; una pura debe implementarse y
            //     un metodo NativeSharp de ese nombre debe implementar alguna.
            const auto sameSignature = [](const ClassMemberSymbol& own, const ClassMemberSymbol& cpp)
            {
                const bool accessOk = own.accessibility == ClassMemberAccessibility::Public ||
                                      (cpp.accessibility == ClassMemberAccessibility::Protected &&
                                       own.accessibility == ClassMemberAccessibility::Protected);
                return !own.isStatic && accessOk && own.declaredTypeKey == cpp.declaredTypeKey &&
                       own.parameters.size() == cpp.parameters.size() &&
                       std::equal(own.parameters.begin(), own.parameters.end(), cpp.parameters.begin(),
                                  [](const auto& left, const auto& right)
                                  {
                                      return left.typeKey == right.typeKey && left.passKind == right.passKind;
                                  });
            };
            for (const auto& name : interface->cppInterfaceMethods)
            {
                std::vector<const ClassMemberSymbol*> overloads;
                for (const auto ordinal : memberModel_->findMembers(*field.cppInterfaceTypeOrdinal, name))
                {
                    if (ordinal < memberModel_->members().size() &&
                        memberModel_->members()[ordinal].kind == ClassMemberKind::Method &&
                        !memberModel_->members()[ordinal].isStatic)
                    {
                        overloads.push_back(&memberModel_->members()[ordinal]);
                    }
                }
                std::vector<const ClassMemberSymbol*> own;
                for (const auto ordinal : memberModel_->findMembers(field.declaringTypeOrdinal, name))
                {
                    if (ordinal < memberModel_->members().size() &&
                        memberModel_->members()[ordinal].kind == ClassMemberKind::Method)
                    {
                        own.push_back(&memberModel_->members()[ordinal]);
                    }
                }
                const bool required =
                    std::find(interface->cppInterfacePureMethods.begin(), interface->cppInterfacePureMethods.end(),
                              name) != interface->cppInterfacePureMethods.end();
                if (overloads.empty())
                {
                    if (required || !own.empty())
                    {
                        report("its method '" + name + "' has no NativeSharp signature");
                    }
                    continue;
                }
                for (const auto* cpp : overloads)
                {
                    std::string key = name + "(";
                    for (std::size_t index = 0; index < cpp->cppParameterSpellings.size(); ++index)
                    {
                        key += (index ? "," : "") + cpp->cppParameterSpellings[index];
                    }
                    key += ")";
                    const bool pure = std::find(interface->cppInterfacePureOverloads.begin(),
                                                interface->cppInterfacePureOverloads.end(),
                                                key) != interface->cppInterfacePureOverloads.end();
                    const bool implemented = std::any_of(own.begin(), own.end(),
                                                         [&](const ClassMemberSymbol* method)
                                                         {
                                                             return sameSignature(*method, *cpp);
                                                         });
                    if (pure && !implemented)
                    {
                        report("it must declare one public instance method '" + name + "' with the signature '" +
                               cpp->signatureKey + "' returning '" + cpp->declaredTypeKey + "'");
                    }
                }
                for (const auto* method : own)
                {
                    if (std::none_of(overloads.begin(), overloads.end(),
                                     [&](const ClassMemberSymbol* cpp)
                                     {
                                         return sameSignature(*method, *cpp);
                                     }))
                    {
                        report("its method '" + method->signatureKey + "' implements no C++ virtual method '" + name +
                               "' (" + overloads.front()->signatureKey + " returning '" +
                               overloads.front()->declaredTypeKey + "')");
                    }
                }
            }
        }
    }
    return built && implemented;
}

// EN: Builds the interface model with the accepted snapshots (plan 3.7) and, in the reference
//     compilation of a producer, with the FileId of the captured API unit.
// ES: Construye el modelo de interfaces con los snapshots aceptados (plan 3.7) y, en la compilación
//     de referencia de un productor, con el FileId de la unidad de API capturada.
bool ProjectCompilation::buildInterfaceModel()
{
    interfaceModel_ = std::make_unique<ProjectInterfaceModel>();
    interfaceModel_->setPrecompiledSnapshots(precompiledSnapshots_);
    if (precompiledSnapshotCapture_.has_value())
    {
        interfaceModel_->setPrecompiledSnapshotCaptureFile(precompiledSnapshotCapture_->fileId);
    }
    const bool built = interfaceModel_->build(*nameLookup_, *memberModel_, *inheritanceModel_, diagnostics_);
    if (reportSink_ && !precompiledSnapshots_.empty())
    {
        reportSink_("precompiled-snapshot-install: interfaces=" +
                    std::to_string(interfaceModel_->installedSnapshotInterfaceCount()) +
                    " implementing-types=" + std::to_string(interfaceModel_->installedSnapshotImplementingTypeCount()));
    }
    return built;
}

// EN: Builds the virtual dispatch model with the accepted snapshots (plan 3.9) and, in the
//     reference compilation of a producer, with the FileId of the captured API unit.
// ES: Construye el modelo de despacho virtual con los snapshots aceptados (plan 3.9) y, en la
//     compilación de referencia de un productor, con el FileId de la unidad de API capturada.
bool ProjectCompilation::buildVirtualDispatchModel()
{
    virtualDispatchModel_ = std::make_unique<ProjectVirtualDispatchModel>(lifetime_->indexes());
    virtualDispatchModel_->setPrecompiledSnapshots(precompiledSnapshots_);
    if (precompiledSnapshotCapture_.has_value())
    {
        virtualDispatchModel_->setPrecompiledSnapshotCaptureFile(precompiledSnapshotCapture_->fileId);
    }
    const bool built = virtualDispatchModel_->build(*nameLookup_, *memberModel_, *inheritanceModel_, diagnostics_);
    if (reportSink_ && !precompiledSnapshots_.empty())
    {
        reportSink_("precompiled-snapshot-install: dispatch-classes=" +
                    std::to_string(virtualDispatchModel_->installedSnapshotClassCount()));
    }
    return built;
}

// EN: Builds the destruction model with the accepted snapshots (plan 3.10) and, in the reference
//     compilation of a producer, with the FileId of the captured API unit.
// ES: Construye el modelo de destrucción con los snapshots aceptados (plan 3.10) y, en la
//     compilación de referencia de un productor, con el FileId de la unidad de API capturada.
bool ProjectCompilation::buildDestructionModel()
{
    destructionModel_ = std::make_unique<ProjectDestructionModel>();
    destructionModel_->setPrecompiledSnapshots(precompiledSnapshots_);
    if (precompiledSnapshotCapture_.has_value())
    {
        destructionModel_->setPrecompiledSnapshotCaptureFile(precompiledSnapshotCapture_->fileId);
    }
    const bool built = destructionModel_->build(*nameLookup_, *memberModel_, *inheritanceModel_, diagnostics_);
    if (reportSink_ && !precompiledSnapshots_.empty())
    {
        reportSink_("precompiled-snapshot-install: destruction-classes=" +
                    std::to_string(destructionModel_->installedSnapshotClassCount()));
    }
    return built;
}

// EN: Builds the construction model with the accepted snapshots (plan 3.11) and, in the reference
//     compilation of a producer, with the FileId of the captured API unit.
// ES: Construye el modelo de construcción con los snapshots aceptados (plan 3.11) y, en la
//     compilación de referencia de un productor, con el FileId de la unidad de API capturada.
bool ProjectCompilation::buildConstructionModel()
{
    constructionModel_ = std::make_unique<ProjectConstructionModel>();
    constructionModel_->setVirtualDispatchModel(virtualDispatchModel_.get());
    constructionModel_->setPrecompiledSnapshots(precompiledSnapshots_);
    std::vector<bool> guardedConstructors(nameLookup_->namedTypes().size(), false);
    std::vector<bool> guardedDestructors(nameLookup_->namedTypes().size(), false);
    for (std::size_t moduleIndex = 0; moduleIndex < precompiledModules_.size(); ++moduleIndex)
    {
        if (moduleIndex >= precompiledApiUnits_.size() || !precompiledApiUnits_[moduleIndex].has_value())
        {
            continue;
        }
        const std::size_t unitOrdinal = *precompiledApiUnits_[moduleIndex];
        if (unitOrdinal >= units_.size() || units_[unitOrdinal] == nullptr)
        {
            continue;
        }
        const FileId file = units_[unitOrdinal]->fileId();
        for (const auto& record : precompiledModules_[moduleIndex].guardedReceiverContracts)
        {
            const auto ordinal = nameLookup_->typeOrdinalForIdentity(record.identity);
            if (!ordinal.has_value() || *ordinal >= nameLookup_->namedTypes().size())
            {
                continue;
            }
            const auto& type = nameLookup_->namedTypes()[*ordinal];
            if (!type.isPrecompiled || type.kind != NamedTypeDeclarationKind::Class || type.parts.empty())
            {
                continue;
            }
            bool sameUnit = true;
            for (const auto& part : type.parts)
            {
                if (!part.isPrecompiled || part.fileId != file)
                {
                    sameUnit = false;
                    break;
                }
            }
            if (!sameUnit)
            {
                continue;
            }
            if (record.kind == ReceiverContractKind::Constructor)
            {
                guardedConstructors[*ordinal] = true;
            }
            if (record.kind == ReceiverContractKind::Destructor)
            {
                guardedDestructors[*ordinal] = true;
            }
        }
    }
    constructionModel_->setGuardedReceiverContracts(std::move(guardedConstructors), std::move(guardedDestructors));
    if (precompiledSnapshotCapture_.has_value())
    {
        constructionModel_->setPrecompiledSnapshotCaptureFile(precompiledSnapshotCapture_->fileId);
    }
    const bool built = constructionModel_->build(*nameLookup_, *memberModel_, *inheritanceModel_, *interfaceModel_,
                                                 *methodBodyModel_, *namespaceFunctionModel_, units_, diagnostics_);
    if (reportSink_ && !precompiledSnapshots_.empty())
    {
        reportSink_("precompiled-snapshot-install: construction-classes=" +
                    std::to_string(constructionModel_->installedSnapshotClassCount()));
    }
    if (!built || diagnostics_.hasErrors())
    {
        return false;
    }
    reportArrayReferenceLatePaths(*this, methodBodyModel_->arrayReferenceReplayObservations(), diagnostics_);
    return !diagnostics_.hasErrors();
}

// EN: Builds the object layout model with the accepted snapshots (plan 3.12) and, in the reference
//     compilation of a producer, with the FileId of the captured API unit.
// ES: Construye el modelo de layout de objetos con los snapshots aceptados (plan 3.12) y, en la
//     compilación de referencia de un productor, con el FileId de la unidad de API capturada.
bool ProjectCompilation::buildObjectLayoutModel()
{
    objectLayoutModel_ = std::make_unique<ProjectObjectLayoutModel>(lifetime_->indexes());
    objectLayoutModel_->setPrecompiledSnapshots(precompiledSnapshots_);
    if (precompiledSnapshotCapture_.has_value())
    {
        objectLayoutModel_->setPrecompiledSnapshotCaptureFile(precompiledSnapshotCapture_->fileId);
    }
    bool built =
        objectLayoutModel_->build(*nameLookup_, *memberModel_, *inheritanceModel_, *constructionModel_, diagnostics_);
    // EN: T13-007. A NativeSharp struct mirrored for a C++ template has, in NativeSharp, the size, alignment and
    //     field offsets Clang gave its mirror; otherwise the C++ code would read it with another layout.
    // ES: T13-007. Un struct NativeSharp reflejado para una plantilla C++ tiene, en NativeSharp, el tamano, la
    //     alineacion y los offsets de campo que Clang dio a su espejo; si no, el codigo C++ lo leeria con otro.
    for (const auto& [key, mirror] : cppNativeMirrorLayouts_)
    {
        const auto ordinal = built ? nameLookup_->typeOrdinalForIdentity(key) : std::nullopt;
        // The source location identifies the exact overload used to build each C++ mirror declaration.
        // Matching name and arity alone can bind distinct overloads to every mirror symbol.
        if (ordinal)
        {
            for (const auto& [name, parameterCount, symbol, sourceFileId, sourceOffset] : mirror.methodSymbols)
            {
                // L-105: `~` is the struct's destructor. / `~` es el destructor del struct.
                if (name == "~")
                {
                    const auto& members = memberModel_->members();
                    for (std::size_t member = 0; member < members.size(); ++member)
                    {
                        if (members[member].kind == ClassMemberKind::Destructor &&
                            members[member].declaringTypeOrdinal == *ordinal)
                        {
                            memberModel_->addCppMirrorSymbol(member, symbol);
                        }
                    }
                    continue;
                }
                std::vector<std::size_t> matches;
                for (const std::size_t member : memberModel_->findMembers(*ordinal, name))
                {
                    if (member >= memberModel_->members().size())
                    {
                        continue;
                    }
                    const auto& candidate = memberModel_->members()[member];
                    if (candidate.kind != ClassMemberKind::Method || candidate.isStatic ||
                        candidate.parameters.size() != parameterCount)
                    {
                        continue;
                    }
                    if (sourceFileId != 0 &&
                        (!candidate.range.isValid() || candidate.range.begin().fileId().value() != sourceFileId ||
                         candidate.range.begin().offset() > sourceOffset ||
                         candidate.range.end().offset() < sourceOffset))
                    {
                        continue;
                    }
                    matches.push_back(member);
                }
                if (matches.size() == 1)
                {
                    memberModel_->addCppMirrorSymbol(matches.front(), symbol);
                }
                else
                {
                    diagnostics_.report(
                        diagnostics::DiagnosticId::InvalidType, diagnostics::DiagnosticSeverity::Error, SourceRange{},
                        "C++ mirror method does not resolve to exactly one NativeSharp overload: " + key + "::" + name);
                    built = false;
                }
            }
        }
        const auto* layout = ordinal ? objectLayoutModel_->structLayoutForType(*ordinal) : nullptr;
        if (!built || (layout && layout->size == mirror.sizeBytes && layout->alignment == mirror.alignmentBytes &&
                       layout->fields.size() == mirror.fieldOffsets.size() &&
                       std::equal(layout->fields.begin(), layout->fields.end(), mirror.fieldOffsets.begin(),
                                  [](const auto& field, std::uint64_t offset)
                                  {
                                      return field.offset == offset;
                                  })))
        {
            continue;
        }
        diagnostics_.report(
            diagnostics::DiagnosticId::InvalidType, diagnostics::DiagnosticSeverity::Error, SourceRange{},
            "NativeSharp struct '" + key +
                "' does not have the layout of its C++ template argument "
                "mirror (" +
                std::to_string(mirror.sizeBytes) + " bytes, alignment " + std::to_string(mirror.alignmentBytes) + ")");
        built = false;
    }
    if (reportSink_ && !precompiledSnapshots_.empty())
    {
        reportSink_("precompiled-snapshot-install: layout-structs=" +
                    std::to_string(objectLayoutModel_->installedSnapshotStructCount()) +
                    " layout-classes=" + std::to_string(objectLayoutModel_->installedSnapshotClassCount()));
    }
    return built;
}
} // namespace nativesharp::frontend
