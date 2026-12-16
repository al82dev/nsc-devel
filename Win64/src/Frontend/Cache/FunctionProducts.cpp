#include "nativesharp/Interop/CppInteropSession.h"
#include "FunctionProducts.h"
#include "DetachedArchive.h"
#include "../Bodies/SemanticDependencies.h"
#include "nativesharp/Basic/Version.h"

#include <algorithm>
#include <unordered_set>

namespace nativesharp::frontend::internal
{
thread_local FunctionProducts* FunctionProducts::active_ = nullptr;

template <> struct DetachedFields<ProjectImplicitConversion>
{
    template <class Archive, class T> static bool apply(Archive& io, T& v)
    {
        return io(v.kind, v.rank, v.sourceTypeKey, v.targetTypeKey, v.userDefinedMemberOrdinal, v.cppPointerOffset,
                  v.namespaceFunctionOrdinal);
    }
};

template <> struct DetachedFields<ProjectOopHirNode>
{
    template <class Archive, class T> static bool apply(Archive& io, T& v)
    {
        return io(v.kind, v.typeKey, v.elementTypeKey, v.stringValue, v.debugDisplayName, v.operation,
                  v.parameterOrdinal, v.cleanupContinuationKind, v.borrowKind, v.localBorrowSourceKind, v.captureMode,
                  v.conversion, v.switchLabels, v.switchHasDefault, v.integerValue, v.secondaryIntegerValue,
                  v.hasTrailingLengthBounds, v.trailingLengthRelativeOffset, v.resultSuccessTag, v.resultErrorTag,
                  v.resultReturnErrorTag, v.resultSourceCarrierTypeKey, v.resultSourceErrorTypeKey,
                  v.resultReturnCarrierTypeKey, v.resultReturnErrorTypeKey, v.bitOffset, v.bitWidth, v.bitStorageSize,
                  v.bitStorageAlignment, v.floatingValue, v.booleanValue, v.collectionSegments, v.referenceLocal,
                  v.referenceMutable, v.staticLocal, v.threadLocalStorage, v.pinnedStorage, v.referenceResult,
                  v.governingReference, v.nullConditionalCall, v.returnsAssignedValue, v.mustTailCall, v.ownership,
                  v.automaticDestruction, v.cppCalleeDestroyed, v.variableLengthArray, v.variableLengthArrayRank,
                  v.nativeArrayRank, v.placementConstructed, v.stackPromotedObject, v.volatileAccess, v.cppAtomicAccess,
                  v.cppCBoolStorage, v.cppMicrosoftVolatileSemantics, v.cppAtomicAlignmentBytes, v.baseReceiver,
                  v.interfaceDispatch, v.targetIsInterface, v.dynamicDestruction, v.valueTypeNoOpDeletion,
                  v.objectLifetimeOwnership, v.storageOwnership, v.catchAll, v.catchHasFilter, v.catchExhaustive,
                  v.interfaceCleanupDispatch, v.argumentCount, v.argumentTypeKeys, v.argumentParameterOrdinals);
    }
};

namespace
{
using Slot = FunctionProducts::Slot;
using Node = ProjectOopHirNode;
using Graph = SemanticDependencies;

bool scalar(std::string_view type)
{
    return type == "builtin:int" || type == "builtin:uint" || type == "builtin:long" || type == "builtin:ulong" ||
           type == "builtin:bool" || type == "builtin:byte" || type == "builtin:float" || type == "builtin:double" ||
           type == "builtin:short" || type == "builtin:ushort" || type == "builtin:char";
}

using Imports = std::unordered_map<std::string, std::string>;

// Use the actual ABI symbol to associate a static scalar call with its
// provider. Ambiguous providers or incomplete sessions cannot establish it.
Imports importedSignatures(const ProjectCompilation& compilation)
{
    Imports result;
    for (const auto& project : compilation.cppProjectSessions())
    {
        for (const auto& session : project.sessions)
        {
            if (!session)
            {
                return {};
            }
            const auto identity = session->cacheIdentity();
            const auto preprocessing = session->preprocessingFingerprint();
            const auto records = session->recordsSnapshotShared();
            if (!records)
            {
                return {};
            }
            std::string key;
            if (identity && preprocessing && !identity->optionsHash.empty() && !identity->headersHash.empty() &&
                !identity->abi.empty() && !identity->libraryKey.empty())
            {
                key = Graph::digest(Graph::field(identity->libraryKey) + Graph::field(identity->abi) +
                                    Graph::field(identity->headersHash) + Graph::field(identity->optionsHash) +
                                    Graph::field(basic::sha256Hex(*preprocessing)) +
                                    Graph::field(session->activeSpecializationDigest()));
            }
            for (const auto& record : *records)
            {
                for (const auto& method : record.methods)
                {
                    if (method.isStatic && method.externalSymbol && !method.externalSymbol->empty())
                    {
                        auto [entry, unique] = result.try_emplace(*method.externalSymbol, key);
                        if (!unique)
                        {
                            entry->second.clear();
                        }
                    }
                }
            }
        }
    }
    return result;
}

std::string signature(const ClassMemberSymbol& member, const ProjectNameLookup& names,
                      const ProjectCompilation& compilation, const Imports& imports)
{
    if (member.kind != ClassMemberKind::Method || !member.isStatic || member.isReferenceReturn || member.isVirtual ||
        member.isAbstract || member.isImportedC || member.isExternC || member.isVariadic || member.isExportedC ||
        member.isPrecompiled || member.isCompilerGenerated || member.isUserOperator || member.effects.bits() ||
        !member.declaredErrorTypeKey.empty() || member.declaringTypeOrdinal >= names.namedTypes().size() ||
        !scalar(member.declaredTypeKey) || member.declaredOwnership != sema::OwnershipKind::None)
    {
        return {};
    }
    const auto specialization = Graph::specialization(compilation, member);
    if (!specialization)
    {
        return {};
    }
    std::string result = Graph::field(*specialization) +
                         Graph::field(names.namedTypes()[member.declaringTypeOrdinal].identity.key()) +
                         Graph::field(member.signatureKey) + Graph::field(member.declaredTypeKey) +
                         Graph::field(std::to_string(static_cast<unsigned>(member.inliningPolicy)));
    if (member.isCppExternal)
    {
        const auto provider = imports.find(member.cppExternalSymbol);
        if (provider == imports.end() || provider->second.empty() || member.cppConstructedResult ||
            member.cppTemplateSpecialization || member.cppDeleted ||
            std::any_of(member.cppObjectSizeModes.begin(), member.cppObjectSizeModes.end(),
                        [](auto mode)
                        {
                            return mode != 0;
                        }))
        {
            return {};
        }
        result += Graph::field("cpp") + Graph::field(provider->second) + Graph::field(member.cppExternalSymbol) +
                  Graph::field(member.cppDllImport ? "dll" : "direct");
    }
    for (const auto& parameter : member.parameters)
    {
        if (parameter.passKind != ParameterPassKind::Value || !scalar(parameter.typeKey) ||
            parameter.ownership != sema::OwnershipKind::None || parameter.isParameterPack)
        {
            return {};
        }
        result += Graph::field(parameter.typeKey) + Graph::field(parameter.name);
    }
    return result;
}

bool indexSyntax(const ProjectCompilation& compilation, const ClassMemberSymbol& member, Slot& slot)
{
    if (!member.syntax || !member.syntax->first())
    {
        return false;
    }
    const auto* file = compilation.sourceManager().getFile(member.fileId);
    const auto range = member.syntax->first()->range();
    if (!file || !range.isValid() || range.begin().fileId() != member.fileId || range.end().fileId() != member.fileId ||
        range.end().offset() <= range.begin().offset() || range.end().offset() > file->buffer().size())
    {
        return false;
    }
    slot.parameters = member.parameters.size();
    slot.key +=
        Graph::field(file->buffer().substr(range.begin().offset(), range.end().offset() - range.begin().offset()));
    std::vector<const ast::AstNode*> pending{member.syntax->first()};
    using K = ast::AstNodeKind;
    while (!pending.empty())
    {
        const auto* node = pending.back();
        pending.pop_back();
        if (!node)
        {
            slot.key += '-';
            continue;
        }
        switch (node->kind())
        {
        case K::BlockStatement:
        case K::ReturnStatement:
        case K::IfStatement:
        case K::IntegerLiteralExpression:
        case K::BooleanLiteralExpression:
        case K::FloatingLiteralExpression:
        case K::CharacterLiteralExpression:
        case K::UnaryExpression:
        case K::BinaryExpression:
        case K::ConditionalExpression:
        case K::IdentifierExpression:
        case K::CallExpression:
        case K::MemberExpression:
            break;
        default:
            return false;
        }
        slot.nodes.push_back(node);
        CachePayloadWriter::u32(slot.key, static_cast<std::uint32_t>(node->kind()));
        CachePayloadWriter::u32(slot.key, static_cast<std::uint32_t>(node->tokenKind()));
        CachePayloadWriter::string(slot.key, node->text());
        CachePayloadWriter::string(slot.key, node->auxiliaryText());
        CachePayloadWriter::u64(slot.key, node->children().size());
        pending.insert(pending.end(), node->children().begin(), node->children().end());
        pending.push_back(node->first());
        pending.push_back(node->second());
        pending.push_back(node->third());
    }
    return true;
}

bool supported(const Node& node, const Slot& slot)
{
    using K = ProjectOopHirNodeKind;
    switch (node.kind)
    {
    case K::Block:
    case K::Return:
    case K::If:
    case K::IntegerConstant:
    case K::BooleanConstant:
    case K::FloatingConstant:
    case K::ParameterValue:
    case K::Binary:
    case K::Unary:
    case K::Conditional:
    case K::Conversion:
    case K::StaticCall:
        break;
    default:
        return false;
    }
    if (node.conversion && (node.conversion->userDefinedMemberOrdinal || node.conversion->namespaceFunctionOrdinal))
    {
        return false;
    }
    return (node.kind == K::StaticCall) == node.memberOrdinal.has_value() &&
           (!node.parameterOrdinal || *node.parameterOrdinal < slot.parameters) && !node.namespaceFunctionOrdinal &&
           !node.namespaceStateOrdinal && !node.secondaryMemberOrdinal && !node.resultSuccessTestMemberOrdinal &&
           !node.resultSuccessExtractorMemberOrdinal && !node.resultErrorExtractorMemberOrdinal &&
           !node.resultErrorFactoryMemberOrdinal && !node.resultErrorConversionMemberOrdinal && !node.localOrdinal &&
           !node.constructionOrdinal && !node.targetTypeOrdinal && !node.exceptionTypeOrdinal &&
           !node.cleanupRegionOrdinal && !node.hirRegionOrdinal && !node.exceptionTargetRegionOrdinal &&
           !node.disposeContractMemberOrdinal && !node.disposeImplementationMemberOrdinal &&
           node.cleanupRegionOrdinals.empty() && !node.allocatorContextLocalOrdinal &&
           !node.allocatorDeallocateMemberOrdinal && !node.allocatorTypeOrdinal && !node.cppVariadicCallPlan &&
           !node.cppFunctionPointerPlan;
}

bool encode(const Slot& slot, const Node& root, std::string& out)
{
    std::unordered_map<const ast::AstNode*, std::size_t> syntax;
    for (std::size_t i = 0; i < slot.nodes.size(); ++i)
    {
        syntax.emplace(slot.nodes[i], i + 1);
    }
    std::unordered_map<std::size_t, std::size_t> calleeIndex;
    calleeIndex.reserve(slot.callees.size());
    for (std::size_t i = 0; i < slot.callees.size(); ++i)
    {
        calleeIndex.try_emplace(slot.callees[i], i + 1);
    }
    std::unordered_map<std::size_t, std::size_t> scopeIndex;
    scopeIndex.reserve(slot.scopes.size());
    for (std::size_t i = 0; i < slot.scopes.size(); ++i)
    {
        scopeIndex.try_emplace(slot.scopes[i], i + 1);
    }
    const auto index = [](const std::unordered_map<std::size_t, std::size_t>& map, auto ordinal, std::size_t& result)
    {
        if (!ordinal)
        {
            return true;
        }
        const auto it = map.find(*ordinal);
        if (it == map.end())
        {
            return false;
        }
        result = it->second;
        return true;
    };
    std::vector<const Node*> work{&root};
    DetachedArchive<false> write(out);
    while (!work.empty())
    {
        const auto* node = work.back();
        work.pop_back();
        if (!node || !supported(*node, slot))
        {
            return false;
        }
        std::size_t source = 0, target = 0, scope = 0;
        if (node->syntax)
        {
            const auto found = syntax.find(node->syntax);
            if (found == syntax.end())
            {
                return false;
            }
            source = found->second;
        }
        const auto count = node->children.size();
        if (!index(calleeIndex, node->memberOrdinal, target) || !index(scopeIndex, node->targetScopeOrdinal, scope) ||
            !write(*node, source, target, scope, count))
        {
            return false;
        }
        for (auto it = node->children.rbegin(); it != node->children.rend(); ++it)
        {
            work.push_back(it->get());
        }
    }
    return true;
}

std::unique_ptr<Node> decode(const Slot& slot)
{
    DetachedArchive<true> read(slot.hir);
    auto root = std::make_unique<Node>();
    std::vector<Node*> work{root.get()};
    std::size_t remaining = slot.nodes.size() * 4 + 16;
    while (!work.empty())
    {
        auto* node = work.back();
        work.pop_back();
        std::size_t source = 0, target = 0, scope = 0, count = 0;
        if (!read(*node, source, target, scope, count) || source > slot.nodes.size() || target > slot.callees.size() ||
            scope > slot.scopes.size() || count > remaining)
        {
            return {};
        }
        remaining -= count;
        if (source)
        {
            node->syntax = slot.nodes[source - 1];
        }
        if (target)
        {
            node->memberOrdinal = slot.callees[target - 1];
        }
        if (scope)
        {
            node->targetScopeOrdinal = slot.scopes[scope - 1];
        }
        if (!supported(*node, slot))
        {
            return {};
        }
        for (std::size_t i = 0; i < count; ++i)
        {
            node->children.push_back(std::make_unique<Node>());
        }
        for (auto it = node->children.rbegin(); it != node->children.rend(); ++it)
        {
            work.push_back(it->get());
        }
    }
    if (!read.exhausted() || root->kind != ProjectOopHirNodeKind::Block)
    {
        return {};
    }
    return root;
}
} // namespace

FunctionProducts* FunctionProducts::forMir(const ProjectOopHirModel* model)
{
    return active_ && active_->owner_ && model && active_->compilation_.oopHirModel() == model ? active_ : nullptr;
}

void FunctionProducts::initialize(const std::filesystem::path& root)
{
    const auto& compilation = compilation_;
    if (root.empty() || !compilation.projectGraph())
    {
        return;
    }
    for (const auto& record : compilation.comptimeRecords())
    {
        if (record.evaluationCount || record.executedSteps || !record.dependencies.empty() ||
            !record.macroExpansions.empty() || !record.attributes.empty())
        {
            return;
        }
    }
    const auto& graph = *compilation.projectGraph();
    const auto& names = *compilation.nameLookup();
    const auto members = compilation.memberModel()->members();
    const auto& bodies = *compilation.methodBodyModel();
    const auto imports = importedSignatures(compilation);
    std::vector<std::string> signatures;
    signatures.reserve(members.size());
    slots_.resize(members.size());
    for (std::size_t i = 0; i < members.size(); ++i)
    {
        signatures.push_back(signature(members[i], names, compilation, imports));
        auto& slot = slots_[i];
        if (signatures.back().empty() || members[i].isCppExternal)
        {
            continue;
        }
        slot.key = signatures.back();
        if (!indexSyntax(compilation, members[i], slot))
        {
            slot.key.clear();
        }
    }
    for (const auto& call : bodies.namespaceFunctionCalls())
    {
        if (call.callerCallableOrdinal < slots_.size())
        {
            slots_[call.callerCallableOrdinal].key.clear();
        }
    }
    for (const auto& call : bodies.calls())
    {
        if (call.callerMethodMemberOrdinal >= slots_.size())
        {
            continue;
        }
        auto& slot = slots_[call.callerMethodMemberOrdinal];
        if (slot.key.empty())
        {
            continue;
        }
        if (!call.staticCall || !call.selectedMemberOrdinal || *call.selectedMemberOrdinal >= members.size() ||
            signatures[*call.selectedMemberOrdinal].empty() || !call.selectedDefaultArguments.empty() ||
            call.selectedParameterPackOrdinal || call.interfaceCall)
        {
            slot.key.clear();
            continue;
        }
        slot.callees.push_back(*call.selectedMemberOrdinal);
        CachePayloadWriter::string(slot.key, signatures[*call.selectedMemberOrdinal]);
        DetachedArchive<false> write(slot.key);
        if (!write(call.selectedArgumentParameterOrdinals, call.selectedConversions))
        {
            slot.key.clear();
        }
    }
    for (const auto& name : bodies.nameBindings())
    {
        if (name.methodMemberOrdinal >= slots_.size())
        {
            continue;
        }
        auto& slot = slots_[name.methodMemberOrdinal];
        if (slot.key.empty())
        {
            continue;
        }
        using K = MethodNameBindingKind;
        if (name.kind != K::Parameter && name.kind != K::StaticMethodGroup && name.kind != K::TypeReference &&
            name.kind != K::ImplicitMethodGroup)
        {
            slot.key.clear();
            continue;
        }
        DetachedArchive<false> write(slot.key);
        if (!write(name.kind, name.typeKey, name.parameterOrdinal, name.receiverTypeKey))
        {
            slot.key.clear();
        }
    }
    for (const auto& expression : bodies.expressionTypes())
    {
        if (expression.methodMemberOrdinal >= slots_.size())
        {
            continue;
        }
        auto& slot = slots_[expression.methodMemberOrdinal];
        if (slot.key.empty())
        {
            continue;
        }
        DetachedArchive<false> write(slot.key);
        if (!write(expression.typeKey, expression.valueCategory, expression.ownership,
                   expression.flowRuntimeCheckElided))
        {
            slot.key.clear();
        }
    }
    for (std::size_t i = 0; i < bodies.scopes().size(); ++i)
    {
        const auto owner = bodies.scopes()[i].methodMemberOrdinal;
        if (owner < slots_.size())
        {
            slots_[owner].scopes.push_back(i);
        }
    }
    std::unordered_map<std::string, std::size_t> keys;
    for (std::size_t i = 0; i < slots_.size(); ++i)
    {
        auto& slot = slots_[i];
        if (slot.key.empty())
        {
            continue;
        }
        slot.key = Graph::digest(slot.key);
        if (!keys.emplace(slot.key, i).second)
        {
            return;
        }
    }
    if (keys.empty())
    {
        return;
    }
    owner_ = &bodies;
    const auto path = graph.rootProjectFile().lexically_normal().generic_u8string();
    key_ = Graph::digest("local-hir-mir-v1" + Graph::field(kCompilerBuildId) +
                         Graph::field({reinterpret_cast<const char*>(path.data()), path.size()}));
    cache_.setRoot(root / "function-products");
    std::string error;
    bool hit = false;
    if (!cache_.restore(key_, previous_, hit, error) || !hit)
    {
        return;
    }
    std::unordered_map<std::size_t, std::pair<std::string, std::string>> staged;
    CachePayloadReader reader(previous_);
    while (!reader.remaining().empty())
    {
        std::string key, payload, mir;
        if (!reader.string(key) || key.size() != 64 || !reader.string(payload) || !reader.string(mir))
        {
            return;
        }
        const auto found = keys.find(key);
        if (found != keys.end() && !staged.try_emplace(found->second, std::move(payload), std::move(mir)).second)
        {
            return;
        }
    }
    for (auto& [ordinal, payload] : staged)
    {
        slots_[ordinal].hir = std::move(payload.first);
        slots_[ordinal].mir = std::move(payload.second);
    }
}

std::unique_ptr<ProjectOopHirNode> FunctionProducts::restore(std::size_t member)
{
    auto& slot = slots_.at(member);
    if (slot.hir.empty())
    {
        return {};
    }
    auto result = decode(slot);
    slot.reused = result != nullptr;
    return result;
}

void FunctionProducts::capture(std::size_t member, const ProjectOopHirNode& node)
{
    auto& slot = slots_.at(member);
    if (slot.key.empty() || slot.reused)
    {
        return;
    }
    slot.hir.clear();
    slot.mir.clear();
    if (!encode(slot, node, slot.hir))
    {
        slot.hir.clear();
    }
}

void FunctionProducts::publish(const std::function<void(std::string_view)>& report)
{
    if (!owner_)
    {
        return;
    }
    std::string payload, error;
    std::size_t eligible = 0, restored = 0;
    std::size_t mirEligible = 0, mirRestored = 0;
    for (const auto& slot : slots_)
    {
        if (slot.hir.empty())
        {
            continue;
        }
        ++eligible;
        if (slot.reused)
        {
            ++restored;
        }
        CachePayloadWriter::string(payload, slot.key);
        CachePayloadWriter::string(payload, slot.hir);
        CachePayloadWriter::string(payload, slot.mir);
        if (!slot.mir.empty())
        {
            ++mirEligible;
        }
        if (slot.mirReused)
        {
            ++mirRestored;
        }
    }
    if (!payload.empty() && payload != previous_)
    {
        (void)cache_.store(key_, payload, error);
    }
    if (report)
    {
        report("function-hir-cache: stored=" + std::to_string(eligible) + " reused=" + std::to_string(restored));
        if (mirEligible)
        {
            report("function-mir-cache: stored=" + std::to_string(mirEligible) +
                   " reused=" + std::to_string(mirRestored));
        }
    }
}
} // namespace nativesharp::frontend::internal
