#include "nativesharp/Basic/ExitCode.h"
#include "nativesharp/Driver/Driver.h"
#include "nativesharp/Driver/MigrationBaseline.h"
#include "nativesharp/Interop/LibraryMetadata.h"

#include "../support/TestContext.h"

#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace
{
std::string readFile(const std::filesystem::path& path)
{
    std::ifstream stream(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>());
}

bool writeFile(const std::filesystem::path& path, std::string_view text)
{
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    stream.write(text.data(), static_cast<std::streamsize>(text.size()));
    return static_cast<bool>(stream);
}
} // namespace

int main()
{
    using namespace nativesharp;
    using nativesharp::tests::TestContext;

    TestContext tests;
    const std::string baseline = driver::currentMigrationBaseline();
    tests.expect(baseline.starts_with("NSMIGRATION 1\n") && baseline.ends_with('\n'),
                 "migration baseline has canonical versioned framing");
    tests.expect(baseline.find("source_compiler=none\n") != std::string::npos &&
                     baseline.find("source_language=") == std::string::npos &&
                     baseline.find("target_release=1.0.0\n") != std::string::npos &&
                     baseline.find("status=pending-final-baseline\n") != std::string::npos,
                 "migration baseline identifies its frozen source, current target and pending gate");
    tests.expect(baseline.find("nsmeta=content-compatible\n") != std::string::npos &&
                     baseline.find("native_abi=1.0\n") != std::string::npos &&
                     baseline.find("runtime_abi=1.2\n") != std::string::npos &&
                     baseline.find("runtime_symbol_set=8\n") != std::string::npos &&
                     baseline.find("mir_schema=1.30\n") != std::string::npos,
                 "migration baseline freezes every cross-component contract");
    tests.expect(baseline.find("breaking_change_ledger=1\n") != std::string::npos &&
                     baseline.find("migration_notes=1\n") != std::string::npos &&
                     baseline.find("n_minus_one_matrix=1\n") != std::string::npos &&
                     baseline.find("release_candidate_freeze=1\n") != std::string::npos,
                 "promotion requirements are executable fields rather than prose only");
    tests.expect(baseline.find("final_baseline_contract=1\n") != std::string::npos,
                 "migration baseline binds the final complete-baseline gate");
    tests.expect(baseline.find("promotion_act=1\n") != std::string::npos,
                 "migration baseline records the official promotion authority");

    const std::filesystem::path evidence = nativesharp::tests::evidenceRoot("nativesharp_stage69_migration_baseline");
    std::error_code filesystemError;
    std::filesystem::remove_all(evidence, filesystemError);
    filesystemError.clear();
    std::filesystem::create_directories(evidence, filesystemError);
    tests.expect(!filesystemError, "migration baseline evidence directory is available");

    const std::filesystem::path path = evidence / "NativeSharpMigration.baseline";
    std::string error;
    tests.expect(driver::writeMigrationBaseline(path, error), "migration baseline writer succeeds");
    tests.expect(readFile(path) == baseline, "writer preserves canonical bytes");
    tests.expect(driver::verifyMigrationBaseline(path, error) && error.empty(), "current migration baseline verifies");

    std::string legacy = baseline;
    const auto metadataPosition = legacy.find("nsmeta=content-compatible");
    if (metadataPosition != std::string::npos)
    {
        legacy.replace(metadataPosition, std::string("nsmeta=content-compatible").size(), "nsmeta=opaque-value");
    }
    tests.expect(writeFile(path, legacy) && driver::verifyMigrationBaseline(path, error),
                 "migration baseline accepts opaque metadata annotations");
    std::string withoutMetadata = baseline;
    const std::string metadataLine = "nsmeta=content-compatible\n";
    const auto metadataLinePosition = withoutMetadata.find(metadataLine);
    if (metadataLinePosition != std::string::npos)
    {
        withoutMetadata.erase(metadataLinePosition, metadataLine.size());
    }
    tests.expect(writeFile(path, withoutMetadata) && driver::verifyMigrationBaseline(path, error),
                 "migration baseline accepts an absent metadata annotation");
    tests.expect(writeFile(path, withoutMetadata + "nsmeta=\nnsmeta=other\n") &&
                     driver::verifyMigrationBaseline(path, error),
                 "empty and repeated metadata annotations cannot reject a migration baseline");
    std::string legacyLanguage = baseline;
    const auto targetPosition = legacyLanguage.find("target_release=");
    if (targetPosition != std::string::npos)
    {
        legacyLanguage.insert(targetPosition, "source_language=\nsource_language=opaque-label\n");
    }
    legacyLanguage += "source_language=another-label\n";
    tests.expect(writeFile(path, legacyLanguage) && driver::verifyMigrationBaseline(path, error),
                 "historical language labels cannot reject a migration baseline");

    std::string incompatible = baseline;
    const std::size_t runtime = incompatible.find("runtime_abi=1.2");
    if (runtime != std::string::npos)
    {
        incompatible.replace(runtime, std::string("runtime_abi=1.2").size(), "runtime_abi=2.0");
    }
    tests.expect(writeFile(path, incompatible) && !driver::verifyMigrationBaseline(path, error) &&
                     error.find("incompatible migration baseline field") != std::string::npos,
                 "an unclassified runtime ABI break is rejected precisely");
    tests.expect(writeFile(path, baseline + "silent_break=accepted\n") &&
                     !driver::verifyMigrationBaseline(path, error) &&
                     error.find("unexpected migration baseline field") != std::string::npos,
                 "unknown migration claims are not silently accepted");

    driver::Driver compiler;
    std::ostringstream output;
    std::ostringstream driverError;
    const std::vector<std::string_view> printArguments = {"--print-migration-baseline"};
    tests.expect(compiler.run(printArguments, output, driverError) == ExitCode::Success && output.str() == baseline &&
                     driverError.str().empty(),
                 "public print command emits only canonical migration bytes");

    const std::filesystem::path driverPath = evidence / "driver.baseline";
    const std::string driverPathText = driverPath.string();
    const std::vector<std::string_view> writeArguments = {"--write-migration-baseline", driverPathText};
    output.str({});
    output.clear();
    tests.expect(compiler.run(writeArguments, output, driverError) == ExitCode::Success &&
                     readFile(driverPath) == baseline,
                 "public write command produces the current baseline");
    const std::vector<std::string_view> verifyArguments = {"--verify-migration-baseline", driverPathText};
    output.str({});
    output.clear();
    tests.expect(compiler.run(verifyArguments, output, driverError) == ExitCode::Success &&
                     output.str().find("migration baseline verified") != std::string::npos,
                 "public verifier accepts the installed migration baseline");

    return tests.result();
}
