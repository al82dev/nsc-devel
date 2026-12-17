#include "nativesharp/Frontend/CppReferenceDemandScanner.h"

#include "nativesharp/AST/AstNode.h"
#include "nativesharp/AST/AstNodeKind.h"
#include "nativesharp/AST/TypeSyntax.h"
#include "nativesharp/Compilation/Project.h"
#include "nativesharp/Compilation/ProjectGraph.h"
#include "nativesharp/Compilation/TypeIdentity.h"
#include "nativesharp/Driver/CompilationWorkerPool.h"
#include "nativesharp/Lexer/TokenKind.h"

#include <algorithm>
#include <cctype>
#include <deque>
#include <filesystem>
#include <iterator>
#include <string_view>
#include <unordered_map>

namespace nativesharp::frontend
{
namespace
{
std::string foldedPathKey(const std::filesystem::path& path)
{
    std::error_code ec;
    std::filesystem::path canonical = std::filesystem::weakly_canonical(path, ec);
    if (ec)
    {
        canonical = std::filesystem::absolute(path).lexically_normal();
    }
    const auto encoded = canonical.generic_u8string();
    std::string key(reinterpret_cast<const char*>(encoded.data()), encoded.size());
    std::transform(key.begin(), key.end(), key.begin(),
                   [](unsigned char ch)
                   {
                       return static_cast<char>(std::tolower(ch));
                   });
    return key;
}

std::string_view cppOperatorSpelling(lexer::TokenKind kind) noexcept
{
    switch (kind)
    {
    case lexer::TokenKind::Plus:
        return "+";
    case lexer::TokenKind::Minus:
        return "-";
    case lexer::TokenKind::Star:
        return "*";
    case lexer::TokenKind::Slash:
        return "/";
    case lexer::TokenKind::Percent:
        return "%";
    case lexer::TokenKind::Amp:
        return "&";
    case lexer::TokenKind::Pipe:
        return "|";
    case lexer::TokenKind::Caret:
        return "^";
    case lexer::TokenKind::Tilde:
        return "~";
    case lexer::TokenKind::Bang:
        return "!";
    case lexer::TokenKind::LessLess:
        return "<<";
    case lexer::TokenKind::GreaterGreater:
        return ">>";
    case lexer::TokenKind::EqualEqual:
        return "==";
    case lexer::TokenKind::BangEqual:
        return "!=";
    case lexer::TokenKind::Less:
        return "<";
    case lexer::TokenKind::LessEqual:
        return "<=";
    case lexer::TokenKind::Greater:
        return ">";
    case lexer::TokenKind::GreaterEqual:
        return ">=";
    case lexer::TokenKind::AmpAmp:
        return "&&";
    case lexer::TokenKind::PipePipe:
        return "||";
    case lexer::TokenKind::PlusPlus:
        return "++";
    case lexer::TokenKind::MinusMinus:
        return "--";
    default:
        return {};
    }
}

void splitDots(std::string_view text, std::vector<std::string>& out)
{
    std::size_t begin = 0;
    while (begin <= text.size())
    {
        const std::size_t dot = text.find('.', begin);
        const std::string_view part =
            text.substr(begin, dot == std::string_view::npos ? text.size() - begin : dot - begin);
        if (!part.empty())
        {
            out.emplace_back(part);
        }
        if (dot == std::string_view::npos)
        {
            break;
        }
        begin = dot + 1U;
    }
}

struct UnitScanBucket
{
    std::unordered_map<std::size_t, CppProjectReferenceDemands> byProject;
};

void recordTypeNameSpelling(CppProjectReferenceDemands& bucket, std::string_view spelling, bool publicSurface)
{
    if (spelling.empty())
    {
        return;
    }
    bucket.demandedTypeNames.emplace(spelling);
    if (publicSurface)
    {
        bucket.publicSurfaceTypeNames.emplace(spelling);
    }

    // Record every prefix and terminal segment so unqualified or nested lookups match.
    const std::size_t lastDot = spelling.rfind('.');
    if (lastDot != std::string_view::npos)
    {
        const std::string_view terminal = spelling.substr(lastDot + 1U);
        if (!terminal.empty())
        {
            bucket.demandedTypeNames.emplace(terminal);
            if (publicSurface)
            {
                bucket.publicSurfaceTypeNames.emplace(terminal);
            }
        }
        std::size_t pos = 0;
        while (pos < lastDot)
        {
            const std::size_t dot = spelling.find('.', pos);
            const std::size_t end = dot == std::string_view::npos ? spelling.size() : dot;
            if (end > pos)
            {
                const std::string_view segment = spelling.substr(pos, end - pos);
                bucket.demandedTypeNames.emplace(segment);
                const std::string_view prefix = spelling.substr(0, end);
                bucket.demandedTypeNames.emplace(prefix);
                if (publicSurface)
                {
                    bucket.publicSurfaceTypeNames.emplace(segment);
                    bucket.publicSurfaceTypeNames.emplace(prefix);
                }
            }
            if (dot == std::string_view::npos)
            {
                break;
            }
            pos = dot + 1U;
        }
    }
}

void scanTypeSyntax(const ast::TypeSyntax* rootType, std::size_t defaultProjectOrdinal, bool publicSurface,
                    UnitScanBucket& out, std::vector<const ast::AstNode*>& embeddedExpressions)
{
    if (rootType == nullptr)
    {
        return;
    }
    std::vector<const ast::TypeSyntax*> stack{rootType};
    while (!stack.empty())
    {
        const ast::TypeSyntax* type = stack.back();
        stack.pop_back();
        if (type == nullptr)
        {
            continue;
        }

        const std::size_t targetProject = type->originProjectOrdinal().value_or(defaultProjectOrdinal);
        auto& bucket = out.byProject[targetProject];
        if (!type->baseName().empty())
        {
            recordTypeNameSpelling(bucket, type->baseName(), publicSurface);
        }
        if (type->isOpaqueResult() && !type->opaqueResultTraitName().empty())
        {
            recordTypeNameSpelling(bucket, type->opaqueResultTraitName(), publicSurface);
        }
        for (const ast::TypeSyntax* arg : type->typeArguments())
        {
            if (arg != nullptr)
            {
                stack.push_back(arg);
            }
        }
        if (type->functionReturnType() != nullptr)
        {
            stack.push_back(type->functionReturnType());
        }
        if (type->functionErrorType() != nullptr)
        {
            stack.push_back(type->functionErrorType());
        }
        if (type->constExpression() != nullptr)
        {
            embeddedExpressions.push_back(type->constExpression());
        }
        for (const auto& modifier : type->modifiers())
        {
            if (modifier.arrayCount != nullptr)
            {
                embeddedExpressions.push_back(modifier.arrayCount);
            }
        }
    }
}

bool buildDottedExpressionChain(const ast::AstNode* node, std::string& out)
{
    if (node == nullptr)
    {
        return false;
    }
    if (node->kind() == ast::AstNodeKind::IdentifierExpression)
    {
        if (node->text().empty())
        {
            return false;
        }
        out = node->text();
        return true;
    }
    if (node->kind() == ast::AstNodeKind::MemberExpression ||
        node->kind() == ast::AstNodeKind::NullConditionalMemberExpression)
    {
        if (node->text().empty())
        {
            return false;
        }
        if (!buildDottedExpressionChain(node->first(), out))
        {
            return false;
        }
        out.push_back('.');
        out.append(node->text());
        return true;
    }
    return false;
}

bool isPublicOrProtected(const ast::AstNode& node, bool enclosingIsInterfaceOrEnum) noexcept
{
    if (enclosingIsInterfaceOrEnum)
    {
        return true;
    }
    return node.hasModifier(lexer::TokenKind::KwPublic) || node.hasModifier(lexer::TokenKind::KwProtected) ||
           (!node.hasModifier(lexer::TokenKind::KwPrivate) && !node.hasModifier(lexer::TokenKind::KwInternal));
}

bool isTypeDeclarationKind(ast::AstNodeKind kind) noexcept
{
    return kind == ast::AstNodeKind::ClassDeclaration || kind == ast::AstNodeKind::StructDeclaration ||
           kind == ast::AstNodeKind::InterfaceDeclaration || kind == ast::AstNodeKind::EnumDeclaration ||
           kind == ast::AstNodeKind::DelegateDeclaration;
}

void scanSyntaxUnit(const ProjectSyntaxUnit& unit, std::string_view moduleName, UnitScanBucket& out)
{
    const ast::AstNode* root = unit.syntaxTree();
    if (root == nullptr)
    {
        return;
    }
    const std::size_t projectOrdinal = unit.projectOrdinal();
    auto& projectBucket = out.byProject[projectOrdinal];

    struct Frame
    {
        const ast::AstNode* node = nullptr;
        std::size_t nsDepth = 0;
        std::size_t typeDepth = 0;
        bool publicSurface = true;
        bool insideBody = false;
        bool enclosingInterfaceOrEnum = false;
        bool isExit = false;
    };

    std::vector<std::string> nsSegments;
    std::vector<compilation::TypeNameSegment> enclosingTypes;
    std::vector<Frame> stack;
    stack.reserve(256);
    stack.push_back({root, 0, 0, true, false, false, false});

    std::vector<const ast::AstNode*> embeddedExprs;
    std::unordered_set<const ast::AstNode*> visited;

    while (!stack.empty())
    {
        const Frame frame = stack.back();
        stack.pop_back();
        if (frame.isExit)
        {
            nsSegments.resize(frame.nsDepth);
            enclosingTypes.resize(frame.typeDepth);
            continue;
        }
        const ast::AstNode* node = frame.node;
        if (node == nullptr || !visited.insert(node).second)
        {
            continue;
        }

        const ast::AstNodeKind kind = node->kind();
        const std::size_t prevNsDepth = nsSegments.size();
        const std::size_t prevTypeDepth = enclosingTypes.size();
        bool pushedScope = false;

        bool childPublicSurface = frame.publicSurface;
        bool childInsideBody = frame.insideBody;
        bool childInterfaceOrEnum = frame.enclosingInterfaceOrEnum;

        if (kind == ast::AstNodeKind::NamespaceDeclaration)
        {
            splitDots(node->text(), nsSegments);
            pushedScope = true;
        }
        else if (isTypeDeclarationKind(kind))
        {
            const auto arity = static_cast<std::uint32_t>(node->genericParameters().size());
            if (!node->text().empty() && !moduleName.empty())
            {
                const compilation::TypeIdentity identity(std::string(moduleName), nsSegments, enclosingTypes,
                                                         node->text(), arity);
                if (identity.isValid())
                {
                    projectBucket.declaredNativeTypeKeys.insert(identity.key());
                }
            }
            enclosingTypes.push_back({node->text(), arity});
            pushedScope = true;
            childPublicSurface = frame.publicSurface && isPublicOrProtected(*node, frame.enclosingInterfaceOrEnum);
            childInterfaceOrEnum =
                (kind == ast::AstNodeKind::InterfaceDeclaration || kind == ast::AstNodeKind::EnumDeclaration);
        }
        else if (kind == ast::AstNodeKind::BlockStatement)
        {
            childInsideBody = true;
            childPublicSurface = false;
        }
        else if (kind == ast::AstNodeKind::MethodDeclaration || kind == ast::AstNodeKind::ConstructorDeclaration ||
                 kind == ast::AstNodeKind::DestructorDeclaration || kind == ast::AstNodeKind::FunctionDeclaration ||
                 kind == ast::AstNodeKind::FieldDeclaration || kind == ast::AstNodeKind::PropertyDeclaration ||
                 kind == ast::AstNodeKind::IndexerDeclaration || kind == ast::AstNodeKind::EventDeclaration ||
                 kind == ast::AstNodeKind::GlobalVariableDeclaration)
        {
            childPublicSurface =
                frame.publicSurface && !frame.insideBody && isPublicOrProtected(*node, frame.enclosingInterfaceOrEnum);
        }

        const bool sigPublic = childPublicSurface && !childInsideBody;

        // Scan all TypeSyntax attached to this node.
        embeddedExprs.clear();
        if (node->typeSyntax() != nullptr)
        {
            scanTypeSyntax(node->typeSyntax(), projectOrdinal, sigPublic, out, embeddedExprs);
        }
        if (node->throwsTypeSyntax() != nullptr)
        {
            scanTypeSyntax(node->throwsTypeSyntax(), projectOrdinal, sigPublic, out, embeddedExprs);
        }
        for (const ast::TypeSyntax* ts : node->typeSyntaxes())
        {
            scanTypeSyntax(ts, projectOrdinal, sigPublic, out, embeddedExprs);
        }
        for (const auto& gp : node->genericParameterSyntaxes())
        {
            if (gp.constantType != nullptr)
            {
                scanTypeSyntax(gp.constantType, projectOrdinal, sigPublic, out, embeddedExprs);
            }
        }
        for (const auto& constraint : node->genericConstraints())
        {
            if (constraint.equalityConstraint != nullptr)
            {
                scanTypeSyntax(constraint.equalityConstraint, projectOrdinal, sigPublic, out, embeddedExprs);
            }
            if (constraint.associatedProjection != nullptr)
            {
                scanTypeSyntax(constraint.associatedProjection, projectOrdinal, sigPublic, out, embeddedExprs);
            }
            for (const ast::TypeSyntax* tc : constraint.typeConstraints)
            {
                scanTypeSyntax(tc, projectOrdinal, sigPublic, out, embeddedExprs);
            }
        }

        // Scan directives & expression references.
        switch (kind)
        {
        case ast::AstNodeKind::UsingNamespaceDirective:
            if (!node->text().empty())
            {
                projectBucket.importedNamespaces.insert(node->text());
            }
            break;
        case ast::AstNodeKind::UsingAliasDirective:
            if (!node->text().empty())
            {
                std::string target;
                if (node->typeSyntax() != nullptr)
                {
                    target = node->typeSyntax()->baseName();
                }
                else if (!node->auxiliaryText().empty())
                {
                    target = node->auxiliaryText();
                }
                if (!target.empty())
                {
                    projectBucket.usingAliases.emplace_back(node->text(), target);
                    recordTypeNameSpelling(projectBucket, target, sigPublic);
                }
            }
            break;
        case ast::AstNodeKind::IdentifierExpression:
            if (!node->text().empty())
            {
                projectBucket.demandedUnqualifiedIds.insert(node->text());
            }
            break;
        case ast::AstNodeKind::MemberExpression:
        case ast::AstNodeKind::NullConditionalMemberExpression:
        {
            if (!node->text().empty())
            {
                projectBucket.demandedUnqualifiedIds.insert(node->text());
            }
            std::string receiverChain;
            if (buildDottedExpressionChain(node->first(), receiverChain))
            {
                projectBucket.demandedMemberReceivers.insert(receiverChain);
                recordTypeNameSpelling(projectBucket, receiverChain, false);
                std::string fullChain = receiverChain;
                fullChain.push_back('.');
                fullChain.append(node->text());
                projectBucket.demandedMemberReceivers.insert(fullChain);
                recordTypeNameSpelling(projectBucket, fullChain, false);
            }
            break;
        }
        case ast::AstNodeKind::PointerMemberExpression:
            if (!node->text().empty())
            {
                projectBucket.demandedUnqualifiedIds.insert(node->text());
            }
            break;
        case ast::AstNodeKind::CallExpression:
            if (node->first() != nullptr && node->first()->kind() != ast::AstNodeKind::MemberExpression)
            {
                projectBucket.demandedOperators.emplace("operator()");
            }
            break;
        case ast::AstNodeKind::BinaryExpression:
        case ast::AstNodeKind::UnaryExpression:
            if (node->kind() == ast::AstNodeKind::UnaryExpression && node->auxiliaryText() == "arrow")
            {
                projectBucket.demandedOperators.emplace("operator->");
            }
            else if (const auto op = cppOperatorSpelling(node->tokenKind()); !op.empty())
            {
                projectBucket.demandedOperators.emplace("operator" + std::string(op));
            }
            break;
        case ast::AstNodeKind::AssignmentExpression:
            if (node->tokenKind() == lexer::TokenKind::Equal)
            {
                projectBucket.demandedOperators.emplace("operator=");
            }
            else if (const auto base = lexer::compoundAssignmentBaseOperator(node->tokenKind());
                     base != lexer::TokenKind::Invalid)
            {
                if (const auto op = cppOperatorSpelling(base); !op.empty())
                {
                    projectBucket.demandedOperators.emplace("operator" + std::string(op) + "=");
                }
            }
            break;
        default:
            break;
        }

        if (pushedScope)
        {
            stack.push_back({nullptr, prevNsDepth, prevTypeDepth, false, false, false, true});
        }

        // Push children in reverse order so traversal order is deterministic.
        const auto& children = node->children();
        for (std::size_t i = children.size(); i > 0; --i)
        {
            if (children[i - 1] != nullptr)
            {
                stack.push_back(
                    {children[i - 1], 0, 0, childPublicSurface, childInsideBody, childInterfaceOrEnum, false});
            }
        }
        if (node->third() != nullptr)
        {
            stack.push_back({node->third(), 0, 0, childPublicSurface, childInsideBody, childInterfaceOrEnum, false});
        }
        if (node->second() != nullptr)
        {
            stack.push_back({node->second(), 0, 0, childPublicSurface, childInsideBody, childInterfaceOrEnum, false});
        }
        if (node->first() != nullptr)
        {
            const bool firstIsBody =
                (kind == ast::AstNodeKind::MethodDeclaration || kind == ast::AstNodeKind::ConstructorDeclaration ||
                 kind == ast::AstNodeKind::DestructorDeclaration || kind == ast::AstNodeKind::FunctionDeclaration) &&
                node->first()->kind() == ast::AstNodeKind::BlockStatement;
            stack.push_back({node->first(), 0, 0, firstIsBody ? false : childPublicSurface,
                             firstIsBody ? true : childInsideBody, childInterfaceOrEnum, false});
        }
        for (const ast::AstNode* expr : embeddedExprs)
        {
            if (expr != nullptr)
            {
                stack.push_back({expr, 0, 0, sigPublic, childInsideBody, childInterfaceOrEnum, false});
            }
        }
    }
}

std::vector<std::vector<std::size_t>> buildVisibleProjects(const compilation::ProjectGraph& graph)
{
    const auto projects = graph.projects();
    std::unordered_map<std::string, std::size_t> projectByPath;
    projectByPath.reserve(projects.size());
    for (std::size_t ordinal = 0; ordinal < projects.size(); ++ordinal)
    {
        projectByPath.emplace(foldedPathKey(projects[ordinal].projectFile()), ordinal);
    }

    std::vector<std::vector<std::size_t>> directDeps(projects.size());
    for (std::size_t ordinal = 0; ordinal < projects.size(); ++ordinal)
    {
        for (const auto& ref : projects[ordinal].projectReferences())
        {
            if (const auto it = projectByPath.find(foldedPathKey(ref)); it != projectByPath.end())
            {
                directDeps[ordinal].push_back(it->second);
            }
        }
    }

    std::vector<std::vector<std::size_t>> visible(projects.size());
    for (std::size_t start = 0; start < projects.size(); ++start)
    {
        std::vector<std::uint8_t> seen(projects.size(), 0);
        std::deque<std::size_t> queue;
        seen[start] = 1;
        queue.push_back(start);
        visible[start].push_back(start);
        while (!queue.empty())
        {
            const std::size_t cur = queue.front();
            queue.pop_front();
            for (const std::size_t dep : directDeps[cur])
            {
                if (seen[dep])
                {
                    continue;
                }
                seen[dep] = 1;
                visible[start].push_back(dep);
                queue.push_back(dep);
            }
        }
    }
    return visible;
}
} // namespace

CppGraphReferenceDemands scanCppReferenceDemands(const compilation::ProjectGraph& graph,
                                                 std::span<const std::unique_ptr<ProjectSyntaxUnit>> units,
                                                 driver::CompilationWorkerPool* workerPool)
{
    CppGraphReferenceDemands result;
    const auto projects = graph.projects();
    result.projects.resize(projects.size());
    result.visibleProjectsByProject = buildVisibleProjects(graph);

    if (units.empty())
    {
        return result;
    }

    std::vector<UnitScanBucket> perUnit(units.size());
    const auto scanOne = [&](std::size_t index)
    {
        const auto& unit = units[index];
        if (unit == nullptr || unit->syntaxTree() == nullptr)
        {
            return;
        }
        const std::string_view moduleName = unit->projectOrdinal() < projects.size()
                                                ? projects[unit->projectOrdinal()].moduleName()
                                                : unit->moduleName();
        scanSyntaxUnit(*unit, moduleName, perUnit[index]);
    };

    if (workerPool != nullptr && workerPool->workerCount() > 1U && units.size() > 1U)
    {
        for (std::size_t index = 0; index < units.size(); ++index)
        {
            if (units[index] == nullptr || units[index]->syntaxTree() == nullptr)
            {
                continue;
            }
            workerPool->submit(
                [&, index](std::size_t)
                {
                    scanOne(index);
                });
        }
        workerPool->wait();
    }
    else
    {
        for (std::size_t index = 0; index < units.size(); ++index)
        {
            scanOne(index);
        }
    }

    for (auto& bucket : perUnit)
    {
        for (auto& [projOrdinal, src] : bucket.byProject)
        {
            if (projOrdinal >= result.projects.size())
            {
                continue;
            }
            auto& dst = result.projects[projOrdinal];
            dst.demandedTypeNames.insert(src.demandedTypeNames.begin(), src.demandedTypeNames.end());
            dst.publicSurfaceTypeNames.insert(src.publicSurfaceTypeNames.begin(), src.publicSurfaceTypeNames.end());
            dst.demandedMemberReceivers.insert(src.demandedMemberReceivers.begin(), src.demandedMemberReceivers.end());
            dst.demandedUnqualifiedIds.insert(src.demandedUnqualifiedIds.begin(), src.demandedUnqualifiedIds.end());
            dst.demandedOperators.insert(src.demandedOperators.begin(), src.demandedOperators.end());
            dst.importedNamespaces.insert(src.importedNamespaces.begin(), src.importedNamespaces.end());
            dst.usingAliases.insert(dst.usingAliases.end(), std::make_move_iterator(src.usingAliases.begin()),
                                    std::make_move_iterator(src.usingAliases.end()));
            dst.declaredNativeTypeKeys.insert(src.declaredNativeTypeKeys.begin(), src.declaredNativeTypeKeys.end());
        }
    }

    for (const auto& proj : result.projects)
    {
        if (!proj.demandedTypeNames.empty() || !proj.demandedMemberReceivers.empty() ||
            !proj.demandedUnqualifiedIds.empty() || !proj.demandedOperators.empty())
        {
            result.hasAnyDemands = true;
            break;
        }
    }
    return result;
}
} // namespace nativesharp::frontend
