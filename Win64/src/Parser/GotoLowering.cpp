#include "nativesharp/Parser/Parser.h"

#include "nativesharp/Diagnostics/DiagnosticId.h"
#include "nativesharp/Diagnostics/DiagnosticSeverity.h"
#include "nativesharp/Lexer/TokenKind.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

// Labeled statements and goto.
//
// The NativeSharp 1.0 specification does not define them, so the compiler follows C#:
//   labeled-statement:  identifier ':' statement      (in a block or a switch section)
//   goto-statement:     'goto' identifier ';' | 'goto' 'case' constant ';' | 'goto' 'default' ';'
// A label is in scope in the statement list that declares it, including nested blocks, so a
// goto may leave any number of blocks but never enter one; it never crosses a lambda or a local
// function. As in C++, a forward goto may not skip a local declaration of the same list (the
// local would be in scope, unconstructed, at the label).
//
// No stage after the parser knows goto. This pass rewrites every marker the statement parser
// left (see ParseContinuationCoordinator::startLabelOrGoto) into constructs that already carry
// the whole cleanup model -- labeled loop expressions and labeled break/continue -- so RAII
// locals, using/defer/finally regions and every flow analysis treat a goto exactly like the
// structured exit it becomes:
//
//   * label X with backward gotos: the statements from X to the end of the list become
//       loop $X_back { <X...end>; break $X_back:; }      and goto X  ->  continue $X_back;
//   * label X with forward gotos: the statements from the first goto to X become
//       loop $X_fwd { <goto...X)>; break $X_fwd:; }      and goto X  ->  break $X_fwd:;
//   * a switch with goto case/default classifies its governing value once into a section
//     index and dispatches on that index inside a labeled loop:
//       int $sel = <none>; switch (g) { case A: $sel = 0; ... }
//       loop $sw { switch ($sel) { case 0: <section 0> ... } break $sw:; }
//     and `goto case A;` -> `{ $sel = 0; continue $sw; }`.
// An unlabeled break/continue that the new loop would otherwise capture is forwarded through
// an exit code and re-issued after the loop, where it binds to its original target.
// Regions of one list must nest; a pair of crossing regions is first repaired (a forward
// region grows backwards, a backward region shrinks to its last goto) and otherwise reported
// as irreducible control flow.

namespace nativesharp::parser
{
namespace
{
using ast::AstNode;
using ast::AstNodeKind;
using lexer::TokenKind;

enum class Slot : std::uint8_t
{
    First,
    Second,
    Third,
    Child
};

struct ParentLink final
{
    AstNode* parent = nullptr;
    Slot slot = Slot::Child;
    std::size_t index = 0;
};

bool isMarker(const AstNode* node, std::string_view auxiliary) noexcept
{
    return node != nullptr && node->kind() == AstNodeKind::BlockStatement && node->auxiliaryText() == auxiliary;
}

bool isLabelMarker(const AstNode* node) noexcept
{
    return isMarker(node, "goto-label");
}

bool isJumpMarker(const AstNode* node) noexcept
{
    return isMarker(node, "goto") || isMarker(node, "goto-case") || isMarker(node, "goto-default");
}

bool isStatementList(const AstNode* node) noexcept
{
    if (node == nullptr)
    {
        return false;
    }
    if (node->kind() == AstNodeKind::SwitchSection)
    {
        return true;
    }
    return node->kind() == AstNodeKind::BlockStatement && !isLabelMarker(node) && !isJumpMarker(node);
}

std::size_t listBegin(const AstNode* list) noexcept
{
    if (list->kind() != AstNodeKind::SwitchSection)
    {
        return 0;
    }
    return static_cast<std::size_t>(std::min<std::uint64_t>(list->integerValue(), list->children().size()));
}

// A goto never resolves across a callable body.
bool isCallableBoundary(const AstNode* node) noexcept
{
    switch (node->kind())
    {
    case AstNodeKind::LambdaExpression:
    case AstNodeKind::FunctionDeclaration:
    case AstNodeKind::MethodDeclaration:
    case AstNodeKind::ConstructorDeclaration:
    case AstNodeKind::DestructorDeclaration:
    case AstNodeKind::PropertyDeclaration:
    case AstNodeKind::IndexerDeclaration:
    case AstNodeKind::EventDeclaration:
        return true;
    default:
        return false;
    }
}

// Constructs that bind an unlabeled break and continue.
bool isLoop(const AstNode* node) noexcept
{
    switch (node->kind())
    {
    case AstNodeKind::WhileStatement:
    case AstNodeKind::DoWhileStatement:
    case AstNodeKind::ForStatement:
    case AstNodeKind::ForeachStatement:
    case AstNodeKind::LoopExpression:
    case AstNodeKind::StaticFieldIterationStatement:
        return true;
    default:
        return false;
    }
}

// A list-level statement that brings a local into scope for the rest of the list.
const AstNode* declaredLocal(const AstNode* node) noexcept
{
    if (node == nullptr)
    {
        return nullptr;
    }
    if (node->kind() == AstNodeKind::VariableDeclarationStatement ||
        node->kind() == AstNodeKind::DeconstructionDeclarationStatement)
    {
        return node;
    }
    if (node->kind() == AstNodeKind::BlockStatement && node->auxiliaryText() == "declaration-list" &&
        !node->children().empty())
    {
        return node->children().front();
    }
    return nullptr;
}

std::string declaredName(const AstNode* declaration)
{
    if (declaration->kind() == AstNodeKind::DeconstructionDeclarationStatement)
    {
        return "deconstruction";
    }
    return declaration->text();
}

void forEachChild(AstNode* node, const auto& visit)
{
    visit(node->first(), ParentLink{node, Slot::First, 0});
    visit(node->second(), ParentLink{node, Slot::Second, 0});
    visit(node->third(), ParentLink{node, Slot::Third, 0});
    const std::vector<AstNode*>& children = node->children();
    for (std::size_t index = 0; index < children.size(); ++index)
    {
        visit(children[index], ParentLink{node, Slot::Child, index});
    }
}

void replaceAt(const ParentLink& link, AstNode* replacement) noexcept
{
    switch (link.slot)
    {
    case Slot::First:
        link.parent->setFirst(replacement);
        break;
    case Slot::Second:
        link.parent->setSecond(replacement);
        break;
    case Slot::Third:
        link.parent->setThird(replacement);
        break;
    case Slot::Child:
        link.parent->replaceChild(link.index, replacement);
        break;
    }
}

// Structural equality of two case values, used to bind `goto case value` to its section
// without constant evaluation. Values that differ only in spelling take the classification
// fallback, which evaluates the value against the case labels at run time.
bool sameSyntax(const AstNode* left, const AstNode* right)
{
    std::vector<std::pair<const AstNode*, const AstNode*>> work{{left, right}};
    while (!work.empty())
    {
        const auto [a, b] = work.back();
        work.pop_back();
        if (a == nullptr || b == nullptr)
        {
            if (a != b)
            {
                return false;
            }
            continue;
        }
        if (a->kind() != b->kind() || a->text() != b->text() || a->tokenKind() != b->tokenKind() ||
            a->integerValue() != b->integerValue() || a->children().size() != b->children().size())
        {
            return false;
        }
        work.push_back({a->first(), b->first()});
        work.push_back({a->second(), b->second()});
        work.push_back({a->third(), b->third()});
        for (std::size_t index = 0; index < a->children().size(); ++index)
        {
            work.push_back({a->children()[index], b->children()[index]});
        }
    }
    return true;
}
} // namespace

class Parser::GotoLowering final
{
public:
    explicit GotoLowering(Parser& parser) noexcept : parser_(parser)
    {
    }

    void run(AstNode* root)
    {
        index(root);
        resolveLabels();
        resolveGotos();
        planLists();
        replaceLabelGotos();
        lowerSwitches();
        lowerLists();
    }

private:
    enum class RegionKind : std::uint8_t
    {
        Forward,
        Backward
    };

    struct Region final
    {
        RegionKind kind = RegionKind::Forward;
        std::size_t begin = 0;
        std::size_t end = 0; // inclusive, relative to the list's first statement
        std::size_t lastGoto = 0;
        std::size_t label = 0; // index into labels_
    };

    struct LabelInfo final
    {
        AstNode* marker = nullptr;
        AstNode* list = nullptr;
        std::size_t position = 0; // relative to the list's first statement
        std::string forwardLoop;
        std::string backwardLoop;
        std::vector<std::size_t> forwardGotos; // statement positions
        std::vector<std::size_t> backwardGotos;
        std::vector<AstNode*> gotos;
        bool failed = false;
    };

    struct GotoInfo final
    {
        AstNode* marker = nullptr;
        std::size_t label = noTarget;
        std::size_t position = 0;
    };

    struct SwitchInfo final
    {
        AstNode* statement = nullptr;
        std::vector<std::pair<AstNode*, std::size_t>> gotos; // marker, section or noTarget
    };

    struct ListPlan final
    {
        AstNode* list = nullptr;
        std::vector<Region> regions;
    };

    struct Captured final
    {
        AstNode* jump = nullptr;
        ParentLink link;
    };

    static constexpr std::size_t noTarget = std::numeric_limits<std::size_t>::max();

    Parser& parser_;
    std::unordered_map<AstNode*, ParentLink> parents_;
    std::unordered_map<AstNode*, std::size_t> depth_;
    std::vector<AstNode*> labelMarkers_;
    std::vector<AstNode*> jumpMarkers_;
    std::vector<LabelInfo> labels_;
    std::unordered_map<AstNode*, std::vector<std::size_t>> labelsByList_;
    std::vector<GotoInfo> gotos_;
    std::vector<SwitchInfo> switches_;
    std::unordered_map<AstNode*, std::size_t> switchBySyntax_;
    std::vector<ListPlan> plans_;

    // -- diagnostics and syntax construction ----------------------------------------------

    void error(diagnostics::DiagnosticId id, const AstNode* at, const std::string& message)
    {
        parser_.diagnostics_.report(id, diagnostics::DiagnosticSeverity::Error,
                                    at != nullptr ? at->range() : SourceRange(), message);
    }

    std::string temporary(std::string_view role, std::string_view name)
    {
        return "$__nsc_goto_" + std::string(role) + "_" + std::string(name) + "_" +
               std::to_string(parser_.nextGotoTemporary_++);
    }

    AstNode* block(SourceRange range)
    {
        return parser_.arena_.make<AstNode>(AstNodeKind::BlockStatement, range);
    }

    AstNode* emptyStatement(SourceRange range)
    {
        AstNode* node = block(range);
        node->setAuxiliaryText("declaration-list");
        return node;
    }

    AstNode* jump(AstNodeKind kind, SourceRange range, std::string label)
    {
        AstNode* node = parser_.arena_.make<AstNode>(kind, range);
        node->setText(std::move(label));
        return node;
    }

    AstNode* integerLocal(SourceRange range, std::string name, std::uint64_t value)
    {
        ast::TypeSyntax* type = parser_.arena_.make<ast::TypeSyntax>(range, TokenKind::KwInt, std::string("int"));
        AstNode* declaration = parser_.makeVariableDeclaration(
            type, std::move(name), parser_.makeIntegerLiteralExpression(range, value), false);
        declaration->setRange(range);
        return declaration;
    }

    AstNode* assign(SourceRange range, const std::string& name, std::uint64_t value)
    {
        return parser_.makeExpressionStatement(parser_.makeAssignmentExpression(
            parser_.makeIdentifierExpression(range, name), parser_.makeIntegerLiteralExpression(range, value)));
    }

    // `loop label { statements; break label:; }` as an expression statement.
    AstNode* labeledLoop(SourceRange range, const std::string& label, std::vector<AstNode*> statements)
    {
        AstNode* body = block(range);
        for (AstNode* statement : statements)
        {
            body->addChild(statement);
        }
        if (statements.empty() || !parser_.statementAlwaysDiverges(statements.back()))
        {
            body->addChild(jump(AstNodeKind::BreakStatement, range, label));
        }
        AstNode* loop = parser_.arena_.make<AstNode>(AstNodeKind::LoopExpression, range);
        loop->setText(label);
        loop->setFirst(body);
        AstNode* statement = parser_.makeExpressionStatement(loop);
        statement->setRange(range);
        return statement;
    }

    // -- phase 1: index the unit ----------------------------------------------------------

    void index(AstNode* root)
    {
        std::vector<AstNode*> work{root};
        parents_.emplace(root, ParentLink{});
        depth_.emplace(root, 0);
        while (!work.empty())
        {
            AstNode* node = work.back();
            work.pop_back();
            if (isLabelMarker(node))
            {
                labelMarkers_.push_back(node);
            }
            else if (isJumpMarker(node))
            {
                jumpMarkers_.push_back(node);
            }
            const std::size_t depth = depth_[node] + 1;
            forEachChild(node,
                         [&](AstNode* child, ParentLink link)
                         {
                             if (child == nullptr || !parents_.emplace(child, link).second)
                             {
                                 return;
                             }
                             depth_.emplace(child, depth);
                             work.push_back(child);
                         });
        }
        // Keep source order for deterministic diagnostics and temporaries.
        const auto bySource = [](const AstNode* left, const AstNode* right)
        {
            return left->range().begin().offset() < right->range().begin().offset();
        };
        std::stable_sort(labelMarkers_.begin(), labelMarkers_.end(), bySource);
        std::stable_sort(jumpMarkers_.begin(), jumpMarkers_.end(), bySource);
    }

    AstNode* parentOf(const AstNode* node) const
    {
        const auto found = parents_.find(const_cast<AstNode*>(node));
        return found == parents_.end() ? nullptr : found->second.parent;
    }

    // Position of `child` among the statements of `list`, or noTarget for a switch label.
    std::size_t positionIn(const AstNode* list, const AstNode* child) const
    {
        const std::vector<AstNode*>& children = list->children();
        const std::size_t begin = listBegin(list);
        for (std::size_t index = begin; index < children.size(); ++index)
        {
            if (children[index] == child)
            {
                return index - begin;
            }
        }
        return noTarget;
    }

    const AstNode* boundaryOf(const AstNode* node) const
    {
        for (const AstNode* current = parentOf(node); current != nullptr; current = parentOf(current))
        {
            if (isCallableBoundary(current))
            {
                return current;
            }
        }
        return nullptr;
    }

    // -- phase 2: labels ------------------------------------------------------------------

    void resolveLabels()
    {
        for (AstNode* marker : labelMarkers_)
        {
            AstNode* list = parentOf(marker);
            if (!isStatementList(list))
            {
                continue;
            }
            const std::size_t position = positionIn(list, marker);
            if (position == noTarget)
            {
                continue;
            }
            LabelInfo info;
            info.marker = marker;
            info.list = list;
            info.position = position;
            const std::size_t statementCount = list->children().size() - listBegin(list);
            if (position + 1 >= statementCount)
            {
                error(diagnostics::DiagnosticId::ExpectedToken, marker,
                      "label '" + marker->text() + "' must be followed by a statement");
                info.failed = true;
            }
            std::vector<std::size_t>& sameList = labelsByList_[list];
            for (std::size_t other : sameList)
            {
                if (labels_[other].marker->text() != marker->text())
                {
                    continue;
                }
                error(diagnostics::DiagnosticId::DuplicateSymbol, marker,
                      "label '" + marker->text() + "' is already defined in this block");
                info.failed = true;
                break;
            }
            sameList.push_back(labels_.size());
            labels_.push_back(std::move(info));
        }
        // C# CS0158: a label may not shadow a label of an enclosing block.
        for (LabelInfo& info : labels_)
        {
            for (const AstNode* current = parentOf(info.list); current != nullptr && !isCallableBoundary(current);
                 current = parentOf(current))
            {
                const auto found = labelsByList_.find(const_cast<AstNode*>(current));
                if (found == labelsByList_.end())
                {
                    continue;
                }
                const bool shadows = std::any_of(found->second.begin(), found->second.end(),
                                                 [&](std::size_t other)
                                                 {
                                                     return labels_[other].marker->text() == info.marker->text();
                                                 });
                if (!shadows)
                {
                    continue;
                }
                error(diagnostics::DiagnosticId::DuplicateSymbol, info.marker,
                      "label '" + info.marker->text() + "' shadows a label of the same name in an enclosing block");
                info.failed = true;
                break;
            }
        }
    }

    // -- phase 3: gotos -------------------------------------------------------------------

    void resolveGotos()
    {
        for (AstNode* marker : jumpMarkers_)
        {
            if (isMarker(marker, "goto"))
            {
                resolveLabelGoto(marker);
            }
            else
            {
                resolveSwitchGoto(marker);
            }
        }
    }

    void resolveLabelGoto(AstNode* marker)
    {
        GotoInfo info;
        info.marker = marker;
        const AstNode* child = marker;
        for (AstNode* current = parentOf(marker); current != nullptr && !isCallableBoundary(current);
             current = parentOf(current))
        {
            if (isStatementList(current))
            {
                const auto found = labelsByList_.find(current);
                if (found != labelsByList_.end())
                {
                    for (std::size_t label : found->second)
                    {
                        if (labels_[label].marker->text() != marker->text())
                        {
                            continue;
                        }
                        info.label = label;
                        info.position = positionIn(current, child);
                        break;
                    }
                }
                if (info.label != noTarget)
                {
                    break;
                }
            }
            child = current;
        }
        if (info.label == noTarget || info.position == noTarget)
        {
            info.label = noTarget;
            const AstNode* boundary = boundaryOf(marker);
            const bool elsewhere =
                std::any_of(labels_.begin(), labels_.end(),
                            [&](const LabelInfo& label)
                            {
                                return label.marker->text() == marker->text() && boundaryOf(label.marker) == boundary;
                            });
            error(diagnostics::DiagnosticId::UnknownIdentifier, marker,
                  elsewhere ? "goto cannot jump into a block: label '" + marker->text() +
                                  "' is not within the scope of the goto statement"
                            : "no label '" + marker->text() + "' within the scope of the goto statement");
        }
        else
        {
            LabelInfo& label = labels_[info.label];
            label.gotos.push_back(marker);
            if (info.position > label.position)
            {
                label.backwardGotos.push_back(info.position);
            }
            else
            {
                label.forwardGotos.push_back(info.position);
            }
        }
        gotos_.push_back(info);
    }

    void resolveSwitchGoto(AstNode* marker)
    {
        const bool isDefault = isMarker(marker, "goto-default");
        AstNode* target = nullptr;
        for (AstNode* current = parentOf(marker); current != nullptr && !isCallableBoundary(current);
             current = parentOf(current))
        {
            if (current->kind() == AstNodeKind::SwitchStatement)
            {
                target = current;
                break;
            }
        }
        if (target == nullptr)
        {
            error(diagnostics::DiagnosticId::InvalidOperand, marker,
                  isDefault ? "goto default is only valid inside a switch statement"
                            : "goto case is only valid inside a switch statement");
            replaceAt(parents_[marker], emptyStatement(marker->range()));
            return;
        }
        std::size_t section = noTarget;
        const std::vector<AstNode*>& sections = target->children();
        for (std::size_t index = 0; index < sections.size() && section == noTarget; ++index)
        {
            const AstNode* candidate = sections[index];
            for (std::size_t label = 0; label < listBegin(candidate); ++label)
            {
                const AstNode* switchLabel = candidate->children()[label];
                const bool matches = isDefault
                                         ? switchLabel->flag()
                                         : !switchLabel->flag() && sameSyntax(switchLabel->first(), marker->first());
                if (matches)
                {
                    section = index;
                    break;
                }
            }
        }
        if (isDefault && section == noTarget)
        {
            error(diagnostics::DiagnosticId::UnknownIdentifier, marker,
                  "goto default: the enclosing switch statement has no 'default' label");
            replaceAt(parents_[marker], emptyStatement(marker->range()));
            return;
        }
        const auto [found, inserted] = switchBySyntax_.emplace(target, switches_.size());
        if (inserted)
        {
            switches_.push_back({target, {}});
        }
        switches_[found->second].gotos.push_back({marker, section});
    }

    // -- phase 4: regions of every list ---------------------------------------------------

    bool declarationFree(const AstNode* list, std::size_t first, std::size_t last) const
    {
        const std::size_t begin = listBegin(list);
        for (std::size_t position = first; position <= last; ++position)
        {
            if (declaredLocal(list->children()[begin + position]) != nullptr)
            {
                return false;
            }
        }
        return true;
    }

    void planLists()
    {
        // Source order of the first label keeps generated names deterministic.
        std::vector<AstNode*> lists;
        for (const LabelInfo& info : labels_)
        {
            if (std::find(lists.begin(), lists.end(), info.list) == lists.end())
            {
                lists.push_back(info.list);
            }
        }
        for (AstNode* list : lists)
        {
            const std::vector<std::size_t>& members = labelsByList_[list];
            ListPlan plan;
            plan.list = list;
            bool failed = false;
            for (std::size_t label : members)
            {
                LabelInfo& info = labels_[label];
                if (info.failed || info.gotos.empty())
                {
                    continue;
                }
                info.forwardLoop = temporary("fwd", info.marker->text());
                info.backwardLoop = temporary("back", info.marker->text());
                const std::size_t begin = listBegin(list);
                for (std::size_t from : info.forwardGotos)
                {
                    for (std::size_t position = from + 1; position < info.position; ++position)
                    {
                        const AstNode* declaration = declaredLocal(list->children()[begin + position]);
                        if (declaration == nullptr)
                        {
                            continue;
                        }
                        error(diagnostics::DiagnosticId::InvalidOperand, info.gotos.front(),
                              "goto '" + info.marker->text() + "' jumps forward over the declaration of '" +
                                  declaredName(declaration) + "', which is still in scope at the label");
                        info.failed = true;
                        break;
                    }
                    if (info.failed)
                    {
                        break;
                    }
                }
                if (info.failed)
                {
                    continue;
                }
                if (!info.forwardGotos.empty())
                {
                    Region region;
                    region.kind = RegionKind::Forward;
                    region.begin = *std::min_element(info.forwardGotos.begin(), info.forwardGotos.end());
                    region.end = info.position - 1;
                    region.label = label;
                    plan.regions.push_back(region);
                }
                if (!info.backwardGotos.empty())
                {
                    Region region;
                    region.kind = RegionKind::Backward;
                    region.begin = info.position + 1;
                    region.end = list->children().size() - begin - 1;
                    region.lastGoto = *std::max_element(info.backwardGotos.begin(), info.backwardGotos.end());
                    region.label = label;
                    plan.regions.push_back(region);
                }
            }
            if (!repairCrossings(plan))
            {
                failed = true;
            }
            if (failed)
            {
                for (const Region& region : plan.regions)
                {
                    labels_[region.label].failed = true;
                }
                plan.regions.clear();
            }
            plans_.push_back(std::move(plan));
        }
        // Inner lists first: their forwarded exits become statements of the outer lists.
        std::stable_sort(plans_.begin(), plans_.end(),
                         [&](const ListPlan& left, const ListPlan& right)
                         {
                             return depth_[left.list] > depth_[right.list];
                         });
    }

    // Regions of one list must be nested or disjoint. A forward region may start earlier and
    // a backward region may end at its last goto, both only across declaration-free
    // statements; anything else enters a loop in its middle.
    bool repairCrossings(ListPlan& plan)
    {
        std::vector<Region>& regions = plan.regions;
        for (std::size_t round = 0; round < 4 * regions.size() * regions.size() + 4; ++round)
        {
            bool changed = false;
            for (std::size_t outer = 0; outer < regions.size() && !changed; ++outer)
            {
                for (std::size_t inner = 0; inner < regions.size() && !changed; ++inner)
                {
                    Region& left = regions[outer];
                    Region& right = regions[inner];
                    if (!(left.begin < right.begin && right.begin <= left.end && left.end < right.end))
                    {
                        continue;
                    }
                    if (right.kind == RegionKind::Forward && declarationFree(plan.list, left.begin, right.begin - 1))
                    {
                        right.begin = left.begin;
                        changed = true;
                        continue;
                    }
                    if (right.kind == RegionKind::Backward && right.lastGoto <= left.end &&
                        declarationFree(plan.list, right.begin, right.lastGoto))
                    {
                        right.end = right.lastGoto;
                        changed = true;
                        continue;
                    }
                    const LabelInfo& entered = labels_[left.label];
                    const LabelInfo& looping = labels_[right.label];
                    error(diagnostics::DiagnosticId::InvalidOperand,
                          entered.gotos.empty() ? entered.marker : entered.gotos.front(),
                          "the gotos to labels '" + entered.marker->text() + "' and '" + looping.marker->text() +
                              "' enter a loop in its middle (irreducible control flow), which is not supported");
                    return false;
                }
            }
            if (!changed)
            {
                return true;
            }
        }
        return true;
    }

    // -- phase 5: label gotos -------------------------------------------------------------

    void replaceLabelGotos()
    {
        for (const GotoInfo& info : gotos_)
        {
            AstNode* replacement = nullptr;
            if (info.label == noTarget || labels_[info.label].failed)
            {
                replacement = emptyStatement(info.marker->range());
            }
            else if (info.position > labels_[info.label].position)
            {
                replacement =
                    jump(AstNodeKind::ContinueStatement, info.marker->range(), labels_[info.label].backwardLoop);
            }
            else
            {
                replacement = jump(AstNodeKind::BreakStatement, info.marker->range(), labels_[info.label].forwardLoop);
            }
            replaceAt(parents_[info.marker], replacement);
        }
    }

    // -- unlabeled exits captured by a generated loop --------------------------------------

    // Collects every unlabeled continue (and, when `breaks` is set, every unlabeled break)
    // under `roots` that would bind to a loop wrapped around them.
    void collectCaptured(AstNode* parent, std::size_t first, bool breaks, std::vector<Captured>& out)
    {
        struct Work final
        {
            AstNode* node;
            ParentLink link;
            bool insideSwitch;
        };

        std::vector<Work> work;
        for (std::size_t index = parent->children().size(); index > first; --index)
        {
            work.push_back({parent->children()[index - 1], ParentLink{parent, Slot::Child, index - 1}, !breaks});
        }
        std::unordered_set<const AstNode*> visited;
        while (!work.empty())
        {
            const Work current = work.back();
            work.pop_back();
            AstNode* node = current.node;
            if (node == nullptr || !visited.insert(node).second)
            {
                continue;
            }
            if (isCallableBoundary(node) || isLoop(node))
            {
                continue;
            }
            if ((node->kind() == AstNodeKind::ContinueStatement ||
                 (node->kind() == AstNodeKind::BreakStatement && !current.insideSwitch)) &&
                node->text().empty())
            {
                out.push_back({node, current.link});
                continue;
            }
            const bool insideSwitch = current.insideSwitch || node->kind() == AstNodeKind::SwitchStatement;
            forEachChild(node,
                         [&](AstNode* child, ParentLink link)
                         {
                             if (child != nullptr)
                             {
                                 work.push_back({child, link, insideSwitch});
                             }
                         });
        }
    }

    // Redirects captured exits through an exit code; returns the statements that go before
    // and after the generated loop.
    void forwardCaptured(const std::vector<Captured>& captured, const std::string& loopLabel, SourceRange range,
                         std::vector<AstNode*>& before, std::vector<AstNode*>& after)
    {
        if (captured.empty())
        {
            return;
        }
        const std::string exitCode = temporary("exit", "code");
        bool forwardsBreak = false;
        bool forwardsContinue = false;
        for (const Captured& item : captured)
        {
            const bool isBreak = item.jump->kind() == AstNodeKind::BreakStatement;
            if (isBreak && item.jump->first() != nullptr)
            {
                error(diagnostics::DiagnosticId::InvalidOperand, item.jump,
                      "an unlabeled 'break' with a value cannot leave a goto region; label its loop");
                continue;
            }
            (isBreak ? forwardsBreak : forwardsContinue) = true;
            AstNode* redirect = block(item.jump->range());
            redirect->addChild(assign(item.jump->range(), exitCode, isBreak ? 1U : 2U));
            redirect->addChild(jump(AstNodeKind::BreakStatement, item.jump->range(), loopLabel));
            replaceAt(item.link, redirect);
        }
        before.push_back(integerLocal(range, exitCode, 0));
        const auto reissue = [&](std::uint64_t code, AstNodeKind kind)
        {
            AstNode* condition =
                parser_.makeBinaryExpression(TokenKind::EqualEqual, parser_.makeIdentifierExpression(range, exitCode),
                                             parser_.makeIntegerLiteralExpression(range, code));
            AstNode* then = block(range);
            then->addChild(jump(kind, range, std::string()));
            AstNode* statement = parser_.arena_.make<AstNode>(AstNodeKind::IfStatement, range);
            statement->setFirst(condition);
            statement->setSecond(then);
            after.push_back(statement);
        };
        if (forwardsBreak)
        {
            reissue(1U, AstNodeKind::BreakStatement);
        }
        if (forwardsContinue)
        {
            reissue(2U, AstNodeKind::ContinueStatement);
        }
    }

    // -- phase 6: switches with goto case / goto default ----------------------------------

    void lowerSwitches()
    {
        std::stable_sort(switches_.begin(), switches_.end(),
                         [&](const SwitchInfo& left, const SwitchInfo& right)
                         {
                             return depth_[left.statement] > depth_[right.statement];
                         });
        for (const SwitchInfo& info : switches_)
        {
            lowerSwitch(info);
        }
    }

    void lowerSwitch(const SwitchInfo& info)
    {
        AstNode* statement = info.statement;
        const SourceRange range = statement->range();
        const std::vector<AstNode*> sections = statement->children();
        const std::uint64_t none = sections.size();
        const std::string selector = temporary("case", "selector");
        const std::string loopLabel = temporary("switch", "dispatch");

        // 1. Classification: the original labels select a section index.
        AstNode* classify = parser_.arena_.make<AstNode>(AstNodeKind::SwitchStatement, range);
        classify->setFirst(statement->first());
        std::vector<std::vector<AstNode*>> originalLabels(sections.size());
        for (std::size_t index = 0; index < sections.size(); ++index)
        {
            AstNode* section = sections[index];
            const std::size_t labelCount = listBegin(section);
            AstNode* copy = parser_.arena_.make<AstNode>(AstNodeKind::SwitchSection, section->range());
            for (std::size_t label = 0; label < labelCount; ++label)
            {
                originalLabels[index].push_back(section->children()[label]);
                copy->addChild(section->children()[label]);
            }
            copy->setIntegerValue(labelCount);
            copy->addChild(assign(section->range(), selector, index));
            classify->addChild(copy);
        }

        // 2. Each goto case/default selects its section and re-enters the dispatch.
        for (const auto& [marker, section] : info.gotos)
        {
            const SourceRange at = marker->range();
            AstNode* redirect = block(at);
            if (section != noTarget)
            {
                redirect->addChild(assign(at, selector, section));
            }
            else
            {
                // The value matched no label spelling; classify it like the governing value.
                redirect->addChild(assign(at, selector, none));
                AstNode* lookup = parser_.arena_.make<AstNode>(AstNodeKind::SwitchStatement, at);
                lookup->setFirst(marker->first());
                for (std::size_t index = 0; index < originalLabels.size(); ++index)
                {
                    AstNode* copy = parser_.arena_.make<AstNode>(AstNodeKind::SwitchSection, at);
                    std::size_t labelCount = 0;
                    for (const AstNode* label : originalLabels[index])
                    {
                        if (label->flag())
                        {
                            continue;
                        }
                        copy->addChild(cloneSyntaxSubtree(parser_.arena_, label));
                        ++labelCount;
                    }
                    if (labelCount == 0)
                    {
                        continue;
                    }
                    copy->setIntegerValue(labelCount);
                    copy->addChild(assign(at, selector, index));
                    lookup->addChild(copy);
                }
                redirect->addChild(lookup);
            }
            redirect->addChild(jump(AstNodeKind::ContinueStatement, at, loopLabel));
            replaceAt(parents_[marker], redirect);
        }

        // 3. Dispatch: the original sections, now selected by index.
        std::vector<Captured> captured;
        for (std::size_t index = 0; index < sections.size(); ++index)
        {
            AstNode* section = sections[index];
            section->eraseChildren(0, listBegin(section));
            AstNode* label = parser_.arena_.make<AstNode>(AstNodeKind::SwitchLabel, section->range());
            label->setFirst(parser_.makeIntegerLiteralExpression(section->range(), index));
            section->insertChild(0, label);
            section->setIntegerValue(1);
            collectCaptured(section, 1, false, captured);
        }
        statement->setFirst(parser_.makeIdentifierExpression(range, selector));

        std::vector<AstNode*> before;
        std::vector<AstNode*> after;
        forwardCaptured(captured, loopLabel, range, before, after);
        AstNode* wrapper = block(range);
        wrapper->addChild(integerLocal(range, selector, none));
        wrapper->addChild(classify);
        for (AstNode* item : before)
        {
            wrapper->addChild(item);
        }
        wrapper->addChild(labeledLoop(range, loopLabel, {statement}));
        for (AstNode* item : after)
        {
            wrapper->addChild(item);
        }
        replaceAt(parents_[statement], wrapper);
    }

    // -- phase 7: lists with labels -------------------------------------------------------

    void lowerLists()
    {
        for (const ListPlan& plan : plans_)
        {
            lowerList(plan);
        }
    }

    struct RegionNode final
    {
        const Region* region = nullptr;
        std::vector<std::size_t> children;
    };

    void lowerList(const ListPlan& plan)
    {
        AstNode* list = plan.list;
        const std::size_t begin = listBegin(list);
        const std::vector<AstNode*> items(list->children().begin() + static_cast<std::ptrdiff_t>(begin),
                                          list->children().end());

        // Outer regions first; on equal extent the forward block encloses the loop.
        std::vector<const Region*> ordered;
        for (const Region& region : plan.regions)
        {
            ordered.push_back(&region);
        }
        std::stable_sort(ordered.begin(), ordered.end(),
                         [](const Region* left, const Region* right)
                         {
                             if (left->begin != right->begin)
                             {
                                 return left->begin < right->begin;
                             }
                             if (left->end != right->end)
                             {
                                 return left->end > right->end;
                             }
                             return left->kind == RegionKind::Forward && right->kind == RegionKind::Backward;
                         });
        std::vector<RegionNode> nodes(ordered.size() + 1); // nodes[0] is the whole list
        std::vector<std::size_t> open{0};
        for (std::size_t index = 0; index < ordered.size(); ++index)
        {
            const Region* region = ordered[index];
            while (open.size() > 1 && nodes[open.back()].region->end < region->begin)
            {
                open.pop_back();
            }
            nodes[index + 1].region = region;
            nodes[open.back()].children.push_back(index + 1);
            open.push_back(index + 1);
        }

        std::vector<AstNode*> statements = emit(items, nodes, 0, 0, items.empty() ? 0 : items.size() - 1);
        list->eraseChildren(begin, items.size());
        for (std::size_t index = 0; index < statements.size(); ++index)
        {
            list->insertChild(begin + index, statements[index]);
        }
    }

    std::vector<AstNode*> emit(const std::vector<AstNode*>& items, const std::vector<RegionNode>& nodes,
                               std::size_t node, std::size_t first, std::size_t last)
    {
        std::vector<AstNode*> out;
        if (items.empty())
        {
            return out;
        }
        std::size_t position = first;
        const auto copyUntil = [&](std::size_t stop)
        {
            for (; position < stop && position <= last; ++position)
            {
                if (!isLabelMarker(items[position]))
                {
                    out.push_back(items[position]);
                }
            }
        };
        for (std::size_t child : nodes[node].children)
        {
            const Region& region = *nodes[child].region;
            copyUntil(region.begin);
            const LabelInfo& label = labels_[region.label];
            const std::string& loopLabel = region.kind == RegionKind::Forward ? label.forwardLoop : label.backwardLoop;
            std::vector<AstNode*> body = emit(items, nodes, child, region.begin, region.end);
            const SourceRange range = items[region.begin]->range();
            AstNode* loop = labeledLoop(range, loopLabel, std::move(body));
            std::vector<Captured> captured;
            collectCaptured(loop->first()->first(), 0, true, captured);
            std::vector<AstNode*> before;
            std::vector<AstNode*> after;
            forwardCaptured(captured, loopLabel, range, before, after);
            out.insert(out.end(), before.begin(), before.end());
            out.push_back(loop);
            out.insert(out.end(), after.begin(), after.end());
            position = region.end + 1;
        }
        copyUntil(last + 1);
        return out;
    }
};

void Parser::lowerGotoStatements(ast::AstNode* root)
{
    if (root == nullptr)
    {
        return;
    }
    GotoLowering(*this).run(root);
}
} // namespace nativesharp::parser
