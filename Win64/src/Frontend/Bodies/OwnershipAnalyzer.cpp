#include "nativesharp/Frontend/ProjectMethodBodyModel.h"

#include "MethodBodyInternals.h"

#include "nativesharp/Diagnostics/DiagnosticEngine.h"
#include "nativesharp/Diagnostics/DiagnosticId.h"
#include "nativesharp/Diagnostics/DiagnosticSeverity.h"
#include "nativesharp/Frontend/ProjectGenericConstraintModel.h"
#include "nativesharp/Frontend/ProjectGenericModel.h"
#include "nativesharp/Frontend/ProjectObjectLayoutModel.h"
#include "nativesharp/Frontend/ProjectReferenceEscapeEvaluator.h"
#include "nativesharp/Language/AbiSemantics.h"
#include "nativesharp/Language/CallableSemantics.h"
#include "nativesharp/Language/MemoryModel.h"
#include "nativesharp/Language/TraitSemantics.h"

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <functional>
#include <limits>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

namespace nativesharp::frontend
{
using method_body_detail::pointerContract;

namespace
{
// Prove that the viewed physical field shares no bytes with any other field.
// A missing or ambiguous layout remains conservative; offsets alone are insufficient.
bool explicitViewFieldIsDisjoint(const ProjectNameLookup& lookup, const ProjectMemberModel& members,
                                 std::size_t typeOrdinal, std::size_t fieldOrdinal)
{
    const auto layout = ProjectObjectLayoutModel::tryStructLayoutForBodyAnalysis(lookup, members, typeOrdinal);
    if (!layout.has_value() || layout->isUnion)
    {
        return false;
    }
    const ObjectFieldLayout* source = nullptr;
    for (const auto& field : layout->fields)
    {
        if (field.memberOrdinal >= members.members().size())
        {
            return false;
        }
        if (field.memberOrdinal != fieldOrdinal)
        {
            continue;
        }
        if (source != nullptr || field.size == 0)
        {
            return false;
        }
        source = &field;
    }
    if (source == nullptr)
    {
        return false;
    }
    for (const auto& field : layout->fields)
    {
        if (&field == source)
        {
            continue;
        }
        if (field.size == 0)
        {
            return false;
        }
        const bool overlaps = source->offset <= field.offset ? field.offset - source->offset < source->size
                                                             : source->offset - field.offset < field.size;
        if (overlaps)
        {
            return false;
        }
    }
    return true;
}

bool declaredLifetimeOutlives(const ClassMemberSymbol& callable, std::string_view longer, std::string_view shorter)
{
    if (longer == shorter || longer == "static")
    {
        return true;
    }
    std::unordered_set<std::string> visited;
    std::vector<std::string> pending{std::string(longer)};
    while (!pending.empty())
    {
        std::string current = std::move(pending.back());
        pending.pop_back();
        if (!visited.insert(current).second)
        {
            continue;
        }
        for (const auto& [declaredLonger, declaredShorter] : callable.lifetimeOutlivesConstraints)
        {
            if (declaredLonger != current)
            {
                continue;
            }
            if (declaredShorter == shorter)
            {
                return true;
            }
            pending.push_back(declaredShorter);
        }
    }
    return false;
}
} // namespace

void ProjectMethodBodyModel::collectViewSourceFields(MethodLocalSymbol& local, const ast::AstNode* expression,
                                                     std::size_t scopeOrdinal) const
{
    if (expression == nullptr)
    {
        return;
    }
    const std::size_t callable = scopeOrdinal < scopes_.size() ? scopes_[scopeOrdinal].methodMemberOrdinal
                                                               : std::numeric_limits<std::size_t>::max();
    const auto addIdentity = [&](ViewSourceIdentity identity)
    {
        if (std::ranges::find(local.viewSourceIdentities, identity) == local.viewSourceIdentities.end())
        {
            local.viewSourceIdentities.push_back(std::move(identity));
        }
    };
    // An exact reference to a frame local is a possible loan of that
    // local's storage. Keep all pre-existing Unknown observations as well.
    const auto addExactReferenceOwner = [&](std::size_t referenceOrdinal)
    {
        if (referenceOrdinal >= locals_.size())
        {
            return;
        }
        const MethodLocalSymbol& reference = locals_[referenceOrdinal];
        const MethodEscapeOrigin& origin = reference.referenceEscapeOrigin;
        if (!reference.isReference || reference.methodMemberOrdinal != callable ||
            origin.kind != MethodEscapeOriginKind::CurrentFrameLocal || !origin.ordinal.has_value() ||
            *origin.ordinal >= locals_.size() || reference.referencePlaceKey != "L" + std::to_string(*origin.ordinal))
        {
            return;
        }
        const MethodLocalSymbol& owner = locals_[*origin.ordinal];
        if (owner.methodMemberOrdinal != callable || owner.isReference || owner.isStatic || !owner.isMoveOnly ||
            !scopeContains(owner.scopeOrdinal, scopeOrdinal))
        {
            return;
        }
        addIdentity({owner.name, ViewSourceIdentityKind::Local, *origin.ordinal});
    };
    const auto addUnknownRoot = [&](const std::string& root)
    {
        if (root.size() > 1 && root.front() == '@')
        {
            addIdentity({root.substr(1), ViewSourceIdentityKind::Unknown, 0});
        }
    };
    const auto addUnknownOrigin = [&](ViewUnknownOrigin origin)
    {
        appendViewUnknownOrigin(local.viewUnknownOrigins, origin);
    };
    // Each possible value of a conditional can hold a different field loan.
    // Traverse only its value branches without growing the native call stack.
    std::vector<const ast::AstNode*> pending{expression};
    while (!pending.empty())
    {
        expression = pending.back();
        pending.pop_back();
        if (expression == nullptr)
        {
            continue;
        }
        if (expression->kind() == ast::AstNodeKind::ConditionalExpression)
        {
            pending.push_back(expression->third());
            pending.push_back(expression->second());
            continue;
        }
        if (expression->kind() == ast::AstNodeKind::TupleExpression ||
            expression->kind() == ast::AstNodeKind::AggregateInitializerExpression)
        {
            for (const ast::AstNode* element : expression->children())
            {
                if (element == nullptr)
                {
                    continue;
                }
                const std::string_view type = recordedExpressionTypeKey(element, callable);
                if (typeKeyIsViewLike(type) || tupleTypeKeyContainsView(type) ||
                    element->kind() == ast::AstNodeKind::AggregateInitializerExpression)
                {
                    pending.push_back(element);
                }
            }
            continue;
        }
        if (expression->kind() != ast::AstNodeKind::IdentifierExpression)
        {
            const std::optional<std::size_t> producerScope =
                scopeOrdinal < scopes_.size() ? std::optional<std::size_t>(scopeOrdinal) : std::nullopt;
            addUnknownOrigin({producerScope, locals_.size()});
        }
        const MethodCallBinding* call = callBinding(expression, callable);
        const NamespaceFunctionCallBinding* function = namespaceFunctionCall(expression);
        const bool viewMethod =
            call != nullptr && call->resolution == MethodCallResolutionKind::Resolved &&
            (typeKeyIsViewLike(call->resultTypeKey) || tupleTypeKeyContainsView(call->resultTypeKey));
        const bool viewFunction =
            function != nullptr && function->resolution == MethodCallResolutionKind::Resolved &&
            (typeKeyIsViewLike(function->resultTypeKey) || tupleTypeKeyContainsView(function->resultTypeKey));
        if (viewMethod || viewFunction)
        {
            const auto& arguments = viewMethod ? call->selectedArgumentSyntaxes : function->selectedArgumentSyntaxes;
            bool foundViewArgument = false;
            for (const ast::AstNode* argument : arguments)
            {
                if (argument == nullptr)
                {
                    continue;
                }
                const std::string_view type = recordedExpressionTypeKey(argument, callable);
                if (typeKeyIsViewLike(type) || tupleTypeKeyContainsView(type))
                {
                    pending.push_back(argument);
                    foundViewArgument = true;
                }
            }
            if (viewMethod && !call->staticCall && call->receiverSyntax != nullptr &&
                call->receiverSyntax->kind() == ast::AstNodeKind::IdentifierExpression)
            {
                const auto receiver = lookupScopeName(scopeOrdinal, call->receiverSyntax->text());
                if (receiver.has_value() &&
                    (receiver->kind == ScopeNameKind::Local || receiver->kind == ScopeNameKind::Parameter))
                {
                    const std::string root = "@" + call->receiverSyntax->text();
                    addUnknownRoot(root);
                    // This is a possible receiver loan, not proof that every
                    // implementation stores the receiver in its result.
                    const MethodNameBinding* binding = nameBinding(call->receiverSyntax, callable);
                    if (binding != nullptr && binding->kind == MethodNameBindingKind::Local &&
                        binding->localOrdinal.has_value() && *binding->localOrdinal == receiver->semanticOrdinal &&
                        *binding->localOrdinal < locals_.size())
                    {
                        const MethodLocalSymbol& owner = locals_[*binding->localOrdinal];
                        if (owner.methodMemberOrdinal == callable && !owner.isReference && !owner.isStatic &&
                            owner.isMoveOnly)
                        {
                            addIdentity(
                                {call->receiverSyntax->text(), ViewSourceIdentityKind::Local, *binding->localOrdinal});
                        }
                        else if (owner.isReference)
                        {
                            addExactReferenceOwner(*binding->localOrdinal);
                        }
                    }
                    if (std::ranges::find(local.viewSourceFields, root) == local.viewSourceFields.end())
                    {
                        local.viewSourceFields.push_back(root);
                    }
                }
            }
            if (!viewMethod || call->staticCall)
            {
                if (!foundViewArgument &&
                    std::ranges::find(local.viewSourceFields, "*") == local.viewSourceFields.end())
                {
                    local.viewSourceFields.push_back("*");
                }
                continue;
            }
        }
        // Indirect call results can also carry a view supplied as an argument.
        // Their callable binding is not a method or namespace-function binding.
        if (!viewMethod && !viewFunction && expression->kind() == ast::AstNodeKind::CallExpression &&
            (typeKeyIsViewLike(recordedExpressionTypeKey(expression, callable)) ||
             tupleTypeKeyContainsView(recordedExpressionTypeKey(expression, callable))))
        {
            bool foundViewArgument = false;
            for (const ast::AstNode* argument : expression->children())
            {
                if (argument == nullptr)
                {
                    continue;
                }
                const std::string_view type = recordedExpressionTypeKey(argument, callable);
                if (!typeKeyIsViewLike(type) && !tupleTypeKeyContainsView(type))
                {
                    continue;
                }
                pending.push_back(argument);
                foundViewArgument = true;
            }
            if (foundViewArgument)
            {
                continue;
            }
        }
        if (call != nullptr && call->resolution == MethodCallResolutionKind::Resolved && !call->staticCall &&
            (typeKeyIsViewLike(call->resultTypeKey) || tupleTypeKeyContainsView(call->resultTypeKey)) &&
            (call->implicitThis ||
             (call->receiverSyntax != nullptr && call->receiverSyntax->kind() == ast::AstNodeKind::ThisExpression)))
        {
            if (std::ranges::find(local.viewSourceFields, "$this") == local.viewSourceFields.end())
            {
                local.viewSourceFields.push_back("$this");
            }
            if (std::ranges::find(local.viewSourceFields, "*") == local.viewSourceFields.end())
            {
                local.viewSourceFields.push_back("*");
            }
            continue;
        }
        if (call != nullptr && call->resolution == MethodCallResolutionKind::Resolved && !call->staticCall &&
            (typeKeyIsViewLike(call->resultTypeKey) || tupleTypeKeyContainsView(call->resultTypeKey)) &&
            call->receiverSyntax != nullptr && call->receiverSyntax->kind() == ast::AstNodeKind::IdentifierExpression)
        {
            const MethodNameBinding* receiver = nameBinding(call->receiverSyntax, callable);
            if (receiver != nullptr && receiver->kind == MethodNameBindingKind::ImplicitField)
            {
                if (std::ranges::find(local.viewSourceFields, "$this") == local.viewSourceFields.end())
                {
                    local.viewSourceFields.push_back("$this");
                }
                if (std::ranges::find(local.viewSourceFields, receiver->name) == local.viewSourceFields.end())
                {
                    local.viewSourceFields.push_back(receiver->name);
                }
                if ((memberModel_ == nullptr || !memberModel_->typeIsMoveOnly(receiver->typeKey)) &&
                    std::ranges::find(local.viewSourceFields, "*") == local.viewSourceFields.end())
                {
                    local.viewSourceFields.push_back("*");
                }
                continue;
            }
        }
        if (call != nullptr && call->resolution == MethodCallResolutionKind::Resolved && !call->staticCall &&
            (typeKeyIsViewLike(call->resultTypeKey) || tupleTypeKeyContainsView(call->resultTypeKey)) &&
            call->receiverSyntax != nullptr && call->receiverSyntax->kind() == ast::AstNodeKind::IdentifierExpression &&
            memberModel_ != nullptr)
        {
            const auto source = lookupScopeName(scopeOrdinal, call->receiverSyntax->text());
            const ClassMemberSymbol* method = methodSymbol(callable);
            const bool localOwner = source.has_value() && source->kind == ScopeNameKind::Local &&
                                    source->semanticOrdinal < locals_.size() &&
                                    memberModel_->typeIsMoveOnly(locals_[source->semanticOrdinal].typeKey);
            const bool parameterOwner =
                source.has_value() && source->kind == ScopeNameKind::Parameter && method != nullptr &&
                source->semanticOrdinal < method->parameters.size() &&
                method->parameters[source->semanticOrdinal].passKind == ParameterPassKind::Value &&
                memberModel_->typeIsMoveOnly(method->parameters[source->semanticOrdinal].typeKey);
            if (localOwner || parameterOwner)
            {
                const std::string root = "@" + call->receiverSyntax->text();
                addUnknownRoot(root);
                if (std::ranges::find(local.viewSourceFields, root) == local.viewSourceFields.end())
                {
                    local.viewSourceFields.push_back(root);
                }
                continue;
            }
            // The returned view borrows an instance receiver even when that receiver is
            // not move-only. Its implementation may borrow any of the receiver's fields.
            if (source.has_value() &&
                (source->kind == ScopeNameKind::Local || source->kind == ScopeNameKind::Parameter))
            {
                const std::string root = "@" + call->receiverSyntax->text();
                addUnknownRoot(root);
                if (std::ranges::find(local.viewSourceFields, root) == local.viewSourceFields.end())
                {
                    local.viewSourceFields.push_back(root);
                }
                if (std::ranges::find(local.viewSourceFields, "*") == local.viewSourceFields.end())
                {
                    local.viewSourceFields.push_back("*");
                }
                continue;
            }
        }
        if (call != nullptr && call->resolution == MethodCallResolutionKind::Resolved && !call->staticCall &&
            call->receiverSyntax != nullptr &&
            (call->receiverSyntax->kind() == ast::AstNodeKind::MemberExpression ||
             call->receiverSyntax->kind() == ast::AstNodeKind::IndexExpression))
        {
            const ast::AstNode* fieldSyntax = call->receiverSyntax;
            while (fieldSyntax != nullptr && fieldSyntax->kind() == ast::AstNodeKind::IndexExpression)
            {
                fieldSyntax = fieldSyntax->first();
            }
            if (fieldSyntax != nullptr && fieldSyntax->kind() == ast::AstNodeKind::IdentifierExpression)
            {
                const MethodNameBinding* binding = nameBinding(fieldSyntax, callable);
                const bool implicitField = binding != nullptr && binding->kind == MethodNameBindingKind::ImplicitField;
                const std::string root = implicitField ? "$this" : "@" + fieldSyntax->text();
                addUnknownRoot(root);
                if (std::ranges::find(local.viewSourceFields, root) == local.viewSourceFields.end())
                {
                    local.viewSourceFields.push_back(root);
                }
                if (std::ranges::find(local.viewSourceFields, "*") == local.viewSourceFields.end())
                {
                    local.viewSourceFields.push_back("*");
                }
                continue;
            }
            if (fieldSyntax == nullptr || fieldSyntax->kind() != ast::AstNodeKind::MemberExpression)
            {
                if (std::ranges::find(local.viewSourceFields, "*") == local.viewSourceFields.end())
                {
                    local.viewSourceFields.push_back("*");
                }
                continue;
            }
            // A method on a field that is not itself the move-only owner can
            // return a view of any nested field; preserve that uncertainty.
            if ((typeKeyIsViewLike(call->resultTypeKey) || tupleTypeKeyContainsView(call->resultTypeKey)) &&
                (memberModel_ == nullptr ||
                 !memberModel_->typeIsMoveOnly(recordedExpressionTypeKey(call->receiverSyntax, callable))) &&
                std::ranges::find(local.viewSourceFields, "*") == local.viewSourceFields.end())
            {
                local.viewSourceFields.push_back("*");
            }
            const ast::AstNode* rootSyntax = fieldSyntax->first();
            while (rootSyntax != nullptr && (rootSyntax->kind() == ast::AstNodeKind::MemberExpression ||
                                             rootSyntax->kind() == ast::AstNodeKind::IndexExpression))
            {
                rootSyntax = rootSyntax->first();
            }
            if (rootSyntax == nullptr || (rootSyntax->kind() != ast::AstNodeKind::IdentifierExpression &&
                                          rootSyntax->kind() != ast::AstNodeKind::ThisExpression))
            {
                if (std::ranges::find(local.viewSourceFields, "*") == local.viewSourceFields.end())
                {
                    local.viewSourceFields.push_back("*");
                }
                continue;
            }
            const std::string field = fieldSyntax->text();
            if (std::ranges::find(local.viewSourceFields, field) == local.viewSourceFields.end())
            {
                local.viewSourceFields.push_back(field);
            }
            const std::string_view receiverType = recordedExpressionTypeKey(fieldSyntax->first(), callable);
            bool overlaps = aggregateIsUnion(receiverType);
            if (!overlaps && memberModel_ != nullptr)
            {
                const auto ordinal = namedTypeOrdinalForTypeKey(receiverType);
                if (ordinal.has_value())
                {
                    overlaps = std::ranges::any_of(memberModel_->members(),
                                                   [&](const ClassMemberSymbol& member)
                                                   {
                                                       return member.declaringTypeOrdinal == *ordinal &&
                                                              member.kind == ClassMemberKind::Field &&
                                                              !member.isStatic &&
                                                              member.explicitFieldOffset.has_value();
                                                   });
                    if (overlaps && nameLookup_ != nullptr)
                    {
                        const auto* fieldBinding = nameBinding(fieldSyntax, callable);
                        if (fieldBinding != nullptr && fieldBinding->candidateMemberOrdinals.size() == 1 &&
                            explicitViewFieldIsDisjoint(*nameLookup_, *memberModel_, *ordinal,
                                                        fieldBinding->candidateMemberOrdinals.front()))
                        {
                            overlaps = false;
                        }
                    }
                }
            }
            if (overlaps && std::ranges::find(local.viewSourceFields, "*") == local.viewSourceFields.end())
            {
                local.viewSourceFields.push_back("*");
            }
            const ast::AstNode* ancestor = fieldSyntax->first();
            while (ancestor != nullptr && (ancestor->kind() == ast::AstNodeKind::MemberExpression ||
                                           ancestor->kind() == ast::AstNodeKind::IndexExpression))
            {
                if (ancestor->kind() == ast::AstNodeKind::MemberExpression &&
                    std::ranges::find(local.viewSourceFields, ancestor->text()) == local.viewSourceFields.end())
                {
                    local.viewSourceFields.push_back(ancestor->text());
                }
                ancestor = ancestor->first();
            }
            const MethodNameBinding* rootBinding = rootSyntax->kind() == ast::AstNodeKind::IdentifierExpression
                                                       ? nameBinding(rootSyntax, callable)
                                                       : nullptr;
            const bool implicitField =
                rootBinding != nullptr && rootBinding->kind == MethodNameBindingKind::ImplicitField;
            if (implicitField &&
                std::ranges::find(local.viewSourceFields, rootBinding->name) == local.viewSourceFields.end())
            {
                local.viewSourceFields.push_back(rootBinding->name);
            }
            const std::string root = rootSyntax->kind() == ast::AstNodeKind::ThisExpression || implicitField
                                         ? "$this"
                                         : "@" + rootSyntax->text();
            addUnknownRoot(root);
            if (std::ranges::find(local.viewSourceFields, root) == local.viewSourceFields.end())
            {
                local.viewSourceFields.push_back(root);
            }
            continue;
        }
        // A tuple can contain a view constructed directly from one or more
        // referenced owners. Preserve every named root as well as the
        // existing unknown marker; the constructor may have other effects.
        if (expression->kind() == ast::AstNodeKind::ObjectCreationExpression &&
            typeKeyIsViewLike(recordedExpressionTypeKey(expression, callable)))
        {
            for (const ast::AstNode* argument : expression->children())
            {
                if (argument != nullptr)
                {
                    const std::string_view argumentType = recordedExpressionTypeKey(argument, callable);
                    if (typeKeyIsViewLike(argumentType) || tupleTypeKeyContainsView(argumentType))
                    {
                        pending.push_back(argument);
                    }
                    else if (argumentType.ends_with("*"))
                    {
                        // A pointer taken from an existing view carries that
                        // view's loan into the new descriptor as well.
                        std::vector<const ast::AstNode*> parts{argument};
                        std::unordered_set<const ast::AstNode*> visited;
                        std::unordered_set<std::size_t> pointerLocals;
                        while (!parts.empty())
                        {
                            const ast::AstNode* part = parts.back();
                            parts.pop_back();
                            if (part == nullptr || !visited.insert(part).second)
                            {
                                continue;
                            }
                            if (part->kind() == ast::AstNodeKind::IdentifierExpression &&
                                typeKeyIsViewLike(recordedExpressionTypeKey(part, callable)))
                            {
                                pending.push_back(part);
                            }
                            if (part->kind() == ast::AstNodeKind::IdentifierExpression)
                            {
                                const MethodNameBinding* binding = nameBinding(part, callable);
                                if (binding != nullptr && binding->kind == MethodNameBindingKind::Local &&
                                    binding->localOrdinal.has_value() && *binding->localOrdinal < locals_.size())
                                {
                                    const std::size_t ordinal = *binding->localOrdinal;
                                    const MethodLocalSymbol& source = locals_[ordinal];
                                    if (typeKeyIsViewLike(source.typeKey) || tupleTypeKeyContainsView(source.typeKey))
                                    {
                                        for (const std::string& field : source.viewSourceFields)
                                        {
                                            if (std::ranges::find(local.viewSourceFields, field) ==
                                                local.viewSourceFields.end())
                                            {
                                                local.viewSourceFields.push_back(field);
                                            }
                                        }
                                        for (const ViewSourceIdentity& identity : source.viewSourceIdentities)
                                        {
                                            addIdentity(identity);
                                        }
                                        for (const ViewUnknownOrigin& origin : source.viewUnknownOrigins)
                                        {
                                            addUnknownOrigin(origin);
                                        }
                                    }
                                    if ((source.typeKey.ends_with("*") ||
                                         ProjectTypeConversion::isIntegral(source.typeKey)) &&
                                        pointerLocals.insert(ordinal).second)
                                    {
                                        if (source.syntax != nullptr)
                                        {
                                            parts.push_back(source.syntax->first());
                                        }
                                        const ClassMemberSymbol* method = methodSymbol(callable);
                                        std::vector<const ast::AstNode*> assignments{
                                            method != nullptr && method->syntax != nullptr ? method->syntax->first()
                                                                                           : nullptr};
                                        std::unordered_set<const ast::AstNode*> seenAssignments;
                                        while (!assignments.empty())
                                        {
                                            const ast::AstNode* node = assignments.back();
                                            assignments.pop_back();
                                            if (node == nullptr || !seenAssignments.insert(node).second)
                                            {
                                                continue;
                                            }
                                            if (node->kind() == ast::AstNodeKind::AssignmentExpression &&
                                                node->first() != nullptr &&
                                                node->first()->kind() == ast::AstNodeKind::IdentifierExpression &&
                                                node->first()->text() == source.name)
                                            {
                                                const MethodNameBinding* target = nameBinding(node->first(), callable);
                                                if (target == nullptr ||
                                                    (target->kind == MethodNameBindingKind::Local &&
                                                     target->localOrdinal == ordinal))
                                                {
                                                    parts.push_back(node->second());
                                                }
                                            }
                                            assignments.push_back(node->first());
                                            assignments.push_back(node->second());
                                            assignments.push_back(node->third());
                                            for (const ast::AstNode* child : node->children())
                                            {
                                                assignments.push_back(child);
                                            }
                                        }
                                    }
                                }
                            }
                            parts.push_back(part->first());
                            parts.push_back(part->second());
                            parts.push_back(part->third());
                            for (const ast::AstNode* child : part->children())
                            {
                                parts.push_back(child);
                            }
                        }
                    }
                }
                if (argument == nullptr || argument->kind() != ast::AstNodeKind::UnaryExpression ||
                    argument->auxiliaryText() != "pass:ref")
                {
                    continue;
                }
                const ast::AstNode* owner = argument->first();
                while (owner != nullptr && (owner->kind() == ast::AstNodeKind::MemberExpression ||
                                            owner->kind() == ast::AstNodeKind::IndexExpression))
                {
                    owner = owner->first();
                }
                if (owner == nullptr || owner->kind() != ast::AstNodeKind::IdentifierExpression)
                {
                    continue;
                }
                const auto binding = lookupScopeName(scopeOrdinal, owner->text());
                if (!binding.has_value() ||
                    (binding->kind != ScopeNameKind::Local && binding->kind != ScopeNameKind::Parameter))
                {
                    continue;
                }
                const std::string root = "@" + owner->text();
                addIdentity({owner->text(),
                             binding->kind == ScopeNameKind::Local ? ViewSourceIdentityKind::Local
                                                                   : ViewSourceIdentityKind::Parameter,
                             binding->semanticOrdinal});
                if (binding->kind == ScopeNameKind::Local)
                {
                    addExactReferenceOwner(binding->semanticOrdinal);
                }
                if (std::ranges::find(local.viewSourceFields, root) == local.viewSourceFields.end())
                {
                    local.viewSourceFields.push_back(root);
                }
            }
        }
        if (expression->kind() == ast::AstNodeKind::IdentifierExpression)
        {
            const auto source = lookupScopeName(scopeOrdinal, expression->text());
            // Copy recorded identities even if a destination obtained them
            // through ref/out without acquiring a legacy textual root.
            if (source.has_value() && source->kind == ScopeNameKind::Local &&
                source->semanticOrdinal < locals_.size() &&
                locals_[source->semanticOrdinal].methodMemberOrdinal == callable)
            {
                for (const ViewSourceIdentity& identity : locals_[source->semanticOrdinal].viewSourceIdentities)
                {
                    addIdentity(identity);
                }
            }
            if (source.has_value() && source->kind == ScopeNameKind::Local &&
                source->semanticOrdinal < locals_.size() && !locals_[source->semanticOrdinal].viewSourceFields.empty())
            {
                const auto origins = locals_[source->semanticOrdinal].viewUnknownOrigins;
                if (origins.empty())
                {
                    addUnknownOrigin({});
                }
                for (const ViewUnknownOrigin& origin : origins)
                {
                    addUnknownOrigin(origin);
                }
                for (const std::string& field : locals_[source->semanticOrdinal].viewSourceFields)
                {
                    if (std::ranges::find(local.viewSourceFields, field) == local.viewSourceFields.end())
                    {
                        local.viewSourceFields.push_back(field);
                    }
                    if (field.size() <= 1 || field.front() != '@')
                    {
                        continue;
                    }
                    bool foundIdentity = false;
                    for (const ViewSourceIdentity& identity : locals_[source->semanticOrdinal].viewSourceIdentities)
                    {
                        if (identity.name != field.substr(1))
                        {
                            continue;
                        }
                        addIdentity(identity);
                        foundIdentity = true;
                    }
                    if (!foundIdentity)
                    {
                        addUnknownRoot(field);
                    }
                }
                continue;
            }
            addUnknownOrigin({});
        }
        if (std::ranges::find(local.viewSourceFields, "*") == local.viewSourceFields.end())
        {
            local.viewSourceFields.push_back("*");
        }
    }
}

std::optional<std::string> ProjectMethodBodyModel::viewRootLocalOfExpression(const ast::AstNode* expression,
                                                                             std::size_t scopeOrdinal) const
{
    // Alias chains are data, not control flow. Keep them on the heap-backed worklist so a
    // generated or adversarial source cannot turn the semantic query into native-stack growth.
    // Reverse insertion preserves the former recursive preorder exactly.
    std::vector<const ast::AstNode*> work;
    std::unordered_set<const ast::AstNode*> visited;
    if (expression != nullptr)
    {
        work.push_back(expression);
    }
    while (!work.empty())
    {
        const ast::AstNode* current = work.back();
        work.pop_back();
        if (current == nullptr || !visited.insert(current).second)
        {
            continue;
        }

        // A view returned by an instance method conservatively borrows its receiver.
        // This also covers value-type owners, whose own type need not carry a reference qualifier.
        const std::size_t callable = scopeOrdinal < scopes_.size() ? scopes_[scopeOrdinal].methodMemberOrdinal
                                                                   : std::numeric_limits<std::size_t>::max();
        // A view constructed from an explicit ref argument borrows the addressed local,
        // including a value-type local that does not otherwise carry a lifetime qualifier.
        // When several locals participate, the innermost lexical scope is the limiting one.
        if (current == expression && current->kind() == ast::AstNodeKind::ObjectCreationExpression &&
            typeKeyIsViewLike(recordedExpressionTypeKey(current, callable)))
        {
            const MethodLocalSymbol* limiting = nullptr;
            for (const ast::AstNode* argument : current->children())
            {
                if (argument == nullptr || argument->kind() != ast::AstNodeKind::UnaryExpression ||
                    argument->auxiliaryText() != "pass:ref")
                {
                    continue;
                }
                const ast::AstNode* root = argument->first();
                while (root != nullptr && (root->kind() == ast::AstNodeKind::MemberExpression ||
                                           root->kind() == ast::AstNodeKind::IndexExpression))
                {
                    root = root->first();
                }
                if (root == nullptr || root->kind() != ast::AstNodeKind::IdentifierExpression)
                {
                    continue;
                }
                const auto name = lookupScopeName(scopeOrdinal, root->text());
                if (!name.has_value() || name->kind != ScopeNameKind::Local || name->semanticOrdinal >= locals_.size())
                {
                    continue;
                }
                const MethodLocalSymbol& local = locals_[name->semanticOrdinal];
                if (!local.isStatic &&
                    (limiting == nullptr || scopeContains(limiting->scopeOrdinal, local.scopeOrdinal)))
                {
                    limiting = &local;
                }
            }
            if (limiting != nullptr)
            {
                return typeKeyIsViewLike(limiting->typeKey) && !limiting->viewRootLocalName.empty()
                           ? limiting->viewRootLocalName
                           : limiting->name;
            }
        }
        const MethodCallBinding* call = callBinding(current, callable);
        if (call != nullptr && call->resolution == MethodCallResolutionKind::Resolved && !call->staticCall &&
            call->receiverSyntax != nullptr &&
            (typeKeyIsViewLike(call->resultTypeKey) || tupleTypeKeyContainsView(call->resultTypeKey)))
        {
            const ast::AstNode* receiver = call->receiverSyntax;
            while (receiver != nullptr && (receiver->kind() == ast::AstNodeKind::MemberExpression ||
                                           receiver->kind() == ast::AstNodeKind::IndexExpression))
            {
                receiver = receiver->first();
            }
            if (receiver != nullptr && receiver->kind() == ast::AstNodeKind::IdentifierExpression)
            {
                const auto name = lookupScopeName(scopeOrdinal, receiver->text());
                if (name.has_value() && name->kind == ScopeNameKind::Local && name->semanticOrdinal < locals_.size())
                {
                    const auto& local = locals_[name->semanticOrdinal];
                    if (!local.isStatic)
                    {
                        return typeKeyIsViewLike(local.typeKey) && !local.viewRootLocalName.empty()
                                   ? local.viewRootLocalName
                                   : local.name;
                    }
                }
                const ClassMemberSymbol* method = methodSymbol(callable);
                if (name.has_value() && name->kind == ScopeNameKind::Parameter && method != nullptr &&
                    name->semanticOrdinal < method->parameters.size() &&
                    method->parameters[name->semanticOrdinal].passKind == ParameterPassKind::Value)
                {
                    const MethodParameterSymbol& parameter = method->parameters[name->semanticOrdinal];
                    const auto ordinal = namedTypeOrdinalForTypeKey(parameter.typeKey);
                    const NamedTypeDeclaration* type =
                        ordinal.has_value() && nameLookup_ != nullptr ? nameLookup_->typeForOrdinal(*ordinal) : nullptr;
                    // The standard ReadOnlySpan.Slice derives its result from the span's
                    // backing storage, not from the by-value descriptor in this frame.
                    // Other borrowed-view methods can refer to the descriptor itself and
                    // must keep the conservative receiver lifetime.
                    const bool standardReadOnlySpan =
                        parameter.typeKey.starts_with("type:NativeSharp.Core.ReadOnlySpan__g") ||
                        parameter.typeKey.starts_with("type:NativeSharpCore::NativeSharp.Core.ReadOnlySpan__g");
                    const bool sliceOfParameter =
                        standardReadOnlySpan && call->methodName == "Slice" && call->resultTypeKey == parameter.typeKey;
                    if (!sliceOfParameter &&
                        ((type != nullptr && type->kind == NamedTypeDeclarationKind::Struct) ||
                         (memberModel_ != nullptr && memberModel_->typeIsMoveOnly(parameter.typeKey))))
                    {
                        return parameter.name;
                    }
                }
            }
        }

        if (current->kind() == ast::AstNodeKind::IdentifierExpression)
        {
            const std::optional<ScopeName> name = lookupScopeName(scopeOrdinal, current->text());
            if (name.has_value() && name->kind == ScopeNameKind::Local && name->semanticOrdinal < locals_.size())
            {
                const MethodLocalSymbol& local = locals_[name->semanticOrdinal];
                if (typeKeyIsViewLike(local.typeKey) || tupleTypeKeyContainsView(local.typeKey))
                {
                    if (!local.viewRootLocalName.empty())
                    {
                        return local.viewRootLocalName;
                    }
                }
                else if (local.typeKey.ends_with("*"))
                {
                    // A raw pointer local is a VALUE slot, not the storage it points at. Follow
                    // its initializer instead of declaring every pointer local frame-bound.
                    if (local.variableLengthArrayRootLocalOrdinal.has_value() &&
                        *local.variableLengthArrayRootLocalOrdinal < locals_.size())
                    {
                        return locals_[*local.variableLengthArrayRootLocalOrdinal].name;
                    }
                    const ast::AstNode* initializer = local.syntax != nullptr ? local.syntax->first() : nullptr;
                    if (initializer == nullptr)
                    {
                        continue;
                    }
                    if (initializer->kind() == ast::AstNodeKind::StackallocExpression)
                    {
                        return local.name;
                    }
                    if (initializer->kind() == ast::AstNodeKind::UnaryExpression &&
                        initializer->tokenKind() == lexer::TokenKind::Amp && initializer->first() != nullptr &&
                        initializer->first()->kind() == ast::AstNodeKind::IdentifierExpression)
                    {
                        const std::optional<ScopeName> pointee =
                            lookupScopeName(scopeOrdinal, initializer->first()->text());
                        if (pointee.has_value() && pointee->kind == ScopeNameKind::Local &&
                            pointee->semanticOrdinal < locals_.size())
                        {
                            return locals_[pointee->semanticOrdinal].name;
                        }
                    }
                    work.push_back(initializer);
                }
                else if (typeKeyCarriesLifetime(local.typeKey))
                {
                    return local.name;
                }
            }
            continue;
        }

        const std::span<ast::AstNode* const> children = current->children();
        for (auto child = children.rbegin(); child != children.rend(); ++child)
        {
            work.push_back(*child);
        }
        work.push_back(current->third());
        work.push_back(current->second());
        work.push_back(current->first());
    }
    return std::nullopt;
}

std::optional<std::size_t> ProjectMethodBodyModel::variableArrayRootLocalOfExpression(const ast::AstNode* expression,
                                                                                      std::size_t scopeOrdinal) const
{
    std::vector<const ast::AstNode*> work;
    if (expression != nullptr)
    {
        work.push_back(expression);
    }
    while (!work.empty())
    {
        const ast::AstNode* current = work.back();
        work.pop_back();
        if (current == nullptr)
        {
            continue;
        }
        if (current->kind() == ast::AstNodeKind::IdentifierExpression)
        {
            const std::optional<ScopeName> name = lookupScopeName(scopeOrdinal, current->text());
            if (name.has_value() && name->kind == ScopeNameKind::Local && name->semanticOrdinal < locals_.size())
            {
                const std::optional<std::size_t> root =
                    locals_[name->semanticOrdinal].variableLengthArrayRootLocalOrdinal;
                if (root.has_value())
                {
                    return root;
                }
            }
        }

        const std::span<ast::AstNode* const> children = current->children();
        for (auto child = children.rbegin(); child != children.rend(); ++child)
        {
            work.push_back(*child);
        }
        work.push_back(current->third());
        work.push_back(current->second());
        work.push_back(current->first());
    }
    return std::nullopt;
}

std::optional<std::string> ProjectMethodBodyModel::partialMovePlaceKey(const ast::AstNode* expression,
                                                                       std::size_t scopeOrdinal,
                                                                       std::vector<std::string>* fieldPath) const
{
    if (fieldPath != nullptr)
    {
        fieldPath->clear();
    }
    std::vector<std::string> reversePath;
    const ast::AstNode* root = expression;
    while (root != nullptr && root->kind() == ast::AstNodeKind::MemberExpression)
    {
        reversePath.push_back(root->text());
        root = root->first();
    }
    if (root == nullptr || root->kind() != ast::AstNodeKind::IdentifierExpression)
    {
        return std::nullopt;
    }
    const std::optional<ScopeName> name = lookupScopeName(scopeOrdinal, root->text());
    if (!name.has_value())
    {
        return std::nullopt;
    }

    bool moveOnlyRoot = false;
    if (name->kind == ScopeNameKind::Local)
    {
        moveOnlyRoot = name->semanticOrdinal < locals_.size() && locals_[name->semanticOrdinal].isMoveOnly;
    }
    else
    {
        const std::size_t callable = scopeOrdinal < scopes_.size() ? scopes_[scopeOrdinal].methodMemberOrdinal : 0U;
        const ClassMemberSymbol* method = methodSymbol(callable);
        moveOnlyRoot = method != nullptr && name->semanticOrdinal < method->parameters.size() &&
                       method->parameters[name->semanticOrdinal].passKind == ParameterPassKind::Value &&
                       memberModel_ != nullptr &&
                       memberModel_->typeIsMoveOnly(method->parameters[name->semanticOrdinal].typeKey);
    }
    if (!moveOnlyRoot)
    {
        return std::nullopt;
    }

    std::ranges::reverse(reversePath);
    if (fieldPath != nullptr)
    {
        *fieldPath = reversePath;
    }
    std::string key = name->kind == ScopeNameKind::Local ? "L" : "P";
    key += std::to_string(name->semanticOrdinal);
    for (const std::string& field : reversePath)
    {
        key += '/';
        key += field;
    }
    return key;
}

std::optional<std::string> ProjectMethodBodyModel::storagePlaceKey(const ast::AstNode* expression,
                                                                   std::size_t scopeOrdinal, bool* precise) const
{
    if (precise != nullptr)
    {
        *precise = true;
    }
    if (expression == nullptr)
    {
        return std::nullopt;
    }
    const std::size_t callableOrdinal = scopeOrdinal < scopes_.size() ? scopes_[scopeOrdinal].methodMemberOrdinal
                                                                      : std::numeric_limits<std::size_t>::max();
    bool handled = false;
    std::optional<std::string> result = storagePlaceKeyForReferenceCall(expression, scopeOrdinal, precise, handled);
    if (handled)
    {
        return result;
    }
    switch (expression->kind())
    {
    case ast::AstNodeKind::IdentifierExpression:
        return storageIdentifierPlaceKey(expression, scopeOrdinal, precise);
    case ast::AstNodeKind::MemberExpression:
        return storageMemberPlaceKey(expression, scopeOrdinal, callableOrdinal, precise);
    case ast::AstNodeKind::IndexExpression:
        return storageIndexPlaceKey(expression, scopeOrdinal, callableOrdinal, precise);
    default:
        break;
    }

    // Parentheses do not survive as a distinct AST node. Calls, dereferences and arbitrary
    // expressions have no statically comparable place root here; inventing one from first()
    // would incorrectly equate a returned reference with the call receiver or first argument.
    if (precise != nullptr)
    {
        *precise = false;
    }
    return std::nullopt;
}

std::optional<std::int64_t> ProjectMethodBodyModel::storageIntegerConstant(const ast::AstNode* syntax,
                                                                           std::size_t scopeOrdinal,
                                                                           std::size_t callableOrdinal) const
{
    if (syntax == nullptr)
    {
        return std::nullopt;
    }
    if (syntax->kind() == ast::AstNodeKind::IdentifierExpression)
    {
        const std::optional<ScopeName> name = lookupScopeName(scopeOrdinal, syntax->text());
        if (name.has_value() && name->kind == ScopeNameKind::Local && name->semanticOrdinal < locals_.size() &&
            locals_[name->semanticOrdinal].constantIntegerValue.has_value())
        {
            return locals_[name->semanticOrdinal].constantIntegerValue;
        }
    }
    const MethodExpressionTypeBinding* binding = expressionTypeBinding(syntax, callableOrdinal);
    if (binding == nullptr || !binding->integerConstant.has_value())
    {
        return std::nullopt;
    }
    const ProjectIntegerConstant& value = *binding->integerConstant;
    if (value.isNegative)
    {
        if (value.value > (std::uint64_t{1} << 63U))
        {
            return std::nullopt;
        }
        if (value.value == (std::uint64_t{1} << 63U))
        {
            return std::numeric_limits<std::int64_t>::min();
        }
        return -static_cast<std::int64_t>(value.value);
    }
    if (value.value > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()))
    {
        return std::nullopt;
    }
    return static_cast<std::int64_t>(value.value);
}

std::optional<std::int64_t> ProjectMethodBodyModel::arrayReferenceStableLocalIndex(const ast::AstNode* syntax,
                                                                                   std::size_t callableOrdinal) const
{
    if (syntax == nullptr || syntax->kind() != ast::AstNodeKind::IdentifierExpression)
    {
        return std::nullopt;
    }
    const MethodNameBinding* binding = nameBinding(syntax, callableOrdinal);
    if (binding == nullptr || binding->kind != MethodNameBindingKind::Local || !binding->localOrdinal ||
        *binding->localOrdinal >= locals_.size())
    {
        return std::nullopt;
    }
    const MethodLocalSymbol& local = locals_[*binding->localOrdinal];
    if (local.isStatic || local.isReference || local.syntax == nullptr || local.syntax->first() == nullptr ||
        !ProjectTypeConversion::isIntegral(local.typeKey))
    {
        return std::nullopt;
    }
    const ast::AstNode* initial = local.syntax->first();
    const auto* initialType = expressionTypeBinding(initial, callableOrdinal);
    if (initial->kind() != ast::AstNodeKind::IntegerLiteralExpression || initialType == nullptr ||
        initialType->typeKey != local.typeKey ||
        initial->integerValue() > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()))
    {
        return std::nullopt;
    }
    const ClassMemberSymbol* caller = methodSymbol(callableOrdinal);
    if (caller == nullptr || caller->syntax == nullptr || caller->syntax->first() == nullptr)
    {
        return std::nullopt;
    }
    std::vector<const ast::AstNode*> pending{caller->syntax->first()};
    std::unordered_set<const ast::AstNode*> visited;
    std::size_t uses = 0;
    while (!pending.empty())
    {
        const ast::AstNode* node = pending.back();
        pending.pop_back();
        if (node == nullptr || !visited.insert(node).second)
        {
            continue;
        }
        if (node->kind() == ast::AstNodeKind::LambdaExpression ||
            node->kind() == ast::AstNodeKind::InlineAssemblyStatement || node->auxiliaryText() == "unsafe-block")
        {
            return std::nullopt;
        }
        if (node->kind() == ast::AstNodeKind::IdentifierExpression && node->text() == syntax->text())
        {
            const MethodNameBinding* use = nameBinding(node, callableOrdinal);
            if (use == nullptr)
            {
                return std::nullopt;
            }
            if (use->kind == MethodNameBindingKind::Local && use->localOrdinal == binding->localOrdinal)
            {
                if (node != syntax)
                {
                    return std::nullopt;
                }
                ++uses;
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
    return uses == 1 ? std::optional<std::int64_t>(static_cast<std::int64_t>(initial->integerValue())) : std::nullopt;
}

std::string_view ProjectMethodBodyModel::recordedExpressionTypeKey(const ast::AstNode* syntax,
                                                                   std::size_t callableOrdinal) const
{
    const MethodExpressionTypeBinding* binding = expressionTypeBinding(syntax, callableOrdinal);
    return binding != nullptr ? std::string_view(binding->typeKey) : std::string_view{};
}

std::optional<std::string> ProjectMethodBodyModel::storagePlaceKeyForReferenceCall(const ast::AstNode* expression,
                                                                                   std::size_t scopeOrdinal,
                                                                                   bool* precise, bool& handled) const
{
    // F04: a reference-returning call borrows the place named by its lifetime contract. Keep the
    // old conservative unknown-place fallback when several eligible arguments name different
    // places; a single string key must never pretend that a conditional return has one origin.
    handled = false;
    if (expression->kind() != ast::AstNodeKind::CallExpression &&
        expression->kind() != ast::AstNodeKind::IndexExpression)
    {
        return std::nullopt;
    }
    const std::size_t callableOrdinal = scopeOrdinal < scopes_.size() ? scopes_[scopeOrdinal].methodMemberOrdinal
                                                                      : std::numeric_limits<std::size_t>::max();
    const MethodCallBinding* binding = callBinding(expression, callableOrdinal);
    if (binding == nullptr || binding->resolution != MethodCallResolutionKind::Resolved ||
        !binding->selectedMemberOrdinal.has_value() || memberModel_ == nullptr ||
        *binding->selectedMemberOrdinal >= memberModel_->members().size())
    {
        return std::nullopt;
    }
    const ClassMemberSymbol& callee = memberModel_->members()[*binding->selectedMemberOrdinal];
    if (!callee.isReferenceReturn)
    {
        return std::nullopt;
    }
    handled = true;
    if (callee.returnLifetimeName == "this")
    {
        std::optional<std::string> receiver = storagePlaceKey(binding->receiverSyntax, scopeOrdinal, precise);
        if (!receiver.has_value() && precise != nullptr)
        {
            *precise = false;
        }
        return receiver;
    }
    if (callee.returnLifetimeName == "static")
    {
        if (precise != nullptr)
        {
            *precise = false;
        }
        return std::nullopt;
    }
    std::optional<std::string> result;
    bool resultPrecise = true;
    for (std::size_t index = 0; index < expression->children().size(); ++index)
    {
        const std::size_t parameterIndex = index < binding->selectedArgumentParameterOrdinals.size()
                                               ? binding->selectedArgumentParameterOrdinals[index]
                                               : index;
        if (parameterIndex >= callee.parameters.size() ||
            !declaredLifetimeOutlives(callee, callee.parameters[parameterIndex].lifetimeName,
                                      callee.returnLifetimeName))
        {
            continue;
        }
        bool argumentPrecise = true;
        const std::optional<std::string> argument =
            storagePlaceKey(expression->children()[index], scopeOrdinal, &argumentPrecise);
        if (!argument.has_value() || !argumentPrecise || (result.has_value() && *result != *argument))
        {
            if (precise != nullptr)
            {
                *precise = false;
            }
            return std::nullopt;
        }
        result = *argument;
        resultPrecise = resultPrecise && argumentPrecise;
    }
    if (precise != nullptr)
    {
        *precise = result.has_value() && resultPrecise;
    }
    return result;
}

std::optional<std::string> ProjectMethodBodyModel::storageIdentifierPlaceKey(const ast::AstNode* expression,
                                                                             std::size_t scopeOrdinal,
                                                                             bool* precise) const
{
    const std::optional<ScopeName> name = lookupScopeName(scopeOrdinal, expression->text());
    if (!name.has_value())
    {
        return std::nullopt;
    }
    if (name->kind != ScopeNameKind::Local)
    {
        return "P" + std::to_string(name->semanticOrdinal);
    }
    if (name->semanticOrdinal >= locals_.size())
    {
        return std::nullopt;
    }
    const MethodLocalSymbol& local = locals_[name->semanticOrdinal];
    if (!local.isReference)
    {
        return "L" + std::to_string(name->semanticOrdinal);
    }
    if (!local.referencePlaceKey.empty())
    {
        return local.referencePlaceKey;
    }
    if (precise != nullptr)
    {
        *precise = false;
    }
    return std::nullopt;
}

std::optional<std::string> ProjectMethodBodyModel::storageMemberPlaceKey(const ast::AstNode* expression,
                                                                         std::size_t scopeOrdinal,
                                                                         std::size_t callableOrdinal,
                                                                         bool* precise) const
{
    bool receiverPrecise = true;
    std::optional<std::string> key = storagePlaceKey(expression->first(), scopeOrdinal, &receiverPrecise);
    if (!key.has_value())
    {
        if (precise != nullptr)
        {
            *precise = false;
        }
        return std::nullopt;
    }
    const std::string_view receiverTypeKey = recordedExpressionTypeKey(expression->first(), callableOrdinal);
    bool overlappingLayout = aggregateIsUnion(receiverTypeKey);
    if (!overlappingLayout && memberModel_ != nullptr)
    {
        const std::optional<std::size_t> typeOrdinal = namedTypeOrdinalForTypeKey(receiverTypeKey);
        if (typeOrdinal.has_value())
        {
            overlappingLayout = std::ranges::any_of(memberModel_->members(),
                                                    [&](const ClassMemberSymbol& member)
                                                    {
                                                        return member.declaringTypeOrdinal == *typeOrdinal &&
                                                               member.kind == ClassMemberKind::Field &&
                                                               !member.isStatic &&
                                                               member.explicitFieldOffset.has_value();
                                                    });
        }
    }
    *key += overlappingLayout ? "/F:*" : "/F:" + expression->text();
    if (precise != nullptr)
    {
        *precise = receiverPrecise && !overlappingLayout;
    }
    return key;
}

void ProjectMethodBodyModel::appendStorageIndexSegment(std::string& key, const ast::AstNode* index,
                                                       std::size_t scopeOrdinal, std::size_t callableOrdinal,
                                                       bool structurallySplittable, bool& indicesPrecise) const
{
    // An arbitrary user indexer may map every written index to the same storage.
    // Only builtin/raw/fixed array projections have a structural disjointness
    // guarantee; all protocol/indexer cases deliberately collapse to a wildcard.
    if (!structurallySplittable)
    {
        key += "/I:*";
        indicesPrecise = false;
        return;
    }
    if (index != nullptr && index->kind() == ast::AstNodeKind::RangeExpression)
    {
        const std::optional<std::int64_t> start =
            index->first() != nullptr ? storageIntegerConstant(index->first(), scopeOrdinal, callableOrdinal)
                                      : std::optional<std::int64_t>{};
        const std::optional<std::int64_t> end =
            index->second() != nullptr ? storageIntegerConstant(index->second(), scopeOrdinal, callableOrdinal)
                                       : std::optional<std::int64_t>{};
        const bool exact =
            (index->first() == nullptr || start.has_value()) && (index->second() == nullptr || end.has_value());
        if (!exact)
        {
            key += "/S:*";
            indicesPrecise = false;
            return;
        }
        key += "/S:";
        key += start.has_value() ? std::to_string(*start) : "_";
        key += ':';
        key += end.has_value() ? std::to_string(*end) : "_";
        return;
    }
    const std::optional<std::int64_t> value = storageIntegerConstant(index, scopeOrdinal, callableOrdinal);
    if (!value.has_value())
    {
        key += "/I:*";
        indicesPrecise = false;
        return;
    }
    key += "/I:" + std::to_string(*value);
}

std::optional<std::string> ProjectMethodBodyModel::storageIndexPlaceKey(const ast::AstNode* expression,
                                                                        std::size_t scopeOrdinal,
                                                                        std::size_t callableOrdinal,
                                                                        bool* precise) const
{
    bool basePrecise = true;
    std::optional<std::string> key = storagePlaceKey(expression->first(), scopeOrdinal, &basePrecise);
    if (!key.has_value())
    {
        if (precise != nullptr)
        {
            *precise = false;
        }
        return std::nullopt;
    }
    bool indicesPrecise = true;
    const std::string_view baseTypeKey = recordedExpressionTypeKey(expression->first(), callableOrdinal);
    const bool structurallySplittable = ProjectTypeConversion::isNativeArray(baseTypeKey) ||
                                        ProjectTypeConversion::isPointer(baseTypeKey) ||
                                        ProjectMemberModel::fixedArrayElementTypeKey(baseTypeKey).has_value() ||
                                        ProjectMemberModel::flexibleArrayElementTypeKey(baseTypeKey).has_value();
    if (!expression->children().empty())
    {
        for (const ast::AstNode* index : expression->children())
        {
            appendStorageIndexSegment(*key, index, scopeOrdinal, callableOrdinal, structurallySplittable,
                                      indicesPrecise);
        }
    }
    else
    {
        appendStorageIndexSegment(*key, expression->second(), scopeOrdinal, callableOrdinal, structurallySplittable,
                                  indicesPrecise);
    }
    if (precise != nullptr)
    {
        *precise = basePrecise && indicesPrecise;
    }
    return key;
}

bool ProjectMethodBodyModel::placeContains(std::string_view ancestor, std::string_view descendant) noexcept
{
    return ancestor == descendant || (descendant.size() > ancestor.size() && descendant.starts_with(ancestor) &&
                                      descendant[ancestor.size()] == '/');
}

namespace
{
std::string_view nextStoragePlaceSegment(std::string_view& value) noexcept
{
    const std::size_t separator = value.find('/');
    const std::string_view segment = value.substr(0, separator);
    value = separator == std::string_view::npos ? std::string_view{} : value.substr(separator + 1U);
    return segment;
}

std::optional<std::int64_t> parseStoragePlaceNumber(std::string_view text) noexcept
{
    std::int64_t value = 0;
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
    if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size())
    {
        return std::nullopt;
    }
    return value;
}

bool parseStoragePlaceSlice(std::string_view segment, std::optional<std::int64_t>& start,
                            std::optional<std::int64_t>& end) noexcept
{
    if (!segment.starts_with("S:") || segment == "S:*")
    {
        return false;
    }
    segment.remove_prefix(2U);
    const std::size_t separator = segment.find(':');
    if (separator == std::string_view::npos)
    {
        return false;
    }
    const std::string_view startText = segment.substr(0, separator);
    const std::string_view endText = segment.substr(separator + 1U);
    if (startText != "_")
    {
        start = parseStoragePlaceNumber(startText);
        if (!start.has_value())
        {
            return false;
        }
    }
    if (endText != "_")
    {
        end = parseStoragePlaceNumber(endText);
        if (!end.has_value())
        {
            return false;
        }
    }
    return true;
}

bool storageIndexOverlapsSlice(std::string_view indexSegment, std::string_view sliceSegment) noexcept
{
    if (!indexSegment.starts_with("I:"))
    {
        return true;
    }
    const std::optional<std::int64_t> index = parseStoragePlaceNumber(indexSegment.substr(2U));
    std::optional<std::int64_t> start;
    std::optional<std::int64_t> end;
    if (!index.has_value() || !parseStoragePlaceSlice(sliceSegment, start, end))
    {
        return true;
    }
    return (!start.has_value() || *index >= *start) && (!end.has_value() || *index < *end);
}
} // namespace

bool ProjectMethodBodyModel::placesOverlap(std::string_view left, std::string_view right) noexcept
{
    const std::string_view leftRoot = nextStoragePlaceSegment(left);
    const std::string_view rightRoot = nextStoragePlaceSegment(right);
    // Unknown reference-return/dereference provenance is one global conservative region.  It may
    // alias any named place, so it never establishes disjointness.
    if (leftRoot == "U" || rightRoot == "U")
    {
        return true;
    }
    if (leftRoot != rightRoot)
    {
        return false;
    }
    while (!left.empty() && !right.empty())
    {
        const std::string_view leftSegment = nextStoragePlaceSegment(left);
        const std::string_view rightSegment = nextStoragePlaceSegment(right);
        if (leftSegment == rightSegment)
        {
            continue;
        }
        if (leftSegment.ends_with(":*") || rightSegment.ends_with(":*"))
        {
            return true;
        }
        if (leftSegment.starts_with("F:") && rightSegment.starts_with("F:"))
        {
            return false;
        }
        if (leftSegment.starts_with("I:") && rightSegment.starts_with("I:"))
        {
            return false;
        }

        if (leftSegment.starts_with("I:") && rightSegment.starts_with("S:"))
        {
            return storageIndexOverlapsSlice(leftSegment, rightSegment);
        }
        if (leftSegment.starts_with("S:") && rightSegment.starts_with("I:"))
        {
            return storageIndexOverlapsSlice(rightSegment, leftSegment);
        }
        if (leftSegment.starts_with("S:") && rightSegment.starts_with("S:"))
        {
            std::optional<std::int64_t> leftStart;
            std::optional<std::int64_t> leftEnd;
            std::optional<std::int64_t> rightStart;
            std::optional<std::int64_t> rightEnd;
            if (!parseStoragePlaceSlice(leftSegment, leftStart, leftEnd) ||
                !parseStoragePlaceSlice(rightSegment, rightStart, rightEnd))
            {
                return true;
            }
            if (leftEnd.has_value() && rightStart.has_value() && *leftEnd <= *rightStart)
            {
                return false;
            }
            if (rightEnd.has_value() && leftStart.has_value() && *rightEnd <= *leftStart)
            {
                return false;
            }
            return true;
        }
        return true;
    }
    // Equal paths and ancestor/descendant paths overlap.
    return true;
}

std::optional<std::size_t> ProjectMethodBodyModel::referenceRootLocalOrdinal(const ast::AstNode* expression,
                                                                             std::size_t scopeOrdinal) const noexcept
{
    const ast::AstNode* root = expression;
    while (root != nullptr && root->kind() != ast::AstNodeKind::IdentifierExpression)
    {
        root = root->first();
    }
    if (root == nullptr)
    {
        return std::nullopt;
    }
    const std::optional<ScopeName> name = lookupScopeName(scopeOrdinal, root->text());
    if (!name.has_value() || name->kind != ScopeNameKind::Local || name->semanticOrdinal >= locals_.size() ||
        !locals_[name->semanticOrdinal].isReference)
    {
        return std::nullopt;
    }
    return name->semanticOrdinal;
}

bool ProjectMethodBodyModel::referenceLocalDescendsFrom(std::size_t localOrdinal,
                                                        std::size_t possibleAncestorOrdinal) const noexcept
{
    std::size_t cursor = localOrdinal;
    std::size_t remaining = locals_.size();
    while (cursor < locals_.size() && remaining-- != 0U)
    {
        const std::optional<std::size_t> parent = locals_[cursor].referenceReborrowSourceLocalOrdinal;
        if (!parent.has_value())
        {
            return false;
        }
        if (*parent == possibleAncestorOrdinal)
        {
            return true;
        }
        cursor = *parent;
    }
    return false;
}

std::optional<std::size_t> ProjectMethodBodyModel::conflictingMutableReference(
    std::string_view place, std::size_t scopeOrdinal, std::optional<std::size_t> accessThroughReference,
    std::optional<std::size_t> reborrowSource, std::optional<std::size_t> ignoredReference) const noexcept
{
    if (place.empty())
    {
        return std::nullopt;
    }
    for (std::size_t ordinal = currentCallableLocalBase_; ordinal < locals_.size(); ++ordinal)
    {
        const MethodLocalSymbol& candidate = locals_[ordinal];
        if (ignoredReference && ordinal == *ignoredReference)
        {
            continue;
        }
        if (!candidate.isReference || candidate.referencePlaceKey.empty() ||
            !scopeContains(candidate.scopeOrdinal, scopeOrdinal) || !placesOverlap(place, candidate.referencePlaceKey))
        {
            continue;
        }

        if (accessThroughReference.has_value())
        {
            if (ordinal == *accessThroughReference)
            {
                continue;
            }
            // Access through the most-derived live reborrow is valid.  Its ancestors are
            // suspended, not competing aliases.
            if (referenceLocalDescendsFrom(*accessThroughReference, ordinal))
            {
                continue;
            }
        }
        if (reborrowSource.has_value())
        {
            if (ordinal == *reborrowSource || referenceLocalDescendsFrom(*reborrowSource, ordinal))
            {
                continue;
            }
        }
        return ordinal;
    }
    return std::nullopt;
}

bool ProjectMethodBodyModel::placeOrAncestorIsPartiallyMoved(std::string_view place) const
{
    return std::ranges::any_of(partiallyMovedPlaces_,
                               [&](const std::string& moved)
                               {
                                   return placeContains(moved, place);
                               });
}

bool ProjectMethodBodyModel::placeOrAncestorIsMaybePartiallyMoved(std::string_view place) const
{
    return std::ranges::any_of(maybePartiallyMovedPlaces_,
                               [&](const std::string& moved)
                               {
                                   return placeContains(moved, place);
                               });
}

bool ProjectMethodBodyModel::placeHasMovedDescendant(std::string_view place) const
{
    return std::ranges::any_of(partiallyMovedPlaces_,
                               [&](const std::string& moved)
                               {
                                   return moved != place && placeContains(place, moved);
                               });
}

bool ProjectMethodBodyModel::placeHasMaybeMovedDescendant(std::string_view place) const
{
    return std::ranges::any_of(maybePartiallyMovedPlaces_,
                               [&](const std::string& moved)
                               {
                                   return moved != place && placeContains(place, moved);
                               });
}

void ProjectMethodBodyModel::reinitializePartialPlace(std::string_view place)
{
    std::erase_if(partiallyMovedPlaces_,
                  [&](const std::string& moved)
                  {
                      return placeContains(place, moved);
                  });
    std::erase_if(maybePartiallyMovedPlaces_,
                  [&](const std::string& moved)
                  {
                      return placeContains(place, moved);
                  });
}

MethodBorrowState ProjectMethodBodyModel::localBorrowFlowState(std::size_t borrowOrdinal) const noexcept
{
    if (invalidLocalBorrows_.contains(borrowOrdinal))
    {
        return MethodBorrowState::Invalidated;
    }
    if (maybeInvalidLocalBorrows_.contains(borrowOrdinal))
    {
        return MethodBorrowState::MaybeInvalid;
    }
    return MethodBorrowState::Valid;
}

void ProjectMethodBodyModel::invalidateHistoricalBorrowsOfOwnerLocal(std::size_t localOrdinal)
{
    for (std::size_t ordinal = 0; ordinal < localBorrowBindings_.size(); ++ordinal)
    {
        const MethodLocalBorrowBinding& borrow = localBorrowBindings_[ordinal];
        if (borrow.sourceOwnerLocalOrdinal == localOrdinal ||
            std::find(borrow.possibleSourceOwnerLocalOrdinals.begin(), borrow.possibleSourceOwnerLocalOrdinals.end(),
                      localOrdinal) != borrow.possibleSourceOwnerLocalOrdinals.end())
        {
            maybeInvalidLocalBorrows_.erase(ordinal);
            invalidLocalBorrows_.insert(ordinal);
        }
    }
}

void ProjectMethodBodyModel::invalidateHistoricalBorrowsOfOwnedParameter(std::size_t parameterOrdinal)
{
    for (std::size_t ordinal = 0; ordinal < localBorrowBindings_.size(); ++ordinal)
    {
        const MethodLocalBorrowBinding& borrow = localBorrowBindings_[ordinal];
        if (borrow.sourceOwnerParameterOrdinal == parameterOrdinal ||
            std::find(borrow.possibleSourceOwnerParameterOrdinals.begin(),
                      borrow.possibleSourceOwnerParameterOrdinals.end(),
                      parameterOrdinal) != borrow.possibleSourceOwnerParameterOrdinals.end())
        {
            maybeInvalidLocalBorrows_.erase(ordinal);
            invalidLocalBorrows_.insert(ordinal);
        }
    }
}

// EN: L-044. A borrowed result of an instance call (`borrowed Item found = holder.Find(0);`) may point into storage
//     the owner holds (a list element). While it is alive, a call through that owner, or a write to one of its
//     fields, could free that storage, so both are rejected; a block that ends the borrow first makes them valid.
//     Complexity: O(chain + borrow bindings).
// ES: L-044. Un resultado borrowed de una llamada de instancia puede apuntar a almacenamiento del dueno. Mientras vive,
//     una llamada a traves de ese dueno o la escritura de uno de sus campos podria liberarlo: ambas se rechazan.
bool ProjectMethodBodyModel::rejectUseOfCallBorrowedOwner(const ast::AstNode* place, std::string_view use,
                                                          std::size_t methodMemberOrdinal, std::size_t scopeOrdinal,
                                                          diagnostics::DiagnosticEngine& diagnostics) const
{
    const ast::AstNode* root = place;
    while (root != nullptr &&
           (root->kind() == ast::AstNodeKind::MemberExpression || root->kind() == ast::AstNodeKind::CallExpression ||
            root->kind() == ast::AstNodeKind::IndexExpression))
    {
        root = root->first();
    }
    if (root == nullptr || root->kind() != ast::AstNodeKind::IdentifierExpression)
    {
        return false;
    }
    const auto name = lookupScopeName(scopeOrdinal, root->text());
    if (!name.has_value() || name->kind != ScopeNameKind::Local)
    {
        return false;
    }
    const std::size_t owner = name->semanticOrdinal;
    for (std::size_t ordinal = 0; ordinal < localBorrowBindings_.size(); ++ordinal)
    {
        const MethodLocalBorrowBinding& borrow = localBorrowBindings_[ordinal];
        if (!borrow.fromInstanceCall || borrow.methodMemberOrdinal != methodMemberOrdinal)
        {
            continue;
        }
        const bool rooted = borrow.sourceOwnerLocalOrdinal == owner ||
                            std::ranges::find(borrow.possibleSourceOwnerLocalOrdinals, owner) !=
                                borrow.possibleSourceOwnerLocalOrdinals.end();
        if (!rooted || !scopeContains(borrow.creationScopeOrdinal, scopeOrdinal) ||
            localBorrowFlowState(ordinal) == MethodBorrowState::Invalidated)
        {
            continue;
        }
        diagnostics.report(
            diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error, place->range(),
            "cannot " + std::string(use) + " owner '" + std::string(root->text()) +
                "' while a borrowed result of one of its calls is alive; end that borrow first (a block)");
        return true;
    }
    return false;
}

bool ProjectMethodBodyModel::hasActiveBorrowOfOwnerLocal(std::size_t localOrdinal, std::size_t scopeOrdinal,
                                                         std::optional<std::string_view> accessedPlace,
                                                         std::optional<std::size_t> ignoredReference) const noexcept
{
    if (!accessedPlace.has_value() && std::ranges::any_of(activeArgumentOwnedFields_,
                                                          [localOrdinal](const auto& field)
                                                          {
                                                              return field.first == localOrdinal;
                                                          }))
    {
        return true;
    }
    if (std::find(activePrefixArgumentOwnerLocals_.begin(), activePrefixArgumentOwnerLocals_.end(), localOrdinal) !=
        activePrefixArgumentOwnerLocals_.end())
    {
        return true;
    }
    for (std::size_t ordinal = 0; ordinal < localBorrowBindings_.size(); ++ordinal)
    {
        const MethodLocalBorrowBinding& borrow = localBorrowBindings_[ordinal];
        const bool rootedHere =
            borrow.sourceOwnerLocalOrdinal == localOrdinal ||
            std::find(borrow.possibleSourceOwnerLocalOrdinals.begin(), borrow.possibleSourceOwnerLocalOrdinals.end(),
                      localOrdinal) != borrow.possibleSourceOwnerLocalOrdinals.end();
        if (rootedHere && scopeContains(borrow.creationScopeOrdinal, scopeOrdinal) &&
            localBorrowFlowState(ordinal) != MethodBorrowState::Invalidated)
        {
            return true;
        }
    }
    const std::size_t methodMemberOrdinal = scopeOrdinal < scopes_.size() ? scopes_[scopeOrdinal].methodMemberOrdinal
                                                                          : std::numeric_limits<std::size_t>::max();
    for (const MethodBorrowedParameterReassignmentBinding& borrow : borrowedParameterReassignmentBindings_)
    {
        if (borrow.methodMemberOrdinal == methodMemberOrdinal &&
            std::find(borrow.possibleSourceOwnerLocalOrdinals.begin(), borrow.possibleSourceOwnerLocalOrdinals.end(),
                      localOrdinal) != borrow.possibleSourceOwnerLocalOrdinals.end())
        {
            return true;
        }
    }
    // T31 view values (`borrowed struct`, including Span<T> and BorrowedReference<T>) carry
    // their owner provenance in MethodLocalSymbol::viewRootLocalName rather than in the older
    // explicit `borrowed T` binding table above. Both are real borrows and must block the same
    // move while the view's lexical scope is active.
    if (localOrdinal < locals_.size())
    {
        const std::string rootPlace = "L" + std::to_string(localOrdinal);
        const std::string_view operationPlace = accessedPlace.value_or(rootPlace);
        if (conflictingMutableReference(operationPlace, scopeOrdinal, std::nullopt, std::nullopt, ignoredReference)
                .has_value())
        {
            return true;
        }
        const std::string& ownerName = locals_[localOrdinal].name;
        for (std::size_t localIdx = currentCallableLocalBase_; localIdx < locals_.size(); ++localIdx)
        {
            const MethodLocalSymbol& local = locals_[localIdx];
            if (!scopeContains(local.scopeOrdinal, scopeOrdinal))
            {
                continue;
            }
            if (local.viewRootLocalName == ownerName)
            {
                const auto root = lookupScopeName(local.scopeOrdinal, local.viewRootLocalName);
                if (root.has_value() && root->kind == ScopeNameKind::Local && root->semanticOrdinal == localOrdinal)
                {
                    return true;
                }
            }
            for (const std::string& field : local.viewSourceFields)
            {
                if (field.size() <= 1 || field.front() != '@' || std::string_view(field).substr(1) != ownerName)
                {
                    continue;
                }
                const auto root = lookupScopeName(local.scopeOrdinal, std::string_view(field).substr(1));
                if (root.has_value() && root->kind == ScopeNameKind::Local && root->semanticOrdinal == localOrdinal)
                {
                    return true;
                }
            }
        }
    }
    return false;
}

bool ProjectMethodBodyModel::hasActiveBorrowOfOwnedParameter(
    std::size_t parameterOrdinal, std::size_t scopeOrdinal,
    std::optional<std::string_view> accessedPlace) const noexcept
{
    for (std::size_t ordinal = 0; ordinal < localBorrowBindings_.size(); ++ordinal)
    {
        const MethodLocalBorrowBinding& borrow = localBorrowBindings_[ordinal];
        const bool rootedHere = borrow.sourceOwnerParameterOrdinal == parameterOrdinal ||
                                std::find(borrow.possibleSourceOwnerParameterOrdinals.begin(),
                                          borrow.possibleSourceOwnerParameterOrdinals.end(),
                                          parameterOrdinal) != borrow.possibleSourceOwnerParameterOrdinals.end();
        if (rootedHere && scopeContains(borrow.creationScopeOrdinal, scopeOrdinal) &&
            localBorrowFlowState(ordinal) != MethodBorrowState::Invalidated)
        {
            return true;
        }
    }
    const std::size_t methodMemberOrdinal = scopeOrdinal < scopes_.size() ? scopes_[scopeOrdinal].methodMemberOrdinal
                                                                          : std::numeric_limits<std::size_t>::max();
    for (const MethodBorrowedParameterReassignmentBinding& borrow : borrowedParameterReassignmentBindings_)
    {
        if (borrow.methodMemberOrdinal == methodMemberOrdinal &&
            std::find(borrow.possibleSourceOwnerParameterOrdinals.begin(),
                      borrow.possibleSourceOwnerParameterOrdinals.end(),
                      parameterOrdinal) != borrow.possibleSourceOwnerParameterOrdinals.end())
        {
            return true;
        }
    }
    for (std::size_t localIdx = currentCallableLocalBase_; localIdx < locals_.size(); ++localIdx)
    {
        const MethodLocalSymbol& local = locals_[localIdx];
        if (local.methodMemberOrdinal != methodMemberOrdinal || !scopeContains(local.scopeOrdinal, scopeOrdinal))
        {
            continue;
        }
        if (!local.viewRootLocalName.empty())
        {
            const auto root = lookupScopeName(local.scopeOrdinal, local.viewRootLocalName);
            if (root.has_value() && root->kind == ScopeNameKind::Parameter && root->semanticOrdinal == parameterOrdinal)
            {
                return true;
            }
        }
        for (const std::string& field : local.viewSourceFields)
        {
            if (field.size() <= 1 || field.front() != '@')
            {
                continue;
            }
            const auto root = lookupScopeName(local.scopeOrdinal, std::string_view(field).substr(1));
            if (root.has_value() && root->kind == ScopeNameKind::Parameter && root->semanticOrdinal == parameterOrdinal)
            {
                return true;
            }
        }
    }
    const std::string rootPlace = "P" + std::to_string(parameterOrdinal);
    if (conflictingMutableReference(accessedPlace.value_or(std::string_view(rootPlace)), scopeOrdinal).has_value())
    {
        return true;
    }
    return false;
}
} // namespace nativesharp::frontend
