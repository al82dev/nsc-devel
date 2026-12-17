#pragma once

#include "nativesharp/Basic/TransparentStringHash.h"
#include "nativesharp/Frontend/ProjectSyntaxUnit.h"

#include <cstddef>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace nativesharp::compilation
{
class ProjectGraph;
}

namespace nativesharp::driver
{
class CompilationWorkerPool;
}

namespace nativesharp::frontend
{
struct CppProjectReferenceDemands
{
    using StringSet = std::unordered_set<std::string, basic::TransparentStringHash, std::equal_to<>>;

    // Written type spellings (and terminal segments / qualifier prefixes) from TypeSyntax nodes.
    StringSet demandedTypeNames;
    // Subset of demandedTypeNames appearing on public/protected declaration surfaces (outside bodies).
    StringSet publicSurfaceTypeNames;
    // Dotted receiver chains from MemberExpression / NullConditionalMemberExpression (e.g., "Foo", "Ns.Foo").
    StringSet demandedMemberReceivers;
    // Unqualified identifiers from IdentifierExpression, MemberExpression, PointerMemberExpression.
    StringSet demandedUnqualifiedIds;
    // C++ free/member operator names ("operator+", "operator=", "operator()", etc.).
    StringSet demandedOperators;
    // Imported namespaces from UsingNamespaceDirective.
    StringSet importedNamespaces;
    // UsingAliasDirective entries: (aliasName, targetSpelling).
    std::vector<std::pair<std::string, std::string>> usingAliases;
    // Canonical TypeIdentity::key() strings for every NativeSharp type declared in this project's units.
    StringSet declaredNativeTypeKeys;
};

struct CppGraphReferenceDemands
{
    std::vector<CppProjectReferenceDemands> projects;
    std::vector<std::vector<std::size_t>> visibleProjectsByProject;
    bool hasAnyDemands = false;
};

// Read-only, parallel AST demand scanner over already-parsed ProjectSyntaxUnits (zero AST cloning).
CppGraphReferenceDemands scanCppReferenceDemands(const compilation::ProjectGraph& graph,
                                                 std::span<const std::unique_ptr<ProjectSyntaxUnit>> units,
                                                 driver::CompilationWorkerPool* workerPool = nullptr);
} // namespace nativesharp::frontend
