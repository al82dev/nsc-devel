#pragma once

#include "nativesharp/Interop/CppInteropProjectCache.h"
#include "nativesharp/Interop/CppInteropSessionFactory.h"

#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace nativesharp::interop
{
struct CppHeaderCacheConfig
{
    // Level 1 (read-only): shared SDK/prebuilt header caches passed via --cpp-header-cache=<dir>.
    std::vector<std::filesystem::path> readOnlyCacheDirs;
    // Level 2 (read/write): per-project local CppInterop cache (<artifacts>/CppInterop/<lib>-<key8>/).
    std::optional<std::filesystem::path> localCacheDir;
    // Emit companion session-<headers16>.pch on cache miss when the header has templates or inline C/C++ bodies.
    bool emitPchForTemplatesOrInline = true;
    // Compiler release identity used to key/validate .nscppidx and manifests (defaults to kCompilerReleaseVersion).
    std::string compilerBuildId;
};

// T15-05: Two-level persistent header cache factory wrapping CppClangSessionFactory.
// Lookup order: Level 1 read-only dirs -> Level 2 local cache dir.
// On fresh hit: returns IndexedCppSession without opening Clang.
// On miss: delegates to underlying factory and atomically publishes .nscppidx (+ optional .pch) to Level 2.
class CppCachedSessionFactory final : public CppInteropSessionFactory
{
public:
    CppCachedSessionFactory(std::shared_ptr<CppInteropSessionFactory> underlying,
                            CppHeaderCacheConfig config);

    CppSessionOpenResult open(CppSessionOptions options, CppCancellationToken cancellation) override;

    // Publishes <outDir>/<key>.nscppidx (and optionally <outDir>/<key>.pch) atomically for an already-open session.
    // AB0 V1: `prebuiltPch`, when given, is a .pch already built from the session's own options (open builds it
    //     while the session parses); it is moved into place instead of being built again.
    static bool publishSessionCacheEntry(const CppInteropSession& session,
                                         const std::filesystem::path& outDir,
                                         bool emitPch,
                                         std::string_view compilerBuildId,
                                         std::string& outKey,
                                         bool& outEmittedPch,
                                         std::string& error,
                                         const std::filesystem::path* prebuiltPch = nullptr,
                                         CppInteropLibraryIdentity* outIdentity = nullptr);

private:
    std::shared_ptr<CppInteropSessionFactory> underlying_;
    CppHeaderCacheConfig config_;
};
}
