#pragma once

#include "nativesharp/Basic/Sha256.h"
#include "nativesharp/Frontend/ProjectCompilation.h"
#include "nativesharp/Frontend/ProjectMethodBodyModel.h"

#include <algorithm>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace nativesharp::frontend::internal
{
// Each generation owns its facts and edges. Ordinals index only the live
// model. A removed provider is visible even to a previously failed lookup.
class SemanticDependencies final
{
public:
    struct Fact final
    {
        std::string value;
        std::set<std::string> inputs;
        bool operator==(const Fact&) const = default;
    };

    using Facts = std::map<std::string, Fact>;
    using Changes = std::set<std::string>;

    static std::string field(std::string_view value)
    {
        return std::to_string(value.size()) + ":" + std::string(value);
    }

    static std::string digest(std::string_view value)
    {
        return basic::sha256Hex(basic::sha256({reinterpret_cast<const std::uint8_t*>(value.data()), value.size()}));
    }

    // Empty means an ordinary method, nullopt means that reuse cannot be proven.
    static std::optional<std::string> specialization(const ProjectCompilation& compilation,
                                                     const ClassMemberSymbol& member)
    {
        const auto types = compilation.nameLookup()->namedTypes();
        if (member.declaringTypeOrdinal >= types.size())
        {
            return std::nullopt;
        }
        const auto* owner = types[member.declaringTypeOrdinal].syntax;
        constexpr std::string_view prefix = "stage44-specialization:";
        if (owner && owner->auxiliaryText().starts_with(prefix))
        {
            return std::nullopt;
        }
        if (!member.genericTemplateOrdinal && member.genericTemplateKey.empty() &&
            (!member.syntax || !member.syntax->auxiliaryText().starts_with(prefix)))
        {
            return std::string{};
        }
        const auto* model = compilation.genericModel();
        const auto* constraints = compilation.genericConstraintModel();
        const auto* instance = model && member.syntax ? model->specializationForSyntax(member.syntax) : nullptr;
        if (!instance || instance->kind != GenericTemplateKind::Method || instance->overloadGroup ||
            instance->templateOrdinal != member.genericTemplateOrdinal ||
            instance->templateOrdinal >= model->templates().size() || instance->specializationKey.empty() ||
            !constraints || !constraints->specializationSatisfiesConstraints(member.syntax))
        {
            return std::nullopt;
        }
        const auto& definition = model->templates()[instance->templateOrdinal];
        if (definition.canonicalKey.empty() || definition.canonicalKey != member.genericTemplateKey ||
            definition.canonicalKey != instance->templateKey || definition.syntax != instance->templateSyntax ||
            !definition.extensionSyntaxes.empty() || !definition.unresolvedDependencies.empty() ||
            !definition.dependencies.empty() || definition.isControlledSpecializationFamily ||
            definition.parameters.size() != instance->typeArguments.size())
        {
            return std::nullopt;
        }
        // The authored declaration covers where clauses even when template caching is disabled.
        const auto source = sourceText(compilation, definition.syntax);
        if (source.empty())
        {
            return std::nullopt;
        }
        std::string key = field(definition.canonicalKey) + field(instance->specializationKey) + field(source);
        for (const auto& argument : instance->typeArguments)
        {
            key += field(argument);
        }
        return digest(key);
    }

    static Changes affected(const Facts& before, const Facts& current)
    {
        std::map<std::string, std::vector<std::string>> users;
        Changes changed;
        std::vector<std::string> pending;
        const auto enqueue = [&](const std::string& id)
        {
            if (changed.insert(id).second)
            {
                pending.push_back(id);
            }
        };
        for (const auto& [id, fact] : current)
        {
            const auto old = before.find(id);
            if (old == before.end() || old->second != fact)
            {
                enqueue(id);
            }
            for (const auto& input : fact.inputs)
            {
                users[input].push_back(id);
            }
        }
        for (const auto& [id, fact] : before)
        {
            if (!current.contains(id))
            {
                enqueue(id);
            }
        }
        // A changed input set already dirties its owner. Traversing the new
        // edges alone prevents deleted calls from retaining a subscriber.
        while (!pending.empty())
        {
            const auto found = users.find(pending.back());
            pending.pop_back();
            if (found != users.end())
            {
                for (const auto& user : found->second)
                {
                    enqueue(user);
                }
            }
        }
        return changed;
    }

    void build(const ProjectCompilation& compilation, const ProjectMethodBodyModel& model)
    {
        const auto members = compilation.memberModel()->members();
        const auto types = compilation.nameLookup()->namedTypes();
        const auto functions = compilation.namespaceFunctionModel()->functions();
        ids.reserve(members.size() + functions.size());
        for (const auto& member : members)
        {
            if (member.declaringTypeOrdinal >= types.size())
            {
                complete = false;
                return;
            }
            const auto& owner = types[member.declaringTypeOrdinal].identity.key();
            const auto key = "m" + field(owner) + field(number(member.kind)) + field(member.name) +
                             field(member.signatureKey) + field(member.genericTemplateKey);
            declare(compilation, key, member, member.syntax);
            if (member.genericTemplateOrdinal ||
                (types[member.declaringTypeOrdinal].syntax != nullptr &&
                 types[member.declaringTypeOrdinal].syntax->auxiliaryText().starts_with("stage44-specialization:")))
            {
                if (auto input = specialization(compilation, member); input && !input->empty())
                {
                    facts["G" + key].value = *input;
                    facts["D" + key].inputs.insert("G" + key);
                }
                else
                {
                    complete = false;
                }
            }
        }
        for (const auto& function : functions)
        {
            const auto key = "f" + field(function.moduleName) + field(function.namespaceName) + field(function.name) +
                             field(function.signatureKey);
            declare(compilation, key, function, function.definitionSyntax);
        }
        typeFacts(compilation);
        for (const auto& local : model.locals())
        {
            lifetime(local.methodMemberOrdinal, local.typeKey);
        }
        for (const auto& cleanup : model.cleanupRegions())
        {
            for (const auto provider :
                 {cleanup.disposeContractMemberOrdinal, cleanup.disposeImplementationMemberOrdinal})
            {
                if (provider && *provider < ids.size() && cleanup.methodMemberOrdinal < ids.size())
                {
                    facts["B" + ids[cleanup.methodMemberOrdinal]].inputs.insert("B" + ids[*provider]);
                }
            }
        }
        for (const auto& call : model.calls())
        {
            const auto consumer = call.callerMethodMemberOrdinal;
            lookup(consumer, call.methodName);
            if (consumer < ids.size() && !call.receiverTypeKey.empty())
            {
                facts["B" + ids[consumer]].inputs.insert("V" + call.receiverTypeKey);
            }
            for (const auto ordinal : call.candidateMemberOrdinals)
            {
                candidate(consumer, ordinal);
            }
            if (call.selectedMemberOrdinal)
            {
                candidate(consumer, *call.selectedMemberOrdinal);
                if (consumer < ids.size() && *call.selectedMemberOrdinal < members.size() &&
                    requestsInlining(members[*call.selectedMemberOrdinal].inliningPolicy))
                {
                    facts["B" + ids[consumer]].inputs.insert("B" + ids[*call.selectedMemberOrdinal]);
                }
            }
        }
        for (const auto& call : model.namespaceFunctionCalls())
        {
            lookup(call.callerCallableOrdinal, call.writtenName);
            for (const auto ordinal : call.candidateFunctionOrdinals)
            {
                candidate(call.callerCallableOrdinal, members.size() + ordinal);
            }
            if (call.selectedFunctionOrdinal)
            {
                candidate(call.callerCallableOrdinal, members.size() + *call.selectedFunctionOrdinal);
                if (call.callerCallableOrdinal < ids.size() && *call.selectedFunctionOrdinal < functions.size() &&
                    requestsInlining(functions[*call.selectedFunctionOrdinal].inliningPolicy))
                {
                    facts["B" + ids[call.callerCallableOrdinal]].inputs.insert(
                        "B" + ids[members.size() + *call.selectedFunctionOrdinal]);
                }
            }
        }
        for (const auto& name : model.nameBindings())
        {
            for (const auto provider : name.candidateMemberOrdinals)
            {
                candidate(name.methodMemberOrdinal, provider);
            }
        }
    }

    Facts facts;
    std::vector<std::string> ids;
    bool complete = true;

private:
    void lifetime(std::size_t consumer, std::string type)
    {
        if (consumer >= ids.size())
        {
            return;
        }
        while (auto element = ProjectMemberModel::fixedArrayElementTypeKey(type))
        {
            type = std::move(*element);
        }
        if (!type.starts_with("type:"))
        {
            return;
        }
        auto& body = facts["B" + ids[consumer]];
        body.inputs.insert("T" + type);
        layoutInput(body, type);
    }

    void typeFacts(const ProjectCompilation& compilation)
    {
        const auto types = compilation.nameLookup()->namedTypes();
        const auto members = compilation.memberModel()->members();
        const auto& inheritance = *compilation.inheritanceModel();
        const auto& interfaces = *compilation.interfaceModel();
        const auto key = [&](std::size_t index)
        {
            return "type:" + types[index].identity.key();
        };
        for (std::size_t i = 0; i < types.size(); ++i)
        {
            const auto& type = types[i];
            const auto name = key(i);
            auto& layout = facts["L" + name];
            auto& dispatch = facts["V" + name];
            layout.value = field(number(type.kind));
            if (type.syntax)
            {
                layout.value += field(type.syntax->auxiliaryText());
            }
            dispatch.value = field(number(type.accessibility)) + field(number(type.isAbstract)) +
                             field(number(type.isSealed)) + field(number(type.kind));
            const auto base = type.kind == NamedTypeDeclarationKind::Struct ? inheritance.structBaseTypeOrdinal(i)
                                                                            : inheritance.baseTypeOrdinal(i);
            if (base && *base < types.size())
            {
                layout.inputs.insert("L" + key(*base));
                facts["T" + name].inputs.insert("T" + key(*base));
                dispatch.inputs.insert("V" + key(*base));
            }
            for (const auto provider : interfaces.interfacesOfClass(i))
            {
                if (provider < types.size())
                {
                    dispatch.inputs.insert("V" + key(provider));
                }
            }
            if (const auto* info = interfaces.interfaceInfo(i))
            {
                for (const auto provider : info->directBaseInterfaceOrdinals)
                {
                    if (provider < types.size())
                    {
                        dispatch.inputs.insert("V" + key(provider));
                    }
                }
            }
        }
        for (std::size_t i = 0; i < members.size(); ++i)
        {
            const auto& m = members[i];
            const auto owner = key(m.declaringTypeOrdinal);
            if (m.kind == ClassMemberKind::Destructor)
            {
                facts["T" + owner].inputs.insert("B" + ids[i]);
            }
            if (m.kind == ClassMemberKind::Field && m.isConst)
            {
                // A constant read consumes the computed initializer. Keep the
                // signature separate so it remains stable when only the value changes.
                auto& constBody = facts["B" + ids[i]];
                if (m.isEnumConstant)
                {
                    constBody.value += field("enum:" + number(m.enumConstantValue));
                }
                if (m.cppHasConstantValue)
                {
                    constBody.value += field("cpp:" + number(m.cppConstantIntegerBits)) +
                                       field(std::to_string(m.cppConstantFloating)) +
                                       field(number(m.cppConstantBoolean));
                }
                facts["Q" + m.name].inputs.insert("B" + ids[i]);
            }
            if (!m.isStatic && m.kind == ClassMemberKind::Field)
            {
                std::string fieldType = m.declaredTypeKey;
                while (auto element = ProjectMemberModel::fixedArrayElementTypeKey(fieldType))
                {
                    fieldType = std::move(*element);
                }
                if (fieldType.starts_with("type:"))
                {
                    facts["T" + owner].inputs.insert("T" + fieldType);
                }
            }
            auto& signature = facts["D" + ids[i]];
            for (bool flag : {m.isStatic, m.isReadonly, m.isConst, m.isVirtual, m.isOverride, m.isNewSlot, m.isAbstract,
                              m.isSealed, m.isVolatile, m.isUnsafe, m.isNoHeap})
            {
                signature.value += flag ? '1' : '0';
            }
            if (m.kind == ClassMemberKind::Field && !m.isStatic)
            {
                auto& layout = facts["L" + owner];
                // A set of fields alone would miss a physical reorder.
                layout.value += field(ids[i]);
                for (const auto& offset : {m.explicitFieldOffset, m.explicitFieldAlignment, m.explicitBitOffset,
                                           m.explicitBitWidth, m.explicitBitStorageSize})
                {
                    layout.value += field(offset ? number(*offset) : "");
                }
                layout.inputs.insert("D" + ids[i]);
            }
            if (m.isVirtual || m.isOverride || m.isAbstract ||
                types[m.declaringTypeOrdinal].kind == NamedTypeDeclarationKind::Interface)
            {
                auto& dispatch = facts["V" + owner];
                dispatch.value += field(ids[i]);
                dispatch.inputs.insert("D" + ids[i]);
            }
            if (!m.isStatic)
            {
                facts["B" + ids[i]].inputs.insert("V" + owner);
            }
        }
        for (const auto& table : interfaces.tablePlans())
        {
            auto& dispatch = facts["V" + key(table.classTypeOrdinal)];
            dispatch.value += field(key(table.interfaceTypeOrdinal));
            for (const auto target : table.implementationMemberOrdinals)
            {
                if (target && *target < ids.size())
                {
                    dispatch.value += field(ids[*target]);
                    dispatch.inputs.insert("D" + ids[*target]);
                }
                else
                {
                    dispatch.value += field("");
                }
            }
        }
    }

    void layoutInput(Fact& consumer, std::string_view type)
    {
        while (const auto element = ProjectMemberModel::fixedArrayElementTypeKey(type))
        {
            if (element->size() >= type.size())
            {
                break;
            }
            const auto offset = type.find(*element);
            if (offset == std::string_view::npos)
            {
                break;
            }
            type = type.substr(offset, element->size());
        }
        if (type.starts_with("type:"))
        {
            consumer.inputs.insert("L" + std::string(type));
        }
    }

    template <class T> static std::string number(T value)
    {
        return std::to_string(static_cast<std::uint64_t>(value));
    }

    static std::string sourceText(const ProjectCompilation& compilation, const ast::AstNode* node)
    {
        if (!node)
        {
            return {};
        }
        const auto range = node->range();
        if (!range.isValid() || range.begin().fileId() != range.end().fileId())
        {
            return {};
        }
        const auto* file = compilation.sourceManager().getFile(range.begin().fileId());
        const auto begin = range.begin().offset();
        const auto end = range.end().offset();
        if (!file || begin >= end || end > file->buffer().size())
        {
            return {};
        }
        return digest(file->buffer().substr(begin, end - begin));
    }

    template <class Symbol>
    void declare(const ProjectCompilation& compilation, const std::string& id, const Symbol& symbol,
                 const ast::AstNode* declaration)
    {
        ids.push_back(id);
        auto [it, inserted] = facts.try_emplace("D" + id);
        if (!inserted)
        {
            complete = false;
            return;
        }
        auto& contract = it->second.value;
        contract = field(symbol.declaredTypeKey) + field(symbol.declaredErrorTypeKey) +
                   field(number(symbol.accessibility)) + field(number(symbol.effects.bits())) +
                   field(number(symbol.declaredOwnership)) + field(number(symbol.isReferenceReturn));
        contract += field(number(symbol.inliningPolicy));
        layoutInput(it->second, symbol.declaredTypeKey);
        for (const auto& parameter : symbol.parameters)
        {
            lifetime(ids.size() - 1, parameter.typeKey);
            if (parameter.passKind == ParameterPassKind::Value)
            {
                layoutInput(it->second, parameter.typeKey);
            }
            contract += field(parameter.name) + field(parameter.typeKey) + field(number(parameter.passKind)) +
                        field(number(parameter.ownership)) +
                        field(sourceText(compilation, parameter.defaultValueSyntax));
        }
        // A conservative name bucket includes overloads from other scopes as
        // well. The exact selected and candidate declarations stay distinct.
        facts["Q" + symbol.name].inputs.insert("D" + id);
        auto& body = facts["B" + id];
        body.inputs.insert("D" + id);
        const auto* root = declaration ? declaration->first() : nullptr;
        body.value = sourceText(compilation, root);
        // A failed lookup may never reach the binding lists. Keep its query
        // even when the set is currently empty.
        std::vector<const ast::AstNode*> stack;
        if (root)
        {
            stack.push_back(root);
        }
        while (!stack.empty())
        {
            const auto* node = stack.back();
            stack.pop_back();
            if (!node)
            {
                continue;
            }
            using K = ast::AstNodeKind;
            if (node->kind() == K::MemberExpression || node->kind() == K::PointerMemberExpression ||
                node->kind() == K::IdentifierExpression)
            {
                lookup(ids.size() - 1, node->text());
            }
            stack.insert(stack.end(), node->children().begin(), node->children().end());
            stack.push_back(node->first());
            stack.push_back(node->second());
            stack.push_back(node->third());
        }
    }

    void lookup(std::size_t consumer, std::string_view name)
    {
        if (consumer >= ids.size())
        {
            complete = false;
            return;
        }
        if (name.empty())
        {
            return;
        }
        const auto query = "Q" + std::string(name);
        facts.try_emplace(query);
        facts["B" + ids[consumer]].inputs.insert(query);
    }

    void candidate(std::size_t consumer, std::size_t provider)
    {
        if (consumer >= ids.size() || provider >= ids.size())
        {
            complete = false;
            return;
        }
        facts["B" + ids[consumer]].inputs.insert("D" + ids[provider]);
    }
};
} // namespace nativesharp::frontend::internal
