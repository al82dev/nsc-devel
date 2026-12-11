#include "nativesharp/Interop/CppMemberThunk.h"
#include "../Internal/OopLlvmImplementation.h"
#include "../Internal/DropCase.h"
#include "../Internal/LlvmExpressionFrame.h"
#include "../Internal/MatchValuePop.h"
#include "OopLlvmSupport.h"

namespace nativesharp::llvm_backend
{
using namespace llvm_api;

namespace
{
std::vector<const frontend::ProjectOopMirNode*> simpleDelegatedFieldStores(
    const frontend::ProjectOopMirFunction& function, const frontend::ProjectMemberModel& members)
{
    using Kind = frontend::ProjectOopMirNodeKind;
    const auto* body = function.body.get();
    if (body == nullptr || body->kind != Kind::Block || body->children.empty())
        return {};
    std::size_t firstStore = 0;
    if (body->children.front() != nullptr && body->children.front()->kind == Kind::DirectInstanceCall)
    {
        const auto* base = body->children.front().get();
        if (base == nullptr || base->kind != Kind::DirectInstanceCall || !base->baseReceiver ||
            !base->memberOrdinal.has_value() ||
            *base->memberOrdinal >= members.members().size() || base->children.size() != 1 || !base->children[0] ||
            base->children[0]->kind != Kind::ThisValue) return {};
        const auto& member = members.members()[*base->memberOrdinal];
        if (member.kind != frontend::ClassMemberKind::Constructor ||
            member.declaringTypeOrdinal == function.declaringTypeOrdinal) return {};
        firstStore = 1;
    }
    if (body->children.size() == firstStore) return {};
    std::vector<const frontend::ProjectOopMirNode*> addresses;
    std::unordered_set<std::size_t> seenFields;
    for (std::size_t index = firstStore; index < body->children.size(); ++index)
    {
        const auto* store = body->children[index].get();
        if (store == nullptr || store->kind != Kind::Store || store->children.size() != 2 ||
            !store->children[0] || !store->children[1]) return {};
        const auto* address = store->children[0].get();
        const auto* value = store->children[1].get();
        if (address->kind != Kind::FieldAddress || !address->memberOrdinal.has_value() ||
            *address->memberOrdinal >= members.members().size() || address->children.size() != 1 ||
            !address->children[0] || address->children[0]->kind != Kind::ThisValue ||
            members.members()[*address->memberOrdinal].declaringTypeOrdinal != function.declaringTypeOrdinal ||
            members.members()[*address->memberOrdinal].isVolatile ||
            value->kind != Kind::ValueConstruct || value->typeKey != address->typeKey || value->placementConstructed)
            return {};
        for (const auto& argument : value->children)
            if (!argument || (argument->kind != Kind::IntegerConstant && argument->kind != Kind::FloatingConstant &&
                              argument->kind != Kind::BooleanConstant)) return {};
        if (!seenFields.insert(*address->memberOrdinal).second) return {};
        addresses.push_back(address);
    }
    return addresses;
}

std::vector<const frontend::ProjectOopMirNode*> provenDelegatedFields(
    const frontend::ProjectOopMirModel& model, const frontend::ProjectMemberModel& members,
    const frontend::ProjectOopMirNode* call, std::size_t declaringType)
{
    if (call == nullptr || !call->memberOrdinal.has_value() || call->calleeName.empty()) return {};
    const auto* found = model.functionForMangledName(call->calleeName);
    if (found == nullptr || !found->constructor || found->isImportedNative || found->isImportedC ||
        found->memberOrdinal != *call->memberOrdinal || found->declaringTypeOrdinal != declaringType)
        return {};
    return simpleDelegatedFieldStores(*found, members);
}
}

bool OopLlvmImplementation::lowerStatement(
        const frontend::ProjectOopMirNode* node, std::string& error)
{
        if (node == nullptr) return true;
        ScopedDebugLocation scopedDebugLocation(builder_, debugLocation(node));
        // EN: Freeze C-02: a statement around a suspension point is a resume target.
        // ES: Congelamiento C-02: una sentencia alrededor de un punto de suspension es destino
        //     de reanudacion.
        enterCoroutineResumeTarget(node);
        switch (node->kind)
        {
            case frontend::ProjectOopMirNodeKind::Block:
                return lowerBlockStatement(node, error);
            case frontend::ProjectOopMirNodeKind::OwnedParameterCleanup:
                return true;
            case frontend::ProjectOopMirNodeKind::GeneratorFrameInit:
                return lowerGeneratorFrameInitStatement(node, error);
            case frontend::ProjectOopMirNodeKind::LocalDeclaration:
                return lowerLocalDeclarationStatement(node, error);
            case frontend::ProjectOopMirNodeKind::ExpressionStatement:
                return lowerExpressionStatement(node, error);
            case frontend::ProjectOopMirNodeKind::InlineAssembly:
                return lowerInlineAssembly(node, error);
            case frontend::ProjectOopMirNodeKind::Return:
            case frontend::ProjectOopMirNodeKind::Break:
            case frontend::ProjectOopMirNodeKind::Continue:
                return lowerStructuredExit(node, error);
            case frontend::ProjectOopMirNodeKind::TryRegion:
                return lowerTryRegion(node, error);
            case frontend::ProjectOopMirNodeKind::CatchRegion:
                return fail(error, "Stage 45.10 catch-region must be lowered by its enclosing try-region");
            case frontend::ProjectOopMirNodeKind::FinallyRegion:
                return fail(error, "Stage 45.10 finally-region must be lowered by its owning try/cleanup path");
            case frontend::ProjectOopMirNodeKind::UsingRegion:
                return lowerUsingRegion(node, error);
            case frontend::ProjectOopMirNodeKind::CleanupContinuation:
                return true;
            case frontend::ProjectOopMirNodeKind::Throw:
                return lowerThrow(node, error);
            case frontend::ProjectOopMirNodeKind::Rethrow:
                return lowerRethrow(node, error);
            case frontend::ProjectOopMirNodeKind::If:
                return lowerIf(node, error);
            case frontend::ProjectOopMirNodeKind::While:
                return lowerWhile(node, error);
            case frontend::ProjectOopMirNodeKind::DoWhile:
                return lowerDoWhile(node, error);
            case frontend::ProjectOopMirNodeKind::For:
                return lowerFor(node, error);
            case frontend::ProjectOopMirNodeKind::Switch:
                return lowerSwitch(node, error);
            case frontend::ProjectOopMirNodeKind::SwitchSection:
                return fail(error, "a switch section must be lowered by its enclosing switch");
            case frontend::ProjectOopMirNodeKind::SuspendPoint:
                return lowerSuspendPointStatement(node, error);
            case frontend::ProjectOopMirNodeKind::YieldValue:
                return lowerYieldValueStatement(node, error);
            case frontend::ProjectOopMirNodeKind::YieldBreak:
                return lowerYieldBreakStatement(node, error);
            case frontend::ProjectOopMirNodeKind::AsyncYieldValue:
                return lowerAsyncYieldValueStatement(node, error);
            case frontend::ProjectOopMirNodeKind::DropFrame:
                return lowerDropFrameStatement(node, error);
            default:
            {
                LLVMValueRef value = lowerExpression(node, error);
                return value != nullptr && error.empty();
            }
        }
}

bool OopLlvmImplementation::lowerExpressionStatement(
        const frontend::ProjectOopMirNode* node, std::string& error)
{
        if (node->children.size() == 1U)
        {
            const auto* expression = node->children.front().get();
            if (expression != nullptr && expression->kind == frontend::ProjectOopMirNodeKind::ValueConstruct &&
                expression->targetTypeOrdinal.has_value() &&
                nameLookup_.cppImportedType(*expression->targetTypeOrdinal) != nullptr)
                return lowerValueConstruction(expression, error, nullptr, true) != nullptr && error.empty();
        }
        if (!node->children.empty() &&
            lowerExpression(node->children.front().get(), error) == nullptr &&
            error.empty())
            return fail(error, "Stage 34 expression statement produced no value");
        return error.empty();
}

bool OopLlvmImplementation::sharedEmptyDefault(const std::string& typeKey) const
{
    const auto* layout = mirModel_.structLayoutForTypeKey(typeKey);
    if (layout == nullptr || layout->isImported || layout->isUnion ||
        layout->hasExplicitFieldOffsets || layout->typeOrdinal >= nameLookup_.namedTypes().size())
        return false;
    const auto& identity = nameLookup_.namedTypes()[layout->typeOrdinal].identity;
    const auto& segments = identity.namespaceSegments();
    if (segments.size() != 2 || segments[0] != "NativeSharp" || segments[1] != "Core" ||
        !identity.containingTypes().empty()) return false;
    // A matching generic name alone is not evidence that its zero state may be
    // destroyed: user code can define a homonym with an observable destructor.
    // Accept only the proven wrapper shape and an inner destructor whose sole
    // action is guarded by a null check of its non-owned array field.
    if (layout->fields.size() != 1U) return false;
    for (const auto& member : memberModel_->members())
        if (member.declaringTypeOrdinal == layout->typeOrdinal &&
            member.kind == frontend::ClassMemberKind::Destructor &&
            !member.isCompilerGenerated) return false;
    const auto& innerField = layout->fields.front();
    if (innerField.memberOrdinal >= memberModel_->members().size()) return false;
    const auto& innerMember = memberModel_->members()[innerField.memberOrdinal];
    if (innerMember.name != "inner" || innerMember.isVolatile ||
        innerMember.declaredOwnership != sema::OwnershipKind::None) return false;
    const auto* innerLayout = mirModel_.structLayoutForTypeKey(innerField.typeKey);
    if (innerLayout == nullptr || innerLayout->isImported || innerLayout->isUnion ||
        innerLayout->hasExplicitFieldOffsets || innerLayout->fields.size() != 2U) return false;
    bool hasBlock = false;
    bool hasSlot = false;
    for (const auto& field : innerLayout->fields)
    {
        if (field.memberOrdinal >= memberModel_->members().size()) return false;
        const auto& symbol = memberModel_->members()[field.memberOrdinal];
        if (symbol.isVolatile || symbol.declaredOwnership != sema::OwnershipKind::None) return false;
        if (symbol.name == "block" && field.typeKey == "builtin:long[]") hasBlock = true;
        else if (symbol.name == "slot" && field.typeKey.ends_with('*')) hasSlot = true;
        else return false;
    }
    if (!hasBlock || !hasSlot) return false;
    const ast::AstNode* destructor = nullptr;
    for (const auto& member : memberModel_->members())
    {
        if (member.declaringTypeOrdinal != innerLayout->typeOrdinal ||
            member.kind != frontend::ClassMemberKind::Destructor) continue;
        if (destructor != nullptr || member.syntax == nullptr || member.isCompilerGenerated) return false;
        destructor = member.syntax;
    }
    if (destructor == nullptr || destructor->first() == nullptr ||
        destructor->first()->kind() != ast::AstNodeKind::BlockStatement ||
        destructor->first()->children().size() != 1U) return false;
    const ast::AstNode* guard = destructor->first()->children().front();
    if (guard == nullptr || guard->kind() != ast::AstNodeKind::IfStatement ||
        guard->third() != nullptr || guard->first() == nullptr ||
        guard->first()->kind() != ast::AstNodeKind::BinaryExpression ||
        guard->first()->tokenKind() != lexer::TokenKind::BangEqual) return false;
    const ast::AstNode* left = guard->first()->first();
    const ast::AstNode* right = guard->first()->second();
    if (left == nullptr || right == nullptr ||
        left->kind() != ast::AstNodeKind::IdentifierExpression || left->text() != "block" ||
        right->kind() != ast::AstNodeKind::NullLiteralExpression) return false;
    const ast::AstNode* declaration = nameLookup_.namedTypes()[layout->typeOrdinal].syntax;
    constexpr std::string_view specializationMarker = "stage44-specialization:";
    if (declaration != nullptr && declaration->auxiliaryText().starts_with(specializationMarker))
    {
        std::string key = declaration->auxiliaryText().substr(specializationMarker.size());
        if (const auto metadata = key.find(";nsc-meta:"); metadata != std::string::npos)
            key.resize(metadata);
        for (const char* family : {"Rc", "WeakRc", "Arc", "WeakArc"})
        {
            const std::string prefix = identity.moduleName() + "::NativeSharp.Core." + family + "`1<";
            if (key.starts_with(prefix) && key.ends_with('>')) return true;
        }
    }
    for (const auto& function : mirModel_.functions())
    {
        if (function.declaringTypeOrdinal != layout->typeOrdinal) continue;
        for (const char* family : {"Rc", "WeakRc", "Arc", "WeakArc"})
        {
            const std::string prefix = identity.moduleName() + "::NativeSharp.Core." + family + "`1<";
            if (function.genericSpecializationKey.starts_with(prefix) &&
                function.genericSpecializationKey.ends_with('>')) return true;
        }
    }
    return false;
}

bool OopLlvmImplementation::lowerBlockStatement(
        const frontend::ProjectOopMirNode* node, std::string& error)
{
                LLVMMetadataRef lexicalScope =
                    createDebugLexicalScope(node, currentDebugScope_);
                ScopedDebugScope scopedDebugScope(currentDebugScope_, lexicalScope);
                const std::size_t cleanupDepthAtEntry = activeCleanupRegions_.size();
                std::vector<std::pair<std::size_t, std::unique_ptr<frontend::ProjectOopMirNode>>>
                    completedBases;
                const auto forgetCompletedBases = [&]()
                {
                    for (const auto& base : completedBases)
                    {
                        cleanupRegions_.erase(base.first);
                        cleanupChainCache_.erase(base.first);
                        localStorage_.erase(base.first);
                    }
                };
                const bool constructorRoot = currentMirFunction_ != nullptr &&
                    currentMirFunction_->constructor && node == currentMirFunction_->body.get() &&
                    memberModel_ != nullptr;
                bool fieldsPrepared = false;
                std::vector<LLVMValueRef> delegationFlags;
                const auto addDeferredBase = [&](std::size_t typeOrdinal)
                {
                    // EN: X3-01. A C++ base built by `base(args)` is destroyed through the adapter if the
                    //     constructor fails afterwards, as C++ destroys a constructed base subobject.
                    // ES: X3-01. Una base C++ construida por `base(args)` se destruye por el adaptador si el
                    //     constructor falla despues, como C++ destruye un subobjeto base construido.
                    if (const auto* imported = nameLookup_.cppImportedType(typeOrdinal);
                        imported != nullptr && imported->cppInterfaceDestructor && imported->clangUsr &&
                        currentMirFunction_->declaringTypeOrdinal < nameLookup_.namedTypes().size())
                    {
                        std::size_t ordinal = std::numeric_limits<std::size_t>::max();
                        while (cleanupRegions_.contains(ordinal) || localStorage_.contains(ordinal)) --ordinal;
                        auto cleanup = std::make_unique<frontend::ProjectOopMirNode>();
                        cleanup->stringValue = "constructor.cpp.base.cleanup";
                        cleanup->calleeName = interop::cppInterfaceAdapterName(
                            nameLookup_.namedTypes()[currentMirFunction_->declaringTypeOrdinal].identity.key(),
                            *imported->clangUsr) + "_destroy";
                        LLVMTypeRef flagType = LLVMInt1TypeInContext(context_);
                        LLVMValueRef flag = entryBlockAlloca(flagType, 0, "constructor.cpp.base.live");
                        LLVMBuildStore(builder_, LLVMConstInt(flagType, 0, 0), flag);
                        cleanupRegions_.emplace(ordinal, cleanup.get());
                        localStorage_.emplace(ordinal, flag);
                        cleanupChainCache_.erase(ordinal);
                        activeCleanupRegions_.push_back(ordinal);
                        delegationFlags.push_back(flag);
                        completedBases.emplace_back(ordinal, std::move(cleanup));
                        LLVMSetPersonalityFn(currentFunction_, currentExceptionPersonality());
                        return;
                    }
                    const bool localEntry = objectDestructionFunctions_.contains(typeOrdinal);
                    const bool importedEntry = typeOrdinal < nameLookup_.namedTypes().size() &&
                        nameLookup_.namedTypes()[typeOrdinal].isPrecompiled &&
                        memberModel_->isNonEscapingLifecycleTypeKey(
                            "type:" + nameLookup_.namedTypes()[typeOrdinal].identity.key()) &&
                        descriptorAccessorFunctions_.contains(typeOrdinal);
                    if (!localEntry && !importedEntry) return;
                    std::size_t ordinal = std::numeric_limits<std::size_t>::max();
                    while (cleanupRegions_.contains(ordinal) || localStorage_.contains(ordinal)) --ordinal;
                    auto cleanup = std::make_unique<frontend::ProjectOopMirNode>();
                    cleanup->stringValue = "constructor.delegated.base.cleanup";
                    cleanup->targetTypeOrdinal = typeOrdinal;
                    LLVMTypeRef flagType = LLVMInt1TypeInContext(context_);
                    LLVMValueRef flag = entryBlockAlloca(flagType, 0, "constructor.delegated.base.live");
                    LLVMBuildStore(builder_, LLVMConstInt(flagType, 0, 0), flag);
                    cleanupRegions_.emplace(ordinal, cleanup.get());
                    localStorage_.emplace(ordinal, flag);
                    cleanupChainCache_.erase(ordinal);
                    activeCleanupRegions_.push_back(ordinal);
                    delegationFlags.push_back(flag);
                    completedBases.emplace_back(ordinal, std::move(cleanup));
                    LLVMSetPersonalityFn(currentFunction_, currentExceptionPersonality());
                };
                bool cppBasesBuilt = false;
                const auto buildCppBases = [&]() -> bool
                {
                    if (cppBasesBuilt || thisValue_ == nullptr) return true;
                    cppBasesBuilt = true;
                    // EN: NSMeta X4-06 (X3 in lib). The implicit constructor a library exports for a class without
                    //     constructors builds its C++ bases by default as the inline construction does in directo
                    //     (X3-01, as C++ does), even when nothing converts the object later.
                    // ES: NSMeta X4-06. El constructor implicito que exporta una biblioteca construye sus bases C++ por
                    //     defecto como la construccion en linea en directo, aunque nada convierta despues el objeto.
                    std::vector<std::string> skip;
                    for (const auto& item : completedBases)
                        if (item.second->stringValue == "constructor.cpp.base.cleanup")
                            skip.push_back(item.second->calleeName);
                    // A base(args) to a C++ base without a destructor registered nothing: skip every C++ base
                    //     the constructor calls explicitly. / Se omiten las bases que el constructor llama.
                    for (const auto& child : node->children)
                    {
                        const auto* call = child.get();
                        if (call != nullptr && call->kind == frontend::ProjectOopMirNodeKind::FullExpressionCleanup &&
                            call->children.size() == 1) call = call->children.front().get();
                        if (call != nullptr && call->kind == frontend::ProjectOopMirNodeKind::DirectInstanceCall &&
                            call->baseReceiver && !call->secondaryCalleeName.empty())
                        {
                            const auto cut = call->secondaryCalleeName.rfind("_c");
                            if (cut != std::string::npos)
                                skip.push_back(call->secondaryCalleeName.substr(0, cut) + "_destroy");
                        }
                    }
                    // The classes whose implicit initialization this constructor runs, from the root. / Las clases
                    //     cuya inicializacion implicita ejecuta este constructor, desde la raiz.
                    std::unordered_set<std::size_t> inlined{currentMirFunction_->declaringTypeOrdinal};
                    for (const auto& child : node->children)
                        if (child != nullptr && child->stringValue == "constructor.implicit.base.completed" &&
                            child->targetTypeOrdinal.has_value()) inlined.insert(*child->targetTypeOrdinal);
                    std::vector<std::size_t> chain;
                    for (std::optional<std::size_t> type = currentMirFunction_->declaringTypeOrdinal;
                         type.has_value() && chain.size() < 64;)
                    {
                        if (inlined.contains(*type)) chain.push_back(*type);
                        const auto* layout = mirModel_.classLayoutForType(*type);
                        type = layout != nullptr ? layout->baseTypeOrdinal : std::nullopt;
                    }
                    std::vector<std::string> built;
                    std::vector<std::size_t> builtTypes;
                    for (auto type = chain.rbegin(); type != chain.rend(); ++type)
                    {
                        if (!constructCppBasesByDefault(thisValue_, *type, skip, built, error)) return false;
                        builtTypes.resize(built.size(), *type);
                    }
                    for (std::size_t index = 0; index < built.size(); ++index)
                    {
                        const std::string& destroy = built[index];
                        std::size_t ordinal = std::numeric_limits<std::size_t>::max();
                        while (cleanupRegions_.contains(ordinal) || localStorage_.contains(ordinal)) --ordinal;
                        auto cleanup = std::make_unique<frontend::ProjectOopMirNode>();
                        cleanup->stringValue = "constructor.cpp.base.cleanup";
                        cleanup->calleeName = destroy;
                        cleanup->targetTypeOrdinal = builtTypes[index];
                        LLVMTypeRef flagType = LLVMInt1TypeInContext(context_);
                        LLVMValueRef flag = entryBlockAlloca(flagType, 0, "constructor.cpp.base.live");
                        LLVMBuildStore(builder_, LLVMConstInt(flagType, 1, 0), flag);
                        cleanupRegions_.emplace(ordinal, cleanup.get());
                        localStorage_.emplace(ordinal, flag);
                        cleanupChainCache_.erase(ordinal);
                        activeCleanupRegions_.push_back(ordinal);
                        completedBases.emplace_back(ordinal, std::move(cleanup));
                        LLVMSetPersonalityFn(currentFunction_, currentExceptionPersonality());
                    }
                    return true;
                };
                const auto prepareFields = [&](const frontend::ProjectOopMirNode* delegatedCall)
                {
                    const bool delegatesToThis = delegatedCall != nullptr;
                    // X3-01: C++ bases without base(args) are built by default before the fields. / Las bases C++
                    //     sin base(args) se construyen por defecto antes de los campos.
                    if (delegatesToThis) cppBasesBuilt = true;
                    else if (!buildCppBases()) cppBasesBuilt = true;
                    auto delegatedFields = provenDelegatedFields(
                        mirModel_, *memberModel_, delegatedCall, currentMirFunction_->declaringTypeOrdinal);
                    const auto* valueLayout = mirModel_.structLayoutForType(currentMirFunction_->declaringTypeOrdinal);
                    const bool nonOverlapping = mirModel_.classLayoutForType(currentMirFunction_->declaringTypeOrdinal) ||
                        (valueLayout != nullptr && !valueLayout->isUnion && !valueLayout->hasExplicitFieldOffsets);
                    if (!nonOverlapping) delegatedFields.clear();
                    if (!std::ranges::all_of(delegatedFields, [&](const auto* field) {
                            return memberModel_->typeRequiresValueDrop(field->typeKey);
                        })) delegatedFields.clear();
                    std::unordered_set<std::size_t> delegatedFieldOrdinals;
                    for (const auto* field : delegatedFields)
                        delegatedFieldOrdinals.insert(*field->memberOrdinal);
                    if (delegatesToThis)
                    {
                        const auto* layout = mirModel_.classLayoutForType(currentMirFunction_->declaringTypeOrdinal);
                        if (layout != nullptr && layout->baseTypeOrdinal.has_value())
                            addDeferredBase(*layout->baseTypeOrdinal);
                    }
                    std::unordered_set<std::size_t> trackedTypes{currentMirFunction_->declaringTypeOrdinal};
                    for (const auto& child : node->children)
                        if (child != nullptr && child->stringValue == "constructor.implicit.base.completed" &&
                            child->targetTypeOrdinal.has_value()) trackedTypes.insert(*child->targetTypeOrdinal);
                    std::vector<const frontend::ProjectOopMirNode*> pending{node};
                    std::vector<const frontend::ProjectOopMirNode*> addresses;
                    std::vector<std::unique_ptr<frontend::ProjectOopMirNode>> implicitAddresses;
                    addresses.insert(addresses.end(), delegatedFields.begin(), delegatedFields.end());
                    while (!pending.empty())
                    {
                        const auto* item = pending.back();
                        pending.pop_back();
                        if (item == nullptr) continue;
                        if (item->kind == frontend::ProjectOopMirNodeKind::Store && !item->children.empty() &&
                            item->children.front() != nullptr)
                        {
                            const auto* address = item->children.front().get();
                            if (address->kind == frontend::ProjectOopMirNodeKind::FieldAddress &&
                                address->memberOrdinal.has_value() &&
                                *address->memberOrdinal < memberModel_->members().size() &&
                                !address->children.empty() && address->children.front() != nullptr &&
                                address->children.front()->kind == frontend::ProjectOopMirNodeKind::ThisValue)
                            {
                                const auto& field = memberModel_->members()[*address->memberOrdinal];
                                if (trackedTypes.contains(field.declaringTypeOrdinal) &&
                                    ((field.declaredOwnership == sema::OwnershipKind::Owned &&
                                      requiresOwnedDestruction(address->typeKey)) ||
                                     memberModel_->typeRequiresValueDrop(address->typeKey)))
                                    addresses.push_back(address);
                            }
                        }
                        for (const auto& child : item->children) pending.push_back(child.get());
                    }
                    // NSC-NEW-012: a value field with a destructor that the constructor never stores keeps
                    // its default value, and the object's destructor drops that value on success. It is
                    // live from the start, so a failing constructor must drop it too. A field that is
                    // stored keeps the existing rule: it becomes live at its store.
                    std::unordered_set<std::size_t> storedFieldOrdinals;
                    for (const auto* stored : addresses) storedFieldOrdinals.insert(*stored->memberOrdinal);
                    std::unordered_set<std::size_t> defaultValueDropOrdinals;
                    for (const std::size_t type : trackedTypes)
                    {
                        const std::vector<frontend::ObjectFieldLayout>* fields = nullptr;
                        if (const auto* layout = mirModel_.classLayoutForType(type); layout != nullptr)
                            fields = &layout->fields;
                        else if (const auto* layout = mirModel_.structLayoutForType(type);
                                 layout != nullptr && !layout->isUnion && !layout->hasExplicitFieldOffsets)
                            fields = &layout->fields;
                        if (fields == nullptr) continue;
                        for (const auto& field : *fields)
                        {
                            if (field.memberOrdinal >= memberModel_->members().size()) continue;
                            const auto& symbol = memberModel_->members()[field.memberOrdinal];
                            const bool nullablePointer = symbol.declaredOwnership == sema::OwnershipKind::Owned &&
                                requiresOwnedDestruction(field.typeKey) &&
                                !memberModel_->typeRequiresValueDrop(field.typeKey);
                            // A delegating constructor leaves default fields to the constructor it
                            // delegates to, which may move them out; value fields carry no runtime
                            // moved-from state, so marking them live afterwards would drop twice.
                            const bool defaultValueDrop = !delegatesToThis && !nullablePointer &&
                                !symbol.isStatic && memberModel_->typeRequiresValueDrop(field.typeKey) &&
                                !storedFieldOrdinals.contains(field.memberOrdinal) &&
                                !delegatedFieldOrdinals.contains(field.memberOrdinal);
                            if (symbol.declaringTypeOrdinal != type ||
                                (!nullablePointer && !sharedEmptyDefault(field.typeKey) && !defaultValueDrop))
                                continue;
                            if (defaultValueDrop && !sharedEmptyDefault(field.typeKey))
                                defaultValueDropOrdinals.insert(field.memberOrdinal);
                            auto address = std::make_unique<frontend::ProjectOopMirNode>();
                            address->memberOrdinal = field.memberOrdinal;
                            address->typeKey = field.typeKey;
                            address->immediate = field.offset;
                            addresses.push_back(address.get());
                            implicitAddresses.push_back(std::move(address));
                        }
                    }
                    std::ranges::sort(addresses, {}, [](const auto* address) { return *address->memberOrdinal; });
                    std::optional<std::size_t> previous;
                    for (const auto* address : addresses)
                    {
                        if (previous == address->memberOrdinal) continue;
                        previous = address->memberOrdinal;
                        std::size_t ordinal = std::numeric_limits<std::size_t>::max();
                        while (cleanupRegions_.contains(ordinal) || localStorage_.contains(ordinal)) --ordinal;
                        auto cleanup = std::make_unique<frontend::ProjectOopMirNode>();
                        cleanup->memberOrdinal = address->memberOrdinal;
                        cleanup->typeKey = address->typeKey;
                        cleanup->immediate = address->immediate;
                        LLVMTypeRef flagType = LLVMInt1TypeInContext(context_);
                        LLVMValueRef flag = entryBlockAlloca(flagType, 0, "constructor.field.live");
                        const auto& field = memberModel_->members()[*address->memberOrdinal];
                        const auto* valueLayout = mirModel_.structLayoutForType(field.declaringTypeOrdinal);
                        const bool nonOverlapping = mirModel_.classLayoutForType(field.declaringTypeOrdinal) != nullptr ||
                            (valueLayout != nullptr && !valueLayout->isUnion && !valueLayout->hasExplicitFieldOffsets);
                        const bool sharedEmpty = nonOverlapping && sharedEmptyDefault(address->typeKey);
                        cleanup->stringValue = sharedEmpty ? "constructor.shared.field.cleanup" :
                            "constructor.owned.field.cleanup";
                        const bool nullableOwned = field.declaredOwnership == sema::OwnershipKind::Owned &&
                            requiresOwnedDestruction(address->typeKey) &&
                            !memberModel_->typeRequiresValueDrop(address->typeKey) && nonOverlapping;
                        const bool defaultValueLive = nonOverlapping &&
                            defaultValueDropOrdinals.contains(*address->memberOrdinal);
                        const bool defaultLive = nullableOwned || sharedEmpty || defaultValueLive;
                        LLVMBuildStore(builder_, LLVMConstInt(flagType, defaultLive && !delegatesToThis ? 1 : 0, 0), flag);
                        const bool delegatedLive = delegatedFieldOrdinals.contains(*address->memberOrdinal);
                        if (delegatesToThis && (defaultLive || delegatedLive)) delegationFlags.push_back(flag);
                        cleanupRegions_.emplace(ordinal, cleanup.get());
                        localStorage_.emplace(ordinal, flag);
                        cleanupChainCache_.erase(ordinal);
                        activeCleanupRegions_.push_back(ordinal);
                        completedBases.emplace_back(ordinal, std::move(cleanup));
                    }
                    if (!addresses.empty()) LLVMSetPersonalityFn(currentFunction_, currentExceptionPersonality());
                    fieldsPrepared = true;
                };
                for (const auto& child : node->children)
                {
                    if (terminated()) break;
                    const auto* baseCandidate = child.get();
                    if (baseCandidate != nullptr &&
                        baseCandidate->kind == frontend::ProjectOopMirNodeKind::FullExpressionCleanup &&
                        baseCandidate->children.size() == 1)
                        baseCandidate = baseCandidate->children.front().get();
                    const bool baseCall = constructorRoot && baseCandidate != nullptr &&
                        baseCandidate->kind == frontend::ProjectOopMirNodeKind::DirectInstanceCall &&
                        baseCandidate->baseReceiver && baseCandidate->memberOrdinal.has_value() &&
                        *baseCandidate->memberOrdinal < memberModel_->members().size() &&
                        memberModel_->members()[*baseCandidate->memberOrdinal].kind == frontend::ClassMemberKind::Constructor;
                    const bool delegateCall = constructorRoot && !fieldsPrepared && baseCandidate != nullptr &&
                        baseCandidate->kind == frontend::ProjectOopMirNodeKind::DirectInstanceCall &&
                        !baseCandidate->baseReceiver && baseCandidate->memberOrdinal.has_value() &&
                        *baseCandidate->memberOrdinal < memberModel_->members().size() &&
                        memberModel_->members()[*baseCandidate->memberOrdinal].kind == frontend::ClassMemberKind::Constructor &&
                        memberModel_->members()[*baseCandidate->memberOrdinal].declaringTypeOrdinal ==
                            currentMirFunction_->declaringTypeOrdinal &&
                        !baseCandidate->children.empty() && baseCandidate->children.front() != nullptr &&
                        baseCandidate->children.front()->kind == frontend::ProjectOopMirNodeKind::ThisValue;
                    if (constructorRoot && !fieldsPrepared && !baseCall && child != nullptr &&
                        child->kind != frontend::ProjectOopMirNodeKind::OwnedParameterCleanup)
                        prepareFields(delegateCall ? baseCandidate : nullptr);
                    if (baseCall)
                        addDeferredBase(memberModel_->members()[*baseCandidate->memberOrdinal].declaringTypeOrdinal);
                    // A source block alone is too broad for a local: CodeView treats the
                    // variable's lexical parent as its visibility range, so assigning every
                    // declaration to the brace scope makes a local visible before its own line.
                    // Nest one scope at each declaration and keep it active for the remainder of
                    // this block. Consecutive declarations therefore form the same lifetime
                    // chain as the source language: earlier locals remain visible, later locals
                    // begin exactly where declared, and all scopes close at the brace.
                    //
                    // ES: El inicializador se baja todavía en el ámbito padre y sólo la variable
                    // pertenece al ámbito de la declaración, que se activa al terminar la sentencia.
                    // Un local no se ve en su propia línea (su valor aún no existe: en un bucle
                    // sería el de la vuelta anterior); se ve desde la sentencia siguiente.
                    // EN: The initializer is still lowered in the parent scope and only the
                    // variable belongs to the declaration scope, which becomes active once the
                    // statement ends. A local is not visible on its own line (its value does not
                    // exist yet; in a loop it would be the previous iteration's); it is visible from
                    // the next statement on.
                    LLVMMetadataRef declarationScope = nullptr;
                    if (child != nullptr &&
                        child->kind == frontend::ProjectOopMirNodeKind::LocalDeclaration)
                    {
                        declarationScope = createDebugLexicalScope(child.get(), currentDebugScope_);
                    }
                    LLVMMetadataRef enclosingPendingScope = pendingLocalDebugScope_;
                    pendingLocalDebugScope_ = declarationScope;
                    const auto* previousDelegate = pendingDelegatedConstructor_;
                    const auto* previousDelegationFlags = pendingDelegationFlags_;
                    if (delegateCall || baseCall)
                    {
                        pendingDelegatedConstructor_ = baseCandidate;
                        pendingDelegationFlags_ = &delegationFlags;
                    }
                    const bool lowered = lowerStatement(child.get(), error);
                    pendingDelegatedConstructor_ = previousDelegate;
                    pendingDelegationFlags_ = previousDelegationFlags;
                    pendingLocalDebugScope_ = enclosingPendingScope;
                    if (declarationScope != nullptr) currentDebugScope_ = declarationScope;
                    if (!lowered)
                    {
                        activeCleanupRegions_.resize(cleanupDepthAtEntry);
                        forgetCompletedBases();
                        return false;
                    }
                    if (constructorRoot && !terminated() && child != nullptr &&
                        child->stringValue == "constructor.implicit.base.completed" &&
                        child->targetTypeOrdinal.has_value() &&
                        objectDestructionFunctions_.contains(*child->targetTypeOrdinal))
                    {
                        // X3-01: the completed base's own destruction now covers its C++ bases. / La destruccion
                        //     de la base completa cubre ya sus bases C++.
                        std::unordered_set<std::size_t> completedChain;
                        for (std::optional<std::size_t> type = child->targetTypeOrdinal;
                             type.has_value() && completedChain.size() < 64;)
                        {
                            completedChain.insert(*type);
                            const auto* layout = mirModel_.classLayoutForType(*type);
                            type = layout != nullptr ? layout->baseTypeOrdinal : std::nullopt;
                        }
                        for (const auto& item : completedBases)
                            if (item.second->stringValue == "constructor.cpp.base.cleanup" &&
                                item.second->targetTypeOrdinal.has_value() &&
                                completedChain.contains(*item.second->targetTypeOrdinal))
                                if (const auto flag = localStorage_.find(item.first); flag != localStorage_.end())
                                    LLVMBuildStore(builder_, LLVMConstInt(LLVMInt1TypeInContext(context_), 0, 0), flag->second);
                        for (const auto& item : completedBases)
                        {
                            const auto* action = item.second.get();
                            if ((action->stringValue != "constructor.owned.field.cleanup" &&
                                 action->stringValue != "constructor.shared.field.cleanup") ||
                                !action->memberOrdinal.has_value() ||
                                *action->memberOrdinal >= memberModel_->members().size() ||
                                memberModel_->members()[*action->memberOrdinal].declaringTypeOrdinal !=
                                    *child->targetTypeOrdinal) continue;
                            const auto flag = localStorage_.find(item.first);
                            if (flag != localStorage_.end())
                                LLVMBuildStore(builder_, LLVMConstInt(LLVMInt1TypeInContext(context_), 0, 0), flag->second);
                        }
                        bool updated = false;
                        for (auto& item : completedBases)
                        {
                            if (item.second->stringValue != "constructor.completed.base.cleanup" &&
                                item.second->stringValue != "constructor.delegated.base.cleanup") continue;
                            item.second->targetTypeOrdinal = child->targetTypeOrdinal;
                            cleanupChainCache_.erase(item.first);
                            updated = true;
                            break;
                        }
                        if (!updated)
                        {
                            std::size_t ordinal = std::numeric_limits<std::size_t>::max();
                            while (cleanupRegions_.contains(ordinal) || localStorage_.contains(ordinal)) --ordinal;
                            auto cleanup = std::make_unique<frontend::ProjectOopMirNode>();
                            cleanup->stringValue = "constructor.completed.base.cleanup";
                            cleanup->targetTypeOrdinal = child->targetTypeOrdinal;
                            cleanupRegions_.emplace(ordinal, cleanup.get());
                            cleanupChainCache_.erase(ordinal);
                            auto position = activeCleanupRegions_.begin() + cleanupDepthAtEntry;
                            while (position != activeCleanupRegions_.end())
                            {
                                const auto action = cleanupRegions_.find(*position);
                                if (action == cleanupRegions_.end() || action->second == nullptr ||
                                    action->second->kind != frontend::ProjectOopMirNodeKind::OwnedParameterCleanup) break;
                                ++position;
                            }
                            activeCleanupRegions_.insert(position, ordinal);
                            completedBases.emplace_back(ordinal, std::move(cleanup));
                            LLVMSetPersonalityFn(currentFunction_, currentExceptionPersonality());
                        }
                    }
                    if (child != nullptr &&
                        (child->kind == frontend::ProjectOopMirNodeKind::LocalDeclaration ||
                         child->kind == frontend::ProjectOopMirNodeKind::OwnedParameterCleanup) &&
                        child->cleanupRegionOrdinal.has_value())
                    {
                        activeCleanupRegions_.push_back(*child->cleanupRegionOrdinal);
                    }
                }
                // X3-01: a constructor with no statement after its bases still builds its C++ bases. / Un
                //     constructor sin sentencias tras sus bases tambien construye sus bases C++.
                if (constructorRoot && !fieldsPrepared && !terminated() && !buildCppBases())
                {
                    activeCleanupRegions_.resize(cleanupDepthAtEntry);
                    forgetCompletedBases();
                    return false;
                }
                if (!terminated())
                {
                    while (activeCleanupRegions_.size() > cleanupDepthAtEntry)
                    {
                        const std::size_t ordinal = activeCleanupRegions_.back();
                        activeCleanupRegions_.pop_back();
                        const auto entry = cleanupRegions_.find(ordinal);
                        if (entry != cleanupRegions_.end() && entry->second != nullptr &&
                            (entry->second->stringValue == "constructor.completed.base.cleanup" ||
                             entry->second->stringValue == "constructor.cpp.base.cleanup" ||
                             entry->second->stringValue == "constructor.owned.field.cleanup" ||
                             entry->second->stringValue == "constructor.shared.field.cleanup" ||
                             entry->second->stringValue == "constructor.delegated.base.cleanup")) continue;
                        if (!emitCleanupAction(ordinal, error))
                        {
                            activeCleanupRegions_.resize(cleanupDepthAtEntry);
                            forgetCompletedBases();
                            return false;
                        }
                        if (terminated()) break;
                    }
                }
                activeCleanupRegions_.resize(cleanupDepthAtEntry);
                forgetCompletedBases();
                return true;
}

bool OopLlvmImplementation::lowerGeneratorFrameInitStatement(
        const frontend::ProjectOopMirNode* node, std::string& error)
{
                // NS304-T06-F04: allocate the frame, store the captured parameters, and set
                // self.frame (after the `self` default initializer, which zeroed the struct).
                if (!node->localOrdinal.has_value())
                    return fail(error, "generator frame init missing self local ordinal");
                const auto selfFound = localStorage_.find(*node->localOrdinal);
                if (selfFound == localStorage_.end() || selfFound->second == nullptr)
                    return fail(error, "generator frame init self storage missing");
                LLVMValueRef selfAlloca = selfFound->second;
                if (currentMirFunction_ == nullptr)
                    return fail(error, "generator frame init missing current function");
                // EN: Freeze C-14: an empty frame is not allocated; the future owns and later
                //     frees whatever frame it holds, and a zero-byte block is not one to free.
                // ES: Congelamiento C-14: un frame vacio no se reserva; el future es dueno y luego
                //     libera el frame que tenga, y un bloque de cero bytes no es uno para liberar.
                if (currentMirFunction_->asyncFrameSize == 0 &&
                    currentMirFunction_->returnTypeKey.starts_with("future:")) return true;
                LLVMValueRef size = LLVMConstInt(
                    LLVMInt64TypeInContext(context_), currentMirFunction_->asyncFrameSize, 0);
                LLVMValueRef allocArgs[] = {size};
                LLVMValueRef frame = buildNoUnwindCall(
                    allocationFunctionType_, allocationFunction_, allocArgs, 1, "gen.frame.alloc");
                if (frame == nullptr)
                    return fail(error, "generator constructor frame allocation failed");
                // EN: LKF-476: the runtime allocator returns null when the heap is exhausted, and the
                //     frame was stored and its parameters copied without a check. A null frame now
                //     traps with AllocationFailure, as the coroutine frame does (LKF-447).
                // ES: LKF-476: el asignador del runtime devuelve null si el heap se agota, y el frame se
                //     guardaba y recibía los parámetros sin comprobarlo. Un frame nulo atrapa ahora con
                //     AllocationFailure, como el frame de corrutina (LKF-447).
                frame = checkedStage42Allocation(frame, "gen.frame.alloc", error);
                if (frame == nullptr) return false;
                LLVMBuildStore(builder_, frame, byteOffset(selfAlloca, 8, "gen.self.frame"));
                // EN: Freeze C-02: the frame's drop guards start cleared.
                // ES: Congelamiento C-02: las guardas de destruccion del frame inician en cero.
                zeroCoroutineDropFlags(frame, *currentMirFunction_);
                for (const auto& [paramOrdinal, offset, typeKey] :
                     currentMirFunction_->asyncFrameParameters)
                {
                    // NSC-NEW-029: the receiver of an instance method. / NSC-NEW-029: el receptor de
                    // un método de instancia.
                    // A static callable has no receiver: its slot comes from a `this` of an object
                    // initializer, which reads the object under construction instead. / Un callable
                    // estático no tiene receptor: su ranura sale de un `this` de un inicializador de
                    // objeto, que lee el objeto en construcción.
                    if (paramOrdinal == frontend::kAsyncFrameThisOrdinal)
                    {
                        if (thisValue_ != nullptr)
                            LLVMBuildStore(builder_, thisValue_, byteOffset(frame, offset, "gen.frame.this"));
                        continue;
                    }
                    const auto paramFound = parameterStorage_.find(paramOrdinal);
                    if (paramFound == parameterStorage_.end() || paramFound->second == nullptr) continue;
                    LLVMTypeRef paramType = llvmType(typeKey, error);
                    if (paramType == nullptr) return false;
                    LLVMValueRef captured = LLVMBuildLoad2(
                        builder_, paramType, paramFound->second, "gen.param");
                    LLVMValueRef stored = LLVMBuildStore(
                        builder_, captured, byteOffset(frame, offset, "gen.frame.param"));
                    if (LLVMGetTypeKind(paramType) == LLVMVectorTypeKind)
                    {
                        LLVMSetAlignment(captured, 1U);
                        LLVMSetAlignment(stored, 1U);
                    }
                }
                return true;
}

bool OopLlvmImplementation::lowerLocalDeclarationStatement(
        const frontend::ProjectOopMirNode* node, std::string& error)
{
                if (node->typeKey == "builtin:never")
                {
                    if (node->children.size() != 1 || node->children.front() == nullptr)
                        return fail(error, "T07 never local requires one divergent initializer");
                    LLVMValueRef ignored = lowerExpression(node->children.front().get(), error);
                    if (ignored == nullptr) return false;
                    if (!terminated())
                        return fail(error, "T07 never local initializer unexpectedly produced a value");
                    return true;
                }
                std::optional<StaticLocalGuard> staticGuard;
                if (node->staticLocal)
                {
                    staticGuard = beginStaticLocalInitialization(node, error);
                    if (!staticGuard.has_value()) return false;
                }
                bool initialized = true;
                LLVMValueRef localAddress = nullptr;
                if (node->localOrdinal.has_value())
                {
                    const auto storage = localStorage_.find(*node->localOrdinal);
                    if (storage != localStorage_.end()) localAddress = storage->second;
                }
                if (!node->children.empty() && node->children.front() != nullptr)
                {
                    LLVMValueRef address = localAddress;
                    if (address == nullptr)
                        return fail(error, "Stage 34 local initialization has no storage");
                    const auto* initializer = node->children.front().get();
                    const auto cppOrdinal = node->typeKey.starts_with("type:")
                        ? nameLookup_.typeOrdinalForIdentity(std::string_view(node->typeKey).substr(5))
                        : std::nullopt;
                    const auto* imported = cppOrdinal ? nameLookup_.cppImportedType(*cppOrdinal) : nullptr;
                    const bool cValue = imported && imported->objectLayout && !imported->isIncomplete &&
                        imported->deferredImportError.empty() &&
                        (imported->origin == frontend::CppImportedTypeOrigin::CStruct ||
                         imported->origin == frontend::CppImportedTypeOrigin::CUnion ||
                         ((imported->origin == frontend::CppImportedTypeOrigin::CEnum ||
                           imported->origin == frontend::CppImportedTypeOrigin::CppEnum) && imported->enumBase));
                    const bool trivialCppValue = cppOrdinal && nameLookup_.cppTrivialValueEligible(*cppOrdinal);
                    if (!node->referenceLocal && imported && !cValue && !trivialCppValue)
                    {
                        const auto* innerInitializer = initializer;
                        while (innerInitializer != nullptr &&
                               innerInitializer->kind == frontend::ProjectOopMirNodeKind::FullExpressionCleanup &&
                               innerInitializer->children.size() == 1 && innerInitializer->children[0] != nullptr)
                            innerInitializer = innerInitializer->children[0].get();
                        // X2-05: a NativeSharp function that constructs its C++ result here. / Una funcion
                        //     NativeSharp que construye aqui su resultado C++.
                        const auto* callee = innerInitializer != nullptr &&
                                (innerInitializer->kind == frontend::ProjectOopMirNodeKind::DirectStaticCall ||
                                 innerInitializer->kind == frontend::ProjectOopMirNodeKind::DirectInstanceCall ||
                                 innerInitializer->kind == frontend::ProjectOopMirNodeKind::VirtualInstanceCall)
                            ? mirModel_.functionForMangledName(innerInitializer->calleeName) : nullptr;
                        if (callee != nullptr && callee->cppConstructedResult)
                        {
                            cppResultDestination_ = address;
                            const LLVMValueRef built = lowerExpression(initializer, error);
                            cppResultDestination_ = nullptr;
                            if (built == nullptr) return fail(error, "C++ local requires in-place construction: " + error);
                        }
                        else if (innerInitializer != nullptr &&
                                 (innerInitializer->kind == frontend::ProjectOopMirNodeKind::ValueConstruct ||
                                  innerInitializer->kind == frontend::ProjectOopMirNodeKind::BlockExpression) &&
                                 innerInitializer->targetTypeOrdinal == cppOrdinal)
                        {
                            LLVMValueRef built = nullptr;
                            if (initializer == innerInitializer &&
                                innerInitializer->kind == frontend::ProjectOopMirNodeKind::ValueConstruct)
                            {
                                built = lowerValueConstruction(initializer, error, nullptr, false, address);
                            }
                            else
                            {
                                cppResultDestination_ = address;
                                built = lowerExpression(initializer, error);
                                cppResultDestination_ = nullptr;
                            }
                            if (built == nullptr)
                                return fail(error, "C++ local requires in-place construction: " + error);
                        }
                        else
                            return fail(error, "C++ local requires in-place construction: " + error);
                    }
                    else if (!node->referenceLocal && !imported && structContainsNonTrivialCppField(node->typeKey) &&
                             initializer != nullptr &&
                             initializer->kind == frontend::ProjectOopMirNodeKind::ValueConstruct &&
                             initializer->typeKey == node->typeKey)
                    {
                        if (lowerValueConstruction(initializer, error, nullptr, false, address) == nullptr)
                            return fail(error, "struct with C++ fields failed in-place construction: " + error);
                    }
                    else if (node->children.front()->kind ==
                        frontend::ProjectOopMirNodeKind::AggregateInitialize)
                    {
                        if (!initializeAggregateLocalDeclaration(
                                node, address, initialized, error)) return false;
                    }
                    else
                    {
                        LLVMValueRef value = lowerExpression(node->children.front().get(), error);
                        if (value == nullptr)
                        {
                            staticInitializationFailureUnwindBlock_ = nullptr;
                            const std::string cause = error;
                            return fail(
                                error,
                                "Stage 34 local initialization failed" +
                                    (cause.empty() ? std::string() : ": " + cause));
                        }
                        // `T local = panic()` type-checks through the bottom conversion but never
                        // initializes storage. Do not store the lowering sentinel or mark a drop
                        // flag/debug lifetime after the block has terminated.
                        if (terminated())
                        {
                            if (!staticGuard.has_value()) return true;
                        }
                        else
                        {
                            LLVMValueRef store = LLVMBuildStore(builder_, value, address);
                            if (LLVMGetTypeKind(LLVMTypeOf(value)) == LLVMVectorTypeKind)
                                LLVMSetAlignment(store, 1U);
                        }
                    }
                }
                else
                {
                    initialized = emitDefaultLocalStorage(node, error);
                }
                if (!initialized)
                {
                    staticInitializationFailureUnwindBlock_ = nullptr;
                    return false;
                }
                if (node->localOrdinal.has_value())
                {
                    const auto dropFlag = localValueDropFlags_.find(*node->localOrdinal);
                    if (dropFlag != localValueDropFlags_.end())
                    {
                        LLVMBuildStore(
                            builder_, LLVMConstInt(LLVMInt1TypeInContext(context_), 1, 0),
                            dropFlag->second);
                    }
                }
                if (staticGuard.has_value() &&
                    !finishStaticLocalInitialization(*staticGuard, error)) return false;

                // A local becomes debugger-visible only after its initializer has completed.
                // Emitting dbg.declare before the store lets CodeView extend the location into
                // the preceding source statement when both occupy one machine block.
                if (node->localOrdinal.has_value())
                {
                    const auto storage = localStorage_.find(*node->localOrdinal);
                    if (storage != localStorage_.end() &&
                        !emitDebugLocal(node, storage->second, error))
                        return false;
                }
                return true;
}

bool OopLlvmImplementation::initializeAggregateLocalDeclaration(
        const frontend::ProjectOopMirNode* node,
        LLVMValueRef address,
        bool& initialized,
        std::string& error)
{
        // T01-F05: a declared aggregate already owns its final stack slot. Fill
        // that slot directly instead of constructing an aggregate.init temporary,
        // loading it, and storing the carrier a second time. The helper keeps the
        // same textual evaluation order and zero-initialization contract used by
        // aggregate expressions in non-place contexts.
        const bool cleanupDuringInitialization =
            node->cleanupRegionOrdinal.has_value() && memberModel_ != nullptr &&
            memberModel_->typeRequiresValueDrop(node->typeKey) &&
            !memberModel_->typeTransitivelyHasCustomDestructor(node->typeKey);
        if (cleanupDuringInitialization)
        {
            // T02-F06: the slot is zero-initialized before its first user
            // expression. Activate its existing cleanup while fields are filled so
            // an exception after one transferred owner destroys precisely the
            // fields already installed. Custom destructors remain excluded because
            // they are allowed to observe the complete value.
            const auto dropFlag = node->localOrdinal.has_value()
                ? localValueDropFlags_.find(*node->localOrdinal)
                : localValueDropFlags_.end();
            if (dropFlag != localValueDropFlags_.end())
            {
                LLVMBuildStore(
                    builder_, LLVMConstInt(LLVMInt1TypeInContext(context_), 1, 0),
                    dropFlag->second);
            }
            activeCleanupRegions_.push_back(*node->cleanupRegionOrdinal);
        }
        initialized = initializeAggregateIntoSlot(
            node->children.front().get(), address, error);
        if (cleanupDuringInitialization) activeCleanupRegions_.pop_back();
        return true;
}

bool OopLlvmImplementation::lowerSuspendPointStatement(
        const frontend::ProjectOopMirNode* node, std::string& error)
{
                // NS304-T05-F09: a bare `yield;` suspends the poll once. self is parameter 0.
                if (coroutine_.active) return lowerCoroutineSuspendPoint(node, error);
                if (parameterStorage_.empty())
                    return fail(error, "suspend point has no poll self parameter");
                LLVMValueRef self = LLVMBuildLoad2(
                    builder_, LLVMPointerTypeInContext(context_, 0), parameterStorage_[0],
                    "suspend.self");
                LLVMTypeRef intType = llvmType("builtin:int", error);
                if (intType == nullptr) return false;
                LLVMValueRef selfState = LLVMBuildLoad2(builder_, intType, self, "suspend.self.state");
                LLVMValueRef prevState = LLVMConstInt(intType, node->integerValue - 1, 0);
                LLVMBasicBlockRef suspendBlock = appendBlock("suspend.suspend");
                LLVMBasicBlockRef resumeBlock = appendBlock("suspend.resume");
                LLVMBuildCondBr(
                    builder_,
                    LLVMBuildICmp(builder_, LLVMIntEQ, selfState, prevState, "suspend.is.entry"),
                    suspendBlock, resumeBlock);

                const auto& frameLocals = currentMirFunction_ != nullptr
                    ? currentMirFunction_->asyncFrameLocals
                    : std::vector<std::tuple<std::size_t, std::uint64_t, std::string>>{};

                // Suspend: save the live locals into the frame, then state = N and return.
                enterBlock(suspendBlock);
                LLVMValueRef suspendFrame = LLVMBuildLoad2(
                    builder_, LLVMPointerTypeInContext(context_, 0),
                    byteOffset(self, 8, "suspend.self.frame.addr"), "suspend.self.frame");
                for (const auto& [localOrdinal, offset, typeKey] : frameLocals)
                {
                    const auto localFound = localStorage_.find(localOrdinal);
                    if (localFound == localStorage_.end() || localFound->second == nullptr) continue;
                    LLVMTypeRef localType = llvmType(typeKey, error);
                    if (localType == nullptr) return false;
                    LLVMValueRef loaded = LLVMBuildLoad2(builder_, localType, localFound->second, "suspend.local");
                    LLVMValueRef stored = LLVMBuildStore(builder_, loaded, byteOffset(suspendFrame, offset, "suspend.frame.slot"));
                    if (LLVMGetTypeKind(localType) == LLVMVectorTypeKind)
                    { LLVMSetAlignment(loaded, 1U); LLVMSetAlignment(stored, 1U); }
                }
                LLVMBuildStore(builder_, LLVMConstInt(intType, node->integerValue, 0), self);
                LLVMBuildRetVoid(builder_);

                // Resume: restore the live locals from the frame and continue.
                enterBlock(resumeBlock);
                LLVMValueRef resumeFrame = LLVMBuildLoad2(
                    builder_, LLVMPointerTypeInContext(context_, 0),
                    byteOffset(self, 8, "suspend.self.frame.addr2"), "suspend.self.frame");
                for (const auto& [localOrdinal, offset, typeKey] : frameLocals)
                {
                    const auto localFound = localStorage_.find(localOrdinal);
                    if (localFound == localStorage_.end() || localFound->second == nullptr) continue;
                    LLVMTypeRef localType = llvmType(typeKey, error);
                    if (localType == nullptr) return false;
                    LLVMValueRef loaded = LLVMBuildLoad2(
                        builder_, localType, byteOffset(resumeFrame, offset, "suspend.frame.slot"), "suspend.saved");
                    LLVMValueRef stored = LLVMBuildStore(builder_, loaded, localFound->second);
                    if (LLVMGetTypeKind(localType) == LLVMVectorTypeKind)
                    { LLVMSetAlignment(loaded, 1U); LLVMSetAlignment(stored, 1U); }
                }
                return true;
}

bool OopLlvmImplementation::lowerYieldValueStatement(
        const frontend::ProjectOopMirNode* node, std::string& error)
{
                // NS304-T06-F03: `yield return v` produces the item and returns true on the entry
                // state; on a later state it falls through (the next yield or the terminal return).
                if (coroutine_.active) return lowerCoroutineYieldValue(node, error);
                if (parameterStorage_.empty())
                    return fail(error, "yield value has no MoveNext self parameter");
                LLVMValueRef self = LLVMBuildLoad2(
                    builder_, LLVMPointerTypeInContext(context_, 0), parameterStorage_[0],
                    "yield.self");
                LLVMTypeRef intType = llvmType("builtin:int", error);
                if (intType == nullptr) return false;
                LLVMValueRef selfState = LLVMBuildLoad2(builder_, intType, self, "yield.self.state");
                LLVMValueRef prevState = LLVMConstInt(intType, node->integerValue - 1, 0);
                LLVMBasicBlockRef entryBlock = appendBlock("yield.entry");
                LLVMBasicBlockRef resumeBlock = appendBlock("yield.resume");
                LLVMBuildCondBr(
                    builder_,
                    LLVMBuildICmp(builder_, LLVMIntEQ, selfState, prevState, "yield.is.entry"),
                    entryBlock, resumeBlock);

                LLVMValueRef framePhi = prepareYieldValueFrame(self, entryBlock, error);
                if (framePhi == nullptr) return false;
                if (!storeYieldValueItem(node, self, error)) return false;
                LLVMBuildStore(
                    builder_, LLVMConstInt(intType, node->integerValue, 0), self);
                LLVMBuildRet(builder_, LLVMConstInt(LLVMInt1TypeInContext(context_), 1, 0));

                // Resume: restore the live locals and fall through to the next yield.
                enterBlock(resumeBlock);
                return restoreYieldValueFrame(self, error);
}

bool OopLlvmImplementation::storeYieldValueItem(
        const frontend::ProjectOopMirNode* node, LLVMValueRef self, std::string& error)
{
                LLVMValueRef item = node->children.empty()
                    ? nullptr : lowerExpression(node->children.front().get(), error);
                if (!node->children.empty() && item == nullptr) return false;
                if (item != nullptr)
                {
                    // NS304-T06-F05: a `ref`/`ref mut` item yields an ADDRESS (the child is a
                    // LocalAddress/FieldAddress), so the item slot stores the pointer itself.
                    const bool itemByReference =
                        node->children.front()->kind == frontend::ProjectOopMirNodeKind::LocalAddress ||
                        node->children.front()->kind == frontend::ProjectOopMirNodeKind::FieldAddress;
                    LLVMTypeRef itemType = itemByReference
                        ? LLVMPointerTypeInContext(context_, 0)
                        : llvmType(node->children.front()->typeKey, error);
                    if (itemType == nullptr) return false;
                    LLVMValueRef stored = LLVMBuildStore(builder_, item, byteOffset(self, 16, "yield.item"));
                    LLVMSetAlignment(stored, 1);
                }
                return true;
}

LLVMValueRef OopLlvmImplementation::prepareYieldValueFrame(
        LLVMValueRef self, LLVMBasicBlockRef entryBlock, std::string& error)
{
                const auto& frameLocals = currentMirFunction_ != nullptr
                    ? currentMirFunction_->asyncFrameLocals
                    : std::vector<std::tuple<std::size_t, std::uint64_t, std::string>>{};

                // Entry: allocate the frame once (if null), save live locals, store item + state,
                // return true.
                enterBlock(entryBlock);
                LLVMValueRef frame = LLVMBuildLoad2(
                    builder_, LLVMPointerTypeInContext(context_, 0),
                    byteOffset(self, 8, "yield.frame.addr"), "yield.frame");
                LLVMBasicBlockRef haveFrame = appendBlock("yield.have.frame");
                LLVMBasicBlockRef allocFrame = appendBlock("yield.alloc.frame");
                LLVMBuildCondBr(
                    builder_,
                    LLVMBuildICmp(
                        builder_, LLVMIntEQ, frame,
                        LLVMConstNull(LLVMPointerTypeInContext(context_, 0)), "yield.frame.null"),
                    allocFrame, haveFrame);
                enterBlock(allocFrame);
                LLVMTypeRef frameType = LLVMArrayType2(
                    LLVMInt8TypeInContext(context_), currentMirFunction_ != nullptr
                        ? currentMirFunction_->asyncFrameSize : 0);
                LLVMValueRef newFrame = entryBlockAlloca(frameType, 8, "yield.frame.storage");
                LLVMBuildStore(builder_, newFrame, byteOffset(self, 8, "yield.frame.addr2"));
                LLVMBuildBr(builder_, haveFrame);
                enterBlock(haveFrame);
                LLVMValueRef framePhi = LLVMBuildPhi(
                    builder_, LLVMPointerTypeInContext(context_, 0), "yield.frame.phi");
                LLVMValueRef frameIncoming[] = { frame, newFrame };
                LLVMBasicBlockRef frameBlocks[] = { entryBlock, allocFrame };
                LLVMAddIncoming(framePhi, frameIncoming, frameBlocks, 2);
                for (const auto& [localOrdinal, offset, typeKey] : frameLocals)
                {
                    const auto localFound = localStorage_.find(localOrdinal);
                    if (localFound == localStorage_.end() || localFound->second == nullptr) continue;
                    LLVMTypeRef localType = llvmType(typeKey, error);
                    if (localType == nullptr) return nullptr;
                    LLVMValueRef loaded = LLVMBuildLoad2(builder_, localType, localFound->second, "yield.local");
                    LLVMValueRef stored = LLVMBuildStore(builder_, loaded, byteOffset(framePhi, offset, "yield.frame.slot"));
                    if (LLVMGetTypeKind(localType) == LLVMVectorTypeKind)
                    { LLVMSetAlignment(loaded, 1U); LLVMSetAlignment(stored, 1U); }
                }
        return framePhi;
}

bool OopLlvmImplementation::restoreYieldValueFrame(
        LLVMValueRef self, std::string& error)
{
                const auto& frameLocals = currentMirFunction_ != nullptr
                    ? currentMirFunction_->asyncFrameLocals
                    : std::vector<std::tuple<std::size_t, std::uint64_t, std::string>>{};
                LLVMValueRef resumeFrame = LLVMBuildLoad2(
                    builder_, LLVMPointerTypeInContext(context_, 0),
                    byteOffset(self, 8, "yield.frame.addr3"), "yield.frame");
                for (const auto& [localOrdinal, offset, typeKey] : frameLocals)
                {
                    const auto localFound = localStorage_.find(localOrdinal);
                    if (localFound == localStorage_.end() || localFound->second == nullptr) continue;
                    LLVMTypeRef localType = llvmType(typeKey, error);
                    if (localType == nullptr) return false;
                    LLVMValueRef loaded = LLVMBuildLoad2(
                        builder_, localType, byteOffset(resumeFrame, offset, "yield.frame.slot"), "yield.saved");
                    LLVMValueRef stored = LLVMBuildStore(builder_, loaded, localFound->second);
                    if (LLVMGetTypeKind(localType) == LLVMVectorTypeKind)
                    { LLVMSetAlignment(loaded, 1U); LLVMSetAlignment(stored, 1U); }
                }
                return true;
}

bool OopLlvmImplementation::lowerYieldBreakStatement(
        const frontend::ProjectOopMirNode* node, std::string& error)
{
                // NS304-T06-F07: `yield break` runs the active cleanup (defer/drop) once, then
                // terminates the generator (state = -1) + return false.
                if (parameterStorage_.empty())
                    return fail(error, "yield break has no MoveNext self parameter");
                // This exit is only one generated control-flow path. Restore the lexical
                // lowering state so sibling paths retain their active cleanup identities.
                const std::vector<std::size_t> savedActive = activeCleanupRegions_;
                const std::vector<FuncletContext> savedFunclets = funcletStack_;
                const std::vector<ActiveCatchBody> catches = activeCatchExceptions_;
                // A yield break exits every enclosing catch in synchronous generators too.
                std::size_t catchCount = catches.size();
                bool cleared = false;
                const auto restoreState = [&]()
                {
                    activeCleanupRegions_ = savedActive;
                    funcletStack_ = savedFunclets;
                };
                const auto releaseCatch = [&]()
                {
                    if (!cleared)
                    {
                        buildNoUnwindCall(exceptionClearFunctionType_, exceptionClearFunction_, nullptr, 0, "");
                        cleared = true;
                    }
                    const ActiveCatchBody& frame = catches[--catchCount];
                    return frame.ownerSlot == nullptr || emitCaughtExceptionRelease(frame.ownerSlot, error);
                };
                for (std::size_t index = node->cleanupRegionOrdinals.size(); index > 0; --index)
                {
                    const std::size_t ordinal = node->cleanupRegionOrdinals[index - 1];
                    const auto depth = activeCleanupIndex(ordinal, savedActive);
                    if (!depth.has_value())
                    {
                        restoreState();
                        return fail(error, "yield break cleanup region is inactive");
                    }
                    // A catch owns its exception until the exit crosses that catch's scope;
                    // an inner finally therefore runs before an outer catch is released.
                    while (catchCount > 0 && catches[catchCount - 1].cleanupDepthAtEntry > *depth)
                    {
                        if (!releaseCatch()) { restoreState(); return false; }
                        if (terminated()) { restoreState(); return true; }
                    }
                    if (!emitOneStructuredCleanup(ordinal, error))
                    {
                        restoreState();
                        return false;
                    }
                    if (terminated())
                    {
                        restoreState();
                        return true;
                    }
                }
                while (catchCount > 0)
                {
                    if (!releaseCatch()) { restoreState(); return false; }
                    if (terminated()) { restoreState(); return true; }
                }
                restoreState();
                if (coroutine_.active && coroutine_.asyncGenerator)
                {
                    if (!markCoroutineFinished(error)) return false;
                    releaseOwnedCaptureCells();
                    return publishAsyncGeneratorEnd(error);
                }
                LLVMValueRef self = LLVMBuildLoad2(
                    builder_, LLVMPointerTypeInContext(context_, 0), parameterStorage_[0],
                    "yieldbreak.self");
                LLVMTypeRef intType = llvmType("builtin:int", error);
                if (intType == nullptr) return false;
                LLVMBuildStore(builder_, LLVMConstInt(intType, static_cast<unsigned long long>(-1), 1), self);
                LLVMBuildRet(builder_, LLVMConstInt(LLVMInt1TypeInContext(context_), 0, 0));
                return true;
}

bool OopLlvmImplementation::lowerAsyncYieldValueStatement(
        const frontend::ProjectOopMirNode* node, std::string& error)
{
                // NS304-T07-F02: the async-generator poll's yield. Entry: allocate the frame once,
                // save live locals, write the item + the demand future's result/state and return;
                // resume: restore the live locals and fall through to the next yield.
                if (coroutine_.active) return lowerCoroutineAsyncYield(node, error);
                if (parameterStorage_.empty())
                    return fail(error, "async yield has no poll self parameter");
                LLVMValueRef future = LLVMBuildLoad2(
                    builder_, LLVMPointerTypeInContext(context_, 0), parameterStorage_[0],
                    "ayield.future");
                LLVMValueRef asyncIter = LLVMBuildLoad2(
                    builder_, LLVMPointerTypeInContext(context_, 0),
                    byteOffset(future, 8, "ayield.frame.addr"), "ayield.iter");
                LLVMTypeRef intType = llvmType("builtin:int", error);
                if (intType == nullptr) return false;
                LLVMValueRef iterState = nullptr;
                LLVMBasicBlockRef runBlock = nullptr;
                if (!prepareAsyncYieldRun(
                        node, future, asyncIter, intType, iterState, runBlock, error)) return false;
                if (terminated()) return true;
                LLVMValueRef prevState = LLVMConstInt(intType, node->integerValue - 1, 0);
                LLVMBasicBlockRef entryBlock = appendBlock("ayield.entry");
                LLVMBasicBlockRef resumeBlock = appendBlock("ayield.resume");
                LLVMBuildCondBr(
                    builder_,
                    LLVMBuildICmp(builder_, LLVMIntEQ, iterState, prevState, "ayield.is.entry"),
                    entryBlock, resumeBlock);

                LLVMValueRef frame = prepareAsyncYieldFrame(asyncIter, entryBlock, error);
                if (frame == nullptr) return false;
                LLVMValueRef item = lowerAsyncYieldItem(node, frame, error);
                if (!node->children.empty() && item == nullptr) return false;
                if (item != nullptr)
                {
                    LLVMValueRef stored = LLVMBuildStore(builder_, item, byteOffset(asyncIter, 16, "ayield.item.addr"));
                    LLVMSetAlignment(stored, 1);
                }
                LLVMBuildStore(
                    builder_, LLVMConstInt(LLVMInt1TypeInContext(context_), 1, 0),
                    byteOffset(future, 16, "ayield.result.addr"));
                LLVMBuildStore(
                    builder_, LLVMConstInt(intType, static_cast<unsigned long long>(-1), 1),
                    byteOffset(future, 0, "ayield.state.addr"));
                LLVMBuildStore(
                    builder_, LLVMConstInt(intType, node->integerValue, 0), asyncIter);
                LLVMBuildRetVoid(builder_);

                enterBlock(resumeBlock);
                return restoreAsyncYieldFrame(asyncIter, error);
}

bool OopLlvmImplementation::prepareAsyncYieldRun(
        const frontend::ProjectOopMirNode* node,
        LLVMValueRef future,
        LLVMValueRef asyncIterator,
        LLVMTypeRef intType,
        LLVMValueRef& iteratorState,
        LLVMBasicBlockRef& runBlock,
        std::string& error)
{
                iteratorState = LLVMBuildLoad2(
                    builder_, intType, asyncIterator, "ayield.iter.state");
                // NS304-T07-F05: a cancelled async-iterator (state == -3) yields no more items; the
                // poll returns false and parks the iterator at the terminal state.
                LLVMValueRef cancelledConst = LLVMConstInt(intType, static_cast<unsigned long long>(-3), 1);
                LLVMBasicBlockRef cancelledBlock = appendBlock("ayield.cancelled");
                runBlock = appendBlock("ayield.run");
                LLVMBuildCondBr(
                    builder_,
                    LLVMBuildICmp(
                        builder_, LLVMIntEQ, iteratorState, cancelledConst,
                        "ayield.is.cancelled"),
                    cancelledBlock, runBlock);
                enterBlock(cancelledBlock);
                // NS304-T07-F05: a cooperative cancellation runs the active finally/defer once
                // before parking the iterator, exactly like the terminal return.
                // NS304-T17-F09: emitOneStructuredCleanup mutates the SHARED lowerer state
                // (activeCleanupRegions_ resize, and a finally body may touch funcletStack_).
                // The cancelled path is a separate LLVM branch: the entry/resume paths follow
                // below and the sibling statements after this yield are lowered next, so that
                // mutation must not leak into them. Snapshot and restore, exactly like
                // lowerStructuredExit. Without this, a second (conditional) yield inside the
                // same try/finally found its cleanup regions already popped by the first
                // yield's cancelled branch and failed with "Stage 45.10 structured exit
                // references an inactive cleanup region".
                const std::vector<std::size_t> savedCancelledActive = activeCleanupRegions_;
                const std::vector<FuncletContext> savedCancelledFunclets = funcletStack_;
                for (std::size_t index = node->cleanupRegionOrdinals.size(); index > 0; --index)
                {
                    if (!emitOneStructuredCleanup(node->cleanupRegionOrdinals[index - 1], error))
                    {
                        activeCleanupRegions_ = savedCancelledActive;
                        funcletStack_ = savedCancelledFunclets;
                        return false;
                    }
                    if (terminated())
                    {
                        activeCleanupRegions_ = savedCancelledActive;
                        funcletStack_ = savedCancelledFunclets;
                        return true;
                    }
                }
                        activeCleanupRegions_ = savedCancelledActive;
                        funcletStack_ = savedCancelledFunclets;
                LLVMBuildStore(
                    builder_, LLVMConstInt(LLVMInt1TypeInContext(context_), 0, 0),
                    byteOffset(future, 16, "ayield.cancelled.result"));
                LLVMBuildStore(
                    builder_, LLVMConstInt(intType, static_cast<unsigned long long>(-1), 1),
                    byteOffset(future, 0, "ayield.cancelled.state"));
                LLVMBuildStore(
                    builder_, LLVMConstInt(intType, static_cast<unsigned long long>(-1), 1), asyncIterator);
                LLVMBuildRetVoid(builder_);
                enterBlock(runBlock);
                return true;
}

LLVMValueRef OopLlvmImplementation::prepareAsyncYieldFrame(
        LLVMValueRef asyncIterator, LLVMBasicBlockRef entryBlock, std::string& error)
{
                const auto& frameLocals = currentMirFunction_ != nullptr
                    ? currentMirFunction_->asyncFrameLocals
                    : std::vector<std::tuple<std::size_t, std::uint64_t, std::string>>{};

                enterBlock(entryBlock);
                // NS304-T07-F04: the async-generator's locals live in the async-iterator's PERSISTENT
                // frame (allocated by the constructor via GeneratorFrameInit). A null frame here is an
                // internal invariant violation, never recoverable with a stack alloca.
                LLVMValueRef frame = LLVMBuildLoad2(
                    builder_, LLVMPointerTypeInContext(context_, 0),
                    byteOffset(asyncIterator, 8, "ayield.frame.slot.addr"), "ayield.frame");
                LLVMBasicBlockRef frameOk = appendBlock("ayield.frame.ok");
                LLVMBasicBlockRef frameTrap = appendBlock("ayield.frame.trap");
                LLVMBuildCondBr(
                    builder_,
                    LLVMBuildICmp(
                        builder_, LLVMIntEQ, frame,
                        LLVMConstNull(LLVMPointerTypeInContext(context_, 0)), "ayield.frame.null"),
                    frameTrap, frameOk);
                enterBlock(frameTrap);
                if (trapFunction_ == nullptr || trapFunctionType_ == nullptr)
                    return failValue(error, "async yield frame invariant trap is unavailable");
                {
                    LLVMValueRef trapReason = LLVMConstInt(
                        LLVMInt32TypeInContext(context_), static_cast<std::uint64_t>(0x7F04), 0);
                    LLVMValueRef trapArguments[] = {trapReason};
                    buildNoUnwindCall(trapFunctionType_, trapFunction_, trapArguments, 1, "");
                    LLVMBuildUnreachable(builder_);
                }
                enterBlock(frameOk);
                for (const auto& [localOrdinal, offset, typeKey] : frameLocals)
                {
                    const auto localFound = localStorage_.find(localOrdinal);
                    if (localFound == localStorage_.end() || localFound->second == nullptr) continue;
                    LLVMTypeRef localType = llvmType(typeKey, error);
                    if (localType == nullptr) return nullptr;
                    LLVMValueRef loaded = LLVMBuildLoad2(builder_, localType, localFound->second, "ayield.local");
                    LLVMValueRef stored = LLVMBuildStore(builder_, loaded, byteOffset(frame, offset, "ayield.frame.local.slot"));
                    if (LLVMGetTypeKind(localType) == LLVMVectorTypeKind)
                    { LLVMSetAlignment(loaded, 1U); LLVMSetAlignment(stored, 1U); }
                }
                return frame;
}

LLVMValueRef OopLlvmImplementation::lowerAsyncYieldItem(
        const frontend::ProjectOopMirNode* node, LLVMValueRef frame, std::string& error)
{
                const auto& frameLocals = currentMirFunction_ != nullptr
                    ? currentMirFunction_->asyncFrameLocals
                    : std::vector<std::tuple<std::size_t, std::uint64_t, std::string>>{};
                LLVMValueRef item = nullptr;
                if (!node->children.empty())
                {
                    const bool itemByReference =
                        node->children.front()->kind == frontend::ProjectOopMirNodeKind::LocalAddress ||
                        node->children.front()->kind == frontend::ProjectOopMirNodeKind::FieldAddress;
                    if (itemByReference && node->children.front()->localOrdinal.has_value())
                    {
                        const auto* frameLocal = currentMirFunction_ == nullptr
                            ? nullptr
                            : mirModel_.asyncFrameLocal(
                                *currentMirFunction_, *node->children.front()->localOrdinal);
                        if (frameLocal == nullptr)
                            return failValue(error, "async ref item local has no frame slot");
                        item = byteOffset(frame, std::get<1>(*frameLocal), "ayield.item.frame.slot");
                    }
                    else
                    {
                        item = lowerExpression(node->children.front().get(), error);
                        if (item == nullptr) return nullptr;
                    }
                }
                return item;
}

bool OopLlvmImplementation::restoreAsyncYieldFrame(
        LLVMValueRef asyncIterator, std::string& error)
{
                const auto& frameLocals = currentMirFunction_ != nullptr
                    ? currentMirFunction_->asyncFrameLocals
                    : std::vector<std::tuple<std::size_t, std::uint64_t, std::string>>{};
                LLVMValueRef resumeFrame = LLVMBuildLoad2(
                    builder_, LLVMPointerTypeInContext(context_, 0),
                    byteOffset(asyncIterator, 8, "ayield.resume.frame.addr"), "ayield.resume.frame");
                for (const auto& [localOrdinal, offset, typeKey] : frameLocals)
                {
                    const auto localFound = localStorage_.find(localOrdinal);
                    if (localFound == localStorage_.end() || localFound->second == nullptr) continue;
                    LLVMTypeRef localType = llvmType(typeKey, error);
                    if (localType == nullptr) return false;
                    LLVMValueRef loaded = LLVMBuildLoad2(
                        builder_, localType, byteOffset(resumeFrame, offset, "ayield.frame.local.slot"), "ayield.saved");
                    LLVMValueRef stored = LLVMBuildStore(builder_, loaded, localFound->second);
                    if (LLVMGetTypeKind(localType) == LLVMVectorTypeKind)
                    { LLVMSetAlignment(loaded, 1U); LLVMSetAlignment(stored, 1U); }
                }
                return true;
}

bool OopLlvmImplementation::lowerDropFrameStatement(
        [[maybe_unused]] const frontend::ProjectOopMirNode* node, std::string& error)
{
                // NS304-T06-F07: `Gen$drop` destroys the frame's live locals (reverse order) via
                // the drop glue.
                if (parameterStorage_.empty())
                    return fail(error, "drop frame has no self parameter");
                LLVMValueRef self = LLVMBuildLoad2(
                    builder_, LLVMPointerTypeInContext(context_, 0), parameterStorage_[0],
                    "drop.self");
                // EN: Freeze C-02: a synchronous generator unwinds through its MoveNext, which
                //     runs the finally blocks and destructions active at its yield; its frame
                //     locals are never destroyed blindly (they may be dead or never initialized).
                // ES: Congelamiento C-02: un generador sincrono se desenreda por su MoveNext,
                //     que corre los finally y destrucciones activas en su yield; los locales del
                //     frame nunca se destruyen a ciegas (pueden estar muertos o sin inicializar).
                // EN: Freeze C-14: an async function's future has its own drop.
                // ES: Congelamiento C-14: el future de una funcion async tiene su propio drop.
                if (currentMirFunction_ != nullptr && !currentMirFunction_->parameterTypeKeys.empty() &&
                    currentMirFunction_->parameterTypeKeys[0].starts_with("future:"))
                    return lowerFutureDrop(self, error);
                if (currentMirFunction_ != nullptr && !currentMirFunction_->parameterTypeKeys.empty() &&
                    !currentMirFunction_->parameterTypeKeys[0].starts_with("async-iterator:"))
                    return lowerSyncGeneratorDrop(self, error);
                LLVMValueRef frame = LLVMBuildLoad2(
                    builder_, LLVMPointerTypeInContext(context_, 0),
                    byteOffset(self, 8, "drop.frame.addr"), "drop.frame");
                LLVMBasicBlockRef noFrame = appendBlock("drop.no.frame");
                LLVMBasicBlockRef doDrop = appendBlock("drop.do");
                LLVMBuildCondBr(
                    builder_,
                    LLVMBuildICmp(
                        builder_, LLVMIntEQ, frame,
                        LLVMConstNull(LLVMPointerTypeInContext(context_, 0)), "drop.frame.null"),
                    noFrame, doDrop);
                enterBlock(doDrop);
                // EN: Freeze C-17: the async-generator poll is a coroutine now, so a parked one
                //     unwinds through it (finally blocks and the destructions active at its yield)
                //     instead of a blind drop of every frame slot, which could drop a dead value.
                // ES: Congelamiento C-17: el poll del generador async ahora es una corrutina,
                //     asi que uno detenido se desenreda por el (los finally y las destrucciones
                //     activas en su yield) en lugar de destruir a ciegas cada slot del frame, que
                //     podia destruir un valor muerto.
                if (!lowerAsyncGeneratorDrop(self, error)) return false;
                frame = LLVMBuildLoad2(
                    builder_, LLVMPointerTypeInContext(context_, 0),
                    byteOffset(self, 8, "drop.frame.after.addr"), "drop.frame.after");
                // NS304-T07-F04: the async-iterator's frame is heap (allocated by the constructor's
                // GeneratorFrameInit). Release it exactly once and null it + park the terminal state
                // so a second destruction never re-drops or re-frees. The sync iterator is left alone
                // here: its foreach teardown still owns the frame twice (T06-F08 double-owner), so a
                // shared free would double-free; that repair is a separate causal commit.
                const bool asyncIterator = currentMirFunction_ != nullptr &&
                    !currentMirFunction_->parameterTypeKeys.empty() &&
                    currentMirFunction_->parameterTypeKeys[0].starts_with("async-iterator:");
                if (asyncIterator)
                {
                    if (deallocationFunction_ == nullptr || deallocationFunctionType_ == nullptr)
                        return fail(error, "async iterator drop deallocation is unavailable");
                    LLVMValueRef freeArgs[] = { frame };
                    buildNoUnwindCall(deallocationFunctionType_, deallocationFunction_, freeArgs, 1, "");
                    LLVMBuildStore(
                        builder_, LLVMConstNull(LLVMPointerTypeInContext(context_, 0)),
                        byteOffset(self, 8, "drop.frame.null.store"));
                    LLVMTypeRef dropStateType = llvmType("builtin:int", error);
                    if (dropStateType == nullptr) return false;
                    LLVMBuildStore(
                        builder_, LLVMConstInt(dropStateType, static_cast<unsigned long long>(-1), 1),
                        self);
                }
                LLVMBuildBr(builder_, noFrame);
                enterBlock(noFrame);
                return true;
}

bool OopLlvmImplementation::emitDefaultLocalStorage(const frontend::ProjectOopMirNode* node, std::string& error)
{
        if (node == nullptr || !node->localOrdinal.has_value())
        {
            return true;
        }
        const auto slot = localStorage_.find(*node->localOrdinal);
        if (slot == localStorage_.end() || slot->second == nullptr)
        {
            return fail(error, "Stage 56 C7 default local storage has no alloca");
        }
        LLVMTypeRef type = llvmType(node->typeKey, error);
        if (type == nullptr)
        {
            return false;
        }
        // LLVMConstNull covers every shape this can be -- integers and floats zero, pointers
        // null, and an indirect-aggregate carrier `[N x i8]` becomes `zeroinitializer`, which the
        // backend expands into the memset it would have taken to write by hand.
        // EN: At O0 the backend expands an aggregate zeroinitializer store into one store per element;
        //     `int[100000] a;` crashed the compiler (LKF-293). Aggregates are cleared with one memset.
        // ES: En O0 el backend expande el store zeroinitializer de un agregado en un store por
        //     elemento; `int[100000] a;` hacía caer el compilador (LKF-293). Un memset limpia el agregado.
        const LLVMTypeKind kind = LLVMGetTypeKind(type);
        const unsigned structAlignment = structAlignmentFor(node->typeKey);
        if (kind == LLVMArrayTypeKind || kind == LLVMStructTypeKind)
        {
            // EN: The byte size is ptrtoint(gep(type, null, 1)), which LLVM folds to a constant.
            // ES: El tamaño en bytes es ptrtoint(gep(type, null, 1)), que LLVM pliega a constante.
            LLVMTypeRef pointerType = LLVMPointerTypeInContext(context_, 0);
            LLVMValueRef one[] = {LLVMConstInt(LLVMInt64TypeInContext(context_), 1, 0)};
            LLVMValueRef end = LLVMBuildGEP2(builder_, type, LLVMConstNull(pointerType), one, 1, "local.zero.end");
            LLVMValueRef size = LLVMBuildPtrToInt(builder_, end, LLVMInt64TypeInContext(context_), "local.zero.size");
            LLVMValueRef memsetArguments[] = {
                slot->second,
                LLVMConstInt(LLVMInt8TypeInContext(context_), 0, 0),
                size,
                LLVMConstInt(LLVMInt1TypeInContext(context_), 0, 0)};
            buildNoUnwindCall(memsetFunctionType_, memsetFunction_, memsetArguments, 4, "");
            if (structContainsNonTrivialCppField(node->typeKey) &&
                !emitDefaultCppStructFields(slot->second, node->typeKey, error))
                return false;
            return true;
        }
        LLVMValueRef store = LLVMBuildStore(builder_, LLVMConstNull(type), slot->second);
        if (structAlignment > 1U)
        {
            LLVMSetAlignment(store, structAlignment);
        }
        return true;
    }

bool OopLlvmImplementation::structContainsNonTrivialCppField(std::string_view typeKey) const
{
    std::vector<std::string> pending{std::string(typeKey)};
    std::unordered_set<std::string> visited;
    while (!pending.empty())
    {
        std::string current = std::move(pending.back());
        pending.pop_back();
        while (const auto elem = frontend::ProjectMemberModel::fixedArrayElementTypeKey(current))
            current = *elem;
        if (!visited.insert(current).second) continue;
        if (current.starts_with("type:") && !current.ends_with('*'))
            if (const auto ordinal = nameLookup_.typeOrdinalForIdentity(std::string_view(current).substr(5)))
                if (const auto* imported = nameLookup_.cppImportedType(*ordinal);
                    imported && imported->origin == frontend::CppImportedTypeOrigin::CppRecord &&
                    !nameLookup_.cppTrivialValueEligible(*ordinal))
                    return true;
        const auto* layout = findStructLayout(mirModel_, current);
        if (layout == nullptr || layout->isUnion) continue;
        for (const auto& field : layout->fields)
            pending.push_back(field.typeKey);
    }
    return false;
}

bool OopLlvmImplementation::emitDefaultCppStructFields(
    LLVMValueRef address, std::string_view typeKey, std::string& error)
{
    if (address == nullptr || memberModel_ == nullptr) return true;
    if (const auto elem = frontend::ProjectMemberModel::fixedArrayElementTypeKey(typeKey))
    {
        const auto count = frontend::ProjectMemberModel::fixedArrayCount(typeKey);
        if (!count.has_value() || *count == 0) return true;
        const auto [elemSize, ignoredAlign] = captureValueLayout(*elem, error);
        (void)ignoredAlign;
        if (!error.empty() || elemSize == 0) return false;
        for (std::uint64_t i = 0; i < *count; ++i)
        {
            LLVMValueRef elemAddr = byteOffset(address, i * elemSize, "struct.cpp.elem");
            if (!emitDefaultCppStructFields(elemAddr, *elem, error)) return false;
        }
        return true;
    }
    if (typeKey.starts_with("type:") && !typeKey.ends_with('*'))
        if (const auto ordinal = nameLookup_.typeOrdinalForIdentity(typeKey.substr(5)))
            if (const auto* imported = nameLookup_.cppImportedType(*ordinal);
                imported && imported->origin == frontend::CppImportedTypeOrigin::CppRecord &&
                !nameLookup_.cppTrivialValueEligible(*ordinal))
            {
                const frontend::ProjectOopMirFunction* ctor = nullptr;
                bool trivial = false;
                for (const std::size_t memberOrd : memberModel_->findMembers(*ordinal, ".ctor"))
                {
                    if (memberOrd >= memberModel_->members().size()) continue;
                    const auto& sym = memberModel_->members()[memberOrd];
                    if (!sym.isCppExternal || !sym.parameters.empty() || sym.cppDeleted ||
                        sym.accessibility != frontend::ClassMemberAccessibility::Public)
                        continue;
                    ctor = mirModel_.functionForMember(memberOrd);
                    trivial = sym.cppLifetimeTrivial;
                    if (ctor != nullptr) break;
                }
                if (ctor == nullptr)
                    return fail(error, "non-trivial C++ struct field has no accessible default constructor");
                if (trivial) return true;
                LLVMTypeRef ptrType = LLVMPointerTypeInContext(context_, 0);
                LLVMTypeRef ctorType = LLVMFunctionType(LLVMVoidTypeInContext(context_), &ptrType, 1, 0);
                LLVMValueRef ctorFn = nullptr;
                if (const auto found = functions_.find(ctor->mangledName); found != functions_.end())
                {
                    ctorType = found->second.functionType;
                    ctorFn = found->second.function;
                }
                else
                {
                    ctorFn = LLVMGetNamedFunction(module_, ctor->mangledName.c_str());
                    if (ctorFn == nullptr) ctorFn = LLVMAddFunction(module_, ctor->mangledName.c_str(), ctorType);
                }
                LLVMValueRef args[] = {address};
                if (buildPotentiallyThrowingCall(ctorType, ctorFn, args, 1, "", error) == nullptr && !error.empty())
                    return false;
                return true;
            }
    const auto* layout = findStructLayout(mirModel_, typeKey);
    if (layout == nullptr || layout->isUnion) return true;
    for (const auto& field : layout->fields)
    {
        if (!structContainsNonTrivialCppField(field.typeKey)) continue;
        LLVMValueRef fieldAddr = byteOffset(address, field.offset, "struct.cpp.field");
        if (!emitDefaultCppStructFields(fieldAddr, field.typeKey, error)) return false;
    }
    return true;
}

}

namespace nativesharp::llvm_backend
{
bool OopLlvmImplementation::constructCppBasesByDefault(LLVMValueRef object, std::size_t typeOrdinal,
    const std::vector<std::string>& skip, std::vector<std::string>& built, std::string& error)
{
    if (memberModel_ == nullptr || typeOrdinal >= nameLookup_.namedTypes().size()) return true;
    const auto* layout = mirModel_.classLayoutForType(typeOrdinal);
    if (layout == nullptr) return true;
    for (const auto& field : layout->fields)
    {
        if (field.memberOrdinal >= memberModel_->members().size()) continue;
        const auto& member = memberModel_->members()[field.memberOrdinal];
        if (member.name != "__nsc_cpp_interface_vptr" || member.declaringTypeOrdinal != typeOrdinal ||
            !member.cppInterfaceTypeOrdinal) continue;
        const auto* base = nameLookup_.cppImportedType(*member.cppInterfaceTypeOrdinal);
        if (base == nullptr || !base->clangUsr) continue;
        const std::string classKey = nameLookup_.namedTypes()[typeOrdinal].identity.key();
        const std::string destroy = interop::cppInterfaceAdapterName(classKey, *base->clangUsr) + "_destroy";
        if (std::find(skip.begin(), skip.end(), destroy) != skip.end()) continue;
        const std::string symbol = interop::cppInterfaceBindSymbol(classKey, *base->clangUsr);
        LLVMTypeRef pointer = LLVMPointerTypeInContext(context_, 0);
        LLVMTypeRef parameters[] = {pointer, pointer};
        LLVMTypeRef bindType = LLVMFunctionType(pointer, parameters, 2, 0);
        LLVMValueRef bind = LLVMGetNamedFunction(module_, symbol.c_str());
        if (bind == nullptr) bind = LLVMAddFunction(module_, symbol.c_str(), bindType);
        LLVMValueRef offset = LLVMConstInt(LLVMInt64TypeInContext(context_), field.offset, 0);
        LLVMValueRef storage = LLVMBuildGEP2(builder_, LLVMInt8TypeInContext(context_), object, &offset, 1,
            "cpp.base.default.storage");
        LLVMValueRef arguments[] = {storage, object};
        if (buildPotentiallyThrowingCall(bindType, bind, arguments, 2, "cpp.base.default", error) == nullptr &&
            !error.empty()) return false;
        if (base->cppInterfaceDestructor) built.push_back(destroy);
    }
    return true;
}
}
