#pragma once

#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace nativesharp::compilation
{
enum class CompilationBundleLookupKind
{
    Disabled,
    Missing,
    Candidate,
    Verified
};

enum class CompilationBundleMissReason
{
    None,
    Disabled,
    NotFound,
    ManifestUnreadable,
    ManifestInvalid,
    IdentityMismatch,
    ArtifactMissing,
    ArtifactUnreadable,
    ArtifactSizeMismatch,
    ArtifactDigestMismatch,
    RequiredArtifactMissing,
    Hit
};

const char* compilationBundleMissReasonName(
    CompilationBundleMissReason reason) noexcept;

struct CompilationBundleArtifact final
{
    std::filesystem::path cachedPath;
    std::filesystem::path destinationPath;
    std::uintmax_t size = 0;
    std::string digest;
};

struct CompilationBundleLookup final
{
    CompilationBundleLookupKind kind = CompilationBundleLookupKind::Disabled;
    CompilationBundleMissReason reason = CompilationBundleMissReason::Disabled;
    std::string detail;
    std::filesystem::path entryDirectory;
    std::filesystem::path manifestPath;
    std::string resultOutput;
    std::vector<CompilationBundleArtifact> artifacts;
};

struct CppSessionDependencyFile final
{
    std::string utf8Path;
    std::uintmax_t size = 0;
    std::int64_t mtimeTicks = 0;
    std::string sha256Hex;
    // Optional on-disk size/digest when Clang's in-memory buffer differs from the raw file on disk
    // (e.g. single-file headers to which synthetic macro/wrapper declarations were appended).
    std::uintmax_t diskSize = 0;
    std::string diskSha256Hex;
};

struct CppSessionDependencyRecord final
{
    std::string ownerKey;
    std::size_t referenceIndex = 0;
    std::string optionsIdentity;
    std::string preprocessingHex;
    std::string driverReferencePathUtf8;
    std::vector<CppSessionDependencyFile> sources;
};

class CompilationBundleCache final
{
public:
    void setRoot(std::filesystem::path root);
    bool lookup(
        std::string_view identity,
        CompilationBundleLookup& result,
        std::string& error) const;
    bool verify(
        std::string_view identity,
        const std::filesystem::path& outputDirectory,
        const std::vector<std::string>& requiredOutputNames,
        CompilationBundleLookup& lookup,
        bool& hit,
        std::string& error) const;
    bool restore(
        const CompilationBundleLookup& lookup,
        bool& restored,
        std::string& error) const;
    bool store(
        std::string_view identity,
        const std::filesystem::path& outputDirectory,
        const std::vector<std::string>& outputNames,
        std::string_view resultOutput,
        std::string& error) const;
    // T13-01: persist/load transitive C/C++ header dependencies alongside compilation-bundles
    // keyed by deterministic CppSessionOptions identity so bundle hits open 0 Clang sessions.
    bool loadCppDeps(
        std::string_view optionsKey,
        std::vector<CppSessionDependencyRecord>& records) const;
    bool storeCppDeps(
        std::string_view optionsKey,
        std::span<const CppSessionDependencyRecord> records,
        std::string& error) const;

private:
    void quarantine(
        CompilationBundleLookup& lookup,
        CompilationBundleMissReason reason,
        std::string detail) const noexcept;
    std::filesystem::path root_;
};
}
