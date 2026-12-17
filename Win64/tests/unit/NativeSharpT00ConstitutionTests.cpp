#include "nativesharp/Compilation/ProjectDumper.h"
#include "nativesharp/Compilation/ProjectGraphLoader.h"
#include "nativesharp/Compilation/ProjectLoader.h"
#include "nativesharp/Diagnostics/DiagnosticEngine.h"
#include "nativesharp/Diagnostics/DiagnosticRenderer.h"
#include "nativesharp/Frontend/CompilationStage.h"
#include "nativesharp/Frontend/FrontendCompilation.h"
#include "nativesharp/Frontend/ProjectCompilation.h"
#include "nativesharp/Interop/LibraryMetadata.h"
#include "nativesharp/Sema/EffectContext.h"
#include "nativesharp/Sema/ExpressionInfo.h"
#include "nativesharp/Source/SourceManager.h"

#include "../support/TestContext.h"

#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

namespace
{
void writeText(const std::filesystem::path& path, std::string_view text)
{
    std::filesystem::create_directories(path.parent_path());
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    stream << text;
}

std::filesystem::path writeProject(const std::filesystem::path& root, std::string_view name, std::string_view edition,
                                   std::string_view references = {})
{
    const std::filesystem::path directory = root / name;
    writeText(directory / "Main.ns", "int Answer() { return 42; }\n");
    std::string project = "<Project><PropertyGroup><Name>" + std::string(name) +
                          "</Name><OutputType>Library</OutputType><Language>" + std::string(edition) +
                          "</Language></PropertyGroup><ItemGroup><Compile Include=\"Main.ns\"/>";
    project += references;
    project += "</ItemGroup></Project>\n";
    const std::filesystem::path path = directory / (std::string(name) + ".nsproj");
    writeText(path, project);
    return path;
}
} // namespace

int main()
{
    nativesharp::tests::TestContext tests;
    using namespace nativesharp;

    const std::filesystem::path root = nativesharp::tests::evidenceRoot("nativesharp_ns3_t00_constitution");
    std::error_code ignored;
    std::filesystem::remove_all(root, ignored);
    std::filesystem::create_directories(root);

    const auto legacyAProject = writeProject(root, "LegacyA", "legacy-a");
    const auto legacyBProject = writeProject(root, "LegacyB", "legacy-b");
    std::string error;
    compilation::ProjectLoader loader;
    const auto legacyA = loader.load(legacyAProject, error);
    const auto legacyB = loader.load(legacyBProject, error);
    tests.expect(legacyA.has_value() && legacyA->moduleName() == "LegacyA",
                 "project loader accepts a historical Language value as compatibility input");
    tests.expect(legacyB.has_value() && legacyB->moduleName() == "LegacyB",
                 "project loader accepts another historical Language value as compatibility input");
    if (legacyB.has_value())
    {
        std::ostringstream dump;
        compilation::ProjectDumper().dump(*legacyB, dump);
        tests.expect(dump.str().find("language:") == std::string::npos,
                     "project dump has no language-edition identity");
    }

    const auto invalidProject = writeProject(root, "UnknownLabel", "unknown-label");
    tests.expect(loader.load(invalidProject, error).has_value(),
                 "an unknown administrative Language value cannot reject a project");

    const auto dependency = writeProject(root, "Dependency", "legacy-a");
    const std::string reference = "<ProjectReference Include=\"../Dependency/Dependency.nsproj\"/>";
    const auto mixedRoot = writeProject(root, "MixedRoot", "legacy-b", reference);
    tests.expect(compilation::ProjectGraphLoader().load(mixedRoot, error).has_value(),
                 "project graph accepts mixed historical Language values");
    const auto compatibleRoot = writeProject(root, "CompatibleRoot", "legacy-a", reference);
    tests.expect(compilation::ProjectGraphLoader().load(compatibleRoot, error).has_value(),
                 "project graph accepts one explicit edition");

    auto mixedMetadataGraph = compilation::ProjectGraphLoader().load(legacyBProject, error);
    const std::array mixedMetadata = {
        compilation::PrecompiledProjectDescriptor{legacyBProject, root / "LegacyMetadata.nsmeta", "LegacyMetadata"}};
    tests.expect(mixedMetadataGraph.has_value() && mixedMetadataGraph->addPrecompiledProjects(mixedMetadata, error),
                 "project graph accepts metadata regardless of its historical edition field");
    auto alignedMetadataGraph = compilation::ProjectGraphLoader().load(legacyBProject, error);
    const std::array alignedMetadata = {
        compilation::PrecompiledProjectDescriptor{legacyBProject, root / "CurrentMetadata.nsmeta", "CurrentMetadata"}};
    tests.expect(alignedMetadataGraph.has_value() &&
                     alignedMetadataGraph->addPrecompiledProjects(alignedMetadata, error) &&
                     alignedMetadataGraph->projects().front().moduleName() == "CurrentMetadata",
                 "precompiled project nodes expose module identity without an edition boundary");

    frontend::FrontendCompilation frontend;
    tests.expect(frontend.compileBuffer("same.ns", "int Answer() { return 42; }", false),
                 "the cumulative frontend compiles edition-independent source");

    frontend::ProjectCompilation productivePipeline;
    productivePipeline.setCompilationJobs(2);
    error.clear();
    const bool productiveMir = productivePipeline.compileProjectOopMir(legacyBProject, error);
    constexpr std::array productiveStages = {
        frontend::CompilationStage::Parse,        frontend::CompilationStage::Binding,
        frontend::CompilationStage::TypeChecking, frontend::CompilationStage::Comptime,
        frontend::CompilationStage::Mir,          frontend::CompilationStage::Monomorphization,
    };
    tests.expect(productiveMir && std::ranges::equal(productivePipeline.completedStages(), productiveStages),
                 "the production project pipeline records every frontend stage in normative order: " + error);
    error.clear();
    tests.expect(productiveMir && productivePipeline.completeCodeGeneration(error) &&
                     productivePipeline.completedStages().size() == productiveStages.size() + 1U,
                 "the production codegen boundary completes the normative stage sequence: " + error);

    interop::LibraryMetadataCodec metadataCodec;
    interop::LibraryMetadata writtenMetadata;
    const std::filesystem::path metadataPath = root / "CurrentMetadata.nsmeta";
    error.clear();
    const bool metadataWritten =
        productiveMir && metadataCodec.write(productivePipeline, metadataPath, writtenMetadata, error);
    interop::LibraryMetadata decodedMetadata;
    const bool metadataRead = metadataWritten && metadataCodec.read(metadataPath, decodedMetadata, error);
    tests.expect(metadataRead && decodedMetadata.moduleName == writtenMetadata.moduleName,
                 "NSMETA round-trip preserves module identity without selecting source syntax: " + error);

    frontend::CompilationStageTracker stages;
    tests.expect(!stages.enter(frontend::CompilationStage::Binding, error) && error.find("NS3010") != std::string::npos,
                 "stage model rejects a cycle or missing producer before backend work");
    constexpr std::array stageOrder = {
        frontend::CompilationStage::Parse,        frontend::CompilationStage::Binding,
        frontend::CompilationStage::TypeChecking, frontend::CompilationStage::Comptime,
        frontend::CompilationStage::Mir,          frontend::CompilationStage::Monomorphization,
        frontend::CompilationStage::Codegen,
    };
    bool orderedStages = true;
    for (const auto stage : stageOrder)
    {
        orderedStages = stages.enter(stage, error) && orderedStages;
    }
    tests.expect(orderedStages && stages.completed().size() == stageOrder.size(),
                 "all normative stages execute in producer order");
    tests.expect(
        frontend::containsStageInformation(stages.availableInformation(), frontend::StageInformation::MachineCode),
        "codegen publishes machine-code information");
    tests.expect(
        !frontend::compilationStageContract(frontend::CompilationStage::TypeChecking).diagnosticsRequireBackend,
        "type diagnostics are independent of codegen");

    tests.expect(sema::ValueCategory::LValue == sema::ValueCategory::Place &&
                     sema::ValueCategory::RValue == sema::ValueCategory::Value,
                 "historical lvalue/rvalue spellings map to the current value categories");
    tests.expect(sema::isPlaceCategory(sema::ValueCategory::BorrowedValue), "borrowed values preserve place semantics");
    tests.expect(sema::requiresMaterialization(sema::ValueCategory::Temporary), "temporaries require materialization");
    tests.expect(!sema::isUsableValueCategory(sema::ValueCategory::MovedFrom),
                 "moved-from expressions cannot be reused");

    const sema::EffectContext outer(sema::EffectSet(sema::Effect::Unsafe).with(sema::Effect::Throws));
    const sema::EffectContext inner(sema::EffectSet(sema::Effect::NoHeap), &outer);
    tests.expect(inner.allows(sema::Effect::Unsafe) && inner.allows(sema::Effect::NoHeap),
                 "nested effect contexts propagate explicitly");
    tests.expect(inner.require(sema::Effect::Async) == sema::Effect::Async, "missing effect is reported by identity");
    tests.expect(sema::effectParticipatesInFunctionType(sema::Effect::Throws) &&
                     !sema::effectParticipatesInFunctionType(sema::Effect::Unsafe),
                 "effect type participation is explicit, not implicit");

    source::SourceManager sources;
    const FileId file = sources.addBuffer("effects.ns", "call();\nsource();\n");
    diagnostics::DiagnosticEngine diagnostics;
    diagnostics.reportStructured(
        diagnostics::DiagnosticId::NS3030MissingEffectContext, diagnostics::DiagnosticSeverity::Lint,
        SourceRange(SourceLocation(file, 0), SourceLocation(file, 4)), "operation requires async context",
        {{SourceRange(SourceLocation(file, 8), SourceLocation(file, 14)), "effect originates here"}},
        {"add async to the containing function"});
    tests.expect(diagnostics.lintCount() == 1 && diagnostics.warningCount() == 0 && diagnostics.errorCount() == 0,
                 "lint, warning, and error accounting are separate");
    std::ostringstream rendered;
    diagnostics::DiagnosticRenderer(sources).renderAll(diagnostics, rendered);
    tests.expect(rendered.str().find("lint[NS3030]") != std::string::npos &&
                     rendered.str().find("effect originates here") != std::string::npos &&
                     rendered.str().find("add async") != std::string::npos,
                 "structured diagnostic renders code, secondary span, and note");
    tests.expect(diagnostics::isNativeSharpDiagnostic(diagnostics::DiagnosticId::NS3049DeferredLanguageSurface) &&
                     diagnostics::diagnosticIdName(diagnostics::DiagnosticId::NS3049DeferredLanguageSurface) ==
                         "NS3049" &&
                     !diagnostics::isNativeSharpDiagnostic(diagnostics::DiagnosticId::InvalidOperand),
                 "the stable NS3 diagnostic catalog is explicit and does not classify legacy IDs by text");

    return tests.resultKeeping(root);
}
