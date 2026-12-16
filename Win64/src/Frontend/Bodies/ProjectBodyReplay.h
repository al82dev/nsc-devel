#pragma once

#include "nativesharp/Frontend/ProjectBodyReuse.h"
#include "nativesharp/Frontend/ProjectCompilation.h"
#include "SemanticDependencies.h"

#include <algorithm>
#include <limits>
#include <map>
#include <unordered_map>

namespace nativesharp::frontend
{
class ProjectBodyCache final
{
public:
    struct Entry
    {
        std::string identity;
        std::vector<MethodScope> scopes;
        std::vector<MethodNameBinding> names;
        std::vector<MethodExpressionTypeBinding> expressions;
        std::vector<MethodStructuredExitBinding> exits;
        std::vector<std::size_t> syntaxOrdinals;
        std::vector<language::EscapeClass> parameterEscapes;
        ProjectOwnershipFlowStatistics ownership;
        ProjectEscapePropagationStatistics escape;
    };

    std::vector<std::string> surfaces;
    std::vector<std::shared_ptr<const Entry>> entries;
    internal::SemanticDependencies dependencies;
    internal::SemanticDependencies::Changes affected;
};

// The normal compiler still rebuilds syntax, declarations, scopes, global
// escape/ownership checks and diagnostics. Only isolated scalar computations
// with no dispatch, inferred inputs, object lifetimes or external reads can
// replay. The wave reducer sees the same binding lists in the same order.
class ProjectBodyReplay final
{
    using Entry = ProjectBodyCache::Entry;

    struct Plan
    {
        std::size_t project = 0;
        std::vector<const ast::AstNode*> nodes;
        std::string identity;
        std::shared_ptr<const Entry> hit;
    };

    std::vector<Plan> plans_;
    ProjectBodyCache* output_ = nullptr;

    static bool scalar(std::string_view type)
    {
        return type == "builtin:int" || type == "builtin:uint" || type == "builtin:long" || type == "builtin:ulong" ||
               type == "builtin:bool" || type == "builtin:double" || type == "builtin:float" ||
               type == "builtin:byte" || type == "builtin:short" || type == "builtin:ushort" || type == "builtin:char";
    }

    static void field(std::string& key, std::string_view text)
    {
        key += std::to_string(text.size());
        key += ':';
        key += text;
    }

    static bool valid(const Entry& entry, const Plan& plan, std::size_t ordinal, std::size_t parameterCount)
    {
        const auto scopes = entry.scopes.size();
        if (!scopes || entry.scopes.front().kind != MethodScopeKind::Method ||
            entry.syntaxOrdinals.size() != entry.names.size() + entry.expressions.size() + entry.exits.size() ||
            (!entry.parameterEscapes.empty() && entry.parameterEscapes.size() != parameterCount))
        {
            return false;
        }
        for (auto node : entry.syntaxOrdinals)
        {
            if (node >= plan.nodes.size())
            {
                return false;
            }
        }
        for (std::size_t i = 0; i < scopes; ++i)
        {
            const auto& scope = entry.scopes[i];
            if (scope.methodMemberOrdinal != ordinal || !scope.localOrdinals.empty() ||
                (scope.parentScopeOrdinal && *scope.parentScopeOrdinal >= i))
            {
                return false;
            }
        }
        for (const auto& name : entry.names)
        {
            if (name.methodMemberOrdinal != ordinal || name.scopeOrdinal >= scopes ||
                name.kind != MethodNameBindingKind::Parameter || !name.parameterOrdinal ||
                *name.parameterOrdinal >= parameterCount || !name.candidateMemberOrdinals.empty())
            {
                return false;
            }
        }
        for (const auto& expression : entry.expressions)
        {
            if (expression.methodMemberOrdinal != ordinal || expression.scopeOrdinal >= scopes ||
                !scalar(expression.typeKey) || expression.ownership != sema::OwnershipKind::None)
            {
                return false;
            }
        }
        for (const auto& exit : entry.exits)
        {
            if (exit.methodMemberOrdinal != ordinal || exit.sourceScopeOrdinal >= scopes ||
                (exit.targetScopeOrdinal && *exit.targetScopeOrdinal >= scopes) || !exit.cleanupRegionOrdinals.empty())
            {
                return false;
            }
        }
        return true;
    }

    static bool describe(const ClassMemberSymbol& symbol, Plan& plan)
    {
        if (symbol.kind != ClassMemberKind::Method || !symbol.syntax || !symbol.syntax->first() ||
            symbol.isPrecompiled || symbol.isCompilerGenerated || symbol.isReferenceReturn || symbol.isImportedC ||
            symbol.isExternC || symbol.isVariadic || symbol.isUserOperator || symbol.genericTemplateOrdinal ||
            !symbol.genericTemplateKey.empty() || !scalar(symbol.declaredTypeKey) || symbol.effects.bits() != 0 ||
            !symbol.declaredErrorTypeKey.empty() || !symbol.lifetimeParameters.empty())
        {
            return false;
        }
        field(plan.identity, symbol.name);
        field(plan.identity, symbol.signatureKey);
        field(plan.identity, symbol.declaredTypeKey);
        for (const auto& parameter : symbol.parameters)
        {
            if (parameter.passKind != ParameterPassKind::Value || !scalar(parameter.typeKey) ||
                parameter.ownership != sema::OwnershipKind::None)
            {
                return false;
            }
            field(plan.identity, parameter.name);
            field(plan.identity, parameter.typeKey);
        }

        using K = ast::AstNodeKind;
        std::vector<const ast::AstNode*> pending{symbol.syntax->first()};
        while (!pending.empty())
        {
            const auto* node = pending.back();
            pending.pop_back();
            if (!node)
            {
                plan.identity += '-';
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
                break;
            case K::IdentifierExpression:
                if (std::ranges::none_of(symbol.parameters,
                                         [&](const auto& parameter)
                                         {
                                             return parameter.name == node->text();
                                         }))
                {
                    return false;
                }
                break;
            default:
                return false;
            }
            plan.nodes.push_back(node);
            field(plan.identity, std::to_string(static_cast<unsigned>(node->kind())));
            field(plan.identity, std::to_string(static_cast<unsigned>(node->tokenKind())));
            field(plan.identity, node->text());
            field(plan.identity, node->auxiliaryText());
            field(plan.identity, std::to_string(node->children().size()));
            pending.insert(pending.end(), node->children().begin(), node->children().end());
            pending.push_back(node->first());
            pending.push_back(node->second());
            pending.push_back(node->third());
        }
        return true;
    }

public:
    void prepare(ProjectBodyReuse& reuse, const ProjectMethodBodyModel& model)
    {
        const auto& compilation = reuse.compilation;
        const auto* graph = compilation.projectGraph();
        if (!graph || !compilation.cppProjectSessions().empty())
        {
            return;
        }
        for (const auto& record : compilation.comptimeRecords())
        {
            if (record.evaluationCount || record.executedSteps || !record.dependencies.empty() ||
                !record.attributes.empty() || !record.macroExpansions.empty() || !record.authoredDiagnostics.empty() ||
                !record.declaredCapabilities.empty())
            {
                return;
            }
        }

        const auto projects = graph->projects();
        std::map<std::filesystem::path, std::size_t> ordinals;
        for (std::size_t i = 0; i < projects.size(); ++i)
        {
            const auto& p = projects[i];
            if (!p.libraryReferences().empty() || !p.cppLibraryReferences().empty() || !p.sdkReferences().empty())
            {
                return;
            }
            ordinals.emplace(p.projectFile(), i);
        }
        std::unordered_map<std::uint32_t, std::size_t> owners;
        for (const auto& unit : compilation.units())
        {
            if (!unit || unit->isPrecompiled() || unit->projectOrdinal() >= projects.size() ||
                !owners.emplace(unit->fileId().value(), unit->projectOrdinal()).second)
            {
                return;
            }
            const auto* file = compilation.sourceManager().getFile(unit->fileId());
            if (!file || file->buffer().find('#') != std::string_view::npos ||
                file->buffer().find("comptime") != std::string_view::npos ||
                file->buffer().find("__nsc_macro_") != std::string_view::npos)
            {
                return;
            }
        }

        struct Interval
        {
            std::uint32_t begin, end;
            std::size_t ordinal;
        };

        std::unordered_map<std::uint32_t, std::vector<Interval>> local;
        plans_.resize(model.namespaceCallableBase_ + model.namespaceCallableAdapters_.size());
        for (std::size_t i = 0; i < plans_.size(); ++i)
        {
            const auto* symbol = model.methodSymbol(i);
            if (!symbol || !owners.contains(symbol->fileId.value()))
            {
                continue;
            }
            Plan plan;
            if (!describe(*symbol, plan))
            {
                continue;
            }
            const auto range = symbol->syntax->first()->range();
            if (!range.isValid() || range.begin().fileId() != symbol->fileId ||
                range.end().fileId() != symbol->fileId || range.begin().offset() >= range.end().offset())
            {
                continue;
            }
            plan.project = owners.at(symbol->fileId.value());
            field(plan.identity, std::to_string(symbol->fileId.value()));
            plans_[i] = std::move(plan);
            local[symbol->fileId.value()].push_back({range.begin().offset(), range.end().offset(), i});
        }

        auto next = std::make_shared<ProjectBodyCache>();
        next->surfaces.resize(projects.size());
        for (std::size_t i = 0; i < projects.size(); ++i)
        {
            auto& surface = next->surfaces[i];
            field(surface, projects[i].moduleName());
            field(surface, std::to_string(static_cast<unsigned>(projects[i].panicProfile())));
            const auto path = projects[i].projectFile().generic_u8string();
            field(surface, {reinterpret_cast<const char*>(path.data()), path.size()});
            for (const auto& reference : projects[i].projectReferences())
            {
                const auto ref = reference.generic_u8string();
                field(surface, {reinterpret_cast<const char*>(ref.data()), ref.size()});
            }
        }
        for (const auto& unit : compilation.units())
        {
            auto& intervals = local[unit->fileId().value()];
            std::ranges::sort(intervals, {}, &Interval::begin);
            for (std::size_t i = 1; i < intervals.size(); ++i)
            {
                if (intervals[i].begin < intervals[i - 1].end)
                {
                    return;
                }
            }
            auto& surface = next->surfaces[unit->projectOrdinal()];
            field(surface, std::to_string(unit->fileId().value()));
            std::size_t i = 0;
            std::uint32_t last = 0;
            for (const auto& token : unit->tokens())
            {
                const auto range = token.range();
                if (!range.isValid() || range.begin().fileId() != unit->fileId() || range.begin().offset() < last)
                {
                    return;
                }
                last = range.end().offset();
                while (i < intervals.size() && intervals[i].end <= range.begin().offset())
                {
                    ++i;
                }
                auto& key = i < intervals.size() && intervals[i].begin <= range.begin().offset() &&
                                    range.end().offset() <= intervals[i].end
                                ? plans_[intervals[i].ordinal].identity
                                : surface;
                field(key, std::to_string(static_cast<unsigned>(token.kind())));
                field(key, token.lexeme());
            }
        }

        // ProjectGraphLoader supplies dependency-first order. Recheck it
        // instead of assuming a missing edge is independent.
        std::vector<bool> dirty(projects.size(), true);
        for (std::size_t i = 0; i < projects.size(); ++i)
        {
            next->surfaces[i] = internal::SemanticDependencies::digest(next->surfaces[i]);
            bool changed = !reuse.previous || reuse.previous->surfaces.size() != projects.size() ||
                           reuse.previous->surfaces[i] != next->surfaces[i];
            for (const auto& reference : projects[i].projectReferences())
            {
                const auto found = ordinals.find(reference);
                if (found == ordinals.end() || found->second >= i)
                {
                    return;
                }
                if (dirty[found->second])
                {
                    changed = true;
                }
            }
            dirty[i] = changed;
            if (changed)
            {
                ++reuse.invalidatedProjects;
            }
        }
        next->entries.resize(plans_.size());
        for (std::size_t i = 0; i < plans_.size(); ++i)
        {
            auto& plan = plans_[i];
            if (!plan.nodes.empty())
            {
                plan.identity = internal::SemanticDependencies::digest(plan.identity);
            }
            if (plan.nodes.empty() || dirty[plan.project] || i >= reuse.previous->entries.size())
            {
                continue;
            }
            const auto& entry = reuse.previous->entries[i];
            if (entry && entry->identity == plan.identity &&
                valid(*entry, plan, i, model.methodSymbol(i)->parameters.size()))
            {
                plan.hit = entry;
            }
        }
        reuse.current = std::move(next);
        output_ = reuse.current.get();
    }

    void finish(const ProjectBodyReuse& reuse, const ProjectMethodBodyModel& model)
    {
        if (!output_)
        {
            return;
        }
        auto& current = output_->dependencies;
        current.build(reuse.compilation, model);
        if (reuse.previous && current.complete && reuse.previous->dependencies.complete)
        {
            output_->affected =
                internal::SemanticDependencies::affected(reuse.previous->dependencies.facts, current.facts);
        }
    }

    bool hit(std::size_t ordinal) const
    {
        return output_ && ordinal < plans_.size() && plans_[ordinal].hit != nullptr;
    }

    ProjectCallableAnalysisResult restore(const ProjectMethodBodyModel& model,
                                          const ProjectCallableAnalysisContext& context) const
    {
        const auto ordinal = context.callableOrdinal();
        const auto& plan = plans_[ordinal];
        const auto& entry = *plan.hit;
        auto shard = model.createCallableShard(context);
        diagnostics::DiagnosticEngine diagnostics(std::numeric_limits<std::size_t>::max());
        shard->scopes_ = entry.scopes;
        shard->scopeNames_.resize(entry.scopes.size());
        shard->seedParameters(ordinal, 0, diagnostics);
        shard->nameBindings_ = entry.names;
        shard->expressionTypes_ = entry.expressions;
        shard->structuredExits_ = entry.exits;
        shard->isolatedParameterEscapeSummary_ = entry.parameterEscapes;
        shard->ownershipFlowStatistics_ = entry.ownership;
        shard->escapePropagationStatistics_ = entry.escape;
        std::size_t i = 0;
        const auto bind = [&](auto& bindings)
        {
            for (auto& binding : bindings)
            {
                binding.syntax = plan.nodes[entry.syntaxOrdinals[i++]];
            }
        };
        bind(shard->nameBindings_);
        bind(shard->expressionTypes_);
        bind(shard->structuredExits_);
        return ProjectCallableAnalysisResult(ordinal, context.waveOrdinal(), std::move(shard), std::move(diagnostics));
    }

    void capture(const ProjectCallableAnalysisResult& result)
    {
        const auto ordinal = result.callableOrdinal();
        if (!output_ || ordinal >= plans_.size())
        {
            return;
        }
        auto& plan = plans_[ordinal];
        if (plan.nodes.empty() || !result.diagnostics().diagnostics().empty())
        {
            return;
        }
        if (plan.hit)
        {
            output_->entries[ordinal] = plan.hit;
            return;
        }
        const auto& s = result.shard();
        if (!result.discoveredCallables().empty() || s.scopes_.empty() ||
            s.scopes_.front().kind != MethodScopeKind::Method || !s.locals_.empty() || !s.calls_.empty() ||
            !s.namespaceFunctionCalls_.empty() || !s.constructionSites_.empty() || !s.cleanupRegions_.empty() ||
            !s.cleanupContinuations_.empty() || !s.coreBindings_.empty() || !s.ownershipTransferBindings_.empty() ||
            !s.borrowBindings_.empty() || !s.moveBindings_.empty() || !s.exceptionBindings_.empty() ||
            !s.lambdaBindings_.empty() || !s.delegateBindings_.empty() || !s.callablesWithoutNormalExit_.empty() ||
            !s.isolatedDirectArrayReferenceWrites_.empty() || s.isolatedDirectArrayReferenceWritesUnknown_ ||
            !s.deferredStorageViewCalls_.empty() || !s.prototypeViewOutputEdges_.empty() ||
            !s.staticInterpolationValues_.empty())
        {
            return;
        }
        for (const auto& name : s.nameBindings_)
        {
            if (name.kind != MethodNameBindingKind::Parameter || name.receiverSyntax || !name.parameterOrdinal ||
                !name.candidateMemberOrdinals.empty())
            {
                return;
            }
        }
        for (const auto& expression : s.expressionTypes_)
        {
            if (!scalar(expression.typeKey) || expression.ownership != sema::OwnershipKind::None)
            {
                return;
            }
        }

        std::unordered_map<const ast::AstNode*, std::size_t> nodes;
        for (std::size_t i = 0; i < plan.nodes.size(); ++i)
        {
            nodes.emplace(plan.nodes[i], i);
        }
        auto entry = std::make_shared<Entry>();
        const auto detach = [&](const auto& source, auto& destination)
        {
            destination = source;
            for (auto& binding : destination)
            {
                const auto found = nodes.find(binding.syntax);
                if (found == nodes.end())
                {
                    return false;
                }
                entry->syntaxOrdinals.push_back(found->second);
                binding.syntax = nullptr;
            }
            return true;
        };
        if (!detach(s.nameBindings_, entry->names) || !detach(s.expressionTypes_, entry->expressions) ||
            !detach(s.structuredExits_, entry->exits))
        {
            return;
        }
        entry->scopes = s.scopes_;
        entry->parameterEscapes = s.isolatedParameterEscapeSummary_;
        entry->ownership = s.ownershipFlowStatistics_;
        entry->escape = s.escapePropagationStatistics_;
        entry->identity = std::move(plan.identity);
        output_->entries[ordinal] = std::move(entry);
    }
};
} // namespace nativesharp::frontend
