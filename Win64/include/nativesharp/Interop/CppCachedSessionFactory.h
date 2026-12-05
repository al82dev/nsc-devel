#pragma once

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
    // Level 2 (read/write): per-project local header cache (<project>/obj/nativesharp/cpp-cache/).
    std::optional<std::filesystem::path> localCacheDir;
    // Emit companion <key>.pch on cache miss when the header has templates or inline C/C++ bodies.
    bool emitPchForTemplatesOrInline = true;
    // Compiler build hash used to key/validate .nscppidx files (defaults to kCompilerBuildId).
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
    static bool publishSessionCacheEntry(const CppInteropSession& session,
                                         const std::filesystem::path& outDir,
                                         bool emitPch,
                                         std::string_view compilerBuildId,
                                         std::string& outKey,
                                         bool& outEmittedPch,
                                         std::string& error);

private:
    std::shared_ptr<CppInteropSessionFactory> underlying_;
    CppHeaderCacheConfig config_;
};
}
