#pragma once

#include "nativesharp/Basic/Sha256.h"
#include "nativesharp/Interop/CppSessionOptions.h"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace nativesharp::interop
{
class CppIncrementalTemplateCache;
class CppInteropSession;
struct CppSourceFileContent;

struct CppInteropLibraryIdentity
{
    std::string libraryName;
    std::string libraryKey;
    std::string optionsHash;
    std::string headersHash;
    std::string clangVersion;
    std::string abi;
    std::string compilerRelease;
    std::filesystem::path libraryDir;

    bool matches(const CppInteropLibraryIdentity& other) const noexcept
    {
        return libraryKey == other.libraryKey &&
               optionsHash == other.optionsHash &&
               headersHash == other.headersHash &&
               clangVersion == other.clangVersion &&
               abi == other.abi &&
               compilerRelease == other.compilerRelease;
    }
};

struct CppInteropHeaderEntry
{
    std::string path;
    std::uint64_t size = 0;
    std::string sha256;
};

struct CppInteropDeclarationSummary
{
    std::string indexFile = "declarations.nscppidx";
    std::string pchFile;
    std::uint64_t recordCount = 0;
    std::uint64_t functionCount = 0;
    std::uint64_t enumCount = 0;
    std::uint64_t typeAliasCount = 0;
    std::uint64_t globalCount = 0;
    std::uint64_t macroCount = 0;
    std::uint64_t templateCount = 0;
};

struct CppInteropSpecializationRecord
{
    std::string key;
    std::string name;
    bool instantiated = false;
    std::string clangUsr;
};

struct CppInteropObjectFileRecord
{
    std::string relativePath;
    std::uint64_t size = 0;
    std::string sha256;
};

struct CppInteropObjectEntry
{
    std::string objectKey;
    std::string kind;
    std::string headersHash;
    std::string specializationHash;
    std::string optLevel;
    std::string debugInfo;
    std::vector<std::string> emittedSymbols;
    std::vector<CppInteropObjectFileRecord> files;
};

struct CppInteropLibraryManifest
{
    std::string schema = "nativesharp-cpp-interop-cache";
    CppInteropLibraryIdentity identity;
    std::vector<CppInteropHeaderEntry> headers;
    CppInteropDeclarationSummary declarations;
    std::string incrementalFile = "specializations.nscppinc";
    std::vector<CppInteropSpecializationRecord> specializations;
    std::vector<std::string> deductionKeys;
    std::vector<CppInteropObjectEntry> objects;
};

struct CppInteropCachedObjectsResult
{
    std::vector<std::string> emittedSymbols;
    std::vector<std::vector<std::uint8_t>> objectBytes;
    bool fromRam = false;
};

// Experimental RAM + persistent per-project C++ interop cache organized under:
//   <project-artifacts>/CppInterop/<library-name>-<key8>/
//     manifest.json
//     declarations.nscppidx
//     session-<headers16>.pch
//     specializations.nscppinc
//     snippets/
//     objects/<kind>-<objectKey16>-<i>.obj
// Reuses existing .nscppidx, .nscppinc, and .pch formats; falls back transparently on any mismatch/corruption.
class CppInteropProjectCache final
{
public:
    static constexpr std::string_view kManifestSchema = "nativesharp-cpp-interop-cache";
    static constexpr std::string_view kManifestFileName = "manifest.json";
    static constexpr std::string_view kDeclarationsFileName = "declarations.nscppidx";
    static constexpr std::string_view kSpecializationsFileName = "specializations.nscppinc";

    static std::string deriveLibraryName(const CppSessionOptions& options);
    static std::string computeAbiString(const CppSessionOptions& options);
    static std::filesystem::path libraryDirectoryFor(const std::filesystem::path& cppInteropRoot,
                                                     const CppSessionOptions& options,
                                                     std::string_view libraryKey);

    static CppInteropLibraryIdentity makeLibraryIdentity(const std::filesystem::path& cppInteropRoot,
                                                         const CppSessionOptions& options,
                                                         std::string_view libraryKey,
                                                         std::string_view optionsHash,
                                                         std::string_view headersHash,
                                                         std::string_view clangVersion,
                                                         std::string_view compilerRelease);

    // Computes a digest capturing the exact emission request + any NativeSharp mirror struct layouts
    // active in the session so specialization or mirror layout changes invalidate only affected objects.
    static std::string computeSpecializationHash(const CppInteropSession& session,
                                                 std::string_view kind,
                                                 std::string_view requestDigest);

    static std::string computeObjectKey(const CppInteropLibraryIdentity& identity,
                                        std::string_view kind,
                                        std::string_view specializationHash,
                                        std::string_view optLevel,
                                        std::string_view debugInfo);

    // Experimental in-process RAM cache controls (enabled by default; disable with NSC_CPP_RAM_CACHE=0).
    static bool ramCacheEnabled() noexcept;
    static std::optional<std::vector<std::uint8_t>> loadIndexBytes(const std::filesystem::path& indexPath);
    static void putIndexBytes(const std::filesystem::path& indexPath, std::vector<std::uint8_t> bytes);
    static void invalidateLibraryInRam(const std::filesystem::path& libraryDir);

    // Manifest persistence & granular invalidation.
    static bool loadManifest(const std::filesystem::path& libraryDir,
                             CppInteropLibraryManifest& out,
                             std::string& error);
    static bool saveManifestAtomic(const std::filesystem::path& libraryDir,
                                   const CppInteropLibraryManifest& manifest,
                                   std::string& error);

    // Synchronizes manifest.json for a single library; if headersHash / options / clang / ABI / compilerRelease
    // changed, prunes stale objects and stale PCHs for ONLY this library while leaving all other libraries intact.
    static void syncLibraryManifest(const CppInteropLibraryIdentity& identity,
                                    const std::vector<CppSourceFileContent>& headers,
                                    const CppInteropDeclarationSummary& declarations,
                                    const CppIncrementalTemplateCache* incremental = nullptr);

    static void updateManifestIncremental(const CppInteropLibraryIdentity& identity,
                                          const CppIncrementalTemplateCache& incremental);

    // Looks up verified compiled COFF object bytes (RAM first, then disk with SHA-256 verification).
    // Returns std::nullopt on miss or any validation failure (caller falls back to normal Clang/LLVM emission).
    static std::optional<CppInteropCachedObjectsResult> lookupObjects(
        const CppInteropLibraryIdentity& identity,
        std::string_view kind,
        std::string_view specializationHash,
        std::string_view optLevel,
        std::string_view debugInfo);

    // Atomically stores compiled COFF object bytes under <libraryDir>/objects/, updates manifest.json,
    // and populates the experimental RAM cache.
    static bool storeObjects(const CppInteropLibraryIdentity& identity,
                             std::string_view kind,
                             std::string_view specializationHash,
                             std::string_view optLevel,
                             std::string_view debugInfo,
                             std::vector<std::string> emittedSymbols,
                             std::vector<std::vector<std::uint8_t>> objectBytes,
                             std::string& error);

    // Reads a file's full binary contents safely.
    static bool readFileBytes(const std::filesystem::path& path,
                              std::vector<std::uint8_t>& out,
                              std::string& error);

    // Writes binary bytes to a destination file atomically (or directly when inside bundle temp dir).
    static bool writeFileBytes(const std::filesystem::path& path,
                               const std::vector<std::uint8_t>& bytes,
                               std::string& error);
};
}
