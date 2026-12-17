#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_set>

namespace nativesharp::ast
{
class AstNode;
}

namespace nativesharp::driver
{
class CompilationWorkerPool;
}

namespace nativesharp::frontend
{
class ProjectConstructionModel;

struct ProjectMethodBodyBuildOptions final
{
    // Test-only replay; no lifetime diagnostics are enabled by this option.
    bool experimentalArrayReferenceReplay = false;
    // The initial diagnostic covers only proven dead instance receivers in
    // the restricted linear subset; other states remain unchanged.
    bool checkArrayReferenceDeadReceivers = true;
    std::size_t workerCount = 1;
    driver::CompilationWorkerPool* workerPool = nullptr;
    std::function<bool()> cancellationCheck;
    std::function<void(std::string_view, std::chrono::nanoseconds)> phaseTimingSink;
    std::string* executionError = nullptr;
    // EN: Freeze (item 130a): previews which constructor a construction or a this/base initializer
    //     selects, so a constructor of a closed generic type is analyzed only when it is chosen.
    // ES: Congelamiento (elemento 130a): anticipa que constructor elige una construccion o un
    //     inicializador this/base, para analizar un constructor de un tipo generico cerrado solo cuando
    //     se elige.
    const ProjectConstructionModel* constructorDemandResolver = nullptr;
    // EN: AB0 S3c (T219), only with NSC_CPP_INCREMENTAL_DEDUCTION: the callables a bounded re-analysis after a
    //     C++ deduction round would analyze (ProjectCompilation's deduction call graph, T218). The build still
    //     analyzes every callable; it counts the ones inside (`cpp.deduction.subset-in`) and outside
    //     (`cpp.deduction.subset-out`) this set. A build that skips the callables outside it would need to keep
    //     their results from the previous build, and the escape and ownership analyses of the model are global:
    //     written down in AB0-results.md (MethodBodyBuildCoordinator.cpp, ProjectMethodBodyModel::build).
    // ES: AB0 S3c (T219): los callables de un reanalisis acotado; solo se cuentan.
    const std::unordered_set<const ast::AstNode*>* cppReanalysisSubset = nullptr;
};
} // namespace nativesharp::frontend
