#include "nativesharp/Basic/ExitCode.h"
#include "nativesharp/Driver/Driver.h"
#include "nativesharp/Driver/DeprecationPolicy.h"
#include "nativesharp/Driver/ExecutableMigrationGuide.h"
#include "nativesharp/Driver/MigrationAnalyzer.h"
#include "nativesharp/Driver/MigrationCompatibilityMatrix.h"

#include "../support/TestContext.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace
{
std::filesystem::path writeSource(std::string_view text)
{
    const auto path = std::filesystem::temp_directory_path() / "nativesharp-t16-migration-lints.ns";
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    stream << text;
    return path;
}
} // namespace

int main()
{
    using namespace nativesharp;
    tests::TestContext tests;
    constexpr std::string_view source = R"NS(
using Old.Core;
int match = 0;
void Probe()
{
    Select(null);
    owned Box destination = source;
    Widget* pointer = null;
    byte narrow = 42;
    raii Guard guard;
    return;
}
// Select(null); byte ignored = 1; int yield = 2;
string text = "using Fake; int trait = 0;";
// nsc-migration:disable-next-line MIG3006
byte suppressed = 7;
)NS";
    const auto analysis = driver::analyzeMigrationSource("fixture.ns", source);
    tests.expect(analysis.findings.size() == 7, "migration analyzer reports each specified semantic risk once");
    for (std::size_t index = 0; index < analysis.findings.size(); ++index)
    {
        tests.expect(!analysis.findings[index].message.empty() && !analysis.findings[index].alternative.empty(),
                     "every migration lint has an actionable alternative");
        if (index != 0)
        {
            tests.expect(analysis.findings[index - 1].offset <= analysis.findings[index].offset,
                         "migration diagnostics are emitted in deterministic source order");
        }
    }

    const auto generated =
        driver::analyzeMigrationSource("generated.ns", "// nsc-migration:generated\nbyte value = 1;\n");
    tests.expect(generated.generatedSource && generated.findings.empty(),
                 "generated migration sources are recognized and skipped explicitly");

    // LKF-253: a marker is an instruction only inside a `//` comment, not inside a string literal.
    // LKF-253: un marcador es instrucción solo dentro de un comentario `//`, no dentro de un literal.
    const auto quotedGenerated = driver::analyzeMigrationSource(
        "quoted.ns", "string marker = \"// nsc-migration:generated\";\nbyte value = 1;\n");
    tests.expect(!quotedGenerated.generatedSource && !quotedGenerated.findings.empty(),
                 "a generated marker inside a string literal does not skip the file");
    const auto quotedSuppression = driver::analyzeMigrationSource(
        "quoted-suppression.ns", "string marker = \"nsc-migration:disable-next-line MIG3006\";\nbyte value = 1;\n");
    const auto trailingSuppression = driver::analyzeMigrationSource(
        "trailing-suppression.ns", "int keep = 0; // nsc-migration:disable-next-line MIG3006\nbyte value = 1;\n");
    const auto unsuppressed = driver::analyzeMigrationSource("plain.ns", "int keep = 0;\nbyte value = 1;\n");
    tests.expect(quotedSuppression.findings.size() == unsuppressed.findings.size() && !unsuppressed.findings.empty(),
                 "a suppression marker inside a string literal suppresses nothing");
    tests.expect(trailingSuppression.findings.size() + 1 == unsuppressed.findings.size(),
                 "a suppression marker in a trailing line comment still suppresses the next line");

    const std::filesystem::path path = writeSource(source);
    const std::string pathText = path.string();
    std::ostringstream output;
    std::ostringstream error;
    const std::vector<std::string_view> arguments = {"--analyze-migration", pathText};
    const driver::Driver compiler;
    const ExitCode result = compiler.run(arguments, output, error);
    tests.expect(result == ExitCode::Success && error.str().empty() &&
                     output.str().find("NSMIGRATION-ANALYSIS 1") != std::string::npos &&
                     output.str().find("MIG3001") != std::string::npos &&
                     output.str().find("MIG3007") != std::string::npos &&
                     output.str().find("state=warning") != std::string::npos &&
                     output.str().find("removal-not-before=") == std::string::npos,
                 "nsc exposes the migration analyzer as a productive driver command");

    const std::filesystem::path migratedPath = path.parent_path() / "nativesharp-t16-migration-fixed.ns";
    const std::string migratedPathText = migratedPath.string();
    output.str({});
    error.str({});
    const std::vector<std::string_view> fixArguments = {"--apply-migration-fixes", pathText, "-o", migratedPathText};
    const ExitCode fixResult = compiler.run(fixArguments, output, error);
    std::ifstream migratedStream(migratedPath, std::ios::binary);
    const std::string migratedText{std::istreambuf_iterator<char>(migratedStream), std::istreambuf_iterator<char>()};
    tests.expect(fixResult == ExitCode::Success && error.str().empty() &&
                     output.str().find("safe migration fixes applied: 1") != std::string::npos &&
                     migratedText.find("byte narrow = (byte)42;") != std::string::npos &&
                     migratedText.find("// Select(null); byte ignored = 1;") != std::string::npos,
                 "nsc applies only proven edits while preserving formatting and comments");
    // LKF-254: another spelling of the source path is the same file and is refused before truncation.
    // LKF-254: otra escritura de la ruta de origen es el mismo archivo y se rechaza antes de truncar.
    const std::string aliasPathText = (path.parent_path() / "." / path.filename()).string();
    output.str({});
    error.str({});
    const std::vector<std::string_view> aliasArguments = {"--apply-migration-fixes", pathText, "-o", aliasPathText};
    const ExitCode aliasResult = compiler.run(aliasArguments, output, error);
    std::ifstream aliasStream(path, std::ios::binary);
    const std::string aliasText{std::istreambuf_iterator<char>(aliasStream), std::istreambuf_iterator<char>()};
    tests.expect(aliasResult != ExitCode::Success && error.str().find("distinct output path") != std::string::npos &&
                     aliasText == source,
                 "an output path that names the source through another spelling is refused and the source is kept");
    const auto fixedAnalysis = driver::analyzeMigrationSource("fixed.ns", migratedText);
    const bool hasAnotherSafeFix = std::any_of(fixedAnalysis.findings.begin(), fixedAnalysis.findings.end(),
                                               [](const driver::MigrationFinding& finding)
                                               {
                                                   return finding.safeFix.has_value();
                                               });
    tests.expect(!hasAnotherSafeFix, "safe migration fixes are idempotent and ambiguous findings remain manual");

    interop::LibraryApiDiffReport apiDiff;
    apiDiff.sourceCompatible = false;
    apiDiff.abiCompatible = false;
    apiDiff.oldSourceFingerprint = "source-v2";
    apiDiff.newSourceFingerprint = "source-v3";
    apiDiff.oldAbiSurfaceFingerprint = "surface-v2";
    apiDiff.newAbiSurfaceFingerprint = "surface-v3";
    apiDiff.changes = {{interop::LibraryApiChangeImpact::Additive, "source", "Added", "added"},
                       {interop::LibraryApiChangeImpact::SourceBreaking, "source", "Renamed", "changed"},
                       {interop::LibraryApiChangeImpact::AbiBreaking, "abi", "Layout", "changed"}};
    const driver::MigrationCompatibilityMatrix matrix =
        driver::buildMigrationCompatibilityMatrix(apiDiff, "metadata-v2", "metadata-v3");
    const std::string matrixText = driver::renderMigrationCompatibilityMatrix(matrix);
    tests.expect(
        matrix.changes.size() == 3 && matrix.changes[0].sourceClassification == "source-compatible" &&
            matrix.changes[0].abiClassification == "abi-neutral" && !matrix.changes[0].requiresConsumerRebuild &&
            matrix.changes[1].sourceClassification == "source-breaking" && matrix.changes[1].requiresConsumerRebuild &&
            matrix.changes[2].abiClassification == "abi-breaking" && matrix.changes[2].requiresConsumerRebuild,
        "each API change receives independent source/ABI and rebuild classifications");
    tests.expect(matrixText.find("old-source-fingerprint=source-v2") != std::string::npos &&
                     matrixText.find("new-abi-surface-fingerprint=surface-v3") != std::string::npos &&
                     matrixText.find("old-metadata-abi-fingerprint=metadata-v2") != std::string::npos &&
                     matrixText.find("consumer-rebuild=yes") != std::string::npos,
                 "migration matrix ties every classification to source, ABI-surface, and NSMETA fingerprints");

    const driver::ExecutableMigrationGuide guide = driver::buildExecutableMigrationGuide(analysis, source);
    std::string guideError;
    const std::string guideText = driver::renderExecutableMigrationGuide(guide);
    tests.expect(driver::validateExecutableMigrationGuide(guide, guideError) && guide.chapters.size() == 7 &&
                     guideError.empty(),
                 "migration guide contains ordered executable chapters for every detected risk");
    tests.expect(guideText.find("## Incremental strategy") != std::string::npos &&
                     guideText.find("Before:") != std::string::npos && guideText.find("After:") != std::string::npos &&
                     guideText.find("Action: automatic-safe") != std::string::npos &&
                     guideText.find("## Manual-decision inventory") != std::string::npos &&
                     guideText.find("MIG3002 at") != std::string::npos,
                 "rendered guide carries before/after, safe actions, commands, and manual inventory");

    const std::filesystem::path guidePath = path.parent_path() / "nativesharp-t16-migration-guide.md";
    const std::string guidePathText = guidePath.string();
    output.str({});
    error.str({});
    const std::vector<std::string_view> guideArguments = {"--write-source-migration-guide", pathText, "-o",
                                                          guidePathText};
    const ExitCode guideResult = compiler.run(guideArguments, output, error);
    std::ifstream guideStream(guidePath, std::ios::binary);
    const std::string writtenGuide{std::istreambuf_iterator<char>(guideStream), std::istreambuf_iterator<char>()};
    tests.expect(guideResult == ExitCode::Success && error.str().empty() &&
                     output.str().find("migration guide chapters: 7") != std::string::npos &&
                     writtenGuide.find("## Incremental strategy") != std::string::npos &&
                     writtenGuide.find("Action: automatic-safe") != std::string::npos &&
                     writtenGuide.find("MIG3002 at") != std::string::npos,
                 "nsc writes the validated source-specific guide through the productive driver path");

    const driver::DeprecatedFeature* importAlias = driver::deprecatedFeature("using-import-alias");
    tests.expect(
        importAlias != nullptr &&
            driver::evaluateDeprecation(*importAlias, false, false).state == driver::DeprecationState::Warning &&
            driver::evaluateDeprecation(*importAlias, true, false).state == driver::DeprecationState::Suppressed &&
            driver::evaluateDeprecation(*importAlias, false, true).state == driver::DeprecationState::Error,
        "deprecation state depends on suppression and CI policy");
    tests.expect(importAlias != nullptr && !driver::deprecationRemovalAllowed(*importAlias, false, false) &&
                     driver::deprecationRemovalAllowed(*importAlias, false, true) &&
                     driver::deprecationRemovalAllowed(*importAlias, true, false),
                 "removal requires prior deprecation or a documented security/UB exception");
    if (importAlias != nullptr)
    {
        driver::DeprecatedFeature removed = *importAlias;
        removed.removed = true;
        tests.expect(driver::evaluateDeprecation(removed, false, false).state == driver::DeprecationState::Removed &&
                         driver::evaluateDeprecation(removed, true, false).state == driver::DeprecationState::Removed,
                     "explicitly removed features remain removed even when warnings are suppressed");
    }
    tests.expect(driver::currentDeprecationPolicy().find("NSDEPRECATION 1") != std::string::npos &&
                     driver::deprecatedFeatures().size() == 7,
                 "deprecation policy publishes all syntax aliases and behaviors deterministically");

    output.str({});
    output.clear();
    error.str({});
    error.clear();
    const std::vector<std::string_view> simulateArguments = {"--simulate-deprecation-removal", "using-import-alias"};
    tests.expect(compiler.run(simulateArguments, output, error) == ExitCode::Success &&
                     output.str().find("allowed=yes") != std::string::npos && error.str().empty(),
                 "removal simulation accepts a known feature without a language version");
    output.str({});
    output.clear();
    error.str({});
    error.clear();
    const std::vector<std::string_view> invalidSimulation = {"--simulate-deprecation-removal", "unknown-feature"};
    tests.expect(compiler.run(invalidSimulation, output, error) == ExitCode::CommandLineError &&
                     error.str().find("invalid deprecation-removal simulation") != std::string::npos,
                 "removal simulation rejects an unknown feature");
    output.str({});
    output.clear();
    error.str({});
    error.clear();
    const std::vector<std::string_view> securitySimulation = {"--simulate-deprecation-removal", "using-import-alias",
                                                              "--security-ub"};
    tests.expect(compiler.run(securitySimulation, output, error) == ExitCode::Success &&
                     output.str().find("security-ub=yes") != std::string::npos && error.str().empty(),
                 "removal simulation accepts the explicit security exception");
    output.str({});
    output.clear();
    error.str({});
    error.clear();
    const std::vector<std::string_view> invalidOption = {"--simulate-deprecation-removal", "using-import-alias",
                                                         "unexpected"};
    tests.expect(compiler.run(invalidOption, output, error) == ExitCode::CommandLineError &&
                     error.str().find("invalid deprecation-removal simulation") != std::string::npos,
                 "removal simulation rejects an unknown option");

    output.str({});
    error.str({});
    const std::vector<std::string_view> strictArguments = {"--analyze-migration-strict", pathText};
    const ExitCode strictResult = compiler.run(strictArguments, output, error);
    tests.expect(strictResult == ExitCode::CompilationError &&
                     error.str().find("migration warnings are errors") != std::string::npos,
                 "strict migration analysis turns unsuppressed deprecations into CI failures");
    std::error_code removeError;
    std::filesystem::remove(path, removeError);
    std::filesystem::remove(migratedPath, removeError);
    std::filesystem::remove(guidePath, removeError);
    return tests.result();
}
