#include "../CComplexConversion.h"
#include "nativesharp/Frontend/ProjectMethodBodyModel.h"

#include "MethodBodyInternals.h"
#include "Support/ViewProvenanceSummaryPrototype.h"

#include "nativesharp/Diagnostics/DiagnosticEngine.h"
#include "nativesharp/Diagnostics/DiagnosticId.h"
#include "nativesharp/Diagnostics/DiagnosticSeverity.h"
#include "nativesharp/Frontend/EnumUnderlyingType.h"
#include "nativesharp/Frontend/CppImportedEnumNumeric.h"
#include "nativesharp/Frontend/IntegerLiteralTyping.h"
#include "nativesharp/Frontend/ProjectConversionClassifier.h"
#include "nativesharp/Frontend/ProjectGenericConstraintModel.h"
#include "nativesharp/Frontend/ProjectGenericModel.h"
#include "nativesharp/Frontend/ProjectIntegerEvaluator.h"
#include "nativesharp/Frontend/ProjectMemberAccessibility.h"
#include "nativesharp/Frontend/ProjectReferenceEscapeEvaluator.h"
#include "nativesharp/Language/AbiSemantics.h"
#include "nativesharp/Language/CallableSemantics.h"
#include "nativesharp/Language/ExpressionErgonomics.h"
#include "nativesharp/Language/MemoryModel.h"
#include "nativesharp/Language/TraitSemantics.h"
#include "nativesharp/Lexer/TokenKind.h"
#include "nativesharp/Frontend/ReadonlyReferenceReturn.h"

#include <algorithm>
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
using lexer::TokenKind;
using method_body_detail::pointerContract;

namespace
{
bool isGenericValueTypeKey(std::string_view typeKey) noexcept
{
    return typeKey.starts_with("generic:");
}

bool isErrorType(std::string_view key) noexcept
{
    return key.empty() || key == "<error>";
}

bool isShift(TokenKind kind) noexcept
{
    return kind == TokenKind::LessLess || kind == TokenKind::GreaterGreater;
}
} // namespace

void ProjectMethodBodyModel::recordReferenceFieldAssignmentOrigin(const ast::AstNode* expression,
                                                                  std::size_t methodMemberOrdinal,
                                                                  std::size_t scopeOrdinal,
                                                                  diagnostics::DiagnosticEngine& diagnostics)
{
    // NS304-T11-F07: record the storage origin of a `field = ref storage` assignment keyed by the
    // ref field's member ordinal, so the escape evaluator propagates the storage origin instead of
    // the receiver struct value (which is copied on return and would hide the dangling storage).
    if (expression->isReference() && expression->tokenKind() == TokenKind::Equal && expression->first() != nullptr &&
        expression->second() != nullptr && memberModel_ != nullptr && inheritanceModel_ != nullptr &&
        expression->first()->kind() == ast::AstNodeKind::MemberExpression && expression->first()->first() != nullptr)
    {
        const ExpressionResult receiver =
            analyzeExpression(expression->first()->first(), methodMemberOrdinal, scopeOrdinal, diagnostics);
        if (receiver.valid)
        {
            const std::optional<std::size_t> receiverType = inheritanceModel_->typeOrdinalForTypeKey(receiver.typeKey);
            if (receiverType.has_value())
            {
                for (const std::size_t fieldOrdinal :
                     memberModel_->findMembers(*receiverType, expression->first()->text()))
                {
                    if (fieldOrdinal >= memberModel_->members().size())
                    {
                        continue;
                    }
                    if (!memberModel_->members()[fieldOrdinal].isReferenceReturn)
                    {
                        continue;
                    }
                    refFieldOrigins_[fieldOrdinal] =
                        referenceEscapeOriginOfExpression(expression->second(), scopeOrdinal);
                }
            }
        }
    }
}

void ProjectMethodBodyModel::reportScopeAssignmentEscape(const ast::AstNode* expression, std::size_t scopeOrdinal,
                                                         diagnostics::DiagnosticEngine& diagnostics) const
{
    // NS304-T13-F03: a `scope` object cannot be stored in a field/static (it would outlive its frame).
    if (expression->first() != nullptr && expression->second() != nullptr &&
        expression->first()->kind() == ast::AstNodeKind::MemberExpression)
    {
        std::vector<const ast::AstNode*> pending;
        pending.push_back(expression->second());
        while (!pending.empty())
        {
            const ast::AstNode* node = pending.back();
            pending.pop_back();
            if (node == nullptr)
            {
                continue;
            }
            if (node->kind() == ast::AstNodeKind::IdentifierExpression)
            {
                // EN: Freeze (plan item 136): the classifier names the scope object.
                // ES: Congelamiento (elemento 136 del plan): el clasificador nombra el objeto scope.
                const KnownLifeSources named = knownLifeSourcesOfValue(node, nullptr, scopeOrdinal);
                if (named.scopeObject)
                {
                    diagnostics.report(
                        diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                        expression->second()->range(),
                        "scope object '" + locals_[*named.local].name +
                            "' cannot be stored in a field or static because it would outlive its frame");
                    break;
                }
            }
            if (node->first() != nullptr)
            {
                pending.push_back(node->first());
            }
            for (const ast::AstNode* child : node->children())
            {
                pending.push_back(child);
            }
        }
    }
}

bool ProjectMethodBodyModel::assignmentConflictsWithIterationBorrow(const ast::AstNode* expression,
                                                                    std::size_t scopeOrdinal,
                                                                    diagnostics::DiagnosticEngine& diagnostics) const
{
    if (expression->first() != nullptr && !activeIterationBorrows_.empty())
    {
        const std::optional<std::string> targetPlace = storagePlaceKey(expression->first(), scopeOrdinal);
        if (targetPlace.has_value())
        {
            for (auto iterator = activeIterationBorrows_.rbegin(); iterator != activeIterationBorrows_.rend();
                 ++iterator)
            {
                if (!placesOverlap(iterator->sourcePlace, *targetPlace))
                {
                    continue;
                }
                bool directElementWrite = false;
                if (iterator->mutableElements && expression->first()->kind() == ast::AstNodeKind::IdentifierExpression)
                {
                    const std::optional<ScopeName> targetName =
                        lookupScopeName(scopeOrdinal, expression->first()->text());
                    directElementWrite =
                        targetName.has_value() && targetName->kind == ScopeNameKind::Local &&
                        targetName->semanticOrdinal < locals_.size() &&
                        locals_[targetName->semanticOrdinal].syntax != nullptr &&
                        locals_[targetName->semanticOrdinal].syntax->auxiliaryText() == "local:foreach-ref-mut";
                }
                if (iterator->mutableElements && !directElementWrite &&
                    expression->first()->kind() == ast::AstNodeKind::IndexExpression &&
                    expression->first()->first() != nullptr)
                {
                    const std::optional<std::string> indexedSource =
                        storagePlaceKey(expression->first()->first(), scopeOrdinal);
                    directElementWrite = indexedSource.has_value() && *indexedSource == iterator->sourcePlace;
                }
                if (directElementWrite)
                {
                    break;
                }
                diagnostics.report(diagnostics::DiagnosticId::NS3020InvalidValueCategory,
                                   diagnostics::DiagnosticSeverity::Error, expression->first()->range(),
                                   "cannot mutate foreach source storage while a lending iteration is active; "
                                   "use the ref mut element binding for compatible element writes");
                return true;
            }
        }
    }
    return false;
}

void ProjectMethodBodyModel::invalidateAssignedStorage(const ast::AstNode* target, std::size_t scopeOrdinal)
{
    const ast::AstNode* root = definiteAssignmentTargetRoot(target);
    if (root == nullptr || root->kind() != ast::AstNodeKind::IdentifierExpression)
    {
        return;
    }
    const std::optional<ScopeName> name = lookupScopeName(scopeOrdinal, root->text());
    if (!name.has_value() || (name->kind != ScopeNameKind::Local && name->kind != ScopeNameKind::Parameter))
    {
        return;
    }
    const std::size_t storage = name->semanticOrdinal * 2U + (name->kind == ScopeNameKind::Parameter ? 1U : 0U);
    nonNullStorages_.erase(storage);
    integerRanges_.erase(storage);
    activeVariantCases_.erase(storage);
}

bool ProjectMethodBodyModel::assignmentNullCarrier(std::string_view typeKey) const
{
    if (ProjectTypeConversion::isPointer(typeKey) || ProjectTypeConversion::isNativeArray(typeKey) ||
        typeKey == "builtin:string" || isAnyDelegateTypeKey(typeKey))
    {
        return true;
    }
    const std::optional<std::size_t> ordinal = referenceTypeOrdinalForTypeKey(typeKey);
    return ordinal.has_value() && inheritanceModel_ != nullptr &&
           (inheritanceModel_->isClass(*ordinal) ||
            (interfaceModel_ != nullptr && interfaceModel_->isInterface(*ordinal)));
}

ProjectMethodBodyModel::ExpressionResult
ProjectMethodBodyModel::analyzeNullCoalescingAssignment(const ast::AstNode* expression, std::size_t methodMemberOrdinal,
                                                        std::size_t scopeOrdinal,
                                                        diagnostics::DiagnosticEngine& diagnostics)
{
    // T01-F03 `place ??= fallback` is not a numeric compound assignment. Analyze it here before
    // the generic read/modify/write machinery asks compoundAssignmentBaseOperator for a numeric
    // operator. This deliberately accepts only real addressable storage: a property/indexer would
    // require one captured receiver shared by getter and setter, which this HIR cannot represent
    // safely yet, so it receives a source diagnostic instead of being evaluated twice.
    ExpressionResult target = analyzeExpression(expression->first(), methodMemberOrdinal, scopeOrdinal, diagnostics,
                                                false, false, false, false);
    bool valid = target.valid;
    // An imported volatile global cannot expose its address as a source-level pointer,
    // but coalescing keeps that address internal to the generated operation.
    const bool internalVolatilePointer = expression->first() &&
                                         expression->first()->kind() == ast::AstNodeKind::IdentifierExpression &&
                                         target.volatileStorage && ProjectTypeConversion::isPointer(target.typeKey) &&
                                         !target.pointerPointeeReadonly && !target.pointerPointeeVolatile;
    if (valid && (!target.assignable || (!target.addressable && !internalVolatilePointer)))
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidAssignmentTarget, diagnostics::DiagnosticSeverity::Error,
                           expression->first() != nullptr ? expression->first()->range() : expression->range(),
                           "left operand of '?' '?=' must be addressable storage; cache a property/indexer "
                           "receiver explicitly before using null-coalescing assignment");
        valid = false;
    }
    if (valid && !assignmentNullCarrier(target.typeKey))
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                           expression->first() != nullptr ? expression->first()->range() : expression->range(),
                           "left operand of '?' '?=' must have a nullable pointer/reference carrier");
        valid = false;
    }

    const OwnershipFlowSnapshot branchEntry = captureOwnershipFlow();
    ExpressionResult fallback;
    const OwnershipFlowSnapshot fallbackState = analyzeBranchState(
        branchEntry,
        [&]
        {
            fallback = analyzeExpression(expression->second(), methodMemberOrdinal, scopeOrdinal, diagnostics);
        });
    commitBranchJoin(branchEntry, fallbackState);
    if (!fallback.valid)
    {
        valid = false;
    }
    if (valid)
    {
        const ProjectImplicitConversion conversion =
            classifyImplicit(fallback.typeKey, target.typeKey, fallback.integerConstant);
        if (fallback.readonlyBorrowedObject && conversion.userDefinedMemberOrdinal.has_value())
        {
            diagnostics.report(diagnostics::DiagnosticId::InvalidConversion, diagnostics::DiagnosticSeverity::Error,
                               expression->second()->range(),
                               "readonly borrowed object cannot invoke an unchecked implicit conversion");
            valid = false;
        }
        else if (!conversion.exists())
        {
            diagnostics.report(diagnostics::DiagnosticId::InvalidConversion, diagnostics::DiagnosticSeverity::Error,
                               expression->second() != nullptr ? expression->second()->range() : expression->range(),
                               "right operand of '?' '?=' with type '" + fallback.typeKey +
                                   "' is not implicitly convertible to '" + target.typeKey + "'");
            valid = false;
        }
    }
    target.valid = valid;
    target.assignable = false;
    if (valid)
    {
        invalidateAssignedStorage(expression->first(), scopeOrdinal);
    }
    return target;
}

void ProjectMethodBodyModel::bindAssignmentDeconstructionTarget(
    bool& valid, const ast::AstNode* expression, const ast::AstNode* target, const std::string& sourceTypeKey,
    const std::string& path, std::size_t methodMemberOrdinal, std::size_t scopeOrdinal,
    diagnostics::DiagnosticEngine& diagnostics)
{
    if (target == nullptr)
    {
        valid = false;
        return;
    }
    if (target->kind() == ast::AstNodeKind::TupleExpression)
    {
        const std::optional<std::vector<std::string>> nested =
            ProjectTypeConversion::tupleElementTypeKeys(sourceTypeKey);
        if (!nested.has_value())
        {
            diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                               target->range(),
                               "nested deconstruction target at " + path + " requires a tuple source element");
            valid = false;
            return;
        }
        if (nested->size() != target->children().size())
        {
            diagnostics.report(diagnostics::DiagnosticId::InvalidArgumentCount, diagnostics::DiagnosticSeverity::Error,
                               target->range(),
                               "nested deconstruction target at " + path + " has " +
                                   std::to_string(target->children().size()) +
                                   " element(s), but its source tuple has " + std::to_string(nested->size()));
            valid = false;
            return;
        }
        for (std::size_t index = 0; index < nested->size(); ++index)
        {
            bindAssignmentDeconstructionTarget(valid, expression, target->children()[index], (*nested)[index],
                                               path + "." + std::to_string(index), methodMemberOrdinal, scopeOrdinal,
                                               diagnostics);
        }
        return;
    }
    if (target->kind() == ast::AstNodeKind::IdentifierExpression && target->text() == "_")
    {
        return;
    }
    const ast::AstNode* previousWriteTarget = definiteAssignmentWriteTarget_;
    markAssignmentTarget(target, scopeOrdinal);
    const ExpressionResult targetResult =
        analyzeExpression(target, methodMemberOrdinal, scopeOrdinal, diagnostics, false, true, false, true);
    definiteAssignmentWriteTarget_ = previousWriteTarget;
    if (!targetResult.valid || !targetResult.assignable || !targetResult.addressable)
    {
        if (targetResult.valid)
        {
            diagnostics.report(diagnostics::DiagnosticId::InvalidAssignmentTarget,
                               diagnostics::DiagnosticSeverity::Error,
                               target != nullptr ? target->range() : expression->first()->range(),
                               "tuple deconstruction target must be addressable storage or '_'");
        }
        valid = false;
        return;
    }
    const ProjectImplicitConversion conversion = classifyImplicit(sourceTypeKey, targetResult.typeKey, std::nullopt);
    if (!conversion.exists())
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidConversion, diagnostics::DiagnosticSeverity::Error,
                           target->range(),
                           "deconstruction element " + path + " of type '" + sourceTypeKey +
                               "' cannot convert to target type '" + targetResult.typeKey + "'");
        valid = false;
    }
}

ProjectMethodBodyModel::ExpressionResult
ProjectMethodBodyModel::analyzeTupleDeconstructionAssignment(const ast::AstNode* expression,
                                                             std::size_t methodMemberOrdinal, std::size_t scopeOrdinal,
                                                             diagnostics::DiagnosticEngine& diagnostics)
{

    // NativeSharp T02-F03. Evaluate the complete source first, resolve a native tuple or the
    // nominal Deconstruct() protocol exactly once, then validate every target leaf left-to-right.
    // HIR materializes the resulting tuple before taking any destination address, which makes
    // `(a, b) = (b, a)` alias-safe and fixes the observable write order for nested patterns too.
    const ExpressionResult source =
        analyzeExpression(expression->second(), methodMemberOrdinal, scopeOrdinal, diagnostics);
    const std::optional<MethodDeconstructionBinding> deconstruction =
        source.valid
            ? bindDeconstructionSource(expression, expression->second(), source, methodMemberOrdinal, diagnostics)
            : std::nullopt;
    const std::optional<std::vector<std::string>> sourceElements =
        deconstruction.has_value() ? ProjectTypeConversion::tupleElementTypeKeys(deconstruction->tupleTypeKey)
                                   : std::nullopt;
    bool valid = source.valid && deconstruction.has_value() && sourceElements.has_value();
    if (sourceElements.has_value() && sourceElements->size() != expression->first()->children().size())
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidArgumentCount, diagnostics::DiagnosticSeverity::Error,
                           expression->first()->range(),
                           "deconstruction target has " + std::to_string(expression->first()->children().size()) +
                               " element(s), but the source tuple has " + std::to_string(sourceElements->size()));
        valid = false;
    }
    if (deconstruction.has_value() && !elementTypeHasTrivialLifetime(deconstruction->tupleTypeKey))
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                           expression->range(),
                           "tuple deconstruction of owning or move-only elements requires explicit move "
                           "bindings and per-element drop flags; "
                           "move-only elements cannot be split out of a tuple; return them through out "
                           "parameters or keep the value whole");
        valid = false;
    }
    if (deconstruction.has_value())
    {
        deconstructionBindingBySyntax_[expression] = deconstructionBindings_.size();
        deconstructionBindings_.push_back(*deconstruction);
    }

    if (sourceElements.has_value() && sourceElements->size() == expression->first()->children().size())
    {
        for (std::size_t index = 0; index < sourceElements->size(); ++index)
        {
            bindAssignmentDeconstructionTarget(valid, expression, expression->first()->children()[index],
                                               (*sourceElements)[index], std::to_string(index), methodMemberOrdinal,
                                               scopeOrdinal, diagnostics);
        }
    }
    ExpressionResult result = source;
    if (deconstruction.has_value())
    {
        result.typeKey = deconstruction->tupleTypeKey;
    }
    result.valid = valid;
    result.assignable = false;
    result.addressable = false;
    return result;
}

void ProjectMethodBodyModel::recordAssignedOutParameter(const ast::AstNode* expression, std::size_t methodMemberOrdinal,
                                                        std::size_t scopeOrdinal)
{
    // C4 "language references": record that an `out` parameter was written to. The obligation an
    // `out` parameter carries -- the callee MUST assign it -- is checked once the whole body has
    // been analyzed (see verifyOutParameterAssignments), and this is where the evidence is
    // collected.
    // Writing THROUGH an out parameter counts as writing it, whichever way the write is
    // spelled: `rect = other;`, `rect.left = 0;`, `values[0] = 1;`, `*p = v;`. The
    // GetMessage/GetClientRect shape -- the callee filling a record the caller owns, field by
    // field -- is the whole reason `out` exists for a struct, so the check walks the
    // assignment target down to the name it is rooted at.
    const ast::AstNode* rootTarget = expression->first();
    while (rootTarget != nullptr && rootTarget->kind() != ast::AstNodeKind::IdentifierExpression)
    {
        switch (rootTarget->kind())
        {
        case ast::AstNodeKind::MemberExpression:
        case ast::AstNodeKind::IndexExpression:
        case ast::AstNodeKind::UnaryExpression:
            rootTarget = rootTarget->first();
            continue;
        default:
            rootTarget = nullptr;
            continue;
        }
    }
    if (rootTarget == nullptr)
    {
        return;
    }
    const std::optional<ScopeName> outTarget = lookupScopeName(scopeOrdinal, rootTarget->text());
    if (outTarget.has_value() && outTarget->kind == ScopeNameKind::Parameter)
    {
        assignedOutParameters_.insert({methodMemberOrdinal, outTarget->semanticOrdinal});
        activeOutParameterAssignments_.insert(outTarget->semanticOrdinal);
    }
}

void ProjectMethodBodyModel::classifyDirectAssignmentTarget(ExpressionResult& left,
                                                            std::optional<std::size_t>& raiiTargetLocal,
                                                            std::optional<std::size_t>& moveOnlyTargetLocal,
                                                            std::optional<std::size_t>& moveOnlyTargetParameter,
                                                            const ast::AstNode* expression,
                                                            std::size_t methodMemberOrdinal, std::size_t scopeOrdinal)
{
    if (expression->first() == nullptr || expression->first()->kind() != ast::AstNodeKind::IdentifierExpression)
    {
        return;
    }
    const std::optional<ScopeName> target = lookupScopeName(scopeOrdinal, expression->first()->text());
    if (target.has_value() && target->kind == ScopeNameKind::Local && target->semanticOrdinal < locals_.size() &&
        (locals_[target->semanticOrdinal].isRaii || locals_[target->semanticOrdinal].isMoveOnly))
    {
        const MethodLocalSymbol& local = locals_[target->semanticOrdinal];
        if (local.isRaii)
        {
            raiiTargetLocal = target->semanticOrdinal;
        }
        if (local.isMoveOnly)
        {
            moveOnlyTargetLocal = target->semanticOrdinal;
        }
        left.typeKey = local.typeKey;
        left.valid = true;
        left.assignable = true;
        recordNameBinding(MethodNameBinding{MethodNameBindingKind::Local,
                                            expression->first(),
                                            methodMemberOrdinal,
                                            scopeOrdinal,
                                            local.name,
                                            local.typeKey,
                                            target->semanticOrdinal,
                                            std::nullopt,
                                            {},
                                            nullptr,
                                            "",
                                            std::nullopt,
                                            false});
        return;
    }
    if (!target.has_value() || target->kind != ScopeNameKind::Parameter)
    {
        return;
    }
    const ClassMemberSymbol* method = methodSymbol(methodMemberOrdinal);
    if (method == nullptr || target->semanticOrdinal >= method->parameters.size())
    {
        return;
    }
    const MethodParameterSymbol& parameter = method->parameters[target->semanticOrdinal];
    if (parameter.passKind != ParameterPassKind::Value || !memberModel_->typeIsMoveOnly(parameter.typeKey))
    {
        return;
    }
    moveOnlyTargetParameter = target->semanticOrdinal;
    left.typeKey = parameter.typeKey;
    left.valid = true;
    left.assignable = true;
    recordNameBinding(MethodNameBinding{MethodNameBindingKind::Parameter,
                                        expression->first(),
                                        methodMemberOrdinal,
                                        scopeOrdinal,
                                        parameter.name,
                                        parameter.typeKey,
                                        std::nullopt,
                                        target->semanticOrdinal,
                                        {},
                                        nullptr,
                                        "",
                                        std::nullopt,
                                        false});
}

bool ProjectMethodBodyModel::analyzeAssignmentLeft(ExpressionResult& left, const ast::AstNode* expression,
                                                   std::size_t methodMemberOrdinal, std::size_t scopeOrdinal,
                                                   diagnostics::DiagnosticEngine& diagnostics)
{
    // C7 "definite assignment": a plain `=` assigns its target; a compound one (`x += 1`) reads it
    // first and therefore requires it to be assigned already, so only `=` marks and suppresses.
    // markAssignmentTarget must run BEFORE the left-hand side is analyzed, because analyzing it is
    // what would otherwise report the target as a read of an unassigned local.
    const ast::AstNode* const previousWriteTarget = definiteAssignmentWriteTarget_;
    const ast::AstNode* const previousUnionWriteTarget = activeUnionWriteTarget_;
    if (expression->tokenKind() == TokenKind::Equal)
    {
        markAssignmentTarget(expression->first(), scopeOrdinal);
        activeUnionWriteTarget_ = expression->first();
    }
    // NS304-T10-F05: un null-conditional write admite campos de tipo valor (el READ nullable lo
    // rechazaria); el flag suprime el chequeo de resultado nullable durante el analisis del LHS.
    const bool nullConditionalWrite = expression->first() != nullptr &&
                                      expression->first()->kind() == ast::AstNodeKind::NullConditionalMemberExpression;
    const bool previousNullConditionalWrite = activeNullConditionalWrite_;
    activeNullConditionalWrite_ = nullConditionalWrite;
    if (!left.valid)
    {
        left = analyzeExpression(expression->first(), methodMemberOrdinal, scopeOrdinal, diagnostics, false, true,
                                 false, expression->tokenKind() == TokenKind::Equal);
    }
    activeNullConditionalWrite_ = previousNullConditionalWrite;
    definiteAssignmentWriteTarget_ = previousWriteTarget;
    activeUnionWriteTarget_ = previousUnionWriteTarget;
    return left.valid;
}

void ProjectMethodBodyModel::trackRequiredFieldAssignment(const ExpressionResult& left, std::size_t methodMemberOrdinal)
{
    // NS304-T09-F01: track assignments on the active constructor path. Branch joins intersect
    // this set, and only the final normal-exit intersection is published for verification.
    if (!left.assignable || !left.assignmentMemberOrdinal.has_value() || memberModel_ == nullptr ||
        *left.assignmentMemberOrdinal >= memberModel_->members().size())
    {
        return;
    }
    const ClassMemberSymbol& targetMember = memberModel_->members()[*left.assignmentMemberOrdinal];
    if (targetMember.kind != ClassMemberKind::Field || !targetMember.isRequired || targetMember.isStatic)
    {
        return;
    }
    const ClassMemberSymbol* callable = methodSymbol(methodMemberOrdinal);
    if (callable != nullptr && callable->kind == ClassMemberKind::Constructor && !callable->isStatic)
    {
        activeRequiredFieldAssignments_.insert(*left.assignmentMemberOrdinal);
    }
}

void ProjectMethodBodyModel::classifyAssignedUnion(std::optional<std::size_t>& assignedUnionStorage,
                                                   std::optional<std::size_t>& assignedUnionMember,
                                                   const ast::AstNode* expression, const ExpressionResult& left,
                                                   std::size_t methodMemberOrdinal, std::size_t scopeOrdinal) const
{
    if (expression->tokenKind() != TokenKind::Equal || expression->first() == nullptr)
    {
        return;
    }
    const ast::AstNode* storageSyntax = expression->first();
    if (storageSyntax->kind() == ast::AstNodeKind::MemberExpression)
    {
        if (left.assignmentMemberOrdinal.has_value())
        {
            assignedUnionMember = *left.assignmentMemberOrdinal;
        }
        storageSyntax = storageSyntax->first();
    }
    const std::optional<ScopeName> storage =
        storageSyntax != nullptr && storageSyntax->kind() == ast::AstNodeKind::IdentifierExpression
            ? lookupScopeName(scopeOrdinal, storageSyntax->text())
            : std::nullopt;
    if (storage.has_value() && (storage->kind == ScopeNameKind::Local || storage->kind == ScopeNameKind::Parameter))
    {
        const std::size_t storageKey =
            storage->semanticOrdinal * 2U + (storage->kind == ScopeNameKind::Parameter ? 1U : 0U);
        std::string storageTypeKey;
        if (storage->kind == ScopeNameKind::Local && storage->semanticOrdinal < locals_.size())
        {
            storageTypeKey = locals_[storage->semanticOrdinal].typeKey;
        }
        else if (storage->kind == ScopeNameKind::Parameter)
        {
            const ClassMemberSymbol* method = methodSymbol(methodMemberOrdinal);
            if (method != nullptr && storage->semanticOrdinal < method->parameters.size())
            {
                storageTypeKey = method->parameters[storage->semanticOrdinal].typeKey;
            }
        }
        if (aggregateRequiresActiveMember(storageTypeKey))
        {
            assignedUnionStorage = storageKey;
        }
    }
    if (!assignedUnionStorage.has_value() || assignedUnionMember.has_value() || expression->second() == nullptr ||
        expression->second()->kind() != ast::AstNodeKind::IdentifierExpression)
    {
        return;
    }
    const std::optional<ScopeName> source = lookupScopeName(scopeOrdinal, expression->second()->text());
    if (!source.has_value() || (source->kind != ScopeNameKind::Local && source->kind != ScopeNameKind::Parameter))
    {
        return;
    }
    const std::size_t sourceKey = source->semanticOrdinal * 2U + (source->kind == ScopeNameKind::Parameter ? 1U : 0U);
    const auto active = activeUnionMembers_.find(sourceKey);
    if (active != activeUnionMembers_.end())
    {
        assignedUnionMember = active->second;
    }
}

void ProjectMethodBodyModel::classifyArrayElementAssignmentTarget(
    bool& arrayElementMoveTarget, bool& ownedArrayElementOwnsStorage, bool& borrowedArrayElementTarget,
    const ast::AstNode* expression, const ExpressionResult& left, const std::optional<std::size_t>& raiiTargetLocal,
    std::size_t methodMemberOrdinal, std::size_t scopeOrdinal, diagnostics::DiagnosticEngine& diagnostics)
{
    const ast::AstNode* target = expression->first();
    if (raiiTargetLocal.has_value() || target == nullptr || !left.valid || !left.assignable)
    {
        return;
    }

    // EN: A writable native *p consumes ownership just like p[0]. Overloaded dereference is not a pointer store.
    // ES: Un *p nativo modificable consume propiedad igual que p[0]. Se excluye la desreferencia sobrecargada.
    const bool indexed = target->kind() == ast::AstNodeKind::IndexExpression;
    const bool dereference =
        target->kind() == ast::AstNodeKind::UnaryExpression && target->tokenKind() == lexer::TokenKind::Star;
    if ((!indexed && !dereference) || target->first() == nullptr)
    {
        return;
    }

    const ExpressionResult receiver =
        analyzeExpression(target->first(), methodMemberOrdinal, scopeOrdinal, diagnostics);
    const std::string& receiverTypeKey = receiver.typeKey;
    arrayElementMoveTarget = ProjectTypeConversion::isPointer(receiverTypeKey) ||
                             (indexed && (ProjectTypeConversion::isNativeArray(receiverTypeKey) ||
                                          ProjectMemberModel::fixedArrayElementTypeKey(receiverTypeKey).has_value()));
    bool receiverOwnsStorage = receiver.ownership == sema::OwnershipKind::Owned;
    if (!receiverOwnsStorage && receiver.assignmentMemberOrdinal.has_value() && memberModel_ != nullptr &&
        *receiver.assignmentMemberOrdinal < memberModel_->members().size())
    {
        const ClassMemberSymbol& receiverMember = memberModel_->members()[*receiver.assignmentMemberOrdinal];
        receiverOwnsStorage = receiverMember.kind == ClassMemberKind::Field && !receiverMember.isStatic &&
                              receiverMember.declaredOwnership == sema::OwnershipKind::Owned;
    }
    const bool elementOwnsSeparateStorage = isReferenceTypeKey(left.typeKey) || left.typeKey == "builtin:string";
    ownedArrayElementOwnsStorage = arrayElementMoveTarget && receiverOwnsStorage && elementOwnsSeparateStorage;
    borrowedArrayElementTarget = arrayElementMoveTarget && receiver.ownership == sema::OwnershipKind::Borrowed;
}

void ProjectMethodBodyModel::classifyOwnedFieldAssignmentTarget(
    bool& ownedFieldMoveTarget, bool& genericFieldMoveTarget, bool& ownedFieldOwnsStorage, std::string& ownedFieldName,
    const ExpressionResult& left, const std::optional<std::size_t>& raiiTargetLocal, bool arrayElementMoveTarget,
    std::size_t methodMemberOrdinal) const
{
    if (raiiTargetLocal.has_value() || arrayElementMoveTarget || !left.valid || !left.assignable ||
        !left.assignmentMemberOrdinal.has_value() || memberModel_ == nullptr ||
        *left.assignmentMemberOrdinal >= memberModel_->members().size())
    {
        return;
    }
    const ClassMemberSymbol& targetMember = memberModel_->members()[*left.assignmentMemberOrdinal];
    ownedFieldMoveTarget = targetMember.kind == ClassMemberKind::Field && !targetMember.isStatic &&
                           (targetMember.declaredOwnership == sema::OwnershipKind::Owned ||
                            memberModel_->typeIsMoveOnly(targetMember.declaredTypeKey) ||
                            isGenericValueTypeKey(targetMember.declaredTypeKey));
    genericFieldMoveTarget = targetMember.kind == ClassMemberKind::Field && !targetMember.isStatic &&
                             callableBelongsToGenericTypeSpecialization(methodMemberOrdinal);
    ownedFieldOwnsStorage = ownedFieldMoveTarget && (isReferenceTypeKey(targetMember.declaredTypeKey) ||
                                                     targetMember.declaredTypeKey == "builtin:string");
    if (ownedFieldMoveTarget)
    {
        ownedFieldName = targetMember.name;
    }
}

std::optional<std::size_t> ProjectMethodBodyModel::assignmentGetterBindingIndex(const ast::AstNode* expression,
                                                                                std::size_t methodMemberOrdinal) const
{
    const MethodCallBinding* getterCandidate = callBinding(expression->first(), methodMemberOrdinal);
    if (getterCandidate == nullptr || getterCandidate->resolution != MethodCallResolutionKind::Resolved ||
        !getterCandidate->selectedMemberOrdinal.has_value())
    {
        return std::nullopt;
    }
    const std::size_t selected = *getterCandidate->selectedMemberOrdinal;
    if (memberModel_ == nullptr || selected >= memberModel_->members().size())
    {
        return std::nullopt;
    }
    const ClassMemberSymbol& member = memberModel_->members()[selected];
    if ((!member.isPropertyAccessor && !member.isIndexerAccessor) || !member.isGetter)
    {
        return std::nullopt;
    }
    return static_cast<std::size_t>(getterCandidate - calls_.data());
}

bool ProjectMethodBodyModel::validateEventAssignment(const ast::AstNode* expression, const ExpressionResult& left,
                                                     diagnostics::DiagnosticEngine& diagnostics) const
{
    if (left.readonlyReceiver)
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidAssignmentTarget, diagnostics::DiagnosticSeverity::Error,
                           expression->range(), "readonly receiver cannot add or remove an event handler");
        return false;
    }
    if (expression->tokenKind() != TokenKind::PlusEqual && expression->tokenKind() != TokenKind::MinusEqual)
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidAssignmentTarget, diagnostics::DiagnosticSeverity::Error,
                           expression->range(), "Stage 42 events support only += and -= subscription operations");
        return false;
    }
    return memberModel_ != nullptr && *left.eventMemberOrdinal < memberModel_->members().size();
}

ProjectMethodBodyModel::ExpressionResult
ProjectMethodBodyModel::analyzeEventHandler(const ast::AstNode* expression, const ClassMemberSymbol& event,
                                            std::size_t methodMemberOrdinal, std::size_t scopeOrdinal,
                                            diagnostics::DiagnosticEngine& diagnostics)
{
    ExpressionResult right;
    if (expression->second()->kind() == ast::AstNodeKind::LambdaExpression)
    {
        right = bindLambdaToDelegate(expression->second(), event.declaredTypeKey, methodMemberOrdinal, scopeOrdinal,
                                     diagnostics);
    }
    else
    {
        right = analyzeExpression(expression->second(), methodMemberOrdinal, scopeOrdinal, diagnostics, true);
    }
    if (right.methodGroup)
    {
        right = bindMethodGroupToDelegate(expression->second(), right, event.declaredTypeKey, methodMemberOrdinal,
                                          scopeOrdinal, diagnostics);
    }
    return right;
}

void ProjectMethodBodyModel::recordEventAssignmentBinding(const ast::AstNode* expression, const ExpressionResult& left,
                                                          const ClassMemberSymbol& event,
                                                          std::size_t backingMemberOrdinal,
                                                          const ProjectImplicitConversion& conversion,
                                                          std::size_t methodMemberOrdinal, std::size_t scopeOrdinal)
{
    MethodEventBinding binding;
    binding.kind = expression->tokenKind() == TokenKind::PlusEqual ? MethodEventOperationKind::Add
                                                                   : MethodEventOperationKind::Remove;
    binding.syntax = expression;
    binding.methodMemberOrdinal = methodMemberOrdinal;
    binding.scopeOrdinal = scopeOrdinal;
    binding.eventMemberOrdinal = *left.eventMemberOrdinal;
    binding.backingMemberOrdinal = backingMemberOrdinal;
    binding.delegateTypeKey = event.declaredTypeKey;
    binding.delegateTypeOrdinal = delegateTypeOrdinalForTypeKey(event.declaredTypeKey).value_or(0);
    binding.receiverSyntax = left.receiverSyntax;
    binding.receiverTypeKey = left.receiverTypeKey;
    binding.receiverTypeOrdinal = left.receiverTypeOrdinal;
    binding.staticEvent = event.isStatic;
    binding.resultTypeKey = "builtin:void";
    binding.argumentConversions.push_back(conversion);
    // NS304-T09-F08: un event con accessors custom invoca add_/remove_ en vez de la storage.
    const std::string accessorName = (binding.kind == MethodEventOperationKind::Add ? "add_" : "remove_") + event.name;
    for (const std::size_t ordinal : memberModel_->findMembers(event.declaringTypeOrdinal, accessorName))
    {
        if (ordinal >= memberModel_->members().size())
        {
            continue;
        }
        const ClassMemberSymbol& candidate = memberModel_->members()[ordinal];
        if (candidate.kind == ClassMemberKind::Method)
        {
            binding.customAccessorMemberOrdinal = ordinal;
            break;
        }
    }
    eventBindings_.push_back(std::move(binding));
}

ProjectMethodBodyModel::ExpressionResult
ProjectMethodBodyModel::analyzeEventAssignment(const ast::AstNode* expression, const ExpressionResult& left,
                                               std::size_t methodMemberOrdinal, std::size_t scopeOrdinal,
                                               diagnostics::DiagnosticEngine& diagnostics)
{
    if (!validateEventAssignment(expression, left, diagnostics))
    {
        return {};
    }
    const ClassMemberSymbol& event = memberModel_->members()[*left.eventMemberOrdinal];
    const std::optional<std::size_t> backing = eventBackingMember(*left.eventMemberOrdinal);
    if (!backing.has_value())
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidAssignmentTarget, diagnostics::DiagnosticSeverity::Error,
                           expression->range(), "Stage 42 event is missing its compiler-generated backing storage");
        return {};
    }
    const ExpressionResult right =
        analyzeEventHandler(expression, event, methodMemberOrdinal, scopeOrdinal, diagnostics);
    if (!right.valid)
    {
        return {};
    }
    if (right.typeKey == "builtin:null")
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidConversion, diagnostics::DiagnosticSeverity::Error,
                           expression->second()->range(),
                           "Stage 42 event subscription/removal requires a non-null delegate value");
        return {};
    }
    const ProjectImplicitConversion conversion =
        classifyImplicit(right.typeKey, event.declaredTypeKey, right.integerConstant);
    if (!conversion.exists())
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidConversion, diagnostics::DiagnosticSeverity::Error,
                           expression->second()->range(),
                           "event handler type '" + right.typeKey + "' is not compatible with event delegate type '" +
                               event.declaredTypeKey + "'");
        return {};
    }
    recordEventAssignmentBinding(expression, left, event, *backing, conversion, methodMemberOrdinal, scopeOrdinal);
    ExpressionResult result;
    result.typeKey = "builtin:void";
    result.valid = true;
    return result;
}

bool ProjectMethodBodyModel::rejectUnavailableAssignmentOwner(const ast::AstNode* expression,
                                                              const std::optional<std::size_t>& raiiTargetLocal,
                                                              std::size_t scopeOrdinal,
                                                              diagnostics::DiagnosticEngine& diagnostics) const
{
    if (raiiTargetLocal.has_value() && locals_[*raiiTargetLocal].isPinned)
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidAssignmentTarget, diagnostics::DiagnosticSeverity::Error,
                           expression->first()->range(),
                           "cannot replace pinned owner '" + locals_[*raiiTargetLocal].name +
                               "'; it must remain at a stable address until lexical destruction");
        return true;
    }
    std::optional<std::size_t> ignoredReference;
    if (raiiTargetLocal && *raiiTargetLocal < locals_.size() && expression && expression->first())
    {
        const auto& owner = locals_[*raiiTargetLocal];
        const auto* initializer = owner.syntax ? owner.syntax->first() : nullptr;
        const auto conflict = conflictingMutableReference("L" + std::to_string(*raiiTargetLocal), scopeOrdinal);
        if (conflict && *conflict < locals_.size() && cppRecordTypeKey(owner.typeKey) && !owner.isStatic &&
            initializer && initializer->kind() == ast::AstNodeKind::ObjectCreationExpression &&
            initializer->children().empty() && locals_[*conflict].referencePlaceKey == "U" &&
            locals_[*conflict].scopeOrdinal == owner.scopeOrdinal &&
            locals_[*conflict].methodMemberOrdinal == owner.methodMemberOrdinal &&
            locals_[*conflict].declarationOrdinal < owner.declarationOrdinal && owner.syntax &&
            owner.syntax->range().end().offset() < expression->range().begin().offset())
        {
            const auto* caller = methodSymbol(owner.methodMemberOrdinal);
            const auto* body = caller && caller->syntax ? caller->syntax->first() : nullptr;
            if (body)
            {
                bool safe = true, found = false;
                std::vector<const ast::AstNode*> pending{body};
                std::unordered_set<const ast::AstNode*> visited;
                const auto ownerEnd = owner.syntax->range().end().offset();
                const auto assignmentBegin = expression->range().begin().offset();
                const auto assignmentEnd = expression->range().end().offset();
                while (safe && !pending.empty())
                {
                    const auto* node = pending.back();
                    pending.pop_back();
                    if (!node || !visited.insert(node).second)
                    {
                        continue;
                    }
                    if (node == expression)
                    {
                        found = true;
                    }
                    const auto kind = node->kind();
                    const auto begin = node->range().begin().offset();
                    const auto end = node->range().end().offset();
                    if ((kind == ast::AstNodeKind::WhileStatement || kind == ast::AstNodeKind::DoWhileStatement ||
                         kind == ast::AstNodeKind::ForStatement || kind == ast::AstNodeKind::ForeachStatement ||
                         kind == ast::AstNodeKind::LoopExpression) &&
                        begin <= assignmentBegin && end >= assignmentEnd)
                    {
                        safe = false;
                    }
                    if (kind == ast::AstNodeKind::LambdaExpression ||
                        kind == ast::AstNodeKind::InlineAssemblyStatement || node->auxiliaryText() == "unsafe-block")
                    {
                        safe = false;
                    }
                    if (kind == ast::AstNodeKind::IdentifierExpression && begin >= ownerEnd && begin < assignmentEnd &&
                        node != expression->first() &&
                        (node->text() == owner.name || node->text() == locals_[*conflict].name))
                    {
                        safe = false;
                    }
                    pending.push_back(node->first());
                    pending.push_back(node->second());
                    pending.push_back(node->third());
                    for (const auto* child : node->children())
                    {
                        pending.push_back(child);
                    }
                }
                if (safe && found)
                {
                    ignoredReference = conflict;
                }
            }
        }
    }
    if (raiiTargetLocal.has_value() &&
        hasActiveBorrowOfOwnerLocal(*raiiTargetLocal, scopeOrdinal, std::nullopt, ignoredReference))
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                           expression->first()->range(),
                           "cannot overwrite owner '" + locals_[*raiiTargetLocal].name +
                               "' while a borrowed local is alive");
        return true;
    }
    return false;
}

ProjectMethodBodyModel::ExpressionResult ProjectMethodBodyModel::analyzeAssignmentRight(
    const ast::AstNode* expression, const ExpressionResult& left, const std::optional<std::size_t>& raiiTargetLocal,
    const std::optional<std::size_t>& moveOnlyTargetLocal, const std::optional<std::size_t>& moveOnlyTargetParameter,
    bool arrayElementMoveTarget, bool ownedFieldMoveTarget, bool genericFieldMoveTarget, bool ownedSetterMoveTarget,
    std::size_t methodMemberOrdinal, std::size_t scopeOrdinal, diagnostics::DiagnosticEngine& diagnostics)
{
    const bool delegateTarget = isDelegateTypeKey(left.typeKey);
    // NS304-T09-F07: expone el tipo objetivo al `new()` target-typed del lado derecho.
    const std::string previousTargetTypeKey = activeTargetTypeKey_;
    const ast::AstNode* const previousTargetTypedConditional = targetTypedConditional_;
    const ast::AstNode* const previousTargetTypedSource = targetTypedSource_;
    activeTargetTypeKey_ = left.typeKey;
    targetTypedSource_ = expression->tokenKind() == TokenKind::Equal ? expression->second() : nullptr;
    targetTypedConditional_ = expression->tokenKind() == TokenKind::Equal && expression->second() != nullptr &&
                                      expression->second()->kind() == ast::AstNodeKind::ConditionalExpression
                                  ? expression->second()
                                  : nullptr;
    ExpressionResult right;
    if (delegateTarget && expression->second()->kind() == ast::AstNodeKind::LambdaExpression)
    {
        right =
            bindLambdaToDelegate(expression->second(), left.typeKey, methodMemberOrdinal, scopeOrdinal, diagnostics);
    }
    // NS1 / L-091: a braced initializer on the RHS of `=` binds against the LHS type (for namespace states,
    //     C++ records/containers, and NativeSharp aggregates).
    else if (expression->tokenKind() == TokenKind::Equal &&
             expression->second()->kind() == ast::AstNodeKind::AggregateInitializerExpression &&
             expression->second()->typeSyntax() == nullptr)
    {
        // LT1: with the state's declared pointee qualifier. / Con el calificador declarado del estado.
        const bool previousPointeeReadonly = aggregateArrayPointeeReadonly_;
        aggregateArrayPointeeReadonly_ = left.pointerPointeeReadonly;
        right = bindAggregateInitializer(expression->second(), left.typeKey, methodMemberOrdinal, scopeOrdinal,
                                         diagnostics);
        aggregateArrayPointeeReadonly_ = previousPointeeReadonly;
    }
    else
    {
        right = analyzeExpression(
            expression->second(), methodMemberOrdinal, scopeOrdinal, diagnostics, delegateTarget, false,
            raiiTargetLocal.has_value() || moveOnlyTargetLocal.has_value() || moveOnlyTargetParameter.has_value() ||
                arrayElementMoveTarget || ownedFieldMoveTarget || genericFieldMoveTarget || ownedSetterMoveTarget);
    }
    activeTargetTypeKey_ = previousTargetTypeKey;
    targetTypedConditional_ = previousTargetTypedConditional;
    targetTypedSource_ = previousTargetTypedSource;
    if (right.methodGroup && delegateTarget)
    {
        right = bindMethodGroupToDelegate(expression->second(), right, left.typeKey, methodMemberOrdinal, scopeOrdinal,
                                          diagnostics);
    }
    return right;
}

bool ProjectMethodBodyModel::rejectMoveOnlyAssignmentCopy(const ast::AstNode* expression, const ExpressionResult& left,
                                                          const ExpressionResult& right,
                                                          diagnostics::DiagnosticEngine& diagnostics) const
{
    if (expression->tokenKind() != TokenKind::Equal || !memberModel_->typeIsMoveOnly(left.typeKey) ||
        !right.addressable || expression->second()->kind() == ast::AstNodeKind::MoveExpression)
    {
        return false;
    }
    // X2-05: a non-trivial C++ record is assigned by its operator= (tryCppAssignment), which decides. / Un record
    //     C++ no trivial se asigna con su operator=, que decide.
    if (nameLookup_ != nullptr && left.typeKey.starts_with("type:"))
    {
        if (const auto ordinal = nameLookup_->typeOrdinalForIdentity(std::string_view(left.typeKey).substr(5));
            ordinal && nameLookup_->cppImportedType(*ordinal) != nullptr &&
            nameLookup_->cppImportedType(*ordinal)->origin == CppImportedTypeOrigin::CppRecord &&
            !nameLookup_->cppTrivialValueEligible(*ordinal))
        {
            return false;
        }
    }
    diagnostics.report(diagnostics::DiagnosticId::NS3020InvalidValueCategory, diagnostics::DiagnosticSeverity::Error,
                       expression->second()->range(),
                       "move-only value of type '" + left.typeKey +
                           "' cannot be copied by assignment; use move(source)");
    return true;
}

void ProjectMethodBodyModel::classifyNamedAssignmentTarget(std::optional<std::size_t>& assignmentTargetLocal,
                                                           std::optional<std::size_t>& assignmentTargetParameter,
                                                           const ast::AstNode* expression,
                                                           std::size_t scopeOrdinal) const
{
    if (expression->first() == nullptr || expression->first()->kind() != ast::AstNodeKind::IdentifierExpression)
    {
        return;
    }
    const std::optional<ScopeName> target = lookupScopeName(scopeOrdinal, expression->first()->text());
    if (target.has_value() && target->kind == ScopeNameKind::Local && target->semanticOrdinal < locals_.size())
    {
        assignmentTargetLocal = target->semanticOrdinal;
    }
    else if (target.has_value() && target->kind == ScopeNameKind::Parameter)
    {
        assignmentTargetParameter = target->semanticOrdinal;
    }
}

bool ProjectMethodBodyModel::validateAssignmentTargetStorage(const ast::AstNode* expression,
                                                             const ExpressionResult& right,
                                                             const std::optional<std::size_t>& assignmentTargetLocal,
                                                             std::size_t scopeOrdinal,
                                                             diagnostics::DiagnosticEngine& diagnostics)
{
    if (assignmentTargetLocal.has_value() && locals_[*assignmentTargetLocal].isVariableLengthArray)
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidAssignmentTarget, diagnostics::DiagnosticSeverity::Error,
                           expression->first()->range(),
                           "a variable-length array is storage, not a reassignable pointer");
        return false;
    }
    if (assignmentTargetLocal.has_value() && ProjectTypeConversion::isPointer(locals_[*assignmentTargetLocal].typeKey))
    {
        const MethodLocalSymbol& target = locals_[*assignmentTargetLocal];
        if (!language::pointerContractImplicitlyAssignable(
                pointerContract(right.pointerNullable, right.pointerPointeeReadonly, right.pointerHasProvenance,
                                right.pointerKnownAlignment, right.pointerAddressSpace),
                pointerContract(target.pointerNullable, target.pointerPointeeReadonly, target.pointerHasProvenance,
                                target.pointerKnownAlignment, target.pointerAddressSpace)))
        {
            diagnostics.report(diagnostics::DiagnosticId::InvalidConversion, diagnostics::DiagnosticSeverity::Error,
                               expression->second()->range(),
                               "assignment does not satisfy the destination pointer nullability, mutability, "
                               "provenance, alignment, or address-space contract");
            return false;
        }
        // Qualifier/provenance joins are MAY properties. Once any reachable assignment can make
        // a pointer readonly or one-past, later dereference must remain conservative.
        locals_[*assignmentTargetLocal].onePastEndPointer =
            locals_[*assignmentTargetLocal].onePastEndPointer || right.onePastEndPointer;
        // EN: PC1. The provenance of the storage joins the same way and for the same reason: once any
        //     reachable assignment can leave the pointer on storage the program only borrows -- a placement
        //     construction into storage somebody else owns -- `delete` on it must stay refused, because
        //     releasing it would free storage the object does not own. `destroy` ends such an object.
        // ES: PC1. La procedencia del almacenamiento se une igual y por lo mismo: si alguna asignacion
        //     alcanzable puede dejar el puntero sobre almacenamiento que el programa solo tiene prestado --una
        //     construccion en sitio sobre almacenamiento de otro-- `delete` debe seguir rechazado, porque
        //     liberarlo soltaria almacenamiento que el objeto no posee. `destroy` termina ese objeto.
        if (right.storageOwnership == sema::OwnershipKind::Borrowed)
        {
            locals_[*assignmentTargetLocal].storageOwnership = sema::OwnershipKind::Borrowed;
            borrowedStorages_.insert(*assignmentTargetLocal * 2U);
        }
        else
        {
            borrowedStorages_.erase(*assignmentTargetLocal * 2U);
        }
        // EN: T08-D13. A reassigned C alias joins the contract of every assigned value: its mode becomes unknown
        //     (plain volatile, as a direct access to a record of mixed modes) when they disagree or the value is not
        //     a C alias, and its alignment is the smallest one.
        // ES: T08-D13. Un alias C reasignado une el contrato de cada valor asignado: su modo pasa a desconocido
        //     (volatile simple, como el acceso directo a un record de modos mezclados) si discrepan o el valor no es
        //     alias C, y su alineacion es la menor.
        // EN: A volatile C flexible member that decays into the alias is a C alias value, as in its initializer.
        // ES: Un miembro flexible C volatile que decae en el alias es valor alias C, como en su inicializador.
        MethodLocalSymbol& alias = locals_[*assignmentTargetLocal];
        const bool cAliasValue =
            right.pointerPointeeVolatile && (right.cppVolatilePointeeContract || right.cppFlexibleArrayMember);
        if (alias.cppVolatilePointeeContract)
        {
            if (!cAliasValue || alias.cppVolatilePointeeMicrosoft != right.cppVolatilePointeeMicrosoft)
            {
                alias.cppVolatilePointeeMicrosoft.reset();
            }
            alias.cppVolatilePointeeAlignment =
                cAliasValue ? std::min(alias.cppVolatilePointeeAlignment, right.cppVolatilePointeeAlignment) : 0U;
        }
        // ES: La dirección asignada se une al origen del valor del puntero (ver
        // MethodLocalSymbol::pointerValueOrigin). EN: The assigned address joins the pointer's value
        // origin (see MethodLocalSymbol::pointerValueOrigin).
        if (!target.isReference)
        {
            joinPointerValueOrigin(locals_[*assignmentTargetLocal].pointerValueOrigin,
                                   pointerValueEscapeOriginOfExpression(expression->second(), scopeOrdinal));
        }
    }
    // LKF-097: only an address can carry the frame-owned storage out. `values[i] = values[i] + 1`
    // stores an element value, which mentions the array but holds no pointer into it.
    const std::optional<std::size_t> assignedVlaRoot =
        ProjectTypeConversion::isPointer(right.typeKey)
            ? variableArrayRootLocalOfExpression(expression->second(), scopeOrdinal)
            : std::nullopt;
    if (assignedVlaRoot.has_value() && !assignmentTargetLocal.has_value())
    {
        const std::string name =
            *assignedVlaRoot < locals_.size() ? locals_[*assignedVlaRoot].name : std::string("<variable-length-array>");
        // CS1: the NUL-terminated string copy owned by a pointer local is frame storage too.
        const bool cStringCopy = *assignedVlaRoot < locals_.size() && locals_[*assignedVlaRoot].ownsCStringCopy;
        diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                           expression->second()->range(),
                           (cStringCopy ? "pointer to the NUL-terminated string copy owned by local '" + name + "'"
                                        : "pointer into variable-length array '" + name + "'") +
                               " cannot be stored outside a local alias because the stack frame owns it");
        return false;
    }
    if (assignedVlaRoot.has_value())
    {
        locals_[*assignmentTargetLocal].variableLengthArrayRootLocalOrdinal = assignedVlaRoot;
    }
    else if (assignmentTargetLocal.has_value() && locals_[*assignmentTargetLocal].typeKey.ends_with("*"))
    {
        locals_[*assignmentTargetLocal].variableLengthArrayRootLocalOrdinal.reset();
    }
    return true;
}

bool ProjectMethodBodyModel::recordViewAssignmentRoot(const ast::AstNode* expression, std::size_t scopeOrdinal,
                                                      diagnostics::DiagnosticEngine& diagnostics)
{
    const ast::AstNode* viewAssignmentRoot = expression->first();
    while (viewAssignmentRoot != nullptr && viewAssignmentRoot->kind() == ast::AstNodeKind::IndexExpression)
    {
        viewAssignmentRoot = viewAssignmentRoot->first();
    }
    if (viewAssignmentRoot == nullptr || viewAssignmentRoot->kind() != ast::AstNodeKind::IdentifierExpression)
    {
        return true;
    }
    const std::optional<ScopeName> viewTarget = lookupScopeName(scopeOrdinal, viewAssignmentRoot->text());
    if (!viewTarget.has_value() || viewTarget->kind != ScopeNameKind::Local ||
        viewTarget->semanticOrdinal >= locals_.size() ||
        (!typeKeyIsViewLike(locals_[viewTarget->semanticOrdinal].typeKey) &&
         !tupleTypeKeyContainsView(locals_[viewTarget->semanticOrdinal].typeKey)))
    {
        return true;
    }
    MethodLocalSymbol& target = locals_[viewTarget->semanticOrdinal];
    MethodLocalSymbol sources;
    if (expression->second() != nullptr)
    {
        collectViewSourceFields(sources, expression->second(), scopeOrdinal);
        for (const std::string& field : sources.viewSourceFields)
        {
            if (field.size() <= 1 || field.front() != '@')
            {
                continue;
            }
            const std::string_view name = std::string_view(field).substr(1);
            bool found = false;
            bool incomplete = false;
            for (const ViewSourceIdentity& identity : sources.viewSourceIdentities)
            {
                if (identity.name != name)
                {
                    continue;
                }
                found = true;
                if (identity.kind == ViewSourceIdentityKind::Unknown ||
                    (identity.kind == ViewSourceIdentityKind::Local && identity.ordinal >= locals_.size()))
                {
                    incomplete = true;
                    continue;
                }
                if (identity.kind != ViewSourceIdentityKind::Local ||
                    scopeContains(locals_[identity.ordinal].scopeOrdinal, target.scopeOrdinal))
                {
                    continue;
                }
                diagnostics.report(diagnostics::DiagnosticId::InvalidAssignmentTarget,
                                   diagnostics::DiagnosticSeverity::Error, expression->range(),
                                   "view borrowed from local '" + std::string(name) +
                                       "' cannot be stored in a longer-lived local");
                return false;
            }
            if (!found || incomplete)
            {
                const auto owner = lookupScopeName(scopeOrdinal, name);
                if (!owner.has_value() || owner->kind != ScopeNameKind::Local ||
                    owner->semanticOrdinal >= locals_.size() ||
                    scopeContains(locals_[owner->semanticOrdinal].scopeOrdinal, target.scopeOrdinal))
                {
                    continue;
                }
                diagnostics.report(diagnostics::DiagnosticId::InvalidAssignmentTarget,
                                   diagnostics::DiagnosticSeverity::Error, expression->range(),
                                   "view borrowed from local '" + std::string(name) +
                                       "' cannot be stored in a longer-lived local");
                return false;
            }
        }
    }
    collectViewSourceFields(target, expression->second(), scopeOrdinal);
    if (target.isReference)
    {
        const auto mergeUnknown = [&](MethodLocalSymbol& destination, bool exactDestination)
        {
            // The caller only transfers exact roots to an exact destination.
            const std::size_t callable = scopeOrdinal < scopes_.size() ? scopes_[scopeOrdinal].methodMemberOrdinal
                                                                       : std::numeric_limits<std::size_t>::max();
            if (exactDestination && destination.methodMemberOrdinal == callable)
            {
                for (const ViewSourceIdentity& source : sources.viewSourceIdentities)
                {
                    if (source.kind == ViewSourceIdentityKind::Local && source.ordinal < locals_.size() &&
                        locals_[source.ordinal].methodMemberOrdinal == callable &&
                        std::ranges::find(destination.viewSourceIdentities, source) ==
                            destination.viewSourceIdentities.end())
                    {
                        destination.viewSourceIdentities.push_back(source);
                    }
                }
                for (const std::string& source : sources.viewSourceFields)
                {
                    if (std::ranges::find(destination.viewSourceFields, source) == destination.viewSourceFields.end())
                    {
                        destination.viewSourceFields.push_back(source);
                    }
                }
            }
            if (sources.viewUnknownOrigins.empty())
            {
                appendViewUnknownOrigin(destination.viewUnknownOrigins, {});
            }
            for (const ViewUnknownOrigin& source : sources.viewUnknownOrigins)
            {
                appendViewUnknownOrigin(destination.viewUnknownOrigins, source);
            }
        };
        const auto& origin = target.referenceEscapeOrigin;
        if (origin.kind == MethodEscapeOriginKind::CurrentFrameLocal && origin.ordinal.has_value() &&
            *origin.ordinal < locals_.size() && target.referencePlaceKey == "L" + std::to_string(*origin.ordinal))
        {
            mergeUnknown(locals_[*origin.ordinal], true);
        }
        else
        {
            const std::size_t callable = scopeOrdinal < scopes_.size() ? scopes_[scopeOrdinal].methodMemberOrdinal
                                                                       : std::numeric_limits<std::size_t>::max();
            for (std::size_t localIdx = currentCallableLocalBase_; localIdx < locals_.size(); ++localIdx)
            {
                MethodLocalSymbol& possible = locals_[localIdx];
                if (possible.methodMemberOrdinal == callable && scopeContains(possible.scopeOrdinal, scopeOrdinal) &&
                    (typeKeyIsViewLike(possible.typeKey) || tupleTypeKeyContainsView(possible.typeKey)))
                {
                    mergeUnknown(possible, false);
                }
            }
        }
    }
    const std::optional<std::string> root = viewRootLocalOfExpression(expression->second(), scopeOrdinal);
    if (!root.has_value())
    {
        return true;
    }
    bool rootFound = false;
    bool rootIncomplete = false;
    for (const ViewSourceIdentity& identity : sources.viewSourceIdentities)
    {
        if (identity.name != *root)
        {
            continue;
        }
        rootFound = true;
        if (identity.kind == ViewSourceIdentityKind::Unknown ||
            (identity.kind == ViewSourceIdentityKind::Local && identity.ordinal >= locals_.size()))
        {
            rootIncomplete = true;
        }
    }
    const auto owner = lookupScopeName(scopeOrdinal, *root);
    if ((!rootFound || rootIncomplete) && owner.has_value() && owner->kind == ScopeNameKind::Local &&
        owner->semanticOrdinal < locals_.size() &&
        !scopeContains(locals_[owner->semanticOrdinal].scopeOrdinal, target.scopeOrdinal))
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidAssignmentTarget, diagnostics::DiagnosticSeverity::Error,
                           expression->range(),
                           "view borrowed from local '" + *root + "' cannot be stored in a longer-lived local");
        return false;
    }
    if (!target.viewRootLocalName.empty() && target.viewRootLocalName != *root &&
        !tupleTypeKeyContainsView(target.typeKey))
    {
        // Permit a different owner only when every recorded origin resolves to
        // the same move-only local or by-value parameter at the view's scope.
        // Unknown or constructor-derived origins do not establish that proof.
        bool proven = !target.viewSourceFields.empty() && memberModel_ != nullptr;
        bool foundOld = false;
        bool foundNew = false;
        const ClassMemberSymbol* method =
            scopeOrdinal < scopes_.size() ? methodSymbol(scopes_[scopeOrdinal].methodMemberOrdinal) : nullptr;
        for (const std::string& field : target.viewSourceFields)
        {
            if (field.size() <= 1U || field.front() != '@')
            {
                proven = false;
                break;
            }
            const std::string_view name = std::string_view(field).substr(1U);
            const auto original = lookupScopeName(target.scopeOrdinal, name);
            const auto current = lookupScopeName(scopeOrdinal, name);
            if (!original.has_value() || !current.has_value() || original->kind != current->kind ||
                original->semanticOrdinal != current->semanticOrdinal)
            {
                proven = false;
                break;
            }
            const bool local = original->kind == ScopeNameKind::Local && original->semanticOrdinal < locals_.size() &&
                               locals_[original->semanticOrdinal].isMoveOnly;
            const bool parameter = original->kind == ScopeNameKind::Parameter && method != nullptr &&
                                   original->semanticOrdinal < method->parameters.size() &&
                                   method->parameters[original->semanticOrdinal].passKind == ParameterPassKind::Value &&
                                   memberModel_ != nullptr &&
                                   memberModel_->typeIsMoveOnly(method->parameters[original->semanticOrdinal].typeKey);
            if (!local && !parameter)
            {
                proven = false;
                break;
            }
            foundOld = foundOld || name == target.viewRootLocalName;
            foundNew = foundNew || name == *root;
        }
        if (!proven || !foundOld || !foundNew)
        {
            diagnostics.report(diagnostics::DiagnosticId::InvalidAssignmentTarget,
                               diagnostics::DiagnosticSeverity::Error, expression->range(),
                               "view reassignment has a different local owner; its lifetime cannot be proven");
            return false;
        }
    }
    if (target.viewRootLocalName.empty())
    {
        target.viewRootLocalName = *root;
    }
    return true;
}

void ProjectMethodBodyModel::appendUniqueOrdinal(std::vector<std::size_t>& values, std::size_t value)
{
    if (std::find(values.begin(), values.end(), value) == values.end())
    {
        values.push_back(value);
    }
}

bool ProjectMethodBodyModel::classifyBorrowedAssignmentDestination(
    bool& borrowedReassignment, MethodLocalBorrowBinding*& targetLocalBorrow, const ClassMemberSymbol*& enclosingMethod,
    const ast::AstNode* expression, const std::optional<std::size_t>& assignmentTargetLocal,
    const std::optional<std::size_t>& assignmentTargetParameter, std::size_t methodMemberOrdinal)
{
    enclosingMethod = methodSymbol(methodMemberOrdinal);
    if (expression->tokenKind() == TokenKind::Equal && assignmentTargetLocal.has_value() &&
        *assignmentTargetLocal < locals_.size())
    {
        MethodLocalSymbol& targetLocal = locals_[*assignmentTargetLocal];
        if (!targetLocal.isRaii && targetLocal.ownership == sema::OwnershipKind::Borrowed &&
            targetLocal.localBorrowBindingOrdinal.has_value() &&
            *targetLocal.localBorrowBindingOrdinal < localBorrowBindings_.size())
        {
            borrowedReassignment = true;
            targetLocalBorrow = &localBorrowBindings_[*targetLocal.localBorrowBindingOrdinal];
        }
    }
    const bool borrowedParameterReassignment =
        expression->tokenKind() == TokenKind::Equal && assignmentTargetParameter.has_value() &&
        enclosingMethod != nullptr && *assignmentTargetParameter < enclosingMethod->parameters.size() &&
        enclosingMethod->parameters[*assignmentTargetParameter].ownership == sema::OwnershipKind::Borrowed;
    borrowedReassignment = borrowedReassignment || borrowedParameterReassignment;
    return borrowedReassignment;
}

void ProjectMethodBodyModel::collectBorrowedAssignmentOwners(
    std::vector<std::size_t>& ownerLocals, std::vector<std::size_t>& ownerParameters, const ast::AstNode* expression,
    const ClassMemberSymbol* enclosingMethod, std::size_t methodMemberOrdinal, std::size_t scopeOrdinal) const
{
    if (expression->second() == nullptr)
    {
        return;
    }
    // EN: L-038. A borrowed result of an instance call (`last = last.children.Last().Value();`) has the owners of the
    //     local at the root of its receiver chain (analyzeBorrowedReassignment requires a borrowed result).
    // ES: L-038. Un resultado borrowed de una llamada de instancia tiene los duenos del local en la raiz de la cadena
    //     de su receptor.
    const ast::AstNode* sourceSyntax = expression->second();
    if (sourceSyntax->kind() == ast::AstNodeKind::CallExpression && sourceSyntax->first() != nullptr &&
        sourceSyntax->first()->kind() == ast::AstNodeKind::MemberExpression)
    {
        while (sourceSyntax != nullptr && (sourceSyntax->kind() == ast::AstNodeKind::CallExpression ||
                                           sourceSyntax->kind() == ast::AstNodeKind::MemberExpression))
        {
            sourceSyntax = sourceSyntax->first();
        }
    }
    if (sourceSyntax == nullptr || sourceSyntax->kind() != ast::AstNodeKind::IdentifierExpression)
    {
        return;
    }
    const std::optional<ScopeName> source = lookupScopeName(scopeOrdinal, sourceSyntax->text());
    if (source.has_value() && source->kind == ScopeNameKind::Local && source->semanticOrdinal < locals_.size())
    {
        const MethodLocalSymbol& sourceLocal = locals_[source->semanticOrdinal];
        if (sourceLocal.isRaii)
        {
            appendUniqueOrdinal(ownerLocals, source->semanticOrdinal);
        }
        else if (sourceLocal.ownership == sema::OwnershipKind::Borrowed &&
                 sourceLocal.localBorrowBindingOrdinal.has_value() &&
                 *sourceLocal.localBorrowBindingOrdinal < localBorrowBindings_.size())
        {
            const MethodLocalBorrowBinding& sourceBorrow = localBorrowBindings_[*sourceLocal.localBorrowBindingOrdinal];
            if (sourceBorrow.sourceOwnerLocalOrdinal.has_value())
            {
                appendUniqueOrdinal(ownerLocals, *sourceBorrow.sourceOwnerLocalOrdinal);
            }
            if (sourceBorrow.sourceOwnerParameterOrdinal.has_value())
            {
                appendUniqueOrdinal(ownerParameters, *sourceBorrow.sourceOwnerParameterOrdinal);
            }
            for (const std::size_t ordinal : sourceBorrow.possibleSourceOwnerLocalOrdinals)
            {
                appendUniqueOrdinal(ownerLocals, ordinal);
            }
            for (const std::size_t ordinal : sourceBorrow.possibleSourceOwnerParameterOrdinals)
            {
                appendUniqueOrdinal(ownerParameters, ordinal);
            }
        }
        return;
    }
    if (!source.has_value() || source->kind != ScopeNameKind::Parameter || enclosingMethod == nullptr ||
        source->semanticOrdinal >= enclosingMethod->parameters.size())
    {
        return;
    }
    const MethodParameterSymbol& sourceParameter = enclosingMethod->parameters[source->semanticOrdinal];
    if (sourceParameter.ownership != sema::OwnershipKind::Owned &&
        sourceParameter.ownership != sema::OwnershipKind::Borrowed)
    {
        return;
    }
    appendUniqueOrdinal(ownerParameters, source->semanticOrdinal);
    for (const MethodBorrowedParameterReassignmentBinding& prior : borrowedParameterReassignmentBindings_)
    {
        if (prior.methodMemberOrdinal != methodMemberOrdinal || prior.parameterOrdinal != source->semanticOrdinal)
        {
            continue;
        }
        for (const std::size_t ordinal : prior.possibleSourceOwnerLocalOrdinals)
        {
            appendUniqueOrdinal(ownerLocals, ordinal);
        }
        for (const std::size_t ordinal : prior.possibleSourceOwnerParameterOrdinals)
        {
            appendUniqueOrdinal(ownerParameters, ordinal);
        }
    }
}

bool ProjectMethodBodyModel::validateBorrowedAssignmentOwnerScopes(const std::vector<std::size_t>& ownerLocals,
                                                                   const ast::AstNode* expression,
                                                                   const MethodLocalBorrowBinding* targetLocalBorrow,
                                                                   std::size_t scopeOrdinal,
                                                                   diagnostics::DiagnosticEngine& diagnostics) const
{
    std::size_t destinationScope = scopeOrdinal;
    if (targetLocalBorrow != nullptr)
    {
        destinationScope = targetLocalBorrow->creationScopeOrdinal;
    }
    else
    {
        while (destinationScope < scopes_.size() && scopes_[destinationScope].parentScopeOrdinal.has_value())
        {
            destinationScope = *scopes_[destinationScope].parentScopeOrdinal;
        }
    }
    for (const std::size_t ownerLocal : ownerLocals)
    {
        if (ownerLocal < locals_.size() && scopeContains(locals_[ownerLocal].scopeOrdinal, destinationScope))
        {
            continue;
        }
        diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                           expression->second()->range(),
                           "borrowed reassignment would let the destination outlive local owner '" +
                               (ownerLocal < locals_.size() ? locals_[ownerLocal].name : std::string("<local-owner>")) +
                               "'");
        return false;
    }
    return true;
}

void ProjectMethodBodyModel::recordBorrowedAssignmentOwners(const std::vector<std::size_t>& ownerLocals,
                                                            const std::vector<std::size_t>& ownerParameters,
                                                            const ast::AstNode* expression,
                                                            MethodLocalBorrowBinding* targetLocalBorrow,
                                                            const std::optional<std::size_t>& assignmentTargetParameter,
                                                            std::size_t methodMemberOrdinal)
{
    if (targetLocalBorrow != nullptr)
    {
        for (const std::size_t ordinal : ownerLocals)
        {
            appendUniqueOrdinal(targetLocalBorrow->possibleSourceOwnerLocalOrdinals, ordinal);
        }
        for (const std::size_t ordinal : ownerParameters)
        {
            appendUniqueOrdinal(targetLocalBorrow->possibleSourceOwnerParameterOrdinals, ordinal);
        }
        return;
    }
    MethodBorrowedParameterReassignmentBinding* targetBinding = nullptr;
    for (MethodBorrowedParameterReassignmentBinding& candidate : borrowedParameterReassignmentBindings_)
    {
        if (candidate.methodMemberOrdinal == methodMemberOrdinal &&
            candidate.parameterOrdinal == *assignmentTargetParameter)
        {
            targetBinding = &candidate;
            break;
        }
    }
    if (targetBinding == nullptr)
    {
        MethodBorrowedParameterReassignmentBinding binding;
        binding.syntax = expression;
        binding.methodMemberOrdinal = methodMemberOrdinal;
        binding.parameterOrdinal = *assignmentTargetParameter;
        borrowedParameterReassignmentBindings_.push_back(std::move(binding));
        targetBinding = &borrowedParameterReassignmentBindings_.back();
    }
    for (const std::size_t ordinal : ownerLocals)
    {
        appendUniqueOrdinal(targetBinding->possibleSourceOwnerLocalOrdinals, ordinal);
    }
    for (const std::size_t ordinal : ownerParameters)
    {
        appendUniqueOrdinal(targetBinding->possibleSourceOwnerParameterOrdinals, ordinal);
    }
}

bool ProjectMethodBodyModel::analyzeBorrowedReassignment(bool& borrowedReassignment, const ast::AstNode* expression,
                                                         const ExpressionResult& left, const ExpressionResult& right,
                                                         const std::optional<std::size_t>& assignmentTargetLocal,
                                                         const std::optional<std::size_t>& assignmentTargetParameter,
                                                         std::size_t methodMemberOrdinal, std::size_t scopeOrdinal,
                                                         diagnostics::DiagnosticEngine& diagnostics)
{
    MethodLocalBorrowBinding* targetLocalBorrow = nullptr;
    const ClassMemberSymbol* enclosingMethod = nullptr;
    if (!classifyBorrowedAssignmentDestination(borrowedReassignment, targetLocalBorrow, enclosingMethod, expression,
                                               assignmentTargetLocal, assignmentTargetParameter, methodMemberOrdinal))
    {
        return true;
    }
    // Rebinding a mutable borrow to a readonly object would require a flow-sensitive
    // capability join, including loop backedges and borrowed parameters.
    if (right.readonlyBorrowedObject &&
        (!assignmentTargetLocal.has_value() || *assignmentTargetLocal >= locals_.size() ||
         !locals_[*assignmentTargetLocal].readonlyBorrowedObject))
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                           expression->second()->range(),
                           "readonly borrowed object cannot rebind a mutable borrowed destination");
        return false;
    }
    const ProjectImplicitConversion conversion = classifyImplicit(right.typeKey, left.typeKey, right.integerConstant);
    if (!conversion.exists())
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidConversion, diagnostics::DiagnosticSeverity::Error,
                           expression->range(),
                           "cannot rebind borrowed destination from '" + right.typeKey + "' to '" + left.typeKey + "'");
        return false;
    }
    std::vector<std::size_t> ownerLocals;
    std::vector<std::size_t> ownerParameters;
    const bool callSource =
        expression->second() != nullptr && expression->second()->kind() == ast::AstNodeKind::CallExpression;
    // L-038: only a borrowed call result takes its receiver's owners. / Solo un resultado borrowed toma los duenos.
    if (!callSource || right.ownership == sema::OwnershipKind::Borrowed)
    {
        collectBorrowedAssignmentOwners(ownerLocals, ownerParameters, expression, enclosingMethod, methodMemberOrdinal,
                                        scopeOrdinal);
    }
    // L-038: the owners of a call-borrowed local are frozen while it is alive (rejectUseOfCallBorrowedOwner). / Los
    //     duenos de un local prestado por una llamada quedan congelados mientras vive.
    if (callSource && targetLocalBorrow != nullptr && (!ownerLocals.empty() || !ownerParameters.empty()))
    {
        targetLocalBorrow->fromInstanceCall = true;
    }
    if (ownerLocals.empty() && ownerParameters.empty())
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                           expression->second()->range(),
                           "borrowed reassignment requires a named RAII owner, owned/borrowed parameter, "
                           "or borrowed local with tracked provenance");
        return false;
    }
    if (!validateBorrowedAssignmentOwnerScopes(ownerLocals, expression, targetLocalBorrow, scopeOrdinal, diagnostics))
    {
        return false;
    }
    recordBorrowedAssignmentOwners(ownerLocals, ownerParameters, expression, targetLocalBorrow,
                                   assignmentTargetParameter, methodMemberOrdinal);
    return true;
}

bool ProjectMethodBodyModel::rejectBorrowedAssignmentEscape(const ast::AstNode* expression,
                                                            const ExpressionResult& left, const ExpressionResult& right,
                                                            bool borrowedReassignment, std::size_t methodMemberOrdinal,
                                                            std::size_t scopeOrdinal,
                                                            diagnostics::DiagnosticEngine& diagnostics) const
{
    // A C++ record value assignment copies into an existing object; it does not
    // store the borrowed source reference in the destination field.
    if (expression != nullptr && expression->tokenKind() == TokenKind::Equal && left.valid && left.assignable &&
        right.valid && left.typeKey == right.typeKey && left.typeKey.starts_with("type:") &&
        !left.typeKey.ends_with('*') && nameLookup_ != nullptr)
    {
        const auto ordinal = nameLookup_->typeOrdinalForIdentity(std::string_view(left.typeKey).substr(5));
        const auto* imported = ordinal ? nameLookup_->cppImportedType(*ordinal) : nullptr;
        if (imported != nullptr && imported->origin == CppImportedTypeOrigin::CppRecord)
        {
            return false;
        }
    }
    const NamedTypeDeclaration* targetType = right.readonlyBorrowedObject ? namedTypeForTypeKey(left.typeKey) : nullptr;
    const bool assignmentTargetOwnable =
        isReferenceTypeKey(left.typeKey) || left.typeKey == "builtin:string" ||
        (right.readonlyBorrowedObject &&
         (ProjectTypeConversion::isNativeArray(left.typeKey) ||
          (targetType != nullptr && targetType->kind == NamedTypeDeclarationKind::Struct)));
    if (borrowedReassignment || right.ownership != sema::OwnershipKind::Borrowed || !assignmentTargetOwnable)
    {
        return false;
    }
    if (right.readonlyBorrowedObject && expression->first() != nullptr &&
        expression->first()->kind() == ast::AstNodeKind::IndexExpression)
    {
        for (const MethodCoreBinding& binding : coreBindings_)
        {
            if (binding.syntax != expression->first() || binding.methodMemberOrdinal != methodMemberOrdinal ||
                (binding.kind != MethodCoreOperationKind::ArrayElement &&
                 binding.kind != MethodCoreOperationKind::RangeArrayElement))
            {
                continue;
            }
            diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                               expression->second()->range(),
                               "readonly borrowed value cannot be stored in an array without lifetime tracking");
            return true;
        }
    }
    if (left.assignmentMemberOrdinal.has_value() && memberModel_ != nullptr &&
        *left.assignmentMemberOrdinal < memberModel_->members().size())
    {
        const ClassMemberSymbol& field = memberModel_->members()[*left.assignmentMemberOrdinal];
        diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                           expression->second()->range(),
                           "borrowed value cannot be stored in field '" + field.name +
                               "' because the field may outlive its source owner");
        return true;
    }
    if (expression->first() == nullptr || expression->first()->kind() != ast::AstNodeKind::IdentifierExpression)
    {
        return false;
    }
    const std::optional<ScopeName> target = lookupScopeName(scopeOrdinal, expression->first()->text());
    if (!target.has_value())
    {
        return false;
    }
    if (target->kind == ScopeNameKind::Local && target->semanticOrdinal < locals_.size())
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                           expression->second()->range(),
                           "borrowed value cannot be stored in unqualified local '" +
                               locals_[target->semanticOrdinal].name +
                               "'; declare a borrowed local at initialization so provenance remains checked");
        return true;
    }
    if (target->kind != ScopeNameKind::Parameter)
    {
        return false;
    }
    const ClassMemberSymbol* owner = methodSymbol(methodMemberOrdinal);
    const std::string targetName = owner != nullptr && target->semanticOrdinal < owner->parameters.size()
                                       ? owner->parameters[target->semanticOrdinal].name
                                       : expression->first()->text();
    diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                       expression->second()->range(),
                       "borrowed value cannot be assigned to parameter '" + targetName +
                           "' because replacement lifetime provenance is not tracked in Stage 50");
    return true;
}

bool ProjectMethodBodyModel::rejectOwnerCopyAssignment(const ast::AstNode* expression, bool borrowedReassignment,
                                                       bool borrowedArrayElementTarget,
                                                       const std::optional<std::size_t>& raiiTargetLocal,
                                                       std::size_t methodMemberOrdinal, std::size_t scopeOrdinal,
                                                       diagnostics::DiagnosticEngine& diagnostics) const
{
    if (borrowedReassignment || borrowedArrayElementTarget || raiiTargetLocal.has_value() ||
        expression->second() == nullptr || expression->second()->kind() != ast::AstNodeKind::IdentifierExpression)
    {
        return false;
    }
    // EN: Freeze (plan item 136): the classifier names the raii owner or the owned parameter.
    // ES: Congelamiento (elemento 136 del plan): el clasificador nombra al owner raii o al parametro owned.
    const ClassMemberSymbol* enclosing = methodSymbol(methodMemberOrdinal);
    const KnownLifeSources copied = knownLifeSourcesOfValue(expression->second(), enclosing, scopeOrdinal);
    if (copied.raiiOwner)
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                           expression->second()->range(),
                           "RAII owner '" + locals_[*copied.local].name +
                               "' cannot be copied by assignment; Stage 49 requires ownership transfer to "
                               "another RAII local with move(...)");
        return true;
    }
    if (!copied.ownedReferenceParameter)
    {
        return false;
    }
    const MethodParameterSymbol& source = enclosing->parameters[*copied.parameter];
    diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                       expression->second()->range(),
                       "cannot copy owned value '" + source.name + "' by assignment; use move(" + source.name +
                           ") to transfer ownership");
    return true;
}

bool ProjectMethodBodyModel::validateOwningStorageAssignment(const ast::AstNode* expression,
                                                             const ExpressionResult& right, bool ownedFieldOwnsStorage,
                                                             bool ownedArrayElementOwnsStorage,
                                                             const std::string& ownedFieldName,
                                                             diagnostics::DiagnosticEngine& diagnostics) const
{
    if (!ownedFieldOwnsStorage && !ownedArrayElementOwnsStorage)
    {
        return true;
    }
    const bool freshObject =
        expression->second() != nullptr && expression->second()->kind() == ast::AstNodeKind::ObjectCreationExpression;
    const bool nullValue =
        expression->second() != nullptr && expression->second()->kind() == ast::AstNodeKind::NullLiteralExpression;
    const bool ownershipTransferred = right.ownership == sema::OwnershipKind::Owned && right.ownershipTransfer;
    if (freshObject || nullValue || ownershipTransferred)
    {
        return true;
    }
    diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                       expression->second()->range(),
                       ownedFieldOwnsStorage
                           ? "assignment to owned field '" + ownedFieldName +
                                 "' requires an ownership-transfer expression such as move(owner), new T(...), "
                                 "null, or an owned-returning call"
                           : "assignment to an element of an owned array requires an ownership-transfer "
                             "expression such as move(owner), new T(...), null, or an owned-returning call");
    return false;
}

bool ProjectMethodBodyModel::validateRaiiAssignmentTarget(const ast::AstNode* expression, const ExpressionResult& right,
                                                          const std::optional<std::size_t>& raiiTargetLocal,
                                                          bool raiiStringAppend,
                                                          diagnostics::DiagnosticEngine& diagnostics) const
{
    if (!raiiTargetLocal.has_value())
    {
        return true;
    }
    // EN: LKF-103. A fresh owner -- `new T(...)`, `new T[n]`, `null` or an owned-returning call -- replaces the
    //     owner like move(source) does: the previous object is destroyed before the store, and
    //     the local is live again afterwards.
    // ES: LKF-103. Un dueno nuevo -- `new T(...)`, `new T[n]`, `null` o una llamada que retorna owned --
    //     reemplaza al dueno igual que move(source): el objeto anterior se destruye antes del
    //     store y el local queda vivo otra vez.
    const ast::AstNode* value = expression->second();
    // EN: NSC-NCSS-004: a user operator that returns an owner (`a = a + b` with `owned C operator +`) is an
    //     owned-returning call too; the result, not the call syntax, decides. move(source) keeps its own
    //     path below, which records the move.
    // ES: NSC-NCSS-004: un operador de usuario que devuelve un dueño (`a = a + b` con `owned C operator +`)
    //     también es una llamada que retorna owned; decide el resultado, no la sintaxis de llamada.
    //     move(source) conserva su ruta de abajo, que registra el movimiento.
    const bool ownedOperatorResult =
        value != nullptr &&
        (value->kind() == ast::AstNodeKind::BinaryExpression || value->kind() == ast::AstNodeKind::UnaryExpression) &&
        right.ownership == sema::OwnershipKind::Owned && right.ownershipTransfer;
    const bool freshOwner =
        expression->tokenKind() == TokenKind::Equal && value != nullptr &&
        (value->kind() == ast::AstNodeKind::ObjectCreationExpression ||
         value->kind() == ast::AstNodeKind::NewExpression || value->kind() == ast::AstNodeKind::NullLiteralExpression ||
         (value->kind() == ast::AstNodeKind::CallExpression && right.ownership == sema::OwnershipKind::Owned &&
          right.ownershipTransfer) ||
         ownedOperatorResult);
    if (freshOwner)
    {
        return true;
    }
    if (!raiiStringAppend && (expression->tokenKind() != TokenKind::Equal || expression->second() == nullptr ||
                              expression->second()->kind() != ast::AstNodeKind::MoveExpression))
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidAssignmentTarget, diagnostics::DiagnosticSeverity::Error,
                           expression->range(),
                           "RAII locals are move-only; assignment requires target = move(source), new T(...), null, "
                           "or an owned-returning call");
        return false;
    }
    const MethodMoveBinding* move = nullptr;
    for (auto iterator = moveBindings_.rbegin(); iterator != moveBindings_.rend(); ++iterator)
    {
        if (iterator->syntax != expression->second())
        {
            continue;
        }
        move = &*iterator;
        break;
    }
    if (move == nullptr || move->sourceLocalOrdinal != *raiiTargetLocal)
    {
        return true;
    }
    diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                       expression->range(), "self move-assignment of a RAII local is not allowed");
    return false;
}

bool ProjectMethodBodyModel::validateMoveOnlyAssignmentTarget(const ast::AstNode* expression,
                                                              const std::optional<std::size_t>& moveOnlyTargetLocal,
                                                              const std::optional<std::size_t>& moveOnlyTargetParameter,
                                                              diagnostics::DiagnosticEngine& diagnostics) const
{
    if (!moveOnlyTargetLocal.has_value() && !moveOnlyTargetParameter.has_value())
    {
        return true;
    }
    const MethodMoveBinding* move = nullptr;
    for (auto iterator = moveBindings_.rbegin(); iterator != moveBindings_.rend(); ++iterator)
    {
        if (iterator->syntax != expression->second())
        {
            continue;
        }
        move = &*iterator;
        break;
    }
    const bool selfMove =
        (moveOnlyTargetLocal.has_value() && move != nullptr && move->sourceLocalOrdinal == *moveOnlyTargetLocal) ||
        (moveOnlyTargetParameter.has_value() && move != nullptr &&
         move->sourceParameterOrdinal == *moveOnlyTargetParameter);
    if (selfMove)
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                           expression->range(), "self move-assignment of a move-only value is not allowed");
        return false;
    }
    if (expression->tokenKind() != TokenKind::Equal)
    {
        if ((moveOnlyTargetLocal.has_value() || moveOnlyTargetParameter.has_value()) &&
            expression->first() != nullptr && expression->first()->kind() == ast::AstNodeKind::IdentifierExpression)
        {
            return true;
        }
        diagnostics.report(diagnostics::DiagnosticId::InvalidAssignmentTarget, diagnostics::DiagnosticSeverity::Error,
                           expression->range(),
                           "move-only values support replacement with '=' but not compound assignment");
        return false;
    }
    return true;
}

const MethodCallBinding*
ProjectMethodBodyModel::assignmentSetterGetter(const std::optional<std::size_t>& getterBindingIndex) const
{
    const MethodCallBinding* getterBinding = getterBindingIndex.has_value() ? &calls_[*getterBindingIndex] : nullptr;
    if (getterBinding == nullptr || memberModel_ == nullptr || !getterBinding->selectedMemberOrdinal.has_value() ||
        *getterBinding->selectedMemberOrdinal >= memberModel_->members().size())
    {
        return getterBinding;
    }
    if (memberModel_->members()[*getterBinding->selectedMemberOrdinal].isReferenceReturn)
    {
        return nullptr;
    }
    return getterBinding;
}

bool ProjectMethodBodyModel::validatePropertySetterAssignment(const ast::AstNode* expression,
                                                              const ExpressionResult& left,
                                                              const ExpressionResult& right,
                                                              diagnostics::DiagnosticEngine& diagnostics) const
{
    if (right.ownership == sema::OwnershipKind::Borrowed)
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                           expression->second()->range(),
                           "borrowed value cannot be stored through a property/indexer setter because "
                           "retention is not proven");
        return false;
    }
    if (!left.readonlyReceiver)
    {
        return true;
    }
    diagnostics.report(diagnostics::DiagnosticId::InvalidAssignmentTarget, diagnostics::DiagnosticSeverity::Error,
                       expression->first()->range(), "readonly receiver cannot invoke a property/indexer setter");
    return false;
}

bool ProjectMethodBodyModel::collectPropertySetterCandidates(std::vector<std::size_t>& setters, std::string& setterName,
                                                             const ast::AstNode* expression,
                                                             const MethodCallBinding& getterBinding,
                                                             const ClassMemberSymbol& getter,
                                                             std::size_t methodMemberOrdinal,
                                                             diagnostics::DiagnosticEngine& diagnostics) const
{
    const ClassMemberSymbol* caller = methodSymbol(methodMemberOrdinal);
    const std::size_t accessingTypeOrdinal =
        caller != nullptr ? caller->declaringTypeOrdinal : getter.declaringTypeOrdinal;
    const std::size_t receiverTypeOrdinal = getterBinding.receiverTypeOrdinal.value_or(getter.declaringTypeOrdinal);
    const std::size_t protectedReceiverType = getterBinding.baseReceiver ? accessingTypeOrdinal : receiverTypeOrdinal;
    setterName = getter.isPropertyAccessor ? "set_" + getter.associatedName : "set_Item";
    setters = stage38AccessorCandidates(receiverTypeOrdinal, setterName, getter.isPropertyAccessor, false,
                                        getter.isStatic, accessingTypeOrdinal, protectedReceiverType);
    if (setters.empty())
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidAssignmentTarget, diagnostics::DiagnosticSeverity::Error,
                           expression->first()->range(), "Stage 38 property/indexer has no accessible setter");
        return false;
    }
    for (const std::size_t setterOrdinal : setters)
    {
        const ClassMemberSymbol* setterSymbol = methodSymbol(setterOrdinal);
        if (setterSymbol == nullptr || !setterSymbol->isInit)
        {
            continue;
        }
        if (caller == nullptr || caller->kind != ClassMemberKind::Constructor)
        {
            diagnostics.report(diagnostics::DiagnosticId::InvalidAssignmentTarget,
                               diagnostics::DiagnosticSeverity::Error, expression->first()->range(),
                               "init accessor can only be assigned during construction (in a constructor)");
            return false;
        }
        break;
    }
    return true;
}

void ProjectMethodBodyModel::appendRecordedSetterExpression(std::vector<ExpressionResult>& setterArguments,
                                                            const ast::AstNode* syntax,
                                                            std::size_t methodMemberOrdinal) const
{
    ExpressionResult value;
    const MethodExpressionTypeBinding* binding = expressionTypeBinding(syntax, methodMemberOrdinal);
    if (binding != nullptr)
    {
        value.typeKey = binding->typeKey;
        value.integerConstant = binding->integerConstant;
        value.valid = !isErrorType(value.typeKey);
    }
    setterArguments.push_back(std::move(value));
}

void ProjectMethodBodyModel::collectPropertySetterArguments(std::vector<ExpressionResult>& setterArguments,
                                                            const ast::AstNode* expression,
                                                            const ClassMemberSymbol& getter,
                                                            std::size_t methodMemberOrdinal) const
{
    if (!getter.isIndexerAccessor || expression->first()->kind() != ast::AstNodeKind::IndexExpression)
    {
        return;
    }
    const ast::AstNode* indexExpression = expression->first();
    if (!indexExpression->children().empty())
    {
        for (const ast::AstNode* index : indexExpression->children())
        {
            appendRecordedSetterExpression(setterArguments, index, methodMemberOrdinal);
        }
    }
    else if (indexExpression->second() != nullptr)
    {
        appendRecordedSetterExpression(setterArguments, indexExpression->second(), methodMemberOrdinal);
    }
}

bool ProjectMethodBodyModel::validatePropertySetterReevaluation(const ast::AstNode* expression,
                                                                const MethodCallBinding& getterBinding,
                                                                const ClassMemberSymbol& getter,
                                                                std::size_t scopeOrdinal,
                                                                diagnostics::DiagnosticEngine& diagnostics) const
{
    const ast::AstNode* offender = nullptr;
    bool reevaluable = isAccessorDestinationReevaluable(getterBinding.receiverSyntax, scopeOrdinal, offender);
    if (reevaluable && getter.isIndexerAccessor && expression->first()->kind() == ast::AstNodeKind::IndexExpression)
    {
        const ast::AstNode* indexExpression = expression->first();
        if (!indexExpression->children().empty())
        {
            for (const ast::AstNode* index : indexExpression->children())
            {
                reevaluable = reevaluable && isAccessorDestinationReevaluable(index, scopeOrdinal, offender);
            }
        }
        else
        {
            reevaluable = isAccessorDestinationReevaluable(indexExpression->second(), scopeOrdinal, offender);
        }
    }
    if (reevaluable)
    {
        return true;
    }
    diagnostics.report(diagnostics::DiagnosticId::InvalidAssignmentTarget, diagnostics::DiagnosticSeverity::Error,
                       offender != nullptr ? offender->range() : expression->first()->range(),
                       "compound assignment to a property/indexer evaluates its receiver and index "
                       "arguments once for the getter and once for the setter, so each has to be a "
                       "local, a parameter, `this` or a constant expression; assign this one to a "
                       "local first and use that local");
    return false;
}

bool ProjectMethodBodyModel::preparePropertySetterValue(ExpressionResult& setterValue, const ast::AstNode* expression,
                                                        const ExpressionResult& left, const ExpressionResult& right,
                                                        const MethodCallBinding& getterBinding,
                                                        const ClassMemberSymbol& getter, std::size_t scopeOrdinal,
                                                        diagnostics::DiagnosticEngine& diagnostics) const
{
    if (expression->tokenKind() == TokenKind::Equal)
    {
        return true;
    }
    const TokenKind baseOperator = lexer::compoundAssignmentBaseOperator(expression->tokenKind());
    if (baseOperator == TokenKind::Invalid)
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidAssignmentTarget, diagnostics::DiagnosticSeverity::Error,
                           expression->range(), "unsupported compound assignment operator on a property/indexer");
        return false;
    }
    if (!validatePropertySetterReevaluation(expression, getterBinding, getter, scopeOrdinal, diagnostics))
    {
        return false;
    }
    const bool sameEnumBitwise =
        isEnumTypeKey(left.typeKey) && left.typeKey == right.typeKey &&
        (baseOperator == TokenKind::Amp || baseOperator == TokenKind::Pipe || baseOperator == TokenKind::Caret);
    const bool shiftAssignment = isShift(baseOperator) && ProjectTypeConversion::isIntegral(left.typeKey) &&
                                 ProjectTypeConversion::isIntegral(right.typeKey) && left.typeKey != "builtin:bool" &&
                                 right.typeKey != "builtin:bool";
    const bool sameBoolBitwise =
        left.typeKey == "builtin:bool" && right.typeKey == "builtin:bool" &&
        (baseOperator == TokenKind::Amp || baseOperator == TokenKind::Pipe || baseOperator == TokenKind::Caret);
    const std::optional<std::string> common =
        sameEnumBitwise || sameBoolBitwise || shiftAssignment
            ? std::optional<std::string>(left.typeKey)
            : ProjectTypeConversion::commonNumericType(left.typeKey, right.typeKey, left.integerConstant,
                                                       right.integerConstant);
    if (!common.has_value())
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                           expression->range(),
                           "compound assignment to a property/indexer requires compatible numeric operands");
        return false;
    }
    const ProjectImplicitConversion narrowing = classifyImplicit(right.typeKey, left.typeKey, right.integerConstant);
    if (!shiftAssignment && !narrowing.exists())
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidConversion, diagnostics::DiagnosticSeverity::Error,
                           expression->second()->range(),
                           "compound assignment cannot implicitly convert its right-hand side from '" + right.typeKey +
                               "' to '" + left.typeKey + "'; write the read-modify-write with an explicit cast");
        return false;
    }
    ExpressionResult stored;
    stored.typeKey = left.typeKey;
    stored.valid = true;
    setterValue = std::move(stored);
    return true;
}

ProjectMethodBodyModel::ExpressionResult ProjectMethodBodyModel::analyzePropertySetterAssignment(
    const ast::AstNode* expression, const ExpressionResult& left, const ExpressionResult& right,
    const MethodCallBinding& getterBinding, std::size_t methodMemberOrdinal, std::size_t scopeOrdinal,
    diagnostics::DiagnosticEngine& diagnostics)
{
    if (!validatePropertySetterAssignment(expression, left, right, diagnostics))
    {
        return {};
    }
    const ClassMemberSymbol& getter = memberModel_->members()[*getterBinding.selectedMemberOrdinal];
    std::vector<std::size_t> setters;
    std::string setterName;
    if (!collectPropertySetterCandidates(setters, setterName, expression, getterBinding, getter, methodMemberOrdinal,
                                         diagnostics))
    {
        return {};
    }
    std::vector<ExpressionResult> setterArguments;
    collectPropertySetterArguments(setterArguments, expression, getter, methodMemberOrdinal);
    ExpressionResult setterValue = right;
    if (!preparePropertySetterValue(setterValue, expression, left, right, getterBinding, getter, scopeOrdinal,
                                    diagnostics))
    {
        return {};
    }
    setterArguments.push_back(setterValue);
    ExpressionResult setterResult = resolveSyntheticCall(
        expression, methodMemberOrdinal, scopeOrdinal, setterName, std::move(setters), setterArguments,
        getterBinding.receiverSyntax, getterBinding.receiverTypeKey, getterBinding.receiverTypeOrdinal,
        getterBinding.baseReceiver, getterBinding.interfaceCall, diagnostics);
    if (!setterResult.valid && setterResult.typeKey != "builtin:void")
    {
        return {};
    }
    ExpressionResult assignmentResult = left;
    assignmentResult.assignable = false;
    assignmentResult.valid = true;
    invalidateAssignedStorage(expression->first(), scopeOrdinal);
    return assignmentResult;
}

std::optional<ProjectMethodBodyModel::ExpressionResult>
ProjectMethodBodyModel::analyzeExtensionPropertyAssignment(const ast::AstNode* expression, const ExpressionResult& left,
                                                           std::size_t methodMemberOrdinal, std::size_t scopeOrdinal,
                                                           diagnostics::DiagnosticEngine& diagnostics)
{
    if (expression->tokenKind() != TokenKind::Equal || namespaceFunctionModel_ == nullptr ||
        expression->first() == nullptr || expression->first()->kind() != ast::AstNodeKind::MemberExpression)
    {
        return std::nullopt;
    }
    const NamespaceFunctionReferenceBinding* extension = namespaceFunctionModel_->extensionBinding(expression->first());
    if (extension == nullptr || extension->candidateFunctionOrdinals.empty())
    {
        return std::nullopt;
    }
    const std::size_t getterOrdinal = extension->candidateFunctionOrdinals.front();
    if (getterOrdinal >= namespaceCallableAdapters().size() ||
        namespaceCallableAdapters()[getterOrdinal].parameters.size() != 1U)
    {
        return std::nullopt;
    }
    std::string extensionNamespace;
    if (getterOrdinal < namespaceFunctionModel_->functions().size())
    {
        extensionNamespace = namespaceFunctionModel_->functions()[getterOrdinal].namespaceName;
    }
    const std::span<const std::size_t> setterOrdinals = namespaceFunctionModel_->findFunctions(
        extension->projectOrdinal, extensionNamespace, "set_" + extension->writtenName);
    if (setterOrdinals.empty())
    {
        return std::nullopt;
    }
    NamespaceFunctionReferenceBinding setterReference;
    setterReference.calleeSyntax = expression->first();
    setterReference.projectOrdinal = extension->projectOrdinal;
    setterReference.fileId = extension->fileId;
    setterReference.lexicalNamespace = extensionNamespace;
    setterReference.writtenName = "set_" + extension->writtenName;
    setterReference.qualified = false;
    setterReference.extension = true;
    setterReference.receiverSyntax = extension->receiverSyntax;
    setterReference.candidateFunctionOrdinals.assign(setterOrdinals.begin(), setterOrdinals.end());
    ExpressionResult receiver =
        analyzeExpression(expression->first()->first(), methodMemberOrdinal, scopeOrdinal, diagnostics);
    receiver.receiverTypeKey = receiver.typeKey;
    if (!receiver.valid)
    {
        return std::nullopt;
    }
    ExpressionResult setterResult = analyzeNamespaceFunctionCall(
        expression, setterReference, methodMemberOrdinal, scopeOrdinal, diagnostics, &receiver, expression->second());
    if (!setterResult.valid && setterResult.typeKey != "builtin:void")
    {
        return ExpressionResult{};
    }
    ExpressionResult assignmentResult = left;
    assignmentResult.assignable = false;
    assignmentResult.valid = true;
    invalidateAssignedStorage(expression->first(), scopeOrdinal);
    return assignmentResult;
}

ProjectMethodBodyModel::ExpressionResult ProjectMethodBodyModel::analyzeNullConditionalIndexAssignment(
    const ast::AstNode* expression, const ExpressionResult& left, const ExpressionResult& right,
    bool ownedArrayElementOwnsStorage, diagnostics::DiagnosticEngine& diagnostics) const
{
    const ProjectImplicitConversion conversion = classifyImplicit(right.typeKey, left.typeKey, right.integerConstant);
    if (!conversion.exists())
    {
        diagnostics.report(
            diagnostics::DiagnosticId::InvalidConversion, diagnostics::DiagnosticSeverity::Error, expression->range(),
            "cannot implicitly convert assignment RHS from '" + right.typeKey + "' to '" + left.typeKey + "'");
        return {};
    }
    // EN: LKF-444: the null-conditional store writes the slot directly. An ordinary assignment to an
    //     element or field that owns its value releases the previous value first; this path did not,
    //     so `a?[0] = new P()` twice on an owned array leaked the first object.
    // ES: LKF-444: el store condicional nulo escribe la ranura directamente. Una asignación ordinaria a
    //     un elemento o campo que posee su valor libera antes el valor anterior; esta ruta no lo hacía,
    //     así que `a?[0] = new P()` dos veces sobre un arreglo owned perdía el primer objeto.
    if (ownedArrayElementOwnsStorage && left.typeKey != "builtin:string" && typeKeyIsOwnable(left.typeKey))
    {
        diagnostics.report(
            diagnostics::DiagnosticId::InvalidAssignmentTarget, diagnostics::DiagnosticSeverity::Error,
            expression->range(),
            "a null-conditional assignment cannot replace an element or field that owns its value, because "
            "the previous value would not be released; test the receiver for null and assign directly");
        return {};
    }
    ExpressionResult assignmentResult = right;
    assignmentResult.ownsStorageDestination = ownedArrayElementOwnsStorage;
    assignmentResult.assignable = false;
    assignmentResult.valid = true;
    return assignmentResult;
}

ProjectMethodBodyModel::ExpressionResult ProjectMethodBodyModel::analyzeNullConditionalCompoundAssignment(
    const ast::AstNode* expression, const ExpressionResult& left, const ExpressionResult& right,
    bool ownedFieldOwnsStorage, diagnostics::DiagnosticEngine& diagnostics) const
{
    const TokenKind compoundBase = lexer::compoundAssignmentBaseOperator(expression->tokenKind());
    if (compoundBase == TokenKind::Invalid)
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidAssignmentTarget, diagnostics::DiagnosticSeverity::Error,
                           expression->range(),
                           "unsupported compound assignment operator on a null-conditional target");
        return {};
    }
    if (compoundBase == TokenKind::Plus && left.typeKey == "builtin:string" &&
        (right.typeKey == "builtin:string" || right.typeKey == "string-literal"))
    {
        ExpressionResult assignmentResult = left;
        assignmentResult.typeKey = "builtin:string";
        assignmentResult.ownsStorageDestination = ownedFieldOwnsStorage;
        assignmentResult.assignable = false;
        assignmentResult.valid = true;
        return assignmentResult;
    }
    const std::optional<std::string> common = ProjectTypeConversion::commonNumericType(
        left.typeKey, right.typeKey, left.integerConstant, right.integerConstant);
    if (!common.has_value())
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                           expression->range(),
                           "null-conditional compound assignment requires compatible numeric operands");
        return {};
    }
    const ProjectImplicitConversion narrowing = classifyImplicit(right.typeKey, left.typeKey, right.integerConstant);
    if (!narrowing.exists())
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidConversion, diagnostics::DiagnosticSeverity::Error,
                           expression->range(),
                           "null-conditional compound assignment cannot implicitly convert its right-hand "
                           "side from '" +
                               right.typeKey + "' to '" + left.typeKey + "'");
        return {};
    }
    ExpressionResult assignmentResult = left;
    assignmentResult.ownsStorageDestination = ownedFieldOwnsStorage;
    assignmentResult.assignable = false;
    assignmentResult.valid = true;
    return assignmentResult;
}

bool ProjectMethodBodyModel::validatePlainAssignmentConversion(const ast::AstNode* expression,
                                                               const ExpressionResult& left,
                                                               const ExpressionResult& right,
                                                               diagnostics::DiagnosticEngine& diagnostics) const
{
    const ProjectImplicitConversion conversion = classifyImportedFlexibleConversion(right, left.typeKey);
    if (right.readonlyBorrowedObject && conversion.userDefinedMemberOrdinal.has_value())
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidConversion, diagnostics::DiagnosticSeverity::Error,
                           expression->second()->range(),
                           "readonly borrowed object cannot invoke an unchecked implicit conversion");
        return false;
    }
    // EN: L-078. A string literal assigned to a `const char*` place (`appInfo.pApplicationName = "Hello Triangle";`
    //     with VkApplicationInfo's `const char* pApplicationName`) points at its static NUL-terminated bytes, as an
    //     argument does (L-063); a place that may write through the pointer does not receive it.
    // ES: L-078. Un literal asignado a un lugar `const char*` apunta a sus bytes estaticos con NUL, como un
    //     argumento; un lugar que puede escribir por el puntero no lo recibe.
    if (!conversion.exists() && right.typeKey == "string-literal" && left.pointerPointeeReadonly &&
        (left.typeKey == "builtin:sbyte*" || left.typeKey == "builtin:byte*" || left.typeKey == "builtin:char*"))
    {
        return true;
    }
    // CS1: only the declaration of a pointer local makes the NUL-terminated copy of a runtime string, so the copy
    //     lives exactly as long as that local; an assignment has no storage of its own for a copy.
    if (!conversion.exists() && right.typeKey == "builtin:string" &&
        (left.typeKey == "builtin:sbyte*" || left.typeKey == "builtin:byte*" || left.typeKey == "builtin:char*"))
    {
        diagnostics.report(
            diagnostics::DiagnosticId::InvalidConversion, diagnostics::DiagnosticSeverity::Error, expression->range(),
            "a runtime string cannot be assigned to a C character pointer: its NUL-terminated copy is made only "
            "where a read-only pointer local is declared from it ('sbyte const* p = text;'), which then owns it");
        return false;
    }
    if (!conversion.exists())
    {
        diagnostics.report(
            diagnostics::DiagnosticId::InvalidConversion, diagnostics::DiagnosticSeverity::Error, expression->range(),
            "cannot implicitly convert assignment RHS from '" + right.typeKey + "' to '" + left.typeKey + "'");
        return false;
    }
    if (ProjectTypeConversion::isPointer(left.typeKey) && right.pointerPointeeVolatile && !left.pointerPointeeVolatile)
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidConversion, diagnostics::DiagnosticSeverity::Error,
                           expression->second()->range(),
                           "assignment would discard pointer pointee volatile qualification");
        return false;
    }
    // EN: T19-002. A pointer to C atomic storage and an ordinary pointer do not convert into each other, as in C.
    // ES: T19-002. Un puntero a almacenamiento C atomico y un puntero ordinario no se convierten entre si, como en C.
    if (ProjectTypeConversion::isPointer(left.typeKey) && left.typeKey != "builtin:void*" &&
        right.typeKey != "builtin:null" &&
        (right.cppPointerPointeeAtomic != left.cppPointerPointeeAtomic ||
         right.cppAtomicPointeeHoldsVolatile != left.cppAtomicPointeeHoldsVolatile))
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidConversion, diagnostics::DiagnosticSeverity::Error,
                           expression->second()->range(),
                           right.cppPointerPointeeAtomic
                               ? "assignment would discard pointer pointee atomic qualification"
                               : "assignment would add pointer pointee atomic qualification");
        return false;
    }
    if (method_body_detail::addsNestedPointeeConst(right.typeKey, right.pointerPointeeReadonly, left.typeKey,
                                                   left.pointerPointeeReadonly))
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidConversion, diagnostics::DiagnosticSeverity::Error,
                           expression->second()->range(),
                           std::string("assignment: ") + method_body_detail::kNestedPointeeConstMessage);
        return false;
    }
    if (const char* error = method_body_detail::nestedPointerQualificationError(
            right.typeKey, right.pointerLevelQualifiers, right.pointerPointeeReadonly, right.pointerPointeeVolatile,
            left.typeKey, left.pointerLevelQualifiers, left.pointerPointeeReadonly, left.pointerPointeeVolatile))
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidConversion, diagnostics::DiagnosticSeverity::Error,
                           expression->second()->range(), std::string("assignment: ") + error);
        return false;
    }
    if (!ProjectTypeConversion::isPointer(left.typeKey) ||
        language::pointerContractImplicitlyAssignable(
            pointerContract(right.pointerNullable, right.pointerPointeeReadonly, right.pointerHasProvenance,
                            right.pointerKnownAlignment, right.pointerAddressSpace),
            pointerContract(left.pointerNullable, left.pointerPointeeReadonly, left.pointerHasProvenance,
                            left.pointerKnownAlignment, left.pointerAddressSpace)))
    {
        return true;
    }
    diagnostics.report(diagnostics::DiagnosticId::InvalidConversion, diagnostics::DiagnosticSeverity::Error,
                       expression->second()->range(),
                       "assignment does not satisfy the destination pointer nullability, mutability, provenance, "
                       "alignment, or address-space contract");
    return false;
}

void ProjectMethodBodyModel::updatePlainAssignmentState(
    const ast::AstNode* expression, const ExpressionResult& right, const std::optional<std::size_t>& raiiTargetLocal,
    const std::optional<std::size_t>& assignmentTargetLocal, const std::optional<std::size_t>& moveOnlyTargetLocal,
    const std::optional<std::size_t>& moveOnlyTargetParameter, const std::optional<std::size_t>& assignedUnionStorage,
    const std::optional<std::size_t>& assignedUnionMember, std::size_t methodMemberOrdinal, std::size_t scopeOrdinal)
{
    if (raiiTargetLocal.has_value())
    {
        movedRaiiLocals_.erase(*raiiTargetLocal);
        maybeMovedRaiiLocals_.erase(*raiiTargetLocal);
    }
    if (assignmentTargetLocal.has_value())
    {
        MethodLocalSymbol& targetLocal = locals_[*assignmentTargetLocal];
        assignFnOnceEnvironments(*assignmentTargetLocal, expression->second(), scopeOrdinal,
                                 right.callableTrait == language::CallableTrait::FnOnce);
        targetLocal.callableTrait = right.callableTrait;
        invokedFnOnceLocals_.erase(*assignmentTargetLocal);
        maybeInvokedFnOnceLocals_.erase(*assignmentTargetLocal);
    }
    if (moveOnlyTargetLocal.has_value())
    {
        movedRaiiLocals_.erase(*moveOnlyTargetLocal);
        maybeMovedRaiiLocals_.erase(*moveOnlyTargetLocal);
    }
    if (moveOnlyTargetParameter.has_value())
    {
        movedOwnedParameters_.erase(*moveOnlyTargetParameter);
        maybeMovedOwnedParameters_.erase(*moveOnlyTargetParameter);
    }
    if (const std::optional<std::string> assignedPlace = partialMovePlaceKey(expression->first(), scopeOrdinal))
    {
        reinitializePartialPlace(*assignedPlace);
    }
    if (assignedUnionStorage.has_value())
    {
        if (assignedUnionMember.has_value())
        {
            activeUnionMembers_[*assignedUnionStorage] = *assignedUnionMember;
        }
        else
        {
            activeUnionMembers_.erase(*assignedUnionStorage);
        }
    }
    // Observe this direct deconstruction-to-output form only. Unknown is retained:
    // aliases, calls and other effects have not been modeled, and this observation
    // must not influence escape checks or binary metadata.
    if (expression->first() != nullptr && expression->second() != nullptr &&
        expression->first()->kind() == ast::AstNodeKind::IdentifierExpression &&
        expression->second()->kind() == ast::AstNodeKind::IdentifierExpression)
    {
        const auto destination = lookupScopeName(scopeOrdinal, expression->first()->text());
        const auto source = lookupScopeName(scopeOrdinal, expression->second()->text());
        const ClassMemberSymbol* method = methodSymbol(methodMemberOrdinal);
        if (method != nullptr && destination.has_value() && source.has_value() &&
            destination->kind == ScopeNameKind::Parameter && source->kind == ScopeNameKind::Local &&
            destination->semanticOrdinal < method->parameters.size() && source->semanticOrdinal < locals_.size() &&
            locals_[source->semanticOrdinal].prototypeTupleViewParameter.has_value())
        {
            const auto pass = method->parameters[destination->semanticOrdinal].passKind;
            if (pass == ParameterPassKind::Ref || pass == ParameterPassKind::Out)
            {
                view_provenance_prototype::Graph graph(method->parameters.size());
                const auto input = graph.parameter(*locals_[source->semanticOrdinal].prototypeTupleViewParameter);
                if (input.has_value())
                {
                    const auto element = graph.local();
                    graph.transfer(*input, element);
                    graph.output(element, {view_provenance_prototype::SinkKind::Output, destination->semanticOrdinal});
                    const auto partial = graph.finish(false);
                    for (const auto& edge : partial.edges)
                    {
                        prototypeViewOutputEdges_.push_back(
                            {methodMemberOrdinal, edge.sourceParameter, edge.sink.ordinal});
                    }
                }
            }
        }
    }
    // Preserve the direct relationship between a class-reference parameter and
    // an array-parameter slot. This is a may-write summary, not a lifetime
    // decision: aliases, calls and control flow are handled by a later phase.
    const ast::AstNode* destination = expression->first();
    const ast::AstNode* source = expression->second();
    const ClassMemberSymbol* callable = methodSymbol(methodMemberOrdinal);
    if (arrayReferenceReplaySource_ != nullptr)
    {
        arrayReferenceFlow_.deadPathWitnesses.clear();
    }
    bool reboundArrayAlias = false;
    if (arrayReferenceReplaySource_ != nullptr && assignmentTargetLocal.has_value() &&
        arrayReferenceFlow_.arrayForLocal(*assignmentTargetLocal).has_value())
    {
        arrayReferenceFlow_.markUnknown();
        // EN: The local now names another array: it no longer reads the slots it used to alias.
        // ES: El local ahora nombra otro arreglo: ya no lee las ranuras de las que era alias.
        //     A root that still has aliases keeps its identity for them.
        //     Una raiz que todavia tiene alias conserva su identidad para ellos.
        if (arrayReferenceFlow_.arrayAliases.erase(*assignmentTargetLocal) == 0 &&
            std::ranges::none_of(arrayReferenceFlow_.arrayAliases,
                                 [&](const auto& alias)
                                 {
                                     return alias.second == *assignmentTargetLocal;
                                 }))
        {
            arrayReferenceFlow_.arrays.erase(*assignmentTargetLocal);
        }
        // EN: `alias = other` with `other` a tracked local array rebinds the alias to that array (doc 08).
        // ES: `alias = other` con `other` un arreglo local rastreado reasocia el alias a ese arreglo (doc 08).
        if (expression->tokenKind() == lexer::TokenKind::Equal && source != nullptr &&
            source->kind() == ast::AstNodeKind::IdentifierExpression &&
            !arrayReferenceFlow_.arrays.contains(*assignmentTargetLocal))
        {
            if (const auto name = lookupScopeName(scopeOrdinal, source->text());
                name.has_value() && name->kind == ScopeNameKind::Local && name->semanticOrdinal < locals_.size() &&
                *assignmentTargetLocal < locals_.size() &&
                locals_[name->semanticOrdinal].typeKey == locals_[*assignmentTargetLocal].typeKey)
            {
                if (const auto root = arrayReferenceFlow_.arrayForLocal(name->semanticOrdinal))
                {
                    arrayReferenceFlow_.arrayAliases[*assignmentTargetLocal] = *root;
                    reboundArrayAlias = true;
                }
            }
        }
    }
    // EN: A field write through an adopting owner may replace what it adopted.
    // ES: Una escritura de campo a traves de un dueno adoptante puede reemplazar lo que adopto.
    if (arrayReferenceReplaySource_ != nullptr && destination != nullptr &&
        destination->kind() == ast::AstNodeKind::MemberExpression && destination->first() != nullptr &&
        destination->first()->kind() == ast::AstNodeKind::IdentifierExpression)
    {
        const auto holder = lookupScopeName(scopeOrdinal, destination->first()->text());
        if (holder.has_value() && holder->kind == ScopeNameKind::Local)
        {
            arrayReferenceFlow_.releaseAdopted(holder->semanticOrdinal);
        }
    }
    if (arrayReferenceReplaySource_ != nullptr && destination != nullptr &&
        destination->kind() == ast::AstNodeKind::IndexExpression)
    {
        const ast::AstNode* base = destination->first();
        const auto array = base != nullptr && base->kind() == ast::AstNodeKind::IdentifierExpression
                               ? lookupScopeName(scopeOrdinal, base->text())
                               : std::optional<ScopeName>{};
        const auto root = array && array->kind == ScopeNameKind::Local
                              ? arrayReferenceFlow_.arrayForLocal(array->semanticOrdinal)
                              : std::nullopt;
        // EN: What the stored reference may name (doc 20). A borrowed alias of a tracked owner or an element
        //     copied from a tracked array names tracked objects; an unmodelled value may name any of them.
        //     The life rule must see them in the element; before, the slot was simply forgotten and a later
        //     use after the owner's destruction was accepted.
        // ES: Lo que puede nombrar la referencia guardada (doc 20). Un alias prestado de un dueno rastreado o
        //     un elemento copiado de un arreglo rastreado nombran objetos rastreados; un valor no modelado
        //     puede nombrar cualquiera de ellos. La regla de vida debe verlos en el elemento; antes la ranura
        //     simplemente se olvidaba y se aceptaba un uso posterior a la destruccion del dueno.
        const ArrayReferenceValueObjects stored =
            expression->tokenKind() == lexer::TokenKind::Equal && source != nullptr && isReferenceTypeKey(right.typeKey)
                ? arrayReferenceValueObjects(source, scopeOrdinal, methodMemberOrdinal)
                : ArrayReferenceValueObjects{};
        if (!root)
        {
            arrayReferenceFlow_.markUnknown();
            // EN: An untracked array (a parameter, a nested element, a field) is read through the unknown
            //     receiver, whose candidates are the route-exposed objects.
            // ES: Un arreglo no rastreado (un parametro, un elemento anidado, un campo) se lee mediante el
            //     receptor desconocido, cuyos candidatos son los objetos expuestos por ruta.
            arrayReferenceFlow_.routeExposed.insert(stored.objects.begin(), stored.objects.end());
            arrayReferenceFlow_.exposedObjects.insert(stored.objects.begin(), stored.objects.end());
        }
        else
        {
            const ast::AstNode* index = destination->children().size() == 1
                                            ? destination->children().front()
                                            : (destination->children().empty() ? destination->second() : nullptr);
            const auto constant = index != nullptr ? storageIntegerConstant(index, scopeOrdinal, methodMemberOrdinal)
                                                   : std::optional<std::int64_t>{};
            if (!constant.has_value())
            {
                arrayReferenceFlow_.unknownArrays.insert(*root);
                if (!stored.objects.empty())
                {
                    arrayReferenceFlow_.writeMaybe({*root, std::nullopt}, stored.objects);
                }
            }
            else
            {
                const ArrayReferenceSlot slot{*root, constant};
                if (stored.objects.empty())
                {
                    arrayReferenceFlow_.slots.erase(slot);
                    arrayReferenceFlow_.maybeAbsentSlots.insert(slot);
                }
                else if (stored.exact)
                {
                    arrayReferenceFlow_.write(slot, stored.objects);
                }
                else
                {
                    // EN: The element may also hold an untracked object: never a proven destruction.
                    // ES: El elemento tambien puede guardar un objeto no rastreado: nunca una destruccion
                    //     demostrada.
                    arrayReferenceFlow_.slots.erase(slot);
                    arrayReferenceFlow_.writeMaybe(slot, stored.objects);
                    arrayReferenceFlow_.unknownArrays.insert(*root);
                }
            }
        }
    }
    if (arrayReferenceReplaySource_ != nullptr && assignmentTargetLocal.has_value() &&
        expression->tokenKind() == lexer::TokenKind::Equal && source != nullptr)
    {
        recordArrayReferenceValueLocal(*assignmentTargetLocal, source, scopeOrdinal, methodMemberOrdinal, false);
    }
    if (arrayReferenceReplaySource_ != nullptr && source != nullptr && !reboundArrayAlias &&
        source->kind() == ast::AstNodeKind::IdentifierExpression)
    {
        const auto local = lookupScopeName(scopeOrdinal, source->text());
        const auto root = local && local->kind == ScopeNameKind::Local
                              ? arrayReferenceFlow_.arrayForLocal(local->semanticOrdinal)
                              : std::nullopt;
        if (local.has_value() && local->kind == ScopeNameKind::Local &&
            (arrayReferenceFlow_.owners.contains(local->semanticOrdinal) || root.has_value()))
        {
            arrayReferenceFlow_.publicationUnknown = true;
            if (root)
            {
                arrayReferenceFlow_.escapedArrays.insert(*root);
            }
            if (const auto owner = arrayReferenceFlow_.owners.find(local->semanticOrdinal);
                owner != arrayReferenceFlow_.owners.end())
            {
                arrayReferenceFlow_.exposedObjects.insert(owner->second.begin(), owner->second.end());
            }
        }
    }
    // EN: Follow `destination = move(owner)` of a tracked owner: into a local, the local becomes the
    //     owner (its previous object is destroyed by the assignment); anywhere else (a field, a static,
    //     an element) the new owner is not tracked, so the objects are no longer proven alive.
    // ES: Seguir `destino = move(dueno)` de un dueno rastreado: hacia un local, el local pasa a ser el
    //     dueno (la asignacion destruye su objeto anterior); hacia cualquier otro lugar (un campo, un
    //     static, un elemento) el nuevo dueno no se rastrea, asi los objetos dejan de estar
    //     demostrados vivos.
    if (arrayReferenceReplaySource_ != nullptr && source != nullptr &&
        source->kind() == ast::AstNodeKind::MoveExpression && source->first() != nullptr &&
        source->first()->kind() == ast::AstNodeKind::IdentifierExpression)
    {
        const auto moved = lookupScopeName(scopeOrdinal, source->first()->text());
        if (moved.has_value() && moved->kind == ScopeNameKind::Local &&
            arrayReferenceFlow_.owners.contains(moved->semanticOrdinal))
        {
            const auto target = destination != nullptr && destination->kind() == ast::AstNodeKind::IdentifierExpression
                                    ? lookupScopeName(scopeOrdinal, destination->text())
                                    : std::optional<ScopeName>{};
            if (target.has_value() && target->kind == ScopeNameKind::Local &&
                target->semanticOrdinal < locals_.size() && target->semanticOrdinal != moved->semanticOrdinal &&
                locals_[target->semanticOrdinal].isRaii)
            {
                if (arrayReferenceFlow_.owners.contains(target->semanticOrdinal))
                {
                    arrayReferenceFlow_.cleanup(target->semanticOrdinal);
                }
                arrayReferenceFlow_.transfer(moved->semanticOrdinal, target->semanticOrdinal);
            }
            else
            {
                bool transferredToThisField = false;
                if (destination != nullptr && memberModel_ != nullptr)
                {
                    const MethodNameBinding* destField = nameBinding(destination, methodMemberOrdinal);
                    if (destField != nullptr &&
                        (destField->kind == MethodNameBindingKind::ImplicitField ||
                         destField->kind == MethodNameBindingKind::ExplicitThisField) &&
                        destField->candidateMemberOrdinals.size() == 1U)
                    {
                        const std::size_t fOrd = destField->candidateMemberOrdinals.front();
                        if (fOrd < memberModel_->members().size() &&
                            memberModel_->members()[fOrd].kind == ClassMemberKind::Field &&
                            !memberModel_->members()[fOrd].isStatic &&
                            memberModel_->members()[fOrd].declaredOwnership == sema::OwnershipKind::Owned)
                        {
                            arrayReferenceFlow_.transferToThisField(moved->semanticOrdinal, fOrd);
                            transferredToThisField = true;
                        }
                    }
                }
                if (!transferredToThisField)
                {
                    arrayReferenceFlow_.releaseUnproven(moved->semanticOrdinal);
                }
            }
        }
    }
    bool recordedDirectArrayWrite = false;
    if (isolatedCallableOrdinal_ == methodMemberOrdinal && callable != nullptr && destination != nullptr &&
        destination->kind() == ast::AstNodeKind::IndexExpression && destination->first() != nullptr &&
        destination->first()->kind() == ast::AstNodeKind::IdentifierExpression && source != nullptr &&
        source->kind() == ast::AstNodeKind::IdentifierExpression)
    {
        const std::optional<ScopeName> array = lookupScopeName(scopeOrdinal, destination->first()->text());
        const std::optional<ScopeName> value = lookupScopeName(scopeOrdinal, source->text());
        if (array.has_value() && array->kind == ScopeNameKind::Parameter && value.has_value() &&
            value->kind == ScopeNameKind::Parameter && array->semanticOrdinal < callable->parameters.size() &&
            value->semanticOrdinal < callable->parameters.size() &&
            ProjectTypeConversion::isNativeArray(callable->parameters[array->semanticOrdinal].typeKey) &&
            isReferenceTypeKey(callable->parameters[value->semanticOrdinal].typeKey) &&
            callable->parameters[value->semanticOrdinal].typeKey ==
                recordedExpressionTypeKey(destination, methodMemberOrdinal) &&
            right.typeKey == recordedExpressionTypeKey(destination, methodMemberOrdinal) &&
            classifyImplicit(right.typeKey, recordedExpressionTypeKey(destination, methodMemberOrdinal),
                             right.integerConstant)
                    .kind == ProjectConversionKind::Identity)
        {
            const ast::AstNode* index = destination->children().size() == 1
                                            ? destination->children().front()
                                            : (destination->children().empty() ? destination->second() : nullptr);
            MethodDirectArrayReferenceWrite write;
            write.sourceParameterOrdinal = value->semanticOrdinal;
            write.arrayParameterOrdinal = array->semanticOrdinal;
            if (index != nullptr)
            {
                write.index = storageIntegerConstant(index, scopeOrdinal, methodMemberOrdinal);
            }
            if (!write.index && index != nullptr && index->kind() == ast::AstNodeKind::IdentifierExpression)
            {
                const auto parameter = lookupScopeName(scopeOrdinal, index->text());
                if (parameter && parameter->kind == ScopeNameKind::Parameter &&
                    parameter->semanticOrdinal < callable->parameters.size())
                {
                    const auto& symbol = callable->parameters[parameter->semanticOrdinal];
                    if (symbol.passKind == ParameterPassKind::Value && symbol.ownership == sema::OwnershipKind::None &&
                        ProjectTypeConversion::isIntegral(symbol.typeKey))
                    {
                        write.indexParameterOrdinal = parameter->semanticOrdinal;
                    }
                }
            }
            if (std::find(isolatedDirectArrayReferenceWrites_.begin(), isolatedDirectArrayReferenceWrites_.end(),
                          write) == isolatedDirectArrayReferenceWrites_.end())
            {
                isolatedDirectArrayReferenceWrites_.push_back(std::move(write));
            }
            recordedDirectArrayWrite = true;
        }
    }
    if (isolatedCallableOrdinal_ == methodMemberOrdinal && destination != nullptr &&
        destination->kind() == ast::AstNodeKind::IndexExpression &&
        isReferenceTypeKey(recordedExpressionTypeKey(destination, methodMemberOrdinal)) && !recordedDirectArrayWrite)
    {
        isolatedDirectArrayReferenceWritesUnknown_ = true;
    }
    // For a pointer local, the slot is not the storage addressed by its value.
    // Follow the recorded value origin so saving an alias of an out parameter
    // cannot be published as a non-escaping implementation.
    // Plain value assignments of address-free types (scalars, enums, plain
    // value structs without pointers/references) copy bits and cannot retain a
    // reference to parameter storage; ref-rebind assignments (`x = ref y`) still
    // retain the storage address.
    if (!expression->isReference() && valueTypeCarriesNoAddress(right.typeKey))
    {
        return;
    }
    const MethodEscapeOrigin sourceEscape =
        right.typeKey.ends_with("*") ? pointerValueEscapeOriginOfExpression(expression->second(), scopeOrdinal)
                                     : referenceEscapeOriginOfExpression(expression->second(), scopeOrdinal);
    if (!sourceEscape.ordinal.has_value() || (sourceEscape.kind != MethodEscapeOriginKind::ExternalStorage &&
                                              sourceEscape.kind != MethodEscapeOriginKind::CurrentFrameParameter))
    {
        return;
    }
    const MethodEscapeOrigin destinationEscape = referenceEscapeOriginOfExpression(expression->first(), scopeOrdinal);
    if (destinationEscape.kind == MethodEscapeOriginKind::ExternalStorage && !destinationEscape.ordinal.has_value())
    {
        noteParameterEscape(methodMemberOrdinal, *sourceEscape.ordinal, language::EscapeClass::Global);
    }
    else if (destinationEscape.kind == MethodEscapeOriginKind::CurrentReceiver ||
             (destinationEscape.kind == MethodEscapeOriginKind::ExternalStorage &&
              destinationEscape.ordinal.has_value()))
    {
        noteParameterEscape(methodMemberOrdinal, *sourceEscape.ordinal, language::EscapeClass::CallerOwned);
    }
}

ProjectMethodBodyModel::ExpressionResult ProjectMethodBodyModel::finishPlainAssignment(
    const ast::AstNode* expression, ExpressionResult left, const ExpressionResult& right,
    const std::optional<std::size_t>& raiiTargetLocal, const std::optional<std::size_t>& assignmentTargetLocal,
    const std::optional<std::size_t>& moveOnlyTargetLocal, const std::optional<std::size_t>& moveOnlyTargetParameter,
    const std::optional<std::size_t>& assignedUnionStorage, const std::optional<std::size_t>& assignedUnionMember,
    bool ownsStorageDestination, std::size_t methodMemberOrdinal, std::size_t scopeOrdinal,
    diagnostics::DiagnosticEngine& diagnostics)
{
    if (ExpressionResult cppAssignment;
        tryCppAssignment(expression, left, right, methodMemberOrdinal, scopeOrdinal, diagnostics, cppAssignment))
    {
        return cppAssignment;
    }
    if (ExpressionResult instanceAssignment; tryInstanceAssignOperator(expression, left, right, methodMemberOrdinal,
                                                                       scopeOrdinal, diagnostics, instanceAssignment))
    {
        return instanceAssignment;
    }
    if (!validatePlainAssignmentConversion(expression, left, right, diagnostics))
    {
        return {};
    }
    rejectOwnedTemporaryBorrowEscape(right, expression->second(), "the assignment", diagnostics);
    // EN: Freeze C-01: `x = new T();` into a local that is neither raii nor owned leaves the
    //     object without an owner.
    // ES: Congelamiento C-01: `x = new T();` sobre un local que no es raii ni owned deja al
    //     objeto sin dueno.
    if (assignmentTargetLocal.has_value() && !raiiTargetLocal.has_value() && *assignmentTargetLocal < locals_.size() &&
        !locals_[*assignmentTargetLocal].isRaii && isFreshObjectCreation(expression->second(), right))
    {
        reportLostOwnership(expression->second(), "the non-owning local '" + locals_[*assignmentTargetLocal].name + "'",
                            diagnostics);
    }
    updatePlainAssignmentState(expression, right, raiiTargetLocal, assignmentTargetLocal, moveOnlyTargetLocal,
                               moveOnlyTargetParameter, assignedUnionStorage, assignedUnionMember, methodMemberOrdinal,
                               scopeOrdinal);
    left.ownsStorageDestination = ownsStorageDestination;
    left.assignable = false;
    invalidateAssignedStorage(expression->first(), scopeOrdinal);
    return left;
}

ProjectMethodBodyModel::ExpressionResult
ProjectMethodBodyModel::finishPointerCompoundAssignment(const ast::AstNode* expression, ExpressionResult left,
                                                        const ExpressionResult& right, std::size_t scopeOrdinal,
                                                        diagnostics::DiagnosticEngine& diagnostics)
{
    const bool offsetOperator =
        expression->tokenKind() == TokenKind::PlusEqual || expression->tokenKind() == TokenKind::MinusEqual;
    if (!offsetOperator || left.typeKey == "builtin:void*" || !ProjectTypeConversion::isIntegral(right.typeKey))
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                           expression->range(),
                           "a non-void pointer supports only '+=' and '-=' with an integral right-hand side");
        return {};
    }
    const std::string element = left.typeKey.substr(0, left.typeKey.size() - 1);
    if (nameLookup_ && element.starts_with("type:") && !element.ends_with("*"))
    {
        const auto ordinal = nameLookup_->typeOrdinalForIdentity(std::string_view(element).substr(5));
        const auto* imported = ordinal ? nameLookup_->cppImportedType(*ordinal) : nullptr;
        if (imported && imported->isIncomplete &&
            (imported->origin == CppImportedTypeOrigin::CStruct || imported->origin == CppImportedTypeOrigin::CUnion))
        {
            diagnostics.report(diagnostics::DiagnosticId::IncompleteType, diagnostics::DiagnosticSeverity::Error,
                               expression->range(),
                               "pointer arithmetic requires a complete C type; '" +
                                   imported->identity.fullyQualifiedName() + "' has no element size");
            return {};
        }
    }
    left.assignable = false;
    invalidateAssignedStorage(expression->first(), scopeOrdinal);
    return left;
}

ProjectMethodBodyModel::ExpressionResult ProjectMethodBodyModel::finishNumericCompoundAssignment(
    const ast::AstNode* expression, ExpressionResult left, const ExpressionResult& right,
    std::size_t methodMemberOrdinal, std::size_t scopeOrdinal, diagnostics::DiagnosticEngine& diagnostics)
{
    const TokenKind compoundBase = lexer::compoundAssignmentBaseOperator(expression->tokenKind());
    const bool sameEnumBitwise =
        isEnumTypeKey(left.typeKey) && left.typeKey == right.typeKey &&
        (compoundBase == TokenKind::Amp || compoundBase == TokenKind::Pipe || compoundBase == TokenKind::Caret);
    const bool shiftAssignment = isShift(compoundBase) && ProjectTypeConversion::isIntegral(left.typeKey) &&
                                 ProjectTypeConversion::isIntegral(right.typeKey) && left.typeKey != "builtin:bool" &&
                                 right.typeKey != "builtin:bool";
    bool narrowCppAtomic = false;
    bool cAtomicEnum = false;
    bool cVolatileBoolArrayBitwise = false;
    const auto* target = expression->first();
    const bool boolBitwise =
        right.typeKey == "builtin:bool" &&
        (compoundBase == TokenKind::Amp || compoundBase == TokenKind::Pipe || compoundBase == TokenKind::Caret);
    const bool cBoolIntegerOperand =
        right.typeKey == "builtin:bool" || right.typeKey == "builtin:sbyte" || right.typeKey == "builtin:byte" ||
        right.typeKey == "builtin:short" || right.typeKey == "builtin:ushort" || right.typeKey == "builtin:int" ||
        right.typeKey == "builtin:uint" || right.typeKey == "builtin:long" || right.typeKey == "builtin:ulong";
    const bool cBoolIntOperation =
        cBoolIntegerOperand &&
        (compoundBase == TokenKind::Amp || compoundBase == TokenKind::Pipe || compoundBase == TokenKind::Caret ||
         compoundBase == TokenKind::Plus || compoundBase == TokenKind::Minus || compoundBase == TokenKind::Star ||
         compoundBase == TokenKind::Slash || compoundBase == TokenKind::Percent ||
         compoundBase == TokenKind::LessLess || compoundBase == TokenKind::GreaterGreater);
    const bool cBoolFloatOperation = (right.typeKey == "builtin:float" || right.typeKey == "builtin:double") &&
                                     (compoundBase == TokenKind::Plus || compoundBase == TokenKind::Minus ||
                                      compoundBase == TokenKind::Star || compoundBase == TokenKind::Slash);
    const bool cBoolIndexedTarget = target && target->kind() == ast::AstNodeKind::IndexExpression && target->first();
    const bool cBoolScalarTarget = target && target->kind() == ast::AstNodeKind::IdentifierExpression;
    if (namespaceFunctionModel_ && left.typeKey == "builtin:bool" &&
        (boolBitwise || cBoolIntOperation || cBoolFloatOperation) && (cBoolIndexedTarget || cBoolScalarTarget))
    {
        const auto* binding = recordedNameBinding(cBoolIndexedTarget ? target->first() : target, methodMemberOrdinal);
        if (binding && binding->kind == MethodNameBindingKind::NamespaceState &&
            binding->candidateMemberOrdinals.size() == 1)
        {
            const auto ordinal = binding->candidateMemberOrdinals.front();
            const auto states = namespaceFunctionModel_->states();
            cVolatileBoolArrayBitwise =
                ordinal < states.size() && states[ordinal].isCppExternal && states[ordinal].cppCGlobal &&
                states[ordinal].isVolatile && !states[ordinal].cppAtomicStorage &&
                states[ordinal].cppMicrosoftVolatileSemantics == std::optional<bool>{true} &&
                (cBoolIndexedTarget ? states[ordinal].declaredTypeKey.starts_with("builtin:bool[")
                                    : states[ordinal].declaredTypeKey == "builtin:bool");
        }
    }
    if (namespaceFunctionModel_ &&
        (ProjectTypeConversion::isIntegral(left.typeKey) || cppImportedCEnumUnderlying(nameLookup_, left.typeKey)) &&
        left.typeKey != "builtin:bool")
    {
        const auto* binding = recordedNameBinding(expression->first(), methodMemberOrdinal);
        if (binding && binding->kind == MethodNameBindingKind::NamespaceState &&
            binding->candidateMemberOrdinals.size() == 1)
        {
            const auto ordinal = binding->candidateMemberOrdinals.front();
            const auto states = namespaceFunctionModel_->states();
            const bool atomic =
                ordinal < states.size() && states[ordinal].isCppExternal && states[ordinal].cppAtomicStorage;
            const bool integerRhs = ProjectTypeConversion::isIntegral(right.typeKey) && right.typeKey != "builtin:bool";
            cAtomicEnum = atomic && cppImportedCEnumUnderlying(nameLookup_, left.typeKey).has_value() &&
                          (integerRhs || cppImportedCEnumUnderlying(nameLookup_, right.typeKey).has_value());
            narrowCppAtomic = atomic && integerRhs && !cAtomicEnum;
        }
    }
    // A C enum object takes `op=` like C: the operation runs in the underlying types and the result is stored
    // back in the enum (C converts integers to enums implicitly).
    // Un objeto enum C admite `op=` como en C: la operación usa los tipos subyacentes y el resultado se guarda
    // en el enum (C convierte enteros a enums de forma implícita).
    const auto leftCEnum = cppImportedCEnumUnderlying(nameLookup_, left.typeKey);
    const auto rightCEnum = cppImportedCEnumUnderlying(nameLookup_, right.typeKey);
    const bool cEnumCompound =
        leftCEnum && !cAtomicEnum && !narrowCppAtomic &&
        (rightCEnum || (ProjectTypeConversion::isIntegral(right.typeKey) && right.typeKey != "builtin:bool"));
    const bool sameBoolBitwise = left.typeKey == "builtin:bool" && boolBitwise;
    const std::optional<std::string> common =
        sameEnumBitwise || sameBoolBitwise || shiftAssignment ? std::optional<std::string>(left.typeKey)
        : cEnumCompound ? ProjectTypeConversion::commonNumericType(*leftCEnum, rightCEnum.value_or(right.typeKey),
                                                                   left.integerConstant, right.integerConstant)
                        : ProjectTypeConversion::commonNumericType(left.typeKey, right.typeKey, left.integerConstant,
                                                                   right.integerConstant);
    if (!common.has_value() && !narrowCppAtomic && !cAtomicEnum && !cVolatileBoolArrayBitwise)
    {
        if (ExpressionResult cppCompound;
            tryCppCompoundAssignment(expression, left, right, methodMemberOrdinal, scopeOrdinal, cppCompound))
        {
            return cppCompound;
        }
    }
    if (!common.has_value() && !narrowCppAtomic && !cAtomicEnum && !cVolatileBoolArrayBitwise)
    {
        // EN: LKF-376: string += is lowered only into a raii string local; other destinations reached
        //     the numeric message, which did not say what string += needs.
        // ES: LKF-376: string += solo se baja sobre un local string raii; otros destinos llegaban al
        //     mensaje numérico, que no decía qué necesita string +=.
        const bool stringAppend = compoundBase == TokenKind::Plus && left.typeKey == "builtin:string";
        // OP1: an operand of an imported C/C++ type says why no C/C++ operator applied.
        diagnostics.reportStructured(
            diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error, expression->range(),
            stringAppend ? "string += needs a raii string local as its target"
                         : "compound assignment requires compatible numeric operands in Stage 34",
            {}, stringAppend ? std::vector<std::string>{} : cppOperatorImportNotes(expression, left, right));
        return {};
    }
    const ProjectImplicitConversion narrowing = classifyImplicit(right.typeKey, left.typeKey, right.integerConstant);
    if (!shiftAssignment && !narrowing.exists() && !narrowCppAtomic && !cAtomicEnum && !cVolatileBoolArrayBitwise &&
        !cEnumCompound)
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidConversion, diagnostics::DiagnosticSeverity::Error,
                           expression->range(),
                           "compound assignment cannot implicitly convert its right-hand side from '" + right.typeKey +
                               "' to '" + left.typeKey + "'; write the read-modify-write with an explicit cast");
        return {};
    }
    left.assignable = false;
    invalidateAssignedStorage(expression->first(), scopeOrdinal);
    return left;
}

bool ProjectMethodBodyModel::hasActiveViewOfStorage(const ast::AstNode* place, std::size_t methodMemberOrdinal,
                                                    std::size_t scopeOrdinal, bool anyField,
                                                    const ast::AstNode* livenessPoint) const
{
    const ClassMemberSymbol* livenessMethod = livenessPoint != nullptr ? methodSymbol(methodMemberOrdinal) : nullptr;
    if (place == nullptr && !anyField)
    {
        return false;
    }
    const auto roots = [&](const ScopeName& name)
    {
        std::vector<std::string> result;
        if (name.kind == ScopeNameKind::Parameter)
        {
            result.push_back("P" + std::to_string(name.semanticOrdinal));
        }
        else if (name.kind == ScopeNameKind::Local && name.semanticOrdinal < locals_.size())
        {
            const auto& local = locals_[name.semanticOrdinal];
            if (local.localBorrowBindingOrdinal.has_value() &&
                *local.localBorrowBindingOrdinal < localBorrowBindings_.size())
            {
                const auto& borrow = localBorrowBindings_[*local.localBorrowBindingOrdinal];
                for (const auto ordinal : borrow.possibleSourceOwnerLocalOrdinals)
                {
                    result.push_back("L" + std::to_string(ordinal));
                }
                for (const auto ordinal : borrow.possibleSourceOwnerParameterOrdinals)
                {
                    result.push_back("P" + std::to_string(ordinal));
                }
                if (borrow.sourceOwnerLocalOrdinal.has_value())
                {
                    result.push_back("L" + std::to_string(*borrow.sourceOwnerLocalOrdinal));
                }
                if (borrow.sourceOwnerParameterOrdinal.has_value())
                {
                    result.push_back("P" + std::to_string(*borrow.sourceOwnerParameterOrdinal));
                }
            }
            if (result.empty())
            {
                result.push_back("L" + std::to_string(name.semanticOrdinal));
            }
            // A class local initialized from a field of this can denote that field's
            // object. Keep its own identity too: a later assignment may change the local.
            std::vector<std::size_t> pending{name.semanticOrdinal};
            std::unordered_set<std::size_t> visited;
            while (!pending.empty())
            {
                const std::size_t ordinal = pending.back();
                pending.pop_back();
                if (ordinal >= locals_.size() || !visited.insert(ordinal).second)
                {
                    continue;
                }
                const auto& candidate = locals_[ordinal];
                result.push_back("L" + std::to_string(ordinal));
                if (!isReferenceTypeKey(candidate.typeKey) && !candidate.typeKey.ends_with("[]"))
                {
                    continue;
                }
                if (candidate.mayAliasThisField)
                {
                    result.push_back("T");
                }
                if (candidate.mayAliasUnknownReference)
                {
                    result.push_back("G");
                }
                pending.insert(pending.end(), candidate.possibleReferenceSourceLocals.begin(),
                               candidate.possibleReferenceSourceLocals.end());
                for (const std::size_t parameter : candidate.possibleReferenceSourceParameters)
                {
                    result.push_back("P" + std::to_string(parameter));
                }
                const ast::AstNode* initializer = candidate.syntax != nullptr ? candidate.syntax->first() : nullptr;
                std::vector<const ast::AstNode*> expressions{initializer};
                while (!expressions.empty())
                {
                    const ast::AstNode* current = expressions.back();
                    expressions.pop_back();
                    if (current == nullptr)
                    {
                        continue;
                    }
                    if (ProjectTypeConversion::isNativeArray(candidate.typeKey) &&
                        (current->kind() == ast::AstNodeKind::NewExpression ||
                         current->kind() == ast::AstNodeKind::CollectionExpression) &&
                        current->auxiliaryText() == "inferred-array-initializer")
                    {
                        for (const ast::AstNode* element : current->children())
                        {
                            if (element != nullptr)
                            {
                                expressions.push_back(element);
                            }
                        }
                        continue;
                    }
                    if (current->kind() == ast::AstNodeKind::ConditionalExpression)
                    {
                        expressions.push_back(current->second());
                        expressions.push_back(current->third());
                        continue;
                    }
                    if (current->kind() == ast::AstNodeKind::IndexExpression)
                    {
                        expressions.push_back(current->first());
                        continue;
                    }
                    if (current->kind() == ast::AstNodeKind::SpreadElementExpression &&
                        ProjectTypeConversion::isNativeArray(candidate.typeKey))
                    {
                        expressions.push_back(current->first());
                        continue;
                    }
                    if (current->kind() == ast::AstNodeKind::CallExpression)
                    {
                        const MethodCallBinding* call = callBinding(current, methodMemberOrdinal);
                        const NamespaceFunctionCallBinding* function = namespaceFunctionCall(current);
                        bool provenIdentity = false;
                        if (call != nullptr && call->staticCall &&
                            call->resolution == MethodCallResolutionKind::Resolved &&
                            call->selectedMemberOrdinal.has_value() && memberModel_ != nullptr &&
                            *call->selectedMemberOrdinal < memberModel_->members().size())
                        {
                            const ClassMemberSymbol& callee = memberModel_->members()[*call->selectedMemberOrdinal];
                            const ast::AstNode* body = callee.syntax != nullptr ? callee.syntax->first() : nullptr;
                            if (!callee.isVirtual && !callee.isExternC && !callee.isCompilerGenerated &&
                                !callee.isReferenceReturn && callee.precompiledMangledName.empty() && body != nullptr &&
                                body->kind() == ast::AstNodeKind::BlockStatement && body->children().size() == 1U)
                            {
                                const ast::AstNode* statement = body->children().front();
                                const ast::AstNode* value = statement != nullptr ? statement->first() : nullptr;
                                if (statement != nullptr && statement->kind() == ast::AstNodeKind::ReturnStatement &&
                                    value != nullptr && value->kind() == ast::AstNodeKind::IdentifierExpression)
                                {
                                    for (const MethodParameterSymbol& parameter : callee.parameters)
                                    {
                                        if (parameter.name == value->text() &&
                                            parameter.passKind == ParameterPassKind::Value &&
                                            parameter.typeKey == callee.declaredTypeKey)
                                        {
                                            provenIdentity = true;
                                        }
                                    }
                                }
                            }
                        }
                        if (!provenIdentity)
                        {
                            result.push_back("G");
                        }
                        if ((call != nullptr && call->resolution == MethodCallResolutionKind::Resolved) ||
                            (function != nullptr && function->resolution == MethodCallResolutionKind::Resolved))
                        {
                            const auto addReference = [&](const ast::AstNode* argument)
                            {
                                if (argument != nullptr &&
                                    isReferenceTypeKey(recordedExpressionTypeKey(argument, methodMemberOrdinal)))
                                {
                                    expressions.push_back(argument);
                                }
                            };
                            for (const ast::AstNode* argument : current->children())
                            {
                                addReference(argument);
                            }
                            if (call != nullptr && !call->staticCall)
                            {
                                addReference(call->receiverSyntax);
                            }
                        }
                        continue;
                    }
                    const MethodNameBinding* binding = nameBinding(current, methodMemberOrdinal);
                    if (binding == nullptr)
                    {
                        continue;
                    }
                    if (binding->kind == MethodNameBindingKind::StaticField ||
                        binding->kind == MethodNameBindingKind::NamespaceState)
                    {
                        result.push_back("G");
                    }
                    else if (binding->kind == MethodNameBindingKind::ImplicitField ||
                             binding->kind == MethodNameBindingKind::ExplicitThisField)
                    {
                        result.push_back("T");
                    }
                    else if (binding->kind == MethodNameBindingKind::Local && binding->localOrdinal.has_value())
                    {
                        pending.push_back(*binding->localOrdinal);
                    }
                    else if (binding->kind == MethodNameBindingKind::Parameter && binding->parameterOrdinal.has_value())
                    {
                        result.push_back("P" + std::to_string(*binding->parameterOrdinal));
                    }
                    else if (binding->kind == MethodNameBindingKind::ExplicitObjectField &&
                             binding->receiverSyntax != nullptr)
                    {
                        expressions.push_back(binding->receiverSyntax);
                    }
                }
            }
        }
        return result;
    };
    const ast::AstNode* targetField = place;
    while (targetField != nullptr && targetField->kind() == ast::AstNodeKind::IndexExpression)
    {
        targetField = targetField->first();
    }
    const MethodNameBinding* binding =
        targetField != nullptr && targetField->kind() == ast::AstNodeKind::IdentifierExpression
            ? nameBinding(targetField, methodMemberOrdinal)
            : nullptr;
    const bool targetIsImplicitField = binding != nullptr && binding->kind == MethodNameBindingKind::ImplicitField;
    const ast::AstNode* targetRoot =
        targetField != nullptr && (targetField->kind() == ast::AstNodeKind::IdentifierExpression ||
                                   targetField->kind() == ast::AstNodeKind::ThisExpression)
            ? targetField
            : (targetField != nullptr ? targetField->first() : nullptr);
    while (targetRoot != nullptr && (targetRoot->kind() == ast::AstNodeKind::MemberExpression ||
                                     targetRoot->kind() == ast::AstNodeKind::IndexExpression))
    {
        targetRoot = targetRoot->first();
    }
    const auto targetName = targetRoot != nullptr && targetRoot->kind() == ast::AstNodeKind::IdentifierExpression
                                ? lookupScopeName(scopeOrdinal, targetRoot->text())
                                : std::nullopt;
    const MethodNameBinding* rootBinding =
        targetRoot != nullptr && targetRoot->kind() == ast::AstNodeKind::IdentifierExpression
            ? nameBinding(targetRoot, methodMemberOrdinal)
            : nullptr;
    const bool targetIsThis = (place == nullptr && anyField) || targetIsImplicitField ||
                              (rootBinding != nullptr && rootBinding->kind == MethodNameBindingKind::ImplicitField) ||
                              (targetRoot != nullptr && targetRoot->kind() == ast::AstNodeKind::ThisExpression);
    if (targetName.has_value() || targetIsThis)
    {
        const ClassMemberSymbol* enclosingMethod = methodSymbol(methodMemberOrdinal);
        std::string thisTypeKeyStorage;
        if (enclosingMethod != nullptr && nameLookup_ != nullptr &&
            enclosingMethod->declaringTypeOrdinal < nameLookup_->namedTypes().size())
        {
            thisTypeKeyStorage =
                "type:" + nameLookup_->namedTypes()[enclosingMethod->declaringTypeOrdinal].identity.key();
        }
        const std::string_view thisTypeKey = thisTypeKeyStorage;
        const auto stripNullable = [](std::string_view key) -> std::string_view
        {
            while (!key.empty() && key.back() == '?')
            {
                key.remove_suffix(1);
            }
            return key;
        };
        const auto typesCanAlias = [&](std::string_view leftKey, std::string_view rightKey) -> bool
        {
            leftKey = stripNullable(leftKey);
            rightKey = stripNullable(rightKey);
            if (leftKey.empty() || rightKey.empty())
            {
                return true;
            }
            if (leftKey == rightKey)
            {
                return true;
            }
            if (leftKey == "builtin:object" || rightKey == "builtin:object" || leftKey == "System.Object" ||
                rightKey == "System.Object" || leftKey.ends_with("*") || rightKey.ends_with("*"))
            {
                return true;
            }
            const bool leftArray = leftKey.ends_with("[]");
            const bool rightArray = rightKey.ends_with("[]");
            if (leftArray || rightArray)
            {
                if (leftArray && rightArray)
                {
                    return leftKey == rightKey;
                }
                const std::string_view other = leftArray ? rightKey : leftKey;
                const auto otherOrd = namedTypeOrdinalForTypeKey(other);
                return otherOrd.has_value() && interfaceModel_ != nullptr && interfaceModel_->isInterface(*otherOrd);
            }
            const auto leftOrd = namedTypeOrdinalForTypeKey(leftKey);
            const auto rightOrd = namedTypeOrdinalForTypeKey(rightKey);
            if (!leftOrd.has_value() || !rightOrd.has_value())
            {
                const bool leftBuiltin = leftKey.starts_with("builtin:");
                const bool rightBuiltin = rightKey.starts_with("builtin:");
                if (leftBuiltin && rightBuiltin)
                {
                    return leftKey == rightKey;
                }
                if ((leftBuiltin && rightOrd.has_value()) || (rightBuiltin && leftOrd.has_value()))
                {
                    const std::size_t namedOrd = leftOrd.has_value() ? *leftOrd : *rightOrd;
                    return interfaceModel_ != nullptr && interfaceModel_->isInterface(namedOrd);
                }
                return true;
            }
            if (*leftOrd == *rightOrd)
            {
                return true;
            }
            const bool leftIsClass = inheritanceModel_ != nullptr && inheritanceModel_->isClass(*leftOrd);
            const bool rightIsClass = inheritanceModel_ != nullptr && inheritanceModel_->isClass(*rightOrd);
            const bool leftIsInterface = interfaceModel_ != nullptr && interfaceModel_->isInterface(*leftOrd);
            const bool rightIsInterface = interfaceModel_ != nullptr && interfaceModel_->isInterface(*rightOrd);
            if (leftIsClass && rightIsClass)
            {
                return inheritanceModel_->isDerivedFrom(*leftOrd, *rightOrd, true) ||
                       inheritanceModel_->isDerivedFrom(*rightOrd, *leftOrd, true);
            }
            if (leftIsInterface && rightIsInterface)
            {
                return true;
            }
            if ((leftIsInterface && rightIsClass) || (leftIsClass && rightIsInterface))
            {
                const std::size_t ifaceOrd = leftIsInterface ? *leftOrd : *rightOrd;
                const std::size_t classOrd = leftIsClass ? *leftOrd : *rightOrd;
                if (interfaceModel_->classImplementsInterface(classOrd, ifaceOrd))
                {
                    return true;
                }
                if (nameLookup_ != nullptr)
                {
                    for (std::size_t cand = 0; cand < nameLookup_->namedTypes().size(); ++cand)
                    {
                        if (inheritanceModel_->isClass(cand) &&
                            inheritanceModel_->isDerivedFrom(cand, classOrd, false) &&
                            interfaceModel_->classImplementsInterface(cand, ifaceOrd))
                        {
                            return true;
                        }
                    }
                }
                return false;
            }
            if (!leftIsClass && !leftIsInterface && !rightIsClass && !rightIsInterface)
            {
                return inheritanceModel_ != nullptr &&
                       (inheritanceModel_->isStructDerivedFrom(*leftOrd, *rightOrd, true) ||
                        inheritanceModel_->isStructDerivedFrom(*rightOrd, *leftOrd, true));
            }
            return false;
        };
        const auto lookupFieldInfo = [&](std::string_view ownerTypeKey,
                                         std::string_view fieldName) -> std::optional<std::pair<std::string_view, bool>>
        {
            if (memberModel_ == nullptr || ownerTypeKey.empty() || fieldName.empty())
            {
                return std::nullopt;
            }
            auto current = namedTypeOrdinalForTypeKey(stripNullable(ownerTypeKey));
            std::unordered_set<std::size_t> visited;
            while (current.has_value() && visited.insert(*current).second)
            {
                for (const std::size_t memberOrdinal : memberModel_->findMembers(*current, fieldName))
                {
                    if (memberOrdinal >= memberModel_->members().size())
                    {
                        continue;
                    }
                    const ClassMemberSymbol& member = memberModel_->members()[memberOrdinal];
                    if (member.kind == ClassMemberKind::Field && !member.isStatic)
                    {
                        return std::pair<std::string_view, bool>{member.declaredTypeKey,
                                                                 member.explicitFieldOffset.has_value()};
                    }
                }
                current = inheritanceModel_ != nullptr ? inheritanceModel_->baseTypeOrdinal(*current) : std::nullopt;
            }
            return std::nullopt;
        };
        std::string_view targetTypeKey = place != nullptr ? recordedExpressionTypeKey(place, methodMemberOrdinal) : "";
        if (targetTypeKey.empty() && targetField != nullptr)
        {
            targetTypeKey = recordedExpressionTypeKey(targetField, methodMemberOrdinal);
        }
        if (targetTypeKey.empty() && targetIsThis &&
            (targetField == nullptr || targetField->kind() == ast::AstNodeKind::ThisExpression))
        {
            targetTypeKey = thisTypeKey;
        }
        if (targetTypeKey.empty() && targetField != nullptr &&
            targetField->kind() == ast::AstNodeKind::IdentifierExpression && targetName.has_value())
        {
            if (targetName->kind == ScopeNameKind::Local && targetName->semanticOrdinal < locals_.size())
            {
                targetTypeKey = locals_[targetName->semanticOrdinal].typeKey;
            }
            else if (targetName->kind == ScopeNameKind::Parameter && enclosingMethod != nullptr &&
                     targetName->semanticOrdinal < enclosingMethod->parameters.size())
            {
                targetTypeKey = enclosingMethod->parameters[targetName->semanticOrdinal].typeKey;
            }
        }
        const bool targetIsDirectField =
            targetField != nullptr &&
            (targetIsImplicitField ||
             (targetField->kind() == ast::AstNodeKind::MemberExpression && targetField->first() == targetRoot));
        std::string_view targetRootTypeKey;
        if (targetIsThis)
        {
            targetRootTypeKey = thisTypeKey;
        }
        else if (targetRoot != nullptr)
        {
            targetRootTypeKey = recordedExpressionTypeKey(targetRoot, methodMemberOrdinal);
            if (targetRootTypeKey.empty() && targetName.has_value())
            {
                if (targetName->kind == ScopeNameKind::Local && targetName->semanticOrdinal < locals_.size())
                {
                    targetRootTypeKey = locals_[targetName->semanticOrdinal].typeKey;
                }
                else if (targetName->kind == ScopeNameKind::Parameter && enclosingMethod != nullptr &&
                         targetName->semanticOrdinal < enclosingMethod->parameters.size())
                {
                    targetRootTypeKey = enclosingMethod->parameters[targetName->semanticOrdinal].typeKey;
                }
            }
        }
        const auto targetRoots = targetIsThis ? std::vector<std::string>{"T"} : roots(*targetName);
        const bool mayAliasParameter = std::ranges::any_of(targetRoots,
                                                           [](const std::string& root)
                                                           {
                                                               return root == "T" || root.starts_with("P");
                                                           });
        if (mayAliasParameter && !activeArgumentParameterOwnedFields_.empty())
        {
            const auto parameterMayAliasTarget = [&](std::size_t parameterOrdinal) -> bool
            {
                if (enclosingMethod == nullptr || parameterOrdinal >= enclosingMethod->parameters.size())
                {
                    return true;
                }
                return typesCanAlias(targetTypeKey, enclosingMethod->parameters[parameterOrdinal].typeKey);
            };
            if (anyField)
            {
                if (std::ranges::any_of(activeArgumentParameterOwnedFields_,
                                        [&](const auto& entry)
                                        {
                                            return parameterMayAliasTarget(entry.first);
                                        }))
                {
                    return true;
                }
            }
            else
            {
                const MethodNameBinding* fieldBinding =
                    targetField != nullptr ? nameBinding(targetField, methodMemberOrdinal) : nullptr;
                if (fieldBinding != nullptr)
                {
                    for (const auto& [parameter, field] : activeArgumentParameterOwnedFields_)
                    {
                        if (parameterMayAliasTarget(parameter) &&
                            std::ranges::find(fieldBinding->candidateMemberOrdinals, field) !=
                                fieldBinding->candidateMemberOrdinals.end())
                        {
                            return true;
                        }
                    }
                }
            }
        }
        if (anyField && targetField != nullptr && targetField->kind() == ast::AstNodeKind::IdentifierExpression)
        {
            for (const auto& [owner, field] : activeArgumentOwnedFields_)
            {
                (void)field;
                if (std::ranges::find(targetRoots, "L" + std::to_string(owner)) != targetRoots.end())
                {
                    return true;
                }
            }
        }
        if (!anyField && targetField != nullptr && targetField->kind() == ast::AstNodeKind::MemberExpression &&
            targetField->first() != nullptr && targetField->first()->kind() == ast::AstNodeKind::IdentifierExpression)
        {
            const MethodNameBinding* fieldBinding = nameBinding(targetField, methodMemberOrdinal);
            if (fieldBinding != nullptr)
            {
                for (const auto& [owner, field] : activeArgumentOwnedFields_)
                {
                    if (std::ranges::find(targetRoots, "L" + std::to_string(owner)) != targetRoots.end() &&
                        std::ranges::find(fieldBinding->candidateMemberOrdinals, field) !=
                            fieldBinding->candidateMemberOrdinals.end())
                    {
                        return true;
                    }
                }
            }
        }
        const auto isUnreassignedFieldViewAlias = [&](std::size_t start, const MethodLocalSymbol& view)
        {
            std::unordered_set<std::size_t> seen;
            std::size_t ordinal = start;
            while (ordinal < locals_.size() && seen.insert(ordinal).second)
            {
                const MethodLocalSymbol& local = locals_[ordinal];
                if (!local.possibleReferenceSourceLocals.empty() || !local.possibleReferenceSourceParameters.empty() ||
                    local.mayAliasThisField)
                {
                    return false;
                }
                if (&local == &view)
                {
                    const ast::AstNode* initializer = local.syntax != nullptr ? local.syntax->first() : nullptr;
                    return !local.viewSourceFields.empty() && initializer != nullptr &&
                           initializer->kind() == ast::AstNodeKind::UnaryExpression &&
                           (initializer->tokenKind() == TokenKind::PlusPlus ||
                            initializer->tokenKind() == TokenKind::MinusMinus);
                }
                if (!local.localBorrowBindingOrdinal.has_value() ||
                    *local.localBorrowBindingOrdinal >= localBorrowBindings_.size())
                {
                    return false;
                }
                const MethodLocalBorrowBinding& borrow = localBorrowBindings_[*local.localBorrowBindingOrdinal];
                if (borrow.sourceKind != MethodLocalBorrowSourceKind::BorrowedLocal ||
                    !borrow.sourceLocalOrdinal.has_value())
                {
                    return false;
                }
                ordinal = *borrow.sourceLocalOrdinal;
            }
            return false;
        };
        // EN: A native array allocated by its own initializer and never named in a call or aliased
        //     cannot be reached by a view of unknown root, so only an exact root overlaps it. The
        //     unknown-root rule rejected `t.CopyTo(Spans.OfRange(other, 0, 4))` (NSC-NEW-018).
        // ES: Un arreglo nativo creado por su propio inicializador, nunca nombrado en una llamada ni
        //     con alias, no puede ser alcanzado por una vista de raíz desconocida: solo lo solapa una
        //     raíz exacta. La regla de raíz desconocida rechazaba ese CopyTo (NSC-NEW-018).
        bool targetFreshArray = false;
        if (targetName.has_value() && targetName->kind == ScopeNameKind::Local &&
            targetName->semanticOrdinal < locals_.size())
        {
            const MethodLocalSymbol& target = locals_[targetName->semanticOrdinal];
            const ast::AstNode* initializer = target.syntax != nullptr ? target.syntax->first() : nullptr;
            targetFreshArray = ProjectTypeConversion::isNativeArray(target.typeKey) && !target.isReference &&
                               !target.mayAliasUnknownReference && !target.passedToCall && !target.mayAliasThisField &&
                               target.possibleReferenceSourceLocals.empty() &&
                               target.possibleReferenceSourceParameters.empty() && initializer != nullptr &&
                               initializer->kind() == ast::AstNodeKind::NewExpression &&
                               std::ranges::none_of(locals_,
                                                    [&](const MethodLocalSymbol& other)
                                                    {
                                                        return std::ranges::find(other.possibleReferenceSourceLocals,
                                                                                 targetName->semanticOrdinal) !=
                                                               other.possibleReferenceSourceLocals.end();
                                                    });
        }
        for (std::size_t viewIdx = currentCallableLocalBase_; viewIdx < locals_.size(); ++viewIdx)
        {
            const auto& view = locals_[viewIdx];
            // A field view and its unreassigned aliases denote the field value,
            // rather than the enclosing container whose field is protected.
            if (anyField && targetName.has_value() && targetName->kind == ScopeNameKind::Local &&
                targetField != nullptr && targetField->kind() == ast::AstNodeKind::IdentifierExpression &&
                isUnreassignedFieldViewAlias(targetName->semanticOrdinal, view))
            {
                continue;
            }
            // EN: With a liveness point, a view whose last read precedes it no longer protects.
            // ES: Con un punto de vida, una vista cuya ultima lectura lo precede ya no protege.
            // EN: A compiler temporary (`$__nsc_match_...`) is read through the bindings it feeds, not
            //     by name, so its liveness cannot be judged from later uses of its name; `delete[]` of
            //     the array behind `match (a[0].value.Get()) { ref item => ... }` was accepted.
            // ES: Un temporal del compilador (`$__nsc_match_...`) se lee a través de los bindings que
            //     alimenta, no por nombre; su vida no se juzga por usos posteriores de su nombre y el
            //     `delete[]` del arreglo detrás de ese match se aceptaba.
            if (view.methodMemberOrdinal == methodMemberOrdinal && livenessMethod != nullptr &&
                !view.name.starts_with('$') && livenessMethod->syntax != nullptr &&
                !identifierMayBeReadAfter(livenessMethod->syntax, view.name, livenessPoint, view.syntax))
            {
                continue;
            }
            if (view.methodMemberOrdinal != methodMemberOrdinal || !scopeContains(view.scopeOrdinal, scopeOrdinal) ||
                ((targetField == nullptr && !anyField) ||
                 (!anyField &&
                  ((targetField->kind() != ast::AstNodeKind::MemberExpression && !targetIsImplicitField) ||
                   std::ranges::find(view.viewSourceFields, targetField->text()) == view.viewSourceFields.end()) &&
                  std::ranges::find(view.viewSourceFields, "*") == view.viewSourceFields.end())))
            {
                continue;
            }
            std::vector<std::string_view> namedViewFields;
            for (const std::string& field : view.viewSourceFields)
            {
                if (!field.empty() && field != "*" && field != "$this" && field.front() != '@')
                {
                    namedViewFields.push_back(field);
                }
            }
            std::vector<std::string> viewRoots;
            std::vector<std::string_view> viewOwnerTypes;
            for (const std::string& field : view.viewSourceFields)
            {
                if (field == "$this")
                {
                    viewRoots.push_back("T");
                    if (!thisTypeKey.empty())
                    {
                        viewOwnerTypes.push_back(thisTypeKey);
                        for (const std::string_view namedField : namedViewFields)
                        {
                            if (const auto info = lookupFieldInfo(thisTypeKey, namedField);
                                info.has_value() && !info->first.empty())
                            {
                                viewOwnerTypes.push_back(info->first);
                            }
                        }
                    }
                    continue;
                }
                if (field.empty() || field.front() != '@')
                {
                    continue;
                }
                const auto viewName = lookupScopeName(view.scopeOrdinal, field.substr(1));
                if (!viewName.has_value())
                {
                    continue;
                }
                const auto possible = roots(*viewName);
                viewRoots.insert(viewRoots.end(), possible.begin(), possible.end());
                std::string_view viewRootType;
                if (viewName->kind == ScopeNameKind::Local && viewName->semanticOrdinal < locals_.size())
                {
                    viewRootType = locals_[viewName->semanticOrdinal].typeKey;
                }
                else if (viewName->kind == ScopeNameKind::Parameter && enclosingMethod != nullptr &&
                         viewName->semanticOrdinal < enclosingMethod->parameters.size())
                {
                    viewRootType = enclosingMethod->parameters[viewName->semanticOrdinal].typeKey;
                }
                if (!viewRootType.empty())
                {
                    viewOwnerTypes.push_back(viewRootType);
                    for (const std::string_view namedField : namedViewFields)
                    {
                        if (const auto info = lookupFieldInfo(viewRootType, namedField);
                            info.has_value() && !info->first.empty())
                        {
                            viewOwnerTypes.push_back(info->first);
                        }
                    }
                }
            }
            if (anyField && targetIsDirectField && !namedViewFields.empty() &&
                std::ranges::find(namedViewFields, targetField->text()) == namedViewFields.end() &&
                !targetRootTypeKey.empty() && !aggregateIsUnion(targetRootTypeKey) && !viewRoots.empty() &&
                std::ranges::all_of(viewRoots,
                                    [&](const std::string& root)
                                    {
                                        return root != "G" && std::ranges::find(targetRoots, root) != targetRoots.end();
                                    }))
            {
                const auto targetInfo = lookupFieldInfo(targetRootTypeKey, targetField->text());
                const bool targetNoExplicitOffset = targetInfo.has_value() && !targetInfo->second;
                const bool allDistinctNonAliasing =
                    targetNoExplicitOffset &&
                    std::ranges::all_of(
                        namedViewFields,
                        [&](std::string_view viewFieldName)
                        {
                            const auto viewFieldInfo = lookupFieldInfo(targetRootTypeKey, viewFieldName);
                            if (!viewFieldInfo.has_value() || viewFieldInfo->second)
                            {
                                return false;
                            }
                            if (!typesCanAlias(targetTypeKey, viewFieldInfo->first))
                            {
                                return true;
                            }
                            return !isReferenceTypeKey(targetTypeKey) && !isReferenceTypeKey(viewFieldInfo->first);
                        });
                if (allDistinctNonAliasing)
                {
                    continue;
                }
            }
            const bool targetCanAliasView =
                viewOwnerTypes.empty() || std::ranges::any_of(viewOwnerTypes,
                                                              [&](std::string_view viewType)
                                                              {
                                                                  return typesCanAlias(targetTypeKey, viewType);
                                                              });
            const bool overlaps = std::ranges::any_of(
                targetRoots,
                [&](const std::string& target)
                {
                    if (target == "G")
                    {
                        return !viewRoots.empty() && targetCanAliasView;
                    }
                    if (!targetFreshArray && std::ranges::find(viewRoots, "G") != viewRoots.end() && targetCanAliasView)
                    {
                        return true;
                    }
                    if (std::ranges::find(viewRoots, target) != viewRoots.end())
                    {
                        if (target == "T" && !targetIsThis && !namedViewFields.empty())
                        {
                            return targetCanAliasView;
                        }
                        return true;
                    }
                    if (target.starts_with("P") && targetCanAliasView &&
                        std::ranges::any_of(viewRoots,
                                            [](const std::string& root)
                                            {
                                                return root == "T" || root.starts_with("P");
                                            }))
                    {
                        return true;
                    }
                    if (target == "T" && targetCanAliasView &&
                        std::ranges::any_of(viewRoots,
                                            [](const std::string& root)
                                            {
                                                return root.starts_with("P");
                                            }))
                    {
                        return true;
                    }
                    return false;
                });
            if (!overlaps)
            {
                continue;
            }
            return true;
        }
    }
    return false;
}

bool ProjectMethodBodyModel::prepareAssignmentTarget(
    ExpressionResult& left, std::optional<std::size_t>& raiiTargetLocal,
    std::optional<std::size_t>& moveOnlyTargetLocal, std::optional<std::size_t>& moveOnlyTargetParameter,
    std::optional<std::size_t>& assignedUnionStorage, std::optional<std::size_t>& assignedUnionMember,
    bool& arrayElementMoveTarget, bool& ownedArrayElementOwnsStorage, bool& borrowedArrayElementTarget,
    bool& ownedFieldMoveTarget, bool& genericFieldMoveTarget, bool& ownedFieldOwnsStorage, std::string& ownedFieldName,
    std::optional<std::size_t>& getterBindingIndex, bool& ownedSetterMoveTarget, const ast::AstNode* expression,
    std::size_t methodMemberOrdinal, std::size_t scopeOrdinal, diagnostics::DiagnosticEngine& diagnostics)
{
    recordAssignedOutParameter(expression, methodMemberOrdinal, scopeOrdinal);
    classifyDirectAssignmentTarget(left, raiiTargetLocal, moveOnlyTargetLocal, moveOnlyTargetParameter, expression,
                                   methodMemberOrdinal, scopeOrdinal);
    if ((moveOnlyTargetLocal.has_value() || moveOnlyTargetParameter.has_value()) &&
        expression->tokenKind() != TokenKind::Equal)
    {
        // Compound assignment reads the old value; unlike replacement, it cannot
        // operate on a moved-from local and needs the ordinary expression binding.
        left = analyzeExpression(expression->first(), methodMemberOrdinal, scopeOrdinal, diagnostics);
        if (!left.valid)
        {
            return false;
        }
    }
    if (!analyzeAssignmentLeft(left, expression, methodMemberOrdinal, scopeOrdinal, diagnostics))
    {
        return false;
    }
    trackRequiredFieldAssignment(left, methodMemberOrdinal);
    classifyAssignedUnion(assignedUnionStorage, assignedUnionMember, expression, left, methodMemberOrdinal,
                          scopeOrdinal);
    classifyArrayElementAssignmentTarget(arrayElementMoveTarget, ownedArrayElementOwnsStorage,
                                         borrowedArrayElementTarget, expression, left, raiiTargetLocal,
                                         methodMemberOrdinal, scopeOrdinal, diagnostics);
    classifyOwnedFieldAssignmentTarget(ownedFieldMoveTarget, genericFieldMoveTarget, ownedFieldOwnsStorage,
                                       ownedFieldName, left, raiiTargetLocal, arrayElementMoveTarget,
                                       methodMemberOrdinal);
    if ((ownedFieldMoveTarget || arrayElementMoveTarget) && memberModel_ != nullptr &&
        (memberModel_->typeIsMoveOnly(left.typeKey) || ownedFieldOwnsStorage) &&
        hasActiveViewOfStorage(expression->first(), methodMemberOrdinal, scopeOrdinal))
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                           expression->first()->range(), "cannot overwrite owner field while a borrowed view is alive");
        return false;
    }
    if (!ownedFieldMoveTarget && !arrayElementMoveTarget && left.assignmentMemberOrdinal.has_value() &&
        isReferenceTypeKey(left.typeKey) && expression->first() != nullptr &&
        expression->first()->kind() == ast::AstNodeKind::MemberExpression &&
        hasActiveViewOfStorage(expression->first(), methodMemberOrdinal, scopeOrdinal))
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                           expression->first()->range(), "cannot overwrite owner field while a borrowed view is alive");
        return false;
    }
    getterBindingIndex = assignmentGetterBindingIndex(expression, methodMemberOrdinal);
    if (!raiiTargetLocal.has_value() && !arrayElementMoveTarget && !ownedFieldMoveTarget &&
        getterBindingIndex.has_value() && memberModel_ != nullptr)
    {
        const std::size_t getterOrdinal = *calls_[*getterBindingIndex].selectedMemberOrdinal;
        ownedSetterMoveTarget = memberModel_->members()[getterOrdinal].ownsAccessorStorage;
    }
    return true;
}

bool ProjectMethodBodyModel::prepareAssignmentValue(
    ExpressionResult& right, std::optional<std::size_t>& assignmentTargetLocal,
    std::optional<std::size_t>& assignmentTargetParameter, bool& borrowedReassignment, bool& delegateTarget,
    bool& raiiStringAppend, bool& ownsStorageDestination, const ast::AstNode* expression, const ExpressionResult& left,
    const std::optional<std::size_t>& raiiTargetLocal, const std::optional<std::size_t>& moveOnlyTargetLocal,
    const std::optional<std::size_t>& moveOnlyTargetParameter, bool arrayElementMoveTarget,
    bool ownedArrayElementOwnsStorage, bool borrowedArrayElementTarget, bool ownedFieldMoveTarget,
    bool genericFieldMoveTarget, bool ownedFieldOwnsStorage, const std::string& ownedFieldName,
    bool ownedSetterMoveTarget, bool nonOwningPropertySetter, std::size_t methodMemberOrdinal, std::size_t scopeOrdinal,
    diagnostics::DiagnosticEngine& diagnostics)
{
    if (rejectUnavailableAssignmentOwner(expression, raiiTargetLocal, scopeOrdinal, diagnostics))
    {
        return false;
    }
    // L-044: a field write through an owner that a live borrowed call result borrows from. / Escritura de campo a
    //     traves de un dueno prestado por un resultado borrowed vivo.
    if (expression->first() != nullptr && expression->first()->kind() == ast::AstNodeKind::MemberExpression &&
        rejectUseOfCallBorrowedOwner(expression->first(), "write a field of", methodMemberOrdinal, scopeOrdinal,
                                     diagnostics))
    {
        return false;
    }
    if (!raiiTargetLocal.has_value() &&
        rejectUnavailableAssignmentOwner(expression, moveOnlyTargetLocal, scopeOrdinal, diagnostics))
    {
        return false;
    }
    if (moveOnlyTargetParameter.has_value() && hasActiveBorrowOfOwnedParameter(*moveOnlyTargetParameter, scopeOrdinal))
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                           expression->first()->range(),
                           "cannot overwrite owner parameter while a borrowed local is alive");
        return false;
    }
    delegateTarget = isDelegateTypeKey(left.typeKey);
    right = analyzeAssignmentRight(expression, left, raiiTargetLocal, moveOnlyTargetLocal, moveOnlyTargetParameter,
                                   arrayElementMoveTarget, ownedFieldMoveTarget, genericFieldMoveTarget,
                                   ownedSetterMoveTarget, methodMemberOrdinal, scopeOrdinal, diagnostics);
    if (!right.valid || rejectMoveOnlyAssignmentCopy(expression, left, right, diagnostics))
    {
        return false;
    }
    if (moveOnlyTargetLocal.has_value() && expression->tokenKind() != TokenKind::Equal &&
        (movedRaiiLocals_.contains(*moveOnlyTargetLocal) || maybeMovedRaiiLocals_.contains(*moveOnlyTargetLocal)))
    {
        diagnostics.report(diagnostics::DiagnosticId::NS3020InvalidValueCategory,
                           diagnostics::DiagnosticSeverity::Error, expression->range(),
                           "compound assignment target is moved by its right-hand side");
        return false;
    }
    if (moveOnlyTargetParameter.has_value() && expression->tokenKind() != TokenKind::Equal &&
        (movedOwnedParameters_.contains(*moveOnlyTargetParameter) ||
         maybeMovedOwnedParameters_.contains(*moveOnlyTargetParameter)))
    {
        diagnostics.report(diagnostics::DiagnosticId::NS3020InvalidValueCategory,
                           diagnostics::DiagnosticSeverity::Error, expression->range(),
                           "compound assignment target is moved by its right-hand side");
        return false;
    }
    raiiStringAppend = raiiTargetLocal.has_value() && expression->tokenKind() == TokenKind::PlusEqual &&
                       left.typeKey == "builtin:string" &&
                       (right.typeKey == "builtin:string" || right.typeKey == "string-literal");
    classifyNamedAssignmentTarget(assignmentTargetLocal, assignmentTargetParameter, expression, scopeOrdinal);
    // Partial protection: match only a recorded exact local source. Unknown
    // sources remain unresolved and must not be interpreted as disjoint.
    if (assignmentTargetLocal.has_value())
    {
        const MethodLocalSymbol& target = locals_[*assignmentTargetLocal];
        const MethodEscapeOrigin& origin = target.referenceEscapeOrigin;
        if (target.isReference && origin.kind == MethodEscapeOriginKind::CurrentFrameLocal &&
            origin.ordinal.has_value() && *origin.ordinal < locals_.size() &&
            target.referencePlaceKey == "L" + std::to_string(*origin.ordinal))
        {
            const std::size_t ownerOrdinal = *origin.ordinal;
            const MethodLocalSymbol& owner = locals_[ownerOrdinal];
            if (!owner.isReference && !owner.isStatic && owner.isMoveOnly &&
                owner.methodMemberOrdinal == methodMemberOrdinal && scopeContains(owner.scopeOrdinal, scopeOrdinal))
            {
                for (std::size_t viewIdx = currentCallableLocalBase_; viewIdx < locals_.size(); ++viewIdx)
                {
                    const MethodLocalSymbol& view = locals_[viewIdx];
                    if (view.methodMemberOrdinal != methodMemberOrdinal ||
                        !scopeContains(view.scopeOrdinal, scopeOrdinal))
                    {
                        continue;
                    }
                    const bool matches = std::ranges::any_of(view.viewSourceIdentities,
                                                             [ownerOrdinal](const ViewSourceIdentity& source)
                                                             {
                                                                 return source.kind == ViewSourceIdentityKind::Local &&
                                                                        source.ordinal == ownerOrdinal;
                                                             });
                    if (!matches)
                    {
                        continue;
                    }
                    diagnostics.report(diagnostics::DiagnosticId::InvalidOperand,
                                       diagnostics::DiagnosticSeverity::Error, expression->first()->range(),
                                       "cannot overwrite owner '" + owner.name + "' while a borrowed local is alive");
                    return false;
                }
            }
        }
    }
    if (delegateTarget &&
        rejectUnavailableAssignmentOwner(expression, assignmentTargetLocal, scopeOrdinal, diagnostics))
    {
        return false;
    }
    if (assignmentTargetParameter.has_value() && typeKeyIsViewLike(right.typeKey))
    {
        const ClassMemberSymbol* caller = methodSymbol(methodMemberOrdinal);
        if (caller != nullptr && *assignmentTargetParameter < caller->parameters.size() &&
            (caller->parameters[*assignmentTargetParameter].passKind == ParameterPassKind::Ref ||
             caller->parameters[*assignmentTargetParameter].passKind == ParameterPassKind::Out))
        {
            MethodLocalSymbol sources;
            collectViewSourceFields(sources, expression->second(), scopeOrdinal);
            for (const std::string& source : sources.viewSourceFields)
            {
                if (source.size() <= 1 || source.front() != '@')
                {
                    continue;
                }
                const std::string_view rootName = std::string_view(source).substr(1);
                const auto root = lookupScopeName(scopeOrdinal, rootName);
                if (!root.has_value())
                {
                    continue;
                }
                const bool localOwner = root->kind == ScopeNameKind::Local && root->semanticOrdinal < locals_.size() &&
                                        !locals_[root->semanticOrdinal].isStatic;
                const bool consumedParameter =
                    root->kind == ScopeNameKind::Parameter && root->semanticOrdinal < caller->parameters.size() &&
                    caller->parameters[root->semanticOrdinal].passKind == ParameterPassKind::Value &&
                    (caller->parameters[root->semanticOrdinal].ownership == sema::OwnershipKind::Owned ||
                     (memberModel_ != nullptr &&
                      memberModel_->typeIsMoveOnly(caller->parameters[root->semanticOrdinal].typeKey)));
                if (!localOwner && !consumedParameter)
                {
                    continue;
                }
                diagnostics.report(diagnostics::DiagnosticId::NS3020InvalidValueCategory,
                                   diagnostics::DiagnosticSeverity::Error, expression->first()->range(),
                                   "view output cannot outlive its possible owner '" + std::string(rootName) + "'");
                return false;
            }
        }
    }
    if (tupleTypeKeyContainsView(right.typeKey))
    {
        const bool localDestination = assignmentTargetLocal.has_value() && *assignmentTargetLocal < locals_.size() &&
                                      !locals_[*assignmentTargetLocal].isStatic;
        if (!localDestination)
        {
            diagnostics.report(diagnostics::DiagnosticId::InvalidAssignmentTarget,
                               diagnostics::DiagnosticSeverity::Error, expression->first()->range(),
                               "tuple containing a borrowed view cannot be stored outside a tracked local");
            return false;
        }
    }
    if (!validateAssignmentTargetStorage(expression, right, assignmentTargetLocal, scopeOrdinal, diagnostics))
    {
        return false;
    }
    // EN: PC1. A field of `this` that receives a pointer to an object in storage the program only borrows is
    //     remembered for this body, so `delete this.field` is refused here as it is for a local. A field is
    //     reachable from every method of the type, and nothing in the body model answers what another method
    //     stores in it, so the set only grows and says nothing beyond this body.
    // ES: PC1. Un campo de `this` que recibe un puntero a un objeto en almacenamiento prestado se recuerda
    //     para este cuerpo, asi `delete this.campo` se rechaza aqui como para un local. Un campo es alcanzable
    //     desde todo metodo del tipo y el modelo de cuerpos no responde que guarda otro metodo en el, asi que
    //     el conjunto solo crece y no dice nada fuera de este cuerpo.
    if (right.storageOwnership == sema::OwnershipKind::Borrowed && expression->first() != nullptr)
    {
        if (const MethodNameBinding* assigned = nameBinding(expression->first(), methodMemberOrdinal);
            assigned != nullptr && !assigned->name.empty() &&
            (assigned->kind == MethodNameBindingKind::ImplicitField ||
             assigned->kind == MethodNameBindingKind::ExplicitThisField))
        {
            borrowedStorageFields_.insert(assigned->name);
        }
    }
    // A null initializer has no storage. A later heap transfer still needs
    // destroy-and-free at scope exit. Never promote frame or placement storage.
    if (assignmentTargetLocal && *assignmentTargetLocal < locals_.size() && isReferenceTypeKey(left.typeKey))
    {
        MethodLocalSymbol& local = locals_[*assignmentTargetLocal];
        if (local.isRaii && !local.isScope && local.syntax && local.syntax->first() &&
            local.syntax->first()->kind() == ast::AstNodeKind::NullLiteralExpression)
        {
            if (right.storageOwnership == sema::OwnershipKind::Borrowed)
            {
                local.storageOwnership = sema::OwnershipKind::Borrowed;
            }
            else if (local.storageOwnership == sema::OwnershipKind::None &&
                     right.storageOwnership == sema::OwnershipKind::Owned)
            {
                local.storageOwnership = sema::OwnershipKind::Owned;
            }
        }
    }
    if (delegateTarget && assignmentTargetLocal.has_value() && *assignmentTargetLocal < locals_.size() &&
        expression->second() != nullptr)
    {
        auto& sources = locals_[*assignmentTargetLocal].possibleDelegateSources;
        if (std::ranges::find(sources, expression->second()) == sources.end())
        {
            sources.push_back(expression->second());
        }
    }
    // Remember reference values written into a native array: a view of an
    // element's owner may alias the source even when the array is unowned.
    if (arrayElementMoveTarget && isReferenceTypeKey(left.typeKey) && expression->first() != nullptr &&
        expression->second() != nullptr && expression->first()->kind() == ast::AstNodeKind::IndexExpression &&
        expression->first()->first() != nullptr &&
        expression->first()->first()->kind() == ast::AstNodeKind::IdentifierExpression)
    {
        const auto array = lookupScopeName(scopeOrdinal, expression->first()->first()->text());
        if (array.has_value() && array->kind == ScopeNameKind::Local && array->semanticOrdinal < locals_.size() &&
            ProjectTypeConversion::isNativeArray(locals_[array->semanticOrdinal].typeKey))
        {
            MethodLocalSymbol& storage = locals_[array->semanticOrdinal];
            std::vector<const ast::AstNode*> pending{expression->second()};
            while (!pending.empty())
            {
                const ast::AstNode* current = pending.back();
                pending.pop_back();
                if (current == nullptr)
                {
                    continue;
                }
                if (current->kind() == ast::AstNodeKind::ConditionalExpression)
                {
                    pending.push_back(current->second());
                    pending.push_back(current->third());
                    continue;
                }
                if (current->kind() == ast::AstNodeKind::IndexExpression)
                {
                    pending.push_back(current->first());
                    continue;
                }
                if (current->kind() == ast::AstNodeKind::ObjectCreationExpression ||
                    current->kind() == ast::AstNodeKind::NullLiteralExpression)
                {
                    continue;
                }
                const MethodNameBinding* source = nameBinding(current, methodMemberOrdinal);
                if (source != nullptr && source->kind == MethodNameBindingKind::Local &&
                    source->localOrdinal.has_value())
                {
                    appendUniqueOrdinal(storage.possibleReferenceSourceLocals, *source->localOrdinal);
                }
                else if (source != nullptr && source->kind == MethodNameBindingKind::Parameter &&
                         source->parameterOrdinal.has_value())
                {
                    appendUniqueOrdinal(storage.possibleReferenceSourceParameters, *source->parameterOrdinal);
                }
                else if (source != nullptr && source->kind == MethodNameBindingKind::ExplicitObjectField &&
                         source->receiverSyntax != nullptr)
                {
                    pending.push_back(source->receiverSyntax);
                }
                else
                {
                    storage.mayAliasUnknownReference = true;
                }
            }
            const ast::AstNode* initial = storage.syntax != nullptr ? storage.syntax->first() : nullptr;
            if (initial != nullptr && initial->kind() == ast::AstNodeKind::IdentifierExpression &&
                expression->second()->kind() != ast::AstNodeKind::ObjectCreationExpression)
            {
                for (std::size_t localIdx = currentCallableLocalBase_; localIdx < locals_.size(); ++localIdx)
                {
                    MethodLocalSymbol& local = locals_[localIdx];
                    if (local.methodMemberOrdinal == methodMemberOrdinal &&
                        ProjectTypeConversion::isNativeArray(local.typeKey))
                    {
                        local.mayAliasUnknownReference = true;
                    }
                }
            }
        }
    }
    // A published array may later be filled through a field without being
    // passed to the call that mutates it.
    if (expression->first() != nullptr && expression->second() != nullptr &&
        ProjectTypeConversion::isNativeArray(recordedExpressionTypeKey(expression->second(), methodMemberOrdinal)))
    {
        const MethodNameBinding* target = nameBinding(expression->first(), methodMemberOrdinal);
        if (target != nullptr && (target->kind == MethodNameBindingKind::StaticField ||
                                  target->kind == MethodNameBindingKind::NamespaceState ||
                                  target->kind == MethodNameBindingKind::ImplicitField ||
                                  target->kind == MethodNameBindingKind::ExplicitThisField ||
                                  target->kind == MethodNameBindingKind::ExplicitObjectField))
        {
            for (std::size_t localIdx = currentCallableLocalBase_; localIdx < locals_.size(); ++localIdx)
            {
                MethodLocalSymbol& local = locals_[localIdx];
                if (local.methodMemberOrdinal == methodMemberOrdinal &&
                    ProjectTypeConversion::isNativeArray(local.typeKey))
                {
                    local.mayAliasUnknownReference = true;
                }
            }
        }
    }
    if (assignmentTargetLocal.has_value() && *assignmentTargetLocal < locals_.size() &&
        (isReferenceTypeKey(locals_[*assignmentTargetLocal].typeKey) ||
         locals_[*assignmentTargetLocal].typeKey.ends_with("[]") ||
         locals_[*assignmentTargetLocal].typeKey.ends_with("*")) &&
        expression->second() != nullptr)
    {
        std::vector<const ast::AstNode*> sourcesToInspect{expression->second()};
        std::unordered_set<const ast::AstNode*> seenSources;
        const bool pointerTarget = locals_[*assignmentTargetLocal].typeKey.ends_with("*");
        while (!sourcesToInspect.empty())
        {
            const ast::AstNode* current = sourcesToInspect.back();
            sourcesToInspect.pop_back();
            if (current == nullptr || (pointerTarget && !seenSources.insert(current).second))
            {
                continue;
            }
            if (ProjectTypeConversion::isNativeArray(locals_[*assignmentTargetLocal].typeKey) &&
                (current->kind() == ast::AstNodeKind::NewExpression ||
                 current->kind() == ast::AstNodeKind::CollectionExpression) &&
                current->auxiliaryText() == "inferred-array-initializer")
            {
                for (const ast::AstNode* element : current->children())
                {
                    if (element != nullptr)
                    {
                        sourcesToInspect.push_back(element);
                    }
                }
                continue;
            }
            if (current->kind() == ast::AstNodeKind::SpreadElementExpression &&
                ProjectTypeConversion::isNativeArray(locals_[*assignmentTargetLocal].typeKey))
            {
                sourcesToInspect.push_back(current->first());
                continue;
            }
            if (current->kind() == ast::AstNodeKind::ConditionalExpression)
            {
                sourcesToInspect.push_back(current->second());
                sourcesToInspect.push_back(current->third());
                continue;
            }
            if (current->kind() == ast::AstNodeKind::IndexExpression)
            {
                sourcesToInspect.push_back(current->first());
                continue;
            }
            const MethodNameBinding* source = nameBinding(current, methodMemberOrdinal);
            if (isReferenceTypeKey(locals_[*assignmentTargetLocal].typeKey) &&
                (current->kind() == ast::AstNodeKind::CallExpression ||
                 (source != nullptr && (source->kind == MethodNameBindingKind::StaticField ||
                                        source->kind == MethodNameBindingKind::NamespaceState))))
            {
                locals_[*assignmentTargetLocal].mayAliasUnknownReference = true;
            }
            if (source != nullptr && (source->kind == MethodNameBindingKind::ImplicitField ||
                                      source->kind == MethodNameBindingKind::ExplicitThisField))
            {
                locals_[*assignmentTargetLocal].mayAliasThisField = true;
            }
            else if (source != nullptr && source->kind == MethodNameBindingKind::Local &&
                     source->localOrdinal.has_value())
            {
                auto& sources = locals_[*assignmentTargetLocal].possibleReferenceSourceLocals;
                if (std::ranges::find(sources, *source->localOrdinal) == sources.end())
                {
                    sources.push_back(*source->localOrdinal);
                }
            }
            else if (source != nullptr && source->kind == MethodNameBindingKind::Parameter &&
                     source->parameterOrdinal.has_value())
            {
                auto& sources = locals_[*assignmentTargetLocal].possibleReferenceSourceParameters;
                if (std::ranges::find(sources, *source->parameterOrdinal) == sources.end())
                {
                    sources.push_back(*source->parameterOrdinal);
                }
            }
            else if (source != nullptr && source->kind == MethodNameBindingKind::ExplicitObjectField &&
                     source->receiverSyntax != nullptr)
            {
                sourcesToInspect.push_back(source->receiverSyntax);
            }
            if (pointerTarget)
            {
                if (current->first() != nullptr)
                {
                    sourcesToInspect.push_back(current->first());
                }
                if (current->second() != nullptr)
                {
                    sourcesToInspect.push_back(current->second());
                }
                if (current->third() != nullptr)
                {
                    sourcesToInspect.push_back(current->third());
                }
                for (const ast::AstNode* child : current->children())
                {
                    if (child != nullptr)
                    {
                        sourcesToInspect.push_back(child);
                    }
                }
            }
        }
    }
    if (!recordViewAssignmentRoot(expression, scopeOrdinal, diagnostics))
    {
        return false;
    }
    if (!analyzeBorrowedReassignment(borrowedReassignment, expression, left, right, assignmentTargetLocal,
                                     assignmentTargetParameter, methodMemberOrdinal, scopeOrdinal, diagnostics))
    {
        return false;
    }
    if (rejectBorrowedAssignmentEscape(expression, left, right, borrowedReassignment, methodMemberOrdinal, scopeOrdinal,
                                       diagnostics))
    {
        return false;
    }
    // EN: Freeze DEC-10: the caught exception stays in its handler.
    // ES: Congelamiento DEC-10: la excepcion atrapada se queda en su handler.
    if (rejectCaughtExceptionAssignment(expression, assignmentTargetLocal, scopeOrdinal, diagnostics))
    {
        return false;
    }
    // EN: Freeze P10: an exception parameter is a loan that stays in its call.
    // ES: Congelamiento P10: un parametro de excepcion es un prestamo que se queda en su llamada.
    if (rejectExceptionLoanAssignment(expression, assignmentTargetLocal, methodMemberOrdinal, scopeOrdinal,
                                      diagnostics))
    {
        return false;
    }
    // L-090: an instance `operator=` call mutates the target object without replacing an owning local/field slot.
    if (hasInstanceAssignOperatorCandidate(expression, left, right))
    {
        return true;
    }
    if (!nonOwningPropertySetter &&
        rejectOwnerCopyAssignment(expression, borrowedReassignment, borrowedArrayElementTarget, raiiTargetLocal,
                                  methodMemberOrdinal, scopeOrdinal, diagnostics))
    {
        return false;
    }
    ownsStorageDestination = ownedFieldOwnsStorage || ownedArrayElementOwnsStorage;
    if (!validateOwningStorageAssignment(expression, right, ownedFieldOwnsStorage, ownedArrayElementOwnsStorage,
                                         ownedFieldName, diagnostics))
    {
        return false;
    }
    if (delegateTarget && expression->tokenKind() != TokenKind::Equal)
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                           expression->range(),
                           "Stage 42 delegates are single-cast values; use an event for +=/-= multicast subscription");
        return false;
    }
    return validateRaiiAssignmentTarget(expression, right, raiiTargetLocal, raiiStringAppend, diagnostics) &&
           validateMoveOnlyAssignmentTarget(expression, moveOnlyTargetLocal, moveOnlyTargetParameter, diagnostics);
}

ProjectMethodBodyModel::ExpressionResult ProjectMethodBodyModel::finishAssignment(
    const ast::AstNode* expression, ExpressionResult left, const ExpressionResult& right,
    const std::optional<std::size_t>& getterBindingIndex, const std::optional<std::size_t>& raiiTargetLocal,
    const std::optional<std::size_t>& assignmentTargetLocal, const std::optional<std::size_t>& moveOnlyTargetLocal,
    const std::optional<std::size_t>& moveOnlyTargetParameter, const std::optional<std::size_t>& assignedUnionStorage,
    const std::optional<std::size_t>& assignedUnionMember, bool ownedFieldOwnsStorage,
    bool ownedArrayElementOwnsStorage, bool raiiStringAppend, bool ownsStorageDestination,
    std::size_t methodMemberOrdinal, std::size_t scopeOrdinal, diagnostics::DiagnosticEngine& diagnostics)
{
    const MethodCallBinding* getterBinding = assignmentSetterGetter(getterBindingIndex);
    if (getterBinding != nullptr)
    {
        return analyzePropertySetterAssignment(expression, left, right, *getterBinding, methodMemberOrdinal,
                                               scopeOrdinal, diagnostics);
    }
    if (const std::optional<ExpressionResult> extensionAssignment =
            analyzeExtensionPropertyAssignment(expression, left, methodMemberOrdinal, scopeOrdinal, diagnostics))
    {
        return *extensionAssignment;
    }
    // EN: `p?.Field = value` converts like `p?[i] = value`: the conditional write skipped the
    //     implicit-conversion check, so a string or a narrowing long reached an int field (LKF-280).
    // ES: `p?.Campo = valor` convierte como `p?[i] = valor`: la escritura condicional omitía la
    //     conversión implícita y un string o un long que estrecha llegaba a un campo int (LKF-280).
    // EN: LKF-444: the owned-destination classifiers above recognize only `a[i]` and `p.F`, so the
    //     null-conditional forms are classified here from the recorded receiver and member.
    // ES: LKF-444: los clasificadores de destino owned de arriba solo reconocen `a[i]` y `p.F`, así que
    //     las formas condicionales nulas se clasifican aquí con el receptor y el miembro registrados.
    const auto nullConditionalOwnsStorage = [&](bool alreadyOwned) -> bool
    {
        if (alreadyOwned || expression->first() == nullptr)
        {
            return alreadyOwned;
        }
        if (!isReferenceTypeKey(left.typeKey) && left.typeKey != "builtin:string")
        {
            return false;
        }
        if (expression->first()->kind() == ast::AstNodeKind::NullConditionalMemberExpression)
        {
            const MethodNameBinding* field = nameBinding(expression->first(), methodMemberOrdinal);
            return field != nullptr && field->candidateMemberOrdinals.size() == 1 && memberModel_ != nullptr &&
                   field->candidateMemberOrdinals[0] < memberModel_->members().size() &&
                   memberModel_->members()[field->candidateMemberOrdinals[0]].kind == ClassMemberKind::Field &&
                   memberModel_->members()[field->candidateMemberOrdinals[0]].declaredOwnership ==
                       sema::OwnershipKind::Owned;
        }
        const ast::AstNode* receiverSyntax = expression->first()->first();
        if (receiverSyntax == nullptr)
        {
            return false;
        }
        const MethodNameBinding* receiverName = nameBinding(receiverSyntax, methodMemberOrdinal);
        if (receiverName != nullptr && receiverName->localOrdinal.has_value() &&
            *receiverName->localOrdinal < locals_.size())
        {
            const MethodLocalSymbol& local = locals_[*receiverName->localOrdinal];
            if (local.isRaii || local.ownership == sema::OwnershipKind::Owned)
            {
                return true;
            }
        }
        const MethodExpressionTypeBinding* receiver = expressionTypeBinding(receiverSyntax, methodMemberOrdinal);
        return receiver != nullptr && receiver->ownership == sema::OwnershipKind::Owned;
    };
    if (expression->tokenKind() == TokenKind::Equal && expression->first() != nullptr &&
        expression->first()->kind() == ast::AstNodeKind::NullConditionalMemberExpression)
    {
        return analyzeNullConditionalIndexAssignment(expression, left, right,
                                                     nullConditionalOwnsStorage(ownedFieldOwnsStorage), diagnostics);
    }
    if (expression->tokenKind() == TokenKind::Equal && expression->first() != nullptr &&
        expression->first()->kind() == ast::AstNodeKind::NullConditionalIndexExpression)
    {
        return analyzeNullConditionalIndexAssignment(
            expression, left, right, nullConditionalOwnsStorage(ownedArrayElementOwnsStorage), diagnostics);
    }
    if (expression->tokenKind() != TokenKind::Equal && expression->first() != nullptr &&
        expression->first()->kind() == ast::AstNodeKind::NullConditionalMemberExpression)
    {
        return analyzeNullConditionalCompoundAssignment(expression, left, right, ownedFieldOwnsStorage, diagnostics);
    }
    if (!left.assignable)
    {
        if (expression->tokenKind() == TokenKind::Equal && isReferenceTypeKey(left.typeKey))
        {
            if (ExpressionResult instanceAssignment; tryInstanceAssignOperator(
                    expression, left, right, methodMemberOrdinal, scopeOrdinal, diagnostics, instanceAssignment))
            {
                return instanceAssignment;
            }
        }
        diagnostics.report(diagnostics::DiagnosticId::InvalidAssignmentTarget, diagnostics::DiagnosticSeverity::Error,
                           expression->first()->range(), "left side of assignment is not assignable");
        return {};
    }
    if (raiiStringAppend)
    {
        left.ownsStorageDestination = true;
        left.assignable = false;
        left.ownership = sema::OwnershipKind::Owned;
        left.ownershipTransfer = true;
        left.ownershipFreshOwner = true;
        invalidateAssignedStorage(expression->first(), scopeOrdinal);
        return left;
    }
    if (expression->tokenKind() == TokenKind::Equal)
    {
        return finishPlainAssignment(expression, left, right, raiiTargetLocal, assignmentTargetLocal,
                                     moveOnlyTargetLocal, moveOnlyTargetParameter, assignedUnionStorage,
                                     assignedUnionMember, ownsStorageDestination, methodMemberOrdinal, scopeOrdinal,
                                     diagnostics);
    }
    if (ProjectTypeConversion::isPointer(left.typeKey))
    {
        return finishPointerCompoundAssignment(expression, left, right, scopeOrdinal, diagnostics);
    }
    // EN: T19-039. `+=`, `-=`, `*=` and `/=` on a C `_Complex` carrier, as C: with a complex right-hand side the
    //     operation is between complexes, and with a real one between the complex and its real type, as the usual
    //     arithmetic conversions give them. As for real values, the right-hand side must convert implicitly to the
    //     target (C# and NativeSharp); the C function does the rest through the target's address.
    // ES: T19-039. `+=`, `-=`, `*=` y `/=` sobre un portador C `_Complex`, como en C: con un lado derecho complejo la
    //     operacion es entre complejos, y con uno real entre el complejo y su tipo real, como las dan las
    //     conversiones aritmeticas usuales. Como con los reales, el lado derecho debe convertir implicitamente al
    //     destino (C# y NativeSharp); la funcion C hace el resto por la direccion del destino.
    if (inheritanceModel_ && memberModel_ && namespaceFunctionModel_)
    {
        if (const auto element = cComplexCarrierElement(*inheritanceModel_, *memberModel_, left.typeKey))
        {
            const TokenKind base = lexer::compoundAssignmentBaseOperator(expression->tokenKind());
            const char* op = base == TokenKind::Plus    ? "Addition"
                             : base == TokenKind::Minus ? "Subtraction"
                             : base == TokenKind::Star  ? "Multiply"
                             : base == TokenKind::Slash ? "Division"
                                                        : nullptr;
            const bool complexRight =
                cComplexCarrierElement(*inheritanceModel_, *memberModel_, right.typeKey).has_value();
            const std::string operand = complexRight ? left.typeKey : *element;
            const ProjectImplicitConversion conversion =
                right.typeKey == operand ? ProjectImplicitConversion{ProjectConversionKind::Identity, 0, right.typeKey,
                                                                     operand, std::nullopt}
                : complexRight           ? classifyImplicit(right.typeKey, left.typeKey, std::nullopt)
                                         : classifyImplicit(right.typeKey, *element, right.integerConstant);
            std::optional<std::size_t> selected;
            if (op && conversion.exists())
            {
                const auto& functions = namespaceFunctionModel_->functions();
                for (std::size_t ordinal = 0; ordinal < functions.size() && !selected; ++ordinal)
                {
                    if (functions[ordinal].name == std::string("__nsc_complex_as_") + op &&
                        functions[ordinal].parameters.size() == 2 &&
                        functions[ordinal].parameters[0].typeKey == left.typeKey + "*" &&
                        functions[ordinal].parameters[1].typeKey == operand &&
                        functions[ordinal].declaredTypeKey == left.typeKey)
                    {
                        selected = ordinal;
                    }
                }
            }
            if (!selected)
            {
                diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                                   expression->range(),
                                   !op ? "compound assignment on a C complex value supports only +=, -=, *= and /="
                                       : "compound assignment cannot convert its right-hand side from '" +
                                             right.typeKey + "' to '" + operand + "'");
                return {};
            }
            NamespaceFunctionCallBinding call;
            call.resolution = MethodCallResolutionKind::Resolved;
            call.syntax = expression;
            call.callerCallableOrdinal = methodMemberOrdinal;
            call.scopeOrdinal = scopeOrdinal;
            call.writtenName = std::string("__nsc_complex_as_") + op;
            call.candidateFunctionOrdinals = {*selected};
            call.viableCandidateFunctionOrdinals = {*selected};
            call.selectedFunctionOrdinal = selected;
            call.selectedConversions = {ProjectImplicitConversion{ProjectConversionKind::Identity, 0,
                                                                  left.typeKey + "*", left.typeKey + "*", std::nullopt},
                                        conversion};
            call.selectedArgumentParameterOrdinals = {0, 1};
            call.selectedArgumentSyntaxes = {expression->first(), expression->second()};
            call.resultTypeKey = left.typeKey;
            call.cComplexCompoundAssignment = true;
            storeNamespaceFunctionCall(expression, call);
            invalidateAssignedStorage(expression->first(), scopeOrdinal);
            ExpressionResult result = left;
            result.assignable = false;
            result.addressable = false;
            result.valid = true;
            return result;
        }
    }
    if (ExpressionResult cppCompound;
        tryCppCompoundAssignment(expression, left, right, methodMemberOrdinal, scopeOrdinal, cppCompound))
    {
        return cppCompound;
    }
    ExpressionResult overloaded;
    if (analyzeOverloadedBinary(overloaded, expression, left, right,
                                lexer::compoundAssignmentBaseOperator(expression->tokenKind()), methodMemberOrdinal,
                                scopeOrdinal, diagnostics))
    {
        if (!overloaded.valid)
        {
            return {};
        }
        const MethodCallBinding& binding = calls_.back();
        if (!binding.selectedMemberOrdinal.has_value() || memberModel_ == nullptr ||
            *binding.selectedMemberOrdinal >= memberModel_->members().size())
        {
            return {};
        }
        const auto& parameters = memberModel_->members()[*binding.selectedMemberOrdinal].parameters;
        if (parameters.size() != 2 || binding.selectedConversions.size() != 2 ||
            binding.selectedConversions[0].kind != ProjectConversionKind::Identity ||
            parameters[0].passKind == ParameterPassKind::Out || parameters[1].passKind == ParameterPassKind::Out)
        {
            diagnostics.report(
                diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error, expression->range(),
                "compound user operator requires an unconverted destination and value, in or ref parameters");
            return {};
        }
        const bool valueNeedsDrop = memberModel_->typeRequiresValueDrop(left.typeKey);
        const ClassMemberSymbol* caller = methodSymbol(methodMemberOrdinal);
        const bool ownedValueParameter =
            moveOnlyTargetParameter.has_value() && caller != nullptr &&
            *moveOnlyTargetParameter < caller->parameters.size() &&
            caller->parameters[*moveOnlyTargetParameter].ownership == sema::OwnershipKind::Owned;
        const ast::AstNode* targetSyntax = expression->first();
        const MethodExpressionTypeBinding* arrayReceiver =
            targetSyntax != nullptr && targetSyntax->kind() == ast::AstNodeKind::IndexExpression &&
                    targetSyntax->first() != nullptr
                ? expressionTypeBinding(targetSyntax->first(), methodMemberOrdinal)
                : nullptr;
        const bool nativeArrayTarget =
            arrayReceiver != nullptr && ProjectTypeConversion::isNativeArray(arrayReceiver->typeKey);
        const std::optional<ScopeName> rightName =
            expression->second() != nullptr && expression->second()->kind() == ast::AstNodeKind::IdentifierExpression
                ? lookupScopeName(scopeOrdinal, expression->second()->text())
                : std::nullopt;
        const bool distinctLocalRef =
            rightName.has_value() && rightName->kind == ScopeNameKind::Local &&
            (nativeArrayTarget || ownedValueParameter ||
             (moveOnlyTargetLocal.has_value() && rightName->semanticOrdinal != *moveOnlyTargetLocal)) &&
            rightName->semanticOrdinal < locals_.size() && !locals_[rightName->semanticOrdinal].isReference &&
            locals_[rightName->semanticOrdinal].ownership != sema::OwnershipKind::Borrowed;
        if (isReferenceTypeKey(left.typeKey) ||
            (valueNeedsDrop &&
             ((!moveOnlyTargetLocal.has_value() && !ownedValueParameter && !nativeArrayTarget) ||
              (!nativeArrayTarget && expression->first()->kind() != ast::AstNodeKind::IdentifierExpression) ||
              parameters[0].passKind != ParameterPassKind::In ||
              (parameters[1].passKind == ParameterPassKind::Ref && !distinctLocalRef))))
        {
            diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                               expression->range(),
                               "compound user operator does not support this destination or parameter passing mode");
            return {};
        }
        if (valueNeedsDrop && overloaded.typeKey != left.typeKey)
        {
            diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                               expression->range(),
                               "a destructible compound destination requires an operator returning its own type");
            return {};
        }
        if (overloaded.typeKey != left.typeKey)
        {
            const ProjectImplicitConversion conversion =
                classifyImplicit(overloaded.typeKey, left.typeKey, overloaded.integerConstant);
            if (conversion.kind != ProjectConversionKind::UserDefinedImplicit ||
                !conversion.userDefinedMemberOrdinal.has_value() ||
                *conversion.userDefinedMemberOrdinal >= memberModel_->members().size() ||
                isReferenceTypeKey(overloaded.typeKey) || memberModel_->typeRequiresValueDrop(overloaded.typeKey) ||
                memberModel_->members()[*conversion.userDefinedMemberOrdinal].parameters.size() != 1 ||
                memberModel_->members()[*conversion.userDefinedMemberOrdinal].parameters[0].passKind !=
                    ParameterPassKind::Value)
            {
                diagnostics.report(
                    diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                    expression->range(),
                    "compound operator result must have the destination type or an implicit user conversion");
                return {};
            }
        }
        left.assignable = false;
        invalidateAssignedStorage(expression->first(), scopeOrdinal);
        return left;
    }
    return finishNumericCompoundAssignment(expression, left, right, methodMemberOrdinal, scopeOrdinal, diagnostics);
}

ProjectMethodBodyModel::ExpressionResult
ProjectMethodBodyModel::analyzeAssignment(const ast::AstNode* expression, std::size_t methodMemberOrdinal,
                                          std::size_t scopeOrdinal, diagnostics::DiagnosticEngine& diagnostics)
{
    recordReferenceFieldAssignmentOrigin(expression, methodMemberOrdinal, scopeOrdinal, diagnostics);
    reportScopeAssignmentEscape(expression, scopeOrdinal, diagnostics);
    // ES: Un literal de cadena guardado en un elemento de un array local: ese slot no pertenece al
    // array (el literal dura todo el proceso), así que un `delete[]` posterior libera sólo el bloque.
    // EN: A string literal stored into an element of a local array: that slot does not belong to
    // the array (the literal lasts for the whole process), so a later `delete[]` releases the
    // block only.
    // EN: `a[i] ??= "text"` stores the same literal on its fallback path (LKF-277).
    // ES: `a[i] ??= "texto"` guarda el mismo literal en su rama de respaldo (LKF-277).
    if ((expression->tokenKind() == TokenKind::Equal || expression->tokenKind() == TokenKind::QuestionQuestionEqual) &&
        expression->first() != nullptr && expression->second() != nullptr &&
        expression->first()->kind() == ast::AstNodeKind::IndexExpression && expression->first()->first() != nullptr &&
        expression->first()->first()->kind() == ast::AstNodeKind::IdentifierExpression &&
        expression->second()->kind() == ast::AstNodeKind::StringLiteralExpression)
    {
        const std::optional<ScopeName> arrayName = lookupScopeName(scopeOrdinal, expression->first()->first()->text());
        if (arrayName.has_value() && arrayName->kind == ScopeNameKind::Local &&
            arrayName->semanticOrdinal < locals_.size())
        {
            locals_[arrayName->semanticOrdinal].borrowedElementSlots = true;
        }
    }
    if (assignmentConflictsWithIterationBorrow(expression, scopeOrdinal, diagnostics))
    {
        return {};
    }
    if (expression->tokenKind() == TokenKind::QuestionQuestionEqual)
    {
        return analyzeNullCoalescingAssignment(expression, methodMemberOrdinal, scopeOrdinal, diagnostics);
    }
    if (expression->tokenKind() == TokenKind::Equal && expression->first() != nullptr &&
        expression->first()->kind() == ast::AstNodeKind::TupleExpression)
    {
        return analyzeTupleDeconstructionAssignment(expression, methodMemberOrdinal, scopeOrdinal, diagnostics);
    }

    // Stage 52: a plain (non-RAII-local) assignment target may still be a legitimate move(...)
    // destination when it is itself a direct native array element -- e.g. EnsureCapacity's
    // "grown[i] = move(items[i]);" while growing a generic owned T[] backing store to relocate
    // an element from the old array into the new one. This is the exact "single owning slot"
    // invariant move(...) exists to preserve; it just involves two array slots rather than a
    // named RAII local/parameter on either side. The RHS move(...)'s own array-element-source
    // check (see the MoveExpression case in analyzeExpression) independently verifies the
    // source; this only widens which assignment TARGETS are allowed to receive it.
    // SHR-005: y el ARREGLO FIJO, por la misma razon y con la misma forma. La fuente
    // `move(buf[i])` se admite unas mil lineas mas arriba con esta misma condicion doble; si
    // solo se admitiera de un lado, `dst[i] = move(src[j])` compilaria en una direccion y no
    // en la otra. La admision de destino es simetrica a la de fuente a proposito.
    // A native array is raw storage, but an array reached through an `owned`/`raii` binding is
    // also the container's owning element store. Moving into one of its reference-like slots
    // therefore has the same replacement contract as writing an `owned` field: the RHS must
    // transfer ownership and the displaced value must be released before the new value is
    // installed. Value elements remain ordinary value stores.
    // Bloque 1 item 1 (owning field storage): a field declared `owned` is a legitimate move(...)
    // destination. Before this, `owned` FIELDS could be declared and parsed -- the Stage 50 syntax
    // tests assert exactly that -- but nothing could ever be put into one, because no assignment
    // target other than a RAII local or an array element admitted a move. The feature was
    // declarable and unusable.
    //
    // Admitting the target is only half of it: a class that owns a field has to RELEASE it, or the
    // transfer would just move the leak. The generated destruction entry now walks the type's owned
    // fields (see ProjectOopMirDispatchTable::ownedFields), so ownership handed to a field is
    // discharged when the object dies, exactly once.
    // True only when the owned field also OWNS a separate allocation (reference type or native
    // string) -- the storage classes whose stores must be ownership transfers. A generic `owned T`
    // field closed over a value type keeps plain assignment: `owned` is the no-op it has always
    // been there, same rule as owned locals and owned parameters.
    //
    // SHR-005, mitad "agregado por valor" -- MEDIDA, y no es un hueco. Esta condicion es la misma
    // que `requiresOwnedDestruction` en ProjectOopLlvmLowerer.cpp:
    //
    //     requiresOwnedDestruction(t)  ==  (t == "builtin:string" || isClassReference(t))
    //     ownedFieldOwnsStorage        ==  (isReferenceTypeKey(t)  || t == "builtin:string")
    //
    // Las dos mitades de la regla --exigir una expresion de transferencia al escribir, y liberar
    // el valor desplazado al bajar-- disparan sobre EXACTAMENTE el mismo conjunto de tipos. Para
    // un struct por valor no dispara ninguna de las dos, que es lo coherente: no hay reserva
    // separada que transferir ni que liberar. Se comprueba contando destrucciones en ejecucion en
    // Stage50_11OwnershipExecutionTests, que es como este proyecto verifica ownership. Lo que
    // quedaba de SHR-005 era el ARREGLO FIJO, y esta arriba, en arrayElementMoveTarget.
    // Bloque 1 item 9 (ownership-aware properties/indexers): find the getter binding NOW, before
    // the right-hand side is analyzed, so `h.Slot = move(a)` and `h[0] = move(a)` can be admitted
    // as ownership transfers.
    //
    // An assignment to a property or indexer is analyzed by first binding the LHS as a GETTER
    // call and then, further down, re-resolving it as a synthetic `set_X` call with the RHS
    // appended as the last argument. That lookup used to live entirely below the RHS analysis,
    // which was exactly the problem: by the time anything knew a setter was involved, the RHS
    // had already been rejected -- `move(...)` is only accepted when the caller passes
    // allowMove, and no property/indexer target ever set it.
    //
    // The binding is recorded by the `left` analysis above, so the callable-aware index can find
    // it directly. It is remembered as an INDEX rather than a pointer: analyzing the RHS can
    // append to calls_ and invalidate a pointer, while an existing ordinal remains stable.
    // The getter carries the property's ownership (see ClassMemberSymbol::ownsAccessorStorage):
    // when the property is declared `owned`, its setter's implicit `value` parameter is an owned
    // parameter, so storing into it through the setter is a real ownership transfer and not a
    // silent aliasing copy. This is the fourth and last legitimate move(...) destination, next to
    // a RAII local, a native array element and an `owned` field.
    // Stage 52: same value-type bypass as the local-declaration case above -- a borrowed value
    // assigned into a plain local/field/parameter whose CLOSED type never needed ownership
    // tracking (a generic T monomorphized to int, bool, a struct, ...) carries no real lifetime
    // to protect.
    // SHR-013: `v = otra;` cambia de que presta `v`, asi que el enraizamiento grabado en la
    // declaracion deja de valer. Se ACUMULA en vez de reemplazarse: tras dos asignaciones en
    // ramas distintas la vista puede venir de cualquiera de las dos, y la respuesta segura es
    // quedarse con la primera que la ate a un local.
    // El destino puede ser el local a secas (`v = ...`) o un ELEMENTO de un arreglo local de
    // vistas (`tokens[i] = ...`). El segundo caso importa tanto como el primero: un
    // `StringView[]` local lleno de vistas de otro local y devuelto despues seria la misma fuga
    // con un nivel de indireccion. El enraizamiento se acumula EN EL ARREGLO, que es el valor
    // que puede escapar.
    // T41: borrowed names are rebindable alias slots.  Reassignment is safe only when the RHS
    // has explicit, named provenance, and every possible owner root is accumulated instead of
    // replacing the old one.  Accumulation is deliberately conservative across branches: after
    // `if (...) view = a; else view = b;`, moving either owner remains forbidden while `view`
    // lives, and returning the view is rejected if either root is a local/owned parameter.
    // Bloque 1: the same rule with an owned PARAMETER as the source. This was the one hole
    // left in the copy-owner contract, and it was a real double free -- measured, not
    // theorised: `set { backing = value; }` on an `owned` property compiled and destroyed the
    // object twice (the field's release plus the parameter's own end-of-scope cleanup).
    //
    // Every other destination already caught it: owned parameter into a RAII local ("RAII
    // ownership cannot be copied or borrowed"), owned parameter into an owned argument
    // ("cannot copy owned value 'value' into owned parameter; use move(value)"), and an owner
    // LOCAL into a field (the check just above). Only "owned parameter into a field" was
    // missing, which is exactly the store the owned-field work of this same block had just
    // made reachable -- the feature opened a destination and the rule that guards every other
    // destination did not follow it there.
    //
    // Same value-type narrowing as everywhere else: `owned` over a type that owns no separate
    // allocation is the no-op it has always been, so copying one is not a double free and must
    // not be reported as one.
    // Bloque 1 (audit finding "overwrite sin transferencia explicita"): every write into a field
    // that OWNS storage must be an ownership-transfer expression -- move(...), new T(...), null,
    // or an owned-returning call. This is the exact set the owned-return check accepts and the
    // owned-local initializer accepts; a field cannot distinguish initialization from assignment,
    // so it takes the full transfer set rather than the locals' stricter move-only assignment
    // rule, and `field = null` is the legitimate Clear operation (release what the slot holds,
    // leave it empty).
    //
    // What this rejects is the remaining silent hole: a PLAIN alias flowing into an owning slot
    // (`h.slot = plainLocal`, `h.slot = someCall()` returning an unqualified reference). Accepting
    // it converted a non-owner reference into effective ownership -- the container would later
    // release an object somebody else still references, or that somebody else separately frees.
    // The identifier-source cases (raii/owned local, owned parameter) are caught above with their
    // own more specific messages; this catches every other non-transfer shape.
    //
    // The release of the displaced value is the OTHER half of the same rule and is handled in the
    // HIR/lowering (see the Assignment case in ProjectOopHirModel): it fires for every one of
    // these forms, not just the move-spelled one -- that asymmetry was a measured leak (0
    // destructions for `= null`, 1 of 2 for `= new`).
    // Resolved above, before the right-hand side was analyzed, so that an `owned` property or
    // indexer could admit move(...) on its RHS. Only now is it safe to take a pointer: nothing
    // appends to calls_ between here and the last use below.
    // A ref indexer getter exposes its returned location directly. It is an ordinary
    // addressable assignment target and must not be rewritten into a nonexistent setter.
    // A readonly getter can expose a value through an `in` receiver, but that does not make
    // the companion setter callable. Property/indexer assignment is rewritten from the
    // recorded getter before the general `!left.assignable` guard below, so preserve the
    // receiver capability explicitly at this boundary.
    // NS304-T09-F02: un setter `init` solo es asignable durante la construccion. Por ahora el
    // contexto permitido es un constructor de la misma declaracion; el object initializer
    // (`new T { X = 1 }`) queda pendiente del rastreo de contexto de inicializacion.
    // ID 82 -- la asignacion COMPUESTA sobre propiedad e indexador. Hasta aqui esto se
    // rechazaba con «compound assignment to a Stage 38 property/indexer is deferred».
    //
    // QUE SIGNIFICA. `p.X += e` es `set_X(p, get_X(p) + e)`. El getter ya esta ligado arriba
    // (getterBinding) porque el analisis del lado izquierdo lo produjo; el setter se resuelve
    // unas lineas mas abajo. Lo unico que falta es decir de que TIPO es el valor que se le
    // pasa al setter, y decirlo con la MISMA regla que gobierna `x += e` sobre un destino
    // corriente -- no con una segunda.
    //
    // LA REGLA, y es literalmente la de mas abajo en esta misma funcion:
    //
    //   1. `commonNumericType(destino, derecho)` tiene que existir: operandos compatibles.
    //   2. el operando derecho tiene que convertir IMPLICITAMENTE al tipo del destino. Esta
    //      es la divergencia deliberada respecto de C# que el ID 81 escribio: C# mete un cast
    //      implicito de vuelta y TRUNCA (`byte b; int n; b += n;` compila); aqui se pide el
    //      cast escrito. Una propiedad no puede ser la excepcion a esa regla.
    //   3. la operacion ocurre ENTERA en el tipo del destino, que es exactamente lo que
    //      `CompoundStore` hace para un destino con direccion (ver su bajada en
    //      ProjectOopHirModel). Por eso el argumento del setter se anota con el tipo del
    //      GETTER y no con el del operando derecho: asi la conversion que registra
    //      resolveSyntheticCall es la identidad y no hay una segunda tabla de promociones.
    //
    // LO QUE HAY QUE DEMOSTRAR APARTE. El receptor y los argumentos del indexador se bajan
    // dos veces --una por llamada-- porque el arbol HIR es de `unique_ptr` y un nodo no se
    // comparte entre dos padres. Sobre la clase de expresiones que acepta
    // isAccessorDestinationReevaluable esa segunda bajada da el mismo valor por construccion;
    // fuera de ella se rechaza con el rango de fuente del subnodo culpable. Ver la
    // declaracion de esa funcion para el argumento completo.
    // El valor que recibe el setter es del tipo del DESTINO, no del operando derecho.
    // Fresco a proposito: copiar `left` arrastraria assignmentMemberOrdinal y la
    // propiedad de ownership del getter a un valor que ya no es ese almacenamiento.
    // NS304-T08-F02 (residual): `receiver.ExtensionProperty = value` lowers to a namespace call
    // `set_ExtensionProperty(receiver, value)`. The getter was auto-invoked while analyzing the
    // left side; the member's extension binding is re-detected here and re-routed to the setter.
    // The setter lives in the same namespace as the getter, not in the call site's
    // namespace (which may merely import it via `using`).
    // NS304-T10-F05: `obj?.Field = value` evaluates the RHS only on the non-null edge.
    // NS304-T10-F05: `arr?[i] = value` — store condicional al null-check del receptor (array nativo).
    // NS304-T10-F06: null-conditional compound assignment evaluates its RHS and performs the
    // read-modify-write only on the non-null edge.
    // NS304-T10-F06: string concat compound — el lowering hace load + concat + store
    // condicional (la propiedad del string viejo se libera en la ruta normal del backend).
    // The concatenation is a fresh owner. Lowering materializes it before releasing the old
    // buffer, then reuses the ordinary owning-store path to replace the same RAII slot.
    // ID 81. DESTINO PUNTERO: `p += n` y `p -= n` avanzan y retroceden POR ELEMENTOS, igual que
    // `p + n`. Ningun otro operador compuesto tiene sentido sobre un puntero, y `void*` queda
    // fuera por la misma razon que en `*p` y en `++p`: no hay tamano que avanzar.
    // ID 81. Y ADEMAS el operando derecho tiene que caber en el tipo del destino. C# aqui mete un
    // cast implicito de vuelta (`byte b; int n; b += n;` compila y TRUNCA); este lenguaje lo
    // rechaza y pide el cast escrito. Es una DIVERGENCIA DELIBERADA de C#, anotada en el doc 79:
    // el resultado se guarda en el destino, y un estrechamiento que el codigo no escribio es
    // justo la clase de perdida silenciosa que este compilador viene rechazando en todas partes.
    // La conversion constante sigue valiendo, asi que `byte b; b += 1;` compila sin ceremonia.
    ExpressionResult left;
    std::optional<std::size_t> raiiTargetLocal;
    std::optional<std::size_t> moveOnlyTargetLocal;
    std::optional<std::size_t> moveOnlyTargetParameter;
    std::optional<std::size_t> assignedUnionStorage;
    std::optional<std::size_t> assignedUnionMember;
    bool arrayElementMoveTarget = false;
    bool ownedArrayElementOwnsStorage = false;
    bool borrowedArrayElementTarget = false;
    bool ownedFieldMoveTarget = false;
    bool genericFieldMoveTarget = false;
    bool ownedFieldOwnsStorage = false;
    std::string ownedFieldName;
    std::optional<std::size_t> getterBindingIndex;
    bool ownedSetterMoveTarget = false;
    if (!prepareAssignmentTarget(left, raiiTargetLocal, moveOnlyTargetLocal, moveOnlyTargetParameter,
                                 assignedUnionStorage, assignedUnionMember, arrayElementMoveTarget,
                                 ownedArrayElementOwnsStorage, borrowedArrayElementTarget, ownedFieldMoveTarget,
                                 genericFieldMoveTarget, ownedFieldOwnsStorage, ownedFieldName, getterBindingIndex,
                                 ownedSetterMoveTarget, expression, methodMemberOrdinal, scopeOrdinal, diagnostics))
    {
        return {};
    }
    if (left.eventMemberOrdinal.has_value())
    {
        return analyzeEventAssignment(expression, left, methodMemberOrdinal, scopeOrdinal, diagnostics);
    }

    ExpressionResult right;
    std::optional<std::size_t> assignmentTargetLocal;
    std::optional<std::size_t> assignmentTargetParameter;
    bool borrowedReassignment = false;
    bool delegateTarget = false;
    bool raiiStringAppend = false;
    bool ownsStorageDestination = false;
    if (!prepareAssignmentValue(
            right, assignmentTargetLocal, assignmentTargetParameter, borrowedReassignment, delegateTarget,
            raiiStringAppend, ownsStorageDestination, expression, left, raiiTargetLocal, moveOnlyTargetLocal,
            moveOnlyTargetParameter, arrayElementMoveTarget, ownedArrayElementOwnsStorage, borrowedArrayElementTarget,
            ownedFieldMoveTarget, genericFieldMoveTarget, ownedFieldOwnsStorage, ownedFieldName, ownedSetterMoveTarget,
            getterBindingIndex.has_value() && !ownedSetterMoveTarget, methodMemberOrdinal, scopeOrdinal, diagnostics))
    {
        return {};
    }
    return finishAssignment(expression, left, right, getterBindingIndex, raiiTargetLocal, assignmentTargetLocal,
                            moveOnlyTargetLocal, moveOnlyTargetParameter, assignedUnionStorage, assignedUnionMember,
                            ownedFieldOwnsStorage, ownedArrayElementOwnsStorage, raiiStringAppend,
                            ownsStorageDestination, methodMemberOrdinal, scopeOrdinal, diagnostics);
}

std::vector<std::size_t> ProjectMethodBodyModel::memberCandidates(std::size_t methodMemberOrdinal,
                                                                  std::string_view name) const
{
    const ClassMemberSymbol* method = methodSymbol(methodMemberOrdinal);
    if (method == nullptr)
    {
        return {};
    }
    return memberCandidatesForType(method->declaringTypeOrdinal, name);
}

std::vector<std::size_t> ProjectMethodBodyModel::memberCandidatesForType(std::size_t typeOrdinal,
                                                                         std::string_view name) const
{
    if (memberModel_ == nullptr)
    {
        return {};
    }

    if (interfaceModel_ != nullptr && interfaceModel_->isInterface(typeOrdinal))
    {
        const InterfaceTypeInfo* info = interfaceModel_->interfaceInfo(typeOrdinal);
        std::vector<std::size_t> result;
        if (info == nullptr)
        {
            return result;
        }
        for (const std::size_t memberOrdinal : info->effectiveMethodMemberOrdinals)
        {
            if (memberOrdinal < memberModel_->members().size() && memberModel_->members()[memberOrdinal].name == name)
            {
                result.push_back(memberOrdinal);
            }
        }
        return result;
    }

    std::optional<std::size_t> current = typeOrdinal;
    while (current.has_value())
    {
        const std::span<const std::size_t> found = memberModel_->findMembers(*current, name);
        std::vector<std::size_t> candidates(found.begin(), found.end());
        if (!candidates.empty())
        {
            return candidates;
        }
        // X3a: a NativeSharp class deriving from a C++ class inherits its C++ base's fields and methods.
        for (const std::size_t memberOrdinal : memberModel_->membersOfType(*current))
        {
            if (memberOrdinal >= memberModel_->members().size())
            {
                continue;
            }
            const ClassMemberSymbol& field = memberModel_->members()[memberOrdinal];
            if (field.kind != ClassMemberKind::Field || field.name != "__nsc_cpp_interface_vptr" ||
                !field.cppInterfaceTypeOrdinal.has_value())
            {
                continue;
            }
            const std::span<const std::size_t> cppFound =
                memberModel_->findMembers(*field.cppInterfaceTypeOrdinal, name);
            candidates.insert(candidates.end(), cppFound.begin(), cppFound.end());
        }
        if (!candidates.empty())
        {
            return candidates;
        }
        current = inheritanceModel_ != nullptr ? inheritanceModel_->baseTypeOrdinal(*current) : std::nullopt;
    }

    // A default selected for a concrete class is also part of that class's static member
    // surface. Reuse the already-coherent interface-table plan instead of rediscovering
    // precedence here: the same member ordinal must serve a direct/constrained call and the
    // corresponding dyn dispatch slot.
    std::vector<std::size_t> defaults;
    if (interfaceModel_ != nullptr)
    {
        std::vector<std::size_t> fallbackPlanOrdinals;
        std::span<const std::size_t> planOrdinals = interfaceModel_->tablePlanOrdinalsForClass(typeOrdinal);
        if (!interfaceModel_->hasTablePlanOrdinalsByClassIndex())
        {
            for (std::size_t ordinal = 0; ordinal < interfaceModel_->tablePlans().size(); ++ordinal)
            {
                if (interfaceModel_->tablePlans()[ordinal].classTypeOrdinal == typeOrdinal)
                {
                    fallbackPlanOrdinals.push_back(ordinal);
                }
            }
            planOrdinals = fallbackPlanOrdinals;
        }
        for (const std::size_t planOrdinal : planOrdinals)
        {
            if (planOrdinal >= interfaceModel_->tablePlans().size())
            {
                continue;
            }
            const ClassInterfaceTablePlan& plan = interfaceModel_->tablePlans()[planOrdinal];
            for (const std::optional<std::size_t> implementation : plan.implementationMemberOrdinals)
            {
                if (!implementation.has_value() || *implementation >= memberModel_->members().size() ||
                    memberModel_->members()[*implementation].name != name ||
                    std::ranges::find(defaults, *implementation) != defaults.end())
                {
                    continue;
                }
                defaults.push_back(*implementation);
            }
        }
    }
    return defaults;
}

std::optional<std::size_t>
ProjectMethodBodyModel::referenceTypeOrdinalForTypeKey(std::string_view typeKey) const noexcept
{
    if (inheritanceModel_ == nullptr)
    {
        return std::nullopt;
    }
    const std::optional<std::size_t> ordinal = inheritanceModel_->typeOrdinalForTypeKey(typeKey);
    if (!ordinal.has_value())
    {
        return std::nullopt;
    }
    if (inheritanceModel_->isClass(*ordinal) || (interfaceModel_ != nullptr && interfaceModel_->isInterface(*ordinal)))
    {
        return ordinal;
    }
    return std::nullopt;
}

std::optional<std::size_t> ProjectMethodBodyModel::namedTypeOrdinalForTypeKey(std::string_view typeKey) const noexcept
{
    if (inheritanceModel_ == nullptr)
    {
        return std::nullopt;
    }
    return inheritanceModel_->typeOrdinalForTypeKey(typeKey);
}

std::optional<std::size_t> ProjectMethodBodyModel::classTypeOrdinalForTypeKey(std::string_view typeKey) const noexcept
{
    if (inheritanceModel_ == nullptr)
    {
        return std::nullopt;
    }
    const std::optional<std::size_t> ordinal = inheritanceModel_->typeOrdinalForTypeKey(typeKey);
    if (!ordinal.has_value() || !inheritanceModel_->isClass(*ordinal))
    {
        return std::nullopt;
    }
    return ordinal;
}

std::optional<std::size_t> ProjectMethodBodyModel::resolveTypeIdentifier(std::size_t contextMemberOrdinal,
                                                                         std::string_view name) const noexcept
{
    const ClassMemberSymbol* context = methodSymbol(contextMemberOrdinal);
    if (context == nullptr || nameLookup_ == nullptr ||
        context->declaringTypeOrdinal >= nameLookup_->namedTypes().size())
    {
        return std::nullopt;
    }

    const NamedTypeDeclaration& contextType = nameLookup_->namedTypes()[context->declaringTypeOrdinal];
    std::optional<std::size_t> fallback;
    bool ambiguous = false;
    for (const std::size_t ordinal : nameLookup_->typeOrdinalsForName(name))
    {
        if (ordinal >= nameLookup_->namedTypes().size())
        {
            continue;
        }
        const NamedTypeDeclaration& candidate = nameLookup_->namedTypes()[ordinal];
        if ((candidate.kind != NamedTypeDeclarationKind::Class && candidate.kind != NamedTypeDeclarationKind::Struct &&
             candidate.kind != NamedTypeDeclarationKind::Enum) ||
            candidate.identity.name() != name)
        {
            continue;
        }
        if (candidate.projectOrdinal == contextType.projectOrdinal &&
            candidate.identity.namespaceSegments() == contextType.identity.namespaceSegments())
        {
            return ordinal;
        }
        if (!fallback.has_value() && !ambiguous)
        {
            fallback = ordinal;
        }
        else
        {
            // Do not guess between ambiguous simple names from other visible namespaces/modules.
            // EN: Stay ambiguous; a third candidate must not become the fallback again (LKF-281).
            // ES: Sigue ambiguo; un tercer candidato no debe volver a ser el respaldo (LKF-281).
            fallback.reset();
            ambiguous = true;
        }
    }
    return fallback;
}

bool ProjectMethodBodyModel::contextHasImplicitThis(std::size_t memberOrdinal) const noexcept
{
    const ClassMemberSymbol* member = methodSymbol(memberOrdinal);
    return member != nullptr && member->hasImplicitThis;
}

bool ProjectMethodBodyModel::contextHasReadonlyReceiver(std::size_t memberOrdinal) const noexcept
{
    const ClassMemberSymbol* member = methodSymbol(memberOrdinal);
    return member != nullptr && member->declaringTypeIsStruct && member->hasImplicitThis && member->isReadonly;
}

bool ProjectMethodBodyModel::readonlyFieldAssignable(const ClassMemberSymbol& field,
                                                     std::size_t contextMemberOrdinal) const noexcept
{
    if (!field.isReadonly || field.isStatic)
    {
        return false;
    }
    const ClassMemberSymbol* context = methodSymbol(contextMemberOrdinal);
    return context != nullptr && context->kind == ClassMemberKind::Constructor &&
           context->declaringTypeOrdinal == field.declaringTypeOrdinal;
}

std::optional<std::size_t> ProjectMethodBodyModel::automaticPropertyBackingField(std::size_t typeOrdinal,
                                                                                 std::string_view propertyName,
                                                                                 bool isStatic) const noexcept
{
    if (memberModel_ == nullptr)
    {
        return std::nullopt;
    }
    for (const std::size_t ordinal : memberModel_->membersOfType(typeOrdinal))
    {
        if (ordinal >= memberModel_->members().size())
        {
            continue;
        }
        const ClassMemberSymbol& member = memberModel_->members()[ordinal];
        if (member.kind == ClassMemberKind::Field && member.isCompilerGenerated && !member.isEventBacking &&
            member.associatedName == propertyName && member.isStatic == isStatic)
        {
            return ordinal;
        }
    }
    return std::nullopt;
}

bool ProjectMethodBodyModel::cppNonTrivialTemporary(const ExpressionResult& value) const noexcept
{
    if (nameLookup_ == nullptr || !value.valid || value.addressable || !value.typeKey.starts_with("type:"))
    {
        return false;
    }
    const auto ordinal = nameLookup_->typeOrdinalForIdentity(std::string_view(value.typeKey).substr(5));
    const auto* imported = ordinal ? nameLookup_->cppImportedType(*ordinal) : nullptr;
    return imported != nullptr && imported->origin == CppImportedTypeOrigin::CppRecord &&
           !nameLookup_->cppTrivialValueEligible(*ordinal);
}

// X2-08: `++x` / `--x` of a C++ object with a prefix operator. / `++x` / `--x` de un objeto C++ con operador prefijo.
bool ProjectMethodBodyModel::tryCppPrefixIncrement(const ast::AstNode* expression, const ExpressionResult& operand,
                                                   std::size_t methodMemberOrdinal, std::size_t scopeOrdinal,
                                                   ExpressionResult& out)
{
    const auto operation = expression->tokenKind();
    const bool dereference = operation == lexer::TokenKind::Star;
    const bool arrow = dereference && expression->auxiliaryText() == "arrow";
    const bool temporary = cppNonTrivialTemporary(operand); // X2-05: `*lib.make(0)`, `++lib.make(1)`
    bool cppPrvalueDeref = false;
    if (dereference && !operand.addressable && nameLookup_ != nullptr && operand.typeKey.starts_with("type:"))
    {
        const auto ord = nameLookup_->typeOrdinalForIdentity(std::string_view(operand.typeKey).substr(5));
        const auto* imp = ord ? nameLookup_->cppImportedType(*ord) : nullptr;
        cppPrvalueDeref = imp != nullptr && imp->origin == CppImportedTypeOrigin::CppRecord;
    }
    if (namespaceFunctionModel_ == nullptr || !operand.typeKey.starts_with("type:") ||
        !(operand.assignable || temporary || (dereference && (operand.addressable || cppPrvalueDeref))) ||
        expression->first() == nullptr ||
        (operation != lexer::TokenKind::PlusPlus && operation != lexer::TokenKind::MinusMinus && !dereference))
    {
        return false;
    }
    const std::string name = arrow                                     ? "__nsc_cpp_arrow"
                             : dereference                             ? "__nsc_cpp_deref"
                             : operation == lexer::TokenKind::PlusPlus ? "__nsc_cpp_prefix++"
                                                                       : "__nsc_cpp_prefix--";
    std::optional<std::size_t> selected;
    const auto& functions = namespaceFunctionModel_->functions();
    for (std::size_t ordinal = 0; ordinal < functions.size(); ++ordinal)
    {
        const auto& function = functions[ordinal];
        if (function.name != name || function.parameters.size() != 1 ||
            !(function.parameters[0].passKind == ParameterPassKind::Ref ||
              (dereference && function.parameters[0].passKind == ParameterPassKind::In)) ||
            function.parameters[0].pointeeTypeKey != operand.typeKey)
        {
            continue;
        }
        // A const receiver only reaches a const operator. / Un receptor const solo alcanza un operador const.
        if (function.parameters[0].passKind == ParameterPassKind::Ref && !operand.assignable && !temporary &&
            !cppPrvalueDeref)
        {
            continue;
        }
        if (arrow && (function.declaredTypeKey.empty() || function.declaredTypeKey.back() != '*'))
        {
            continue;
        }
        if (selected)
        {
            if (!arrow)
            {
                return false;
            }
            const auto previous = functions[*selected].parameters[0].passKind;
            if (previous == function.parameters[0].passKind)
            {
                return false;
            }
            if (previous == ParameterPassKind::Ref)
            {
                continue;
            }
        }
        selected = ordinal;
    }
    if (!selected)
    {
        return false;
    }
    NamespaceFunctionCallBinding call;
    call.resolution = MethodCallResolutionKind::Resolved;
    call.syntax = expression;
    call.callerCallableOrdinal = methodMemberOrdinal;
    call.scopeOrdinal = scopeOrdinal;
    call.writtenName = name;
    call.candidateFunctionOrdinals = {*selected};
    call.viableCandidateFunctionOrdinals = {*selected};
    call.selectedFunctionOrdinal = *selected;
    call.selectedConversions = {ProjectImplicitConversion{ProjectConversionKind::Identity, 0, operand.typeKey + "*",
                                                          operand.typeKey + "*", std::nullopt}};
    call.selectedArgumentParameterOrdinals = {0};
    call.selectedArgumentSyntaxes = {expression->first()};
    call.resultTypeKey = functions[*selected].declaredTypeKey;
    call.cComplexCompoundAssignment = true;
    storeNamespaceFunctionCall(expression, call);
    if (dereference)
    {
        // The result is the operator's: a `T&` is assignable storage, a `const T&` readonly, a value a value.
        // El resultado es el del operador: un `T&` es almacenamiento asignable, `const T&` de solo lectura.
        const auto& function = functions[*selected];
        ExpressionResult result;
        result.typeKey =
            arrow ? function.declaredTypeKey.substr(0, function.declaredTypeKey.size() - 1) : function.declaredTypeKey;
        result.valid = true;
        result.addressable = arrow || function.isReferenceReturn;
        result.assignable =
            arrow ? !(function.cppReturnType && function.cppReturnType->element &&
                      function.cppReturnType->element->isConst)
                  : function.isReferenceReturn && !isReadonlyReferenceReturn(namespaceCallableAdapters()[*selected]);
        result.readonlyReceiver = arrow && !result.assignable;
        result.cppCOrigin = true;
        out = result;
        return true;
    }
    invalidateAssignedStorage(expression->first(), scopeOrdinal);
    ExpressionResult result = operand;
    result.assignable = false;
    result.addressable = false;
    result.valid = true;
    out = result;
    return true;
}

// EN: X2-05. `o = value` where o is a non-trivial C++ record is C++ assignment, not a byte copy: a prvalue (a
//     factory result) uses the operator= C++ selects for an rvalue (move, or copy when there is no move), an lvalue
//     the one for a const lvalue (copy). The call takes o's address and the value's (a prvalue becomes a temporary
//     destroyed at the end of the full expression). A record whose selected operator is deleted or inaccessible is
//     rejected with that reason.
// ES: X2-05. `o = valor` con o un record C++ no trivial es asignacion C++, no copia de bytes: un prvalue usa el
//     operator= que C++ elige para un rvalue (movimiento, o copia si no hay), un lvalue el de un lvalue const. La
//     llamada recibe la direccion de o y la del valor (un prvalue se vuelve un temporal destruido al final de la
//     expresion completa). Si el operador elegido esta borrado o es inaccesible, se rechaza con ese motivo.
bool ProjectMethodBodyModel::hasInstanceAssignOperatorCandidate(const ast::AstNode* expression,
                                                                const ExpressionResult& left,
                                                                const ExpressionResult& right) const
{
    if (memberModel_ == nullptr || nameLookup_ == nullptr || !left.valid || !right.valid ||
        expression->tokenKind() != lexer::TokenKind::Equal || expression->isReference() ||
        !left.typeKey.starts_with("type:") || right.typeKey == "builtin:null")
    {
        return false;
    }
    if (isReferenceTypeKey(left.typeKey) && isFreshObjectCreation(expression->second(), right))
    {
        return false;
    }
    if (expression->auxiliaryText() == "namespace-state-initializer")
    {
        return false;
    }
    const auto ordinal = nameLookup_->typeOrdinalForIdentity(std::string_view(left.typeKey).substr(5));
    if (!ordinal.has_value() || nameLookup_->cppImportedType(*ordinal) != nullptr)
    {
        return false;
    }
    std::optional<std::size_t> cursor = *ordinal;
    std::unordered_set<std::size_t> visited;
    while (cursor.has_value() && visited.insert(*cursor).second)
    {
        for (const std::size_t memberOrd : memberModel_->findMembers(*cursor, "op_Assign"))
        {
            if (memberOrd >= memberModel_->members().size())
            {
                continue;
            }
            const ClassMemberSymbol& sym = memberModel_->members()[memberOrd];
            if (sym.kind != ClassMemberKind::Method || sym.isStatic ||
                sym.accessibility != ClassMemberAccessibility::Public || sym.parameters.size() != 1)
            {
                continue;
            }
            const MethodParameterSymbol& param = sym.parameters[0];
            if (param.passKind == ParameterPassKind::Out)
            {
                continue;
            }
            if (param.passKind == ParameterPassKind::Ref && (!right.assignable || right.readonlyReceiver))
            {
                continue;
            }
            const std::string_view targetKey = param.passKind == ParameterPassKind::Value
                                                   ? std::string_view(param.typeKey)
                                                   : std::string_view(param.pointeeTypeKey);
            if (classifyImportedFlexibleConversion(right, targetKey).exists())
            {
                return true;
            }
        }
        if (inheritanceModel_ == nullptr)
        {
            break;
        }
        cursor = inheritanceModel_->baseTypeOrdinal(*cursor);
    }
    return false;
}

bool ProjectMethodBodyModel::tryInstanceAssignOperator(const ast::AstNode* expression, const ExpressionResult& left,
                                                       const ExpressionResult& right, std::size_t methodMemberOrdinal,
                                                       std::size_t scopeOrdinal,
                                                       diagnostics::DiagnosticEngine& diagnostics,
                                                       ExpressionResult& out)
{
    if (memberModel_ == nullptr || nameLookup_ == nullptr || !left.valid || !right.valid ||
        expression->tokenKind() != lexer::TokenKind::Equal || expression->isReference() ||
        !left.typeKey.starts_with("type:") || right.typeKey == "builtin:null")
    {
        return false;
    }
    // Reference initialization/reassignment with `new SameType(...)` always assigns the reference itself.
    if (isReferenceTypeKey(left.typeKey) && isFreshObjectCreation(expression->second(), right))
    {
        return false;
    }
    // Do not invoke instance operator= on uninitialized static/namespace-state storage.
    if (expression->auxiliaryText() == "namespace-state-initializer")
    {
        return false;
    }
    const auto ordinal = nameLookup_->typeOrdinalForIdentity(std::string_view(left.typeKey).substr(5));
    if (!ordinal.has_value())
    {
        return false;
    }
    if (nameLookup_->cppImportedType(*ordinal) != nullptr)
    {
        return false;
    }
    if (!isReferenceTypeKey(left.typeKey) && (!left.assignable || left.readonlyReceiver))
    {
        return false;
    }

    std::vector<std::size_t> candidates;
    std::optional<std::size_t> cursor = *ordinal;
    std::unordered_set<std::size_t> visited;
    while (cursor.has_value() && visited.insert(*cursor).second)
    {
        for (const std::size_t memberOrd : memberModel_->findMembers(*cursor, "op_Assign"))
        {
            if (memberOrd >= memberModel_->members().size())
            {
                continue;
            }
            const ClassMemberSymbol& sym = memberModel_->members()[memberOrd];
            if (sym.kind != ClassMemberKind::Method || sym.isStatic ||
                sym.accessibility != ClassMemberAccessibility::Public || sym.parameters.size() != 1)
            {
                continue;
            }
            candidates.push_back(memberOrd);
        }
        if (!candidates.empty() || inheritanceModel_ == nullptr)
        {
            break;
        }
        cursor = inheritanceModel_->baseTypeOrdinal(*cursor);
    }
    if (candidates.empty())
    {
        return false;
    }

    std::vector<std::size_t> viable;
    std::optional<std::size_t> bestOrdinal;
    ProjectImplicitConversion bestConversion;
    bool ambiguous = false;

    for (const std::size_t candOrd : candidates)
    {
        const ClassMemberSymbol& sym = memberModel_->members()[candOrd];
        const MethodParameterSymbol& param = sym.parameters[0];
        if (param.passKind == ParameterPassKind::Out)
        {
            continue;
        }
        if (param.passKind == ParameterPassKind::Ref && (!right.assignable || right.readonlyReceiver))
        {
            continue;
        }
        const std::string_view targetKey = param.passKind == ParameterPassKind::Value
                                               ? std::string_view(param.typeKey)
                                               : std::string_view(param.pointeeTypeKey);
        const ProjectImplicitConversion conv = classifyImportedFlexibleConversion(right, targetKey);
        if (!conv.exists())
        {
            continue;
        }
        viable.push_back(candOrd);
        if (!bestOrdinal.has_value() || conv.rank < bestConversion.rank)
        {
            bestOrdinal = candOrd;
            bestConversion = conv;
            ambiguous = false;
        }
        else if (conv.rank == bestConversion.rank)
        {
            ambiguous = true;
        }
    }

    if (!bestOrdinal.has_value())
    {
        return false;
    }
    if (ambiguous)
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidCall, diagnostics::DiagnosticSeverity::Error,
                           expression->range(), "ambiguous instance 'operator=' overload for assignment");
        out = {};
        return true;
    }

    const ClassMemberSymbol& selected = memberModel_->members()[*bestOrdinal];
    MethodCallBinding assignCall;
    assignCall.resolution = MethodCallResolutionKind::Resolved;
    assignCall.syntax = expression;
    assignCall.callerMethodMemberOrdinal = methodMemberOrdinal;
    assignCall.scopeOrdinal = scopeOrdinal;
    assignCall.methodName = "op_Assign";
    assignCall.receiverSyntax = expression->first();
    assignCall.receiverTypeKey = left.typeKey;
    assignCall.receiverTypeOrdinal = *ordinal;
    assignCall.candidateMemberOrdinals = std::move(candidates);
    assignCall.viableCandidateMemberOrdinals = std::move(viable);
    assignCall.selectedMemberOrdinal = *bestOrdinal;
    assignCall.selectedConversions = {bestConversion};
    assignCall.resultTypeKey = selected.declaredTypeKey;
    recordCallBinding(std::move(assignCall));
    invalidateAssignedStorage(expression->first(), scopeOrdinal);
    out.typeKey = selected.declaredTypeKey;
    out.valid = true;
    out.assignable = false;
    out.addressable = false;
    out.ownership = selected.declaredOwnership;
    return true;
}

bool ProjectMethodBodyModel::tryCppAssignment(const ast::AstNode* expression, const ExpressionResult& left,
                                              const ExpressionResult& right, std::size_t methodMemberOrdinal,
                                              std::size_t scopeOrdinal, diagnostics::DiagnosticEngine& diagnostics,
                                              ExpressionResult& out)
{
    if (namespaceFunctionModel_ == nullptr || nameLookup_ == nullptr || !left.valid || !right.valid ||
        !left.assignable || !left.typeKey.starts_with("type:") || expression->tokenKind() != lexer::TokenKind::Equal)
    {
        return false;
    }
    const bool sameType = right.typeKey == left.typeKey;
    // T18: the dynamic initializer of a namespace state (L-023) initializes storage that holds no object yet, so a
    //     construction `new T(...)` is constructed in that storage, as C++ initializes a namespace-scope variable,
    //     instead of assigned to it with operator=. A store of a construction of a non-trivial C++ record is
    //     lowered as construction in its destination (X2-06). Other initializers keep C++ assignment.
    if (sameType && expression->auxiliaryText() == "namespace-state-initializer" && !right.addressable &&
        expression->second() != nullptr && expression->second()->kind() == ast::AstNodeKind::ObjectCreationExpression)
    {
        return false;
    }
    const auto ordinal = nameLookup_->typeOrdinalForIdentity(std::string_view(left.typeKey).substr(5));
    const auto* imported = ordinal ? nameLookup_->cppImportedType(*ordinal) : nullptr;
    if (imported == nullptr || imported->origin != CppImportedTypeOrigin::CppRecord ||
        (sameType && nameLookup_->cppTrivialValueEligible(*ordinal)))
    {
        return false;
    }
    // L-096: Assigning `null` to `std::shared_ptr<T>` or `std::unique_ptr<T>` (`m_kart_model = null;`) invokes its
    //     public 0-argument `reset()` method to release ownership cleanly.
    if (right.typeKey == "builtin:null" && memberModel_ != nullptr &&
        (imported->identity.name().starts_with("shared_ptr__t") ||
         imported->identity.name().starts_with("unique_ptr__t")))
    {
        for (const std::size_t memberOrd : memberModel_->findMembers(*ordinal, "reset"))
        {
            if (memberOrd >= memberModel_->members().size())
            {
                continue;
            }
            const ClassMemberSymbol& resetSym = memberModel_->members()[memberOrd];
            if (!resetSym.isCppExternal || resetSym.isStatic || !resetSym.parameters.empty() || resetSym.cppDeleted ||
                resetSym.accessibility != ClassMemberAccessibility::Public)
            {
                continue;
            }
            MethodCallBinding resetCall;
            resetCall.resolution = MethodCallResolutionKind::Resolved;
            resetCall.syntax = expression;
            resetCall.callerMethodMemberOrdinal = methodMemberOrdinal;
            resetCall.scopeOrdinal = scopeOrdinal;
            resetCall.methodName = "reset";
            resetCall.receiverSyntax = expression->first();
            resetCall.receiverTypeKey = left.typeKey;
            resetCall.receiverTypeOrdinal = *ordinal;
            resetCall.candidateMemberOrdinals = {memberOrd};
            resetCall.viableCandidateMemberOrdinals = {memberOrd};
            resetCall.selectedMemberOrdinal = memberOrd;
            resetCall.resultTypeKey = resetSym.declaredTypeKey;
            recordCallBinding(std::move(resetCall));
            invalidateAssignedStorage(expression->first(), scopeOrdinal);
            out.typeKey = resetSym.declaredTypeKey;
            out.valid = true;
            return true;
        }
    }
    const auto& functions = namespaceFunctionModel_->functions();
    ProjectImplicitConversion rhsConversion;
    const auto find = [&](std::string_view name, bool allowStringLiteral) -> std::optional<std::size_t>
    {
        for (std::size_t index = 0; index < functions.size(); ++index)
        {
            const auto& function = functions[index];
            if (function.name != name || function.parameters.size() != 2)
            {
                continue;
            }
            if (function.parameters[0].passKind != ParameterPassKind::Ref ||
                function.parameters[0].pointeeTypeKey != left.typeKey)
            {
                continue;
            }
            if (sameType)
            {
                if (function.parameters[1].passKind == ParameterPassKind::Value ||
                    function.parameters[1].pointeeTypeKey != left.typeKey)
                {
                    continue;
                }
            }
            else
            {
                // BA1: overloaded `operator=(const Other&)` or `operator=(Other)` taking a different RHS type.
                const std::string& rhsTarget = function.parameters[1].passKind == ParameterPassKind::Value
                                                   ? function.parameters[1].typeKey
                                                   : function.parameters[1].pointeeTypeKey;
                if (rhsTarget != right.typeKey)
                {
                    if (allowStringLiteral && right.typeKey == "string-literal" &&
                        function.parameters[1].passKind == ParameterPassKind::Value &&
                        function.parameters[1].pointerPointeeReadonly &&
                        (rhsTarget == "builtin:sbyte*" || rhsTarget == "builtin:byte*" || rhsTarget == "builtin:char*"))
                    {
                        rhsConversion = ProjectImplicitConversion{ProjectConversionKind::StringLiteralToCharPointer, 5,
                                                                  right.typeKey, rhsTarget, std::nullopt};
                        return index;
                    }
                    continue;
                }
            }
            return index;
        }
        return std::nullopt;
    };
    const bool prvalue = !right.addressable;
    std::optional<std::size_t> selected = prvalue ? find("__nsc_cpp_assign_move", false) : std::nullopt;
    if (!selected)
    {
        selected = find("__nsc_cpp_assign_copy", false);
    }
    if (!selected && !sameType)
    {
        selected = find("__nsc_cpp_assign_move", true);
        if (!selected)
        {
            selected = find("__nsc_cpp_assign_copy", true);
        }
    }
    if (!selected && !sameType)
    {
        // N-4: fall back to a C++ converting constructor + move/copy assignment when no direct operator= matches.
        const ProjectImplicitConversion converted =
            classifyImplicit(right.typeKey, left.typeKey, right.integerConstant);
        if (converted.exists() && converted.kind == ProjectConversionKind::UserDefinedImplicit)
        {
            const auto findSame = [&](std::string_view name) -> std::optional<std::size_t>
            {
                for (std::size_t index = 0; index < functions.size(); ++index)
                {
                    const auto& fn = functions[index];
                    if (fn.name == name && fn.parameters.size() == 2 &&
                        fn.parameters[0].passKind == ParameterPassKind::Ref &&
                        fn.parameters[0].pointeeTypeKey == left.typeKey &&
                        fn.parameters[1].passKind != ParameterPassKind::Value &&
                        fn.parameters[1].pointeeTypeKey == left.typeKey)
                    {
                        return index;
                    }
                }
                return std::nullopt;
            };
            selected = findSame("__nsc_cpp_assign_move");
            if (!selected)
            {
                selected = findSame("__nsc_cpp_assign_copy");
            }
            if (selected)
            {
                rhsConversion = converted;
            }
        }
    }
    if (selected && (functions[*selected].cppDeleted || functions[*selected].cppInaccessibleAssignment))
    {
        diagnostics.report(
            diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error, expression->range(),
            "C++ assignment selects " + std::string(functions[*selected].cppDeleted ? "a deleted" : "an inaccessible") +
                " operator= for '" + imported->identity.fullyQualifiedName() + "'");
        out = {};
        return true;
    }
    if (!selected)
    {
        if (!sameType)
        {
            return false;
        }
        // EN: L-120. The two outcomes are different and the message says which one happened. C++ selects an
        //     assignment only among the operator= the type has: when the import rejected one -- deleted, not
        //     public -- its own reason is a note here and the message says the operator cannot be used; when
        //     the type has none at all, the message says exactly that, instead of claiming that a selected
        //     operator is deleted when nothing was selected. Either way the assignment is not performed as
        //     bytes, which would skip the semantics the type defines.
        // ES: L-120. Los dos resultados son distintos y el mensaje dice cual ocurrio. C++ selecciona una
        //     asignacion solo entre los operator= que el tipo tiene: cuando la importacion rechazo uno
        //     --borrado, no publico-- su motivo va como nota y el mensaje dice que el operador no se puede
        //     usar; cuando el tipo no tiene ninguno, el mensaje dice justo eso, en vez de afirmar que un
        //     operador seleccionado esta borrado cuando no se selecciono ninguno. En ningun caso se asigna
        //     por bytes, que se saltaria la semantica que el tipo define.
        const ClassMemberSymbol* assignCaller = methodSymbol(methodMemberOrdinal);
        const std::optional<std::size_t> callerProject =
            (assignCaller != nullptr && nameLookup_ != nullptr &&
             assignCaller->declaringTypeOrdinal < nameLookup_->namedTypes().size())
                ? std::optional<std::size_t>(
                      nameLookup_->namedTypes()[assignCaller->declaringTypeOrdinal].projectOrdinal)
                : std::nullopt;
        std::vector<std::string> notes = cppOperatorImportNotes(expression, left, right, false, callerProject);
        // EN: A complete declaration alone does not prove which operator Clang selected, or even
        //     that the relevant adapter was imported. Deferred candidates are reported as notes;
        //     the primary diagnostic only states what this model established.
        // ES: Una declaracion completa no prueba que operador selecciono Clang ni que el
        //     adaptador pertinente se haya importado. Los candidatos diferidos se informan en
        //     notas; el diagnostico principal solo afirma lo que este modelo establecio.
        const std::string operand = prvalue ? "an rvalue" : "an lvalue";
        const std::string message = imported->isIncomplete ? "C++ type '" + imported->identity.fullyQualifiedName() +
                                                                 "' is incomplete here, so no "
                                                                 "operator= of it is known and this assignment from " +
                                                                 operand + " has no candidate"
                                                           : "C++ type '" + imported->identity.fullyQualifiedName() +
                                                                 "' cannot be assigned from " + operand +
                                                                 ": no usable imported operator= candidate was found";
        diagnostics.reportStructured(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                                     expression->range(), message, {}, std::move(notes));
        out = {};
        return true;
    }
    const bool rhsByValue = functions[*selected].parameters[1].passKind == ParameterPassKind::Value;
    NamespaceFunctionCallBinding call;
    call.resolution = MethodCallResolutionKind::Resolved;
    call.syntax = expression;
    call.callerCallableOrdinal = methodMemberOrdinal;
    call.scopeOrdinal = scopeOrdinal;
    call.writtenName = functions[*selected].name;
    call.candidateFunctionOrdinals = {*selected};
    call.viableCandidateFunctionOrdinals = {*selected};
    call.selectedFunctionOrdinal = *selected;
    call.selectedConversions = {
        ProjectImplicitConversion{ProjectConversionKind::Identity, 0, left.typeKey + "*", left.typeKey + "*",
                                  std::nullopt},
        rhsConversion.exists() ? rhsConversion
                               : ProjectImplicitConversion{ProjectConversionKind::Identity, 0,
                                                           rhsByValue ? right.typeKey : right.typeKey + "*",
                                                           functions[*selected].parameters[1].typeKey, std::nullopt}};
    call.selectedArgumentParameterOrdinals = {0, 1};
    call.selectedArgumentSyntaxes = {expression->first(), expression->second()};
    call.resultTypeKey = functions[*selected].declaredTypeKey;
    call.cComplexCompoundAssignment = true;
    storeNamespaceFunctionCall(expression, call);
    invalidateAssignedStorage(expression->first(), scopeOrdinal);
    out = left;
    out.assignable = false;
    out.addressable = false;
    out.valid = true;
    return true;
}

bool ProjectMethodBodyModel::tryCppCompoundAssignment(const ast::AstNode* expression, const ExpressionResult& left,
                                                      const ExpressionResult& right, std::size_t methodMemberOrdinal,
                                                      std::size_t scopeOrdinal, ExpressionResult& out)
{
    // EN: Item 11.4. A C++ compound assignment operator of the target's type (`P& operator+=(P&, const P&)`, free or
    //     member) is called as written, with the target's address and the right-hand side, before the binary
    //     operator is considered: it mutates the receiver and need not equal `a = a + b`.
    // ES: Item 11.4. Un operador C++ de asignacion compuesta del tipo del destino se llama como esta escrito, con la
    //     direccion del destino y el lado derecho, antes de considerar el operador binario: muta el receptor y no
    //     tiene por que equivaler a `a = a + b`.
    if (namespaceFunctionModel_ != nullptr && left.typeKey.starts_with("type:") && left.assignable)
    {
        std::string_view spelling;
        switch (expression->tokenKind())
        {
        case lexer::TokenKind::PlusEqual:
            spelling = "+=";
            break;
        case lexer::TokenKind::MinusEqual:
            spelling = "-=";
            break;
        case lexer::TokenKind::StarEqual:
            spelling = "*=";
            break;
        case lexer::TokenKind::SlashEqual:
            spelling = "/=";
            break;
        case lexer::TokenKind::PercentEqual:
            spelling = "%=";
            break;
        case lexer::TokenKind::AmpEqual:
            spelling = "&=";
            break;
        case lexer::TokenKind::PipeEqual:
            spelling = "|=";
            break;
        case lexer::TokenKind::CaretEqual:
            spelling = "^=";
            break;
        case lexer::TokenKind::LessLessEqual:
            spelling = "<<=";
            break;
        case lexer::TokenKind::GreaterGreaterEqual:
            spelling = ">>=";
            break;
        default:
            break;
        }
        const std::string name = "__nsc_cpp_compound" + std::string(spelling);
        std::vector<std::pair<std::size_t, ProjectImplicitConversion>> matches;
        const auto& functions = namespaceFunctionModel_->functions();
        for (std::size_t ordinal = 0; !spelling.empty() && ordinal < functions.size(); ++ordinal)
        {
            const auto& function = functions[ordinal];
            if (function.name != name || function.parameters.size() != 2)
            {
                continue;
            }
            const auto& target = function.parameters[0];
            const auto& source = function.parameters[1];
            if (target.passKind != ParameterPassKind::Ref || target.pointeeTypeKey != left.typeKey)
            {
                continue;
            }
            ProjectImplicitConversion conversion;
            if (source.passKind == ParameterPassKind::Value)
            {
                conversion = classifyImplicit(right.typeKey, source.typeKey, right.integerConstant);
            }
            // X2: a literal reaches the operator's `const char*` (`s += "text"`), as a C/C++ function's (Item 3.2).
            //     / Un literal llega al `const char*` del operador, como al de una funcion C/C++.
            if (!conversion.exists() && source.passKind == ParameterPassKind::Value &&
                right.typeKey == "string-literal" &&
                (source.typeKey == "builtin:sbyte*" || source.typeKey == "builtin:byte*" ||
                 source.typeKey == "builtin:char*") &&
                source.pointerPointeeReadonly)
            {
                conversion = ProjectImplicitConversion{ProjectConversionKind::StringLiteralToCharPointer, 4,
                                                       right.typeKey, source.typeKey, std::nullopt};
            }
            else if (right.addressable && right.typeKey == source.pointeeTypeKey &&
                     (source.passKind == ParameterPassKind::In || !right.readonlyReceiver))
            {
                conversion = ProjectImplicitConversion{ProjectConversionKind::Identity, 0, right.typeKey + "*",
                                                       source.typeKey, std::nullopt};
            }
            // T19-007: a `const T&` operand binds a temporary (`v += w * s`), materialized for the call as for a
            //     binary operator. / Un operando `const T&` enlaza un temporal, materializado para la llamada.
            else if (!right.addressable && source.passKind == ParameterPassKind::In &&
                     right.typeKey == source.pointeeTypeKey)
            {
                conversion = ProjectImplicitConversion{ProjectConversionKind::Identity, 0, right.typeKey,
                                                       source.pointeeTypeKey, std::nullopt};
            }
            if (conversion.exists())
            {
                matches.emplace_back(ordinal, conversion);
            }
        }
        // EN: A compound operator that is a member function template of the record (GLM's
        //     `template<typename U> vec& operator+=(vec<3, U, Q> const&)`) exists only once Clang deduces it: when no
        //     operator matches, ask Clang for the specialization with the right-hand side's type, as a member template
        //     call does (X2); the bodies are analyzed again with it.
        // ES: Un operador compuesto que es plantilla de funcion miembro del record existe solo cuando Clang lo deduce:
        //     si ningun operador encaja, se pide a Clang la especializacion con el tipo del lado derecho, como en una
        //     llamada a plantilla miembro (X2); los cuerpos se analizan otra vez con ella.
        if (matches.empty() && !spelling.empty() && nameLookup_ != nullptr && right.valid && !right.typeKey.empty())
        {
            const auto ordinal = nameLookup_->typeOrdinalForIdentity(std::string_view(left.typeKey).substr(5));
            const auto* imported = ordinal ? nameLookup_->cppImportedType(*ordinal) : nullptr;
            if (imported != nullptr && imported->origin == CppImportedTypeOrigin::CppRecord && imported->clangUsr)
            {
                CppTemplateDeductionRequest request;
                request.syntax = expression;
                request.projectOrdinal = nameLookup_->namedTypes()[*ordinal].projectOrdinal;
                request.qualifiedNames = {"@member:" + *imported->clangUsr + "::operator" + std::string(spelling)};
                request.range = expression->range();
                request.argumentTypeKeys = {(right.addressable ? "lvalue:" : "") + right.typeKey};
                recordCppTemplateDeductionInCallable(std::move(request));
            }
        }
        // EN: Several specializations of the record's operator templates fit (GLM's `operator+=(U)` with U = vec and
        //     `operator+=(vec<3, U, Q> const&)`): the one Clang chose for this expression by partial ordering is the
        //     call, as in C++.
        // ES: Si encajan varias especializaciones de las plantillas operador del record, la llamada es la que Clang
        //     eligio para esta expresion por ordenamiento parcial, como en C++.
        if (matches.size() > 1)
        {
            if (const std::string* selection = namespaceFunctionModel_->cppMemberTemplateSelection(expression->first()))
            {
                std::string_view chosen = *selection;
                if (chosen.ends_with("#member-template"))
                {
                    chosen.remove_suffix(std::string_view("#member-template").size());
                }
                std::vector<std::pair<std::size_t, ProjectImplicitConversion>> chosenMatches;
                for (const auto& match : matches)
                {
                    if (functions[match.first].cppClangUsr &&
                        std::string_view(*functions[match.first].cppClangUsr).starts_with(chosen))
                    {
                        chosenMatches.push_back(match);
                    }
                }
                if (chosenMatches.size() == 1)
                {
                    matches = std::move(chosenMatches);
                }
            }
        }
        if (matches.size() == 1)
        {
            const auto& [selected, conversion] = matches.front();
            NamespaceFunctionCallBinding call;
            call.resolution = MethodCallResolutionKind::Resolved;
            call.syntax = expression;
            call.callerCallableOrdinal = methodMemberOrdinal;
            call.scopeOrdinal = scopeOrdinal;
            call.writtenName = name;
            call.candidateFunctionOrdinals = {selected};
            call.viableCandidateFunctionOrdinals = {selected};
            call.selectedFunctionOrdinal = selected;
            call.selectedConversions = {ProjectImplicitConversion{ProjectConversionKind::Identity, 0,
                                                                  left.typeKey + "*", left.typeKey + "*", std::nullopt},
                                        conversion};
            call.selectedArgumentParameterOrdinals = {0, 1};
            call.selectedArgumentSyntaxes = {expression->first(), expression->second()};
            call.resultTypeKey = functions[selected].declaredTypeKey;
            call.cComplexCompoundAssignment = true;
            storeNamespaceFunctionCall(expression, call);
            invalidateAssignedStorage(expression->first(), scopeOrdinal);
            ExpressionResult result = left;
            result.assignable = false;
            result.addressable = false;
            result.valid = true;
            out = result;
            return true;
        }
    }
    return false;
}

} // namespace nativesharp::frontend
