#include "nativesharp/Interop/CppCachedSessionFactory.h"
#include "../../Basic/PhaseCounters.h"
#include "nativesharp/Basic/Version.h"
#include "nativesharp/Interop/CppHeaderCacheKey.h"
#include "nativesharp/Interop/CppHeaderIndexReader.h"
#include "nativesharp/Interop/CppHeaderIndexWriter.h"
#include "nativesharp/Interop/CppPrecompiledHeader.h"
#include "nativesharp/Interop/IndexedCppSession.h"

#include <utility>

namespace nativesharp::interop
{
namespace
{
bool sessionHasTemplatesOrInlineCode(const CppInteropSession& session)
{
    if (!session.templatesSnapshot().empty() || !session.memberTemplateNames().empty())
        return true;
    if (const auto records = session.recordsSnapshotShared())
    {
        for (const auto& r : *records)
        {
            if (r.hasConstructorTemplates) return true;
            if (r.isCxx && !r.methods.empty()) return true;
        }
    }
    if (const auto functions = session.freeFunctionsSnapshotShared())
    {
        for (const auto& fn : *functions)
        {
            if (fn.isCStaticInlineDefinition || fn.cppInternalDefinition)
                return true;
        }
    }
    return false;
}
}

CppCachedSessionFactory::CppCachedSessionFactory(
    std::shared_ptr<CppInteropSessionFactory> underlying,
    CppHeaderCacheConfig config)
    : underlying_(std::move(underlying)), config_(std::move(config))
{
    if (config_.compilerBuildId.empty())
        config_.compilerBuildId = std::string(kCompilerBuildId);
}

bool CppCachedSessionFactory::publishSessionCacheEntry(
    const CppInteropSession& session,
    const std::filesystem::path& outDir,
    bool emitPch,
    std::string_view compilerBuildId,
    std::string& outKey,
    bool& outEmittedPch,
    std::string& error)
{
    outKey.clear();
    outEmittedPch = false;
    error.clear();
    if (outDir.empty())
    {
        error = "cache output directory is empty";
        return false;
    }

    const auto buildId = compilerBuildId.empty() ? kCompilerBuildId : compilerBuildId;
    const auto clangVer = cppHeaderIndexClangVersion();
    const auto options = session.optionsSnapshot();
    outKey = computeCppHeaderCacheKey(options, buildId, clangVer);

    const auto indexPath = outDir / (outKey + ".nscppidx");
    if (!CppHeaderIndexWriter::writeFromSession(session, indexPath, buildId, clangVer, error))
        return false;

    if (emitPch && sessionHasTemplatesOrInlineCode(session))
    {
        const auto pchPath = outDir / (outKey + ".pch");
        std::error_code ec;
        if (!std::filesystem::is_regular_file(pchPath, ec) || ec)
        {
            std::string pchError;
            if (emitClangPrecompiledHeader(options, pchPath, pchError))
                outEmittedPch = true;
            // PCH is a pure load accelerator; non-fatal if Clang declines PCH for a synthetic input.
        }
        else
        {
            outEmittedPch = true;
        }
    }
    return true;
}

CppSessionOpenResult CppCachedSessionFactory::open(CppSessionOptions options, CppCancellationToken cancellation)
{
    if (!underlying_)
        return CppSessionOpenFailure{"factory", "underlying C/C++ session factory is null", {}};

    // Bypass header index cache for specialized preprocessing-trace or macro-expansion-only sessions.
    // AB0 S1 (T038): only macro-expansion-only sessions bypass the cache now. A session that captures its
    // preprocessing fingerprint (the default whenever the artifact cache is on) goes through the index like any
    // other; the hit path below checks that the entry carries the fingerprint and dependencies it needs.
    if (options.macroExpansionOnly)
    {
        // AB0 S0 (T014): every underlying open is a full Clang parse of the session's headers.
        basic::PhaseCounters::add("cpp.session.full-parse");
        return underlying_->open(std::move(options), std::move(cancellation));
    }

    const auto clangVer = cppHeaderIndexClangVersion();
    const auto key = computeCppHeaderCacheKey(options, config_.compilerBuildId, clangVer);
    const auto configHash = computeCppHeaderConfigHash(options);

    CppHeaderIndexValidation validation;
    validation.expectedCompilerBuildHash = cppHeaderIndexHashString(config_.compilerBuildId);
    validation.expectedClangVersionHash = cppHeaderIndexHashString(clangVer);
    validation.expectedConfigHash = configHash;

    auto tryCacheDir = [&](const std::filesystem::path& dir) -> std::unique_ptr<CppInteropSession> {
        if (dir.empty()) return nullptr;
        const auto indexPath = dir / (key + ".nscppidx");
        std::error_code ec;
        if (!std::filesystem::is_regular_file(indexPath, ec) || ec)
            return nullptr;
        CppHeaderIndexReader reader;
        std::string openErr;
        if (!reader.open(indexPath, validation, openErr))
            return nullptr;
        std::string freshReason;
        if (!reader.verifyDependenciesFresh(freshReason))
            return nullptr;

        // AB0 S1 (T039): the cache key normalizes the capture flag away (CppHeaderCacheKey.cpp), so an entry
        // written by a session without capture looks like a hit here. Such an entry has no preprocessing
        // fingerprint and possibly no dependencies, and serving it would leave the .cppdeps sidecar incomplete.
        // It is treated as a miss: the miss path below opens the session with capture and republishes the entry
        // over it (atomic temporary file and rename in CppHeaderIndexWriter).
        if (options.capturePreprocessingFingerprint)
        {
            CppHeaderIndexSessionMetadata metadata;
            const bool hasMetadata = reader.readSessionMetadata(metadata);
            if (!hasMetadata || !metadata.preprocessingFingerprint.has_value() || reader.readDependencies().empty())
                return nullptr;
        }

        std::optional<std::filesystem::path> pchPath;
        const auto candidatePch = dir / (key + ".pch");
        if (std::filesystem::is_regular_file(candidatePch, ec) && !ec)
            pchPath = candidatePch;

        std::optional<std::filesystem::path> incrementalPath;
        if (config_.localCacheDir && !config_.localCacheDir->empty())
            incrementalPath = *config_.localCacheDir / (key + ".nscppinc");

        // AB0 S0 (T015): the session is served from the header index instead of a full Clang parse.
        basic::PhaseCounters::add("cpp.session.index-hit");
        return std::make_unique<IndexedCppSession>(
            options, std::move(reader), indexPath, std::move(pchPath),
            std::move(incrementalPath), configHash, underlying_);
    };

    // Level 1: read-only shared SDK header caches (--cpp-header-cache).
    for (const auto& dir : config_.readOnlyCacheDirs)
    {
        if (auto hit = tryCacheDir(dir))
            return hit;
    }

    // Level 2: project-local header cache (<project>/obj/nativesharp/cpp-cache/).
    if (config_.localCacheDir)
    {
        if (auto hit = tryCacheDir(*config_.localCacheDir))
            return hit;
    }

    // Cache miss: open live ClangSession via underlying factory.
    // AB0 S0 (T014): every underlying open is a full Clang parse of the session's headers.
    basic::PhaseCounters::add("cpp.session.full-parse");
    auto opened = underlying_->open(options, std::move(cancellation));
    auto* sessionPtr = std::get_if<std::unique_ptr<CppInteropSession>>(&opened);
    if (!sessionPtr || !*sessionPtr)
        return opened;

    // Publish atomically into Level 2 local cache (best-effort; never fail compilation on cache write error).
    if (config_.localCacheDir && !config_.localCacheDir->empty() &&
        (*sessionPtr)->state() == CppSessionState::Ready)
    {
        std::string outKey;
        bool emittedPch = false;
        std::string publishErr;
        const bool published = publishSessionCacheEntry(
            **sessionPtr, *config_.localCacheDir, config_.emitPchForTemplatesOrInline,
            config_.compilerBuildId, outKey, emittedPch, publishErr);
        if (published)
        {
            // AB0 S0 (T016): a new index entry reached the project-local cache.
            basic::PhaseCounters::add("cpp.session.index-publish");
        }
    }

    return opened;
}
}
