#include "nativesharp/Interop/CppCachedSessionFactory.h"
#include "CppPathTokens.h"
#include "CppBasePrecompiledHeader.h"
#include "../../Basic/PhaseCounters.h"
#include "../../Basic/PhaseTraceLog.h"
#include "nativesharp/Basic/DiagnosticTrace.h"
#include "nativesharp/Basic/DiagnosticTraceScope.h"
#include "nativesharp/Basic/Version.h"
#include "nativesharp/Interop/CppHeaderCacheKey.h"
#include "nativesharp/Interop/CppHeaderIndexReader.h"
#include "nativesharp/Interop/CppHeaderIndexWriter.h"
#include "nativesharp/Interop/CppPrecompiledHeader.h"
#include "nativesharp/Interop/IndexedCppSession.h"

#include <atomic>
#include <future>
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

// AB0 S3 (T055): the .pch of an index entry is named after the cache key and the first 16 hex digits of the
// index's dependency digest. The key alone does not change when a header changes, so a .pch built from older
// headers kept its name, was never rebuilt (it already existed) and was loaded with no check of nsc's own.
std::filesystem::path pchPathFor(const std::filesystem::path& dir, std::string_view key,
                                 const CppHeaderIndexReader& reader)
{
    const std::string digestHex = basic::sha256Hex(reader.dependencyTableDigest());
    return dir / (std::string(key) + "-" + digestHex.substr(0, 16) + ".pch");
}

// AB0 S3 (T055): the identity of the .nscppinc that goes with an index entry: its configHash plus the index's
// dependency digest, so the instantiations and integer constants stored against older headers are a miss.
basic::Sha256Digest incrementalCacheIdentity(const basic::Sha256Digest& configHash,
                                             const CppHeaderIndexReader& reader)
{
    const basic::Sha256Digest dependencies = reader.dependencyTableDigest();
    std::vector<std::uint8_t> bytes;
    const std::string_view tag = "NativeSharp.CppIncrementalIdentity.v2";
    bytes.insert(bytes.end(), tag.begin(), tag.end());
    bytes.insert(bytes.end(), configHash.begin(), configHash.end());
    bytes.insert(bytes.end(), dependencies.begin(), dependencies.end());
    return basic::sha256(bytes);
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
    std::string& error,
    const std::filesystem::path* prebuiltPch)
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
        // AB0 S3 (T055): the .pch name carries the dependency digest of the index just written, read back from
        // that index so it is the same digest the hit path computes.
        CppHeaderIndexReader writtenIndex;
        std::string readError;
        if (!writtenIndex.open(indexPath, CppHeaderIndexValidation{}, readError))
            return true; // The index is published; the PCH is only a load accelerator.
        const auto pchPath = pchPathFor(outDir, outKey, writtenIndex);
        writtenIndex.close();
        std::error_code ec;
        if (!std::filesystem::is_regular_file(pchPath, ec) || ec)
        {
            std::string pchError;
            // EN: AB0 S8 (T211-T214), only with NSC_CPP_BASE_PCH: the group's .pch is stacked on the base .pch of
            //     its leading angle includes, built once and published in the same cache directory. When the
            //     buffer has no base, or building or stacking fails, the complete .pch is built as before.
            // ES: AB0 S8 (T211-T214), solo con NSC_CPP_BASE_PCH: el .pch del grupo se apila sobre el base.
            bool stacked = false;
            // EN: AB0 V1: the .pch open built in parallel from these same options takes the final name; a rename
            //     in the same directory, so the hit path finds it exactly as if it had been built here.
            // ES: AB0 V1: el .pch que open construyo en paralelo con estas mismas opciones toma el nombre final.
            if (prebuiltPch != nullptr && !prebuiltPch->empty() && !cppBasePchEnabled())
            {
                std::error_code renameError;
                std::filesystem::rename(*prebuiltPch, pchPath, renameError);
                if (!renameError)
                {
                    basic::PhaseCounters::add("cpp.session.pch-prebuilt");
                    outEmittedPch = true;
                    return true;
                }
            }
            if (cppBasePchEnabled())
            {
                if (const auto plan = planCppBasePch(options, buildId, clangVer))
                {
                    const auto basePath = cppBasePchPath(outDir, *plan);
                    bool baseBuilt = false;
                    std::string stackError;
                    stacked = ensureCppBasePch(options, *plan, basePath, baseBuilt, stackError) &&
                        emitStackedCppGroupPch(options, *plan, basePath, pchPath, stackError);
                    // T214: the fallback below, counted.
                    if (!stacked) basic::PhaseCounters::add("cpp.base-pch.fallback");
                }
                else basic::PhaseCounters::add("cpp.base-pch.no-base");
            }
            if (stacked) outEmittedPch = true;
            else if (emitClangPrecompiledHeader(options, pchPath, pchError))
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

    // AB0 V1 (C2): every session this factory opens may keep its snippet .pch beside its .nscppidx in the
    //     project-local cache, so the adapters and the inline emission compile over it instead of parsing
    //     the whole text of the headers again. Without a local cache the field stays empty and nothing is
    //     written anywhere.
    if (config_.localCacheDir && !config_.localCacheDir->empty())
        options.snippetCacheDirectory = *config_.localCacheDir;
    const auto clangVer = cppHeaderIndexClangVersion();
    const auto key = computeCppHeaderCacheKey(options, config_.compilerBuildId, clangVer);
    // AB0 V1: opening a session is the single most expensive thing in a cold build, and the trace needs
    //     to name which session it was, not only that one was opened. The key is what the caches are
    //     indexed by, so it is the name a reader can follow across the counters and the cache files.
    const basic::DiagnosticTraceScope openScope(basic::DiagnosticTrace::Channel::Session,
        "open " + key);
    const auto configHash = computeCppHeaderConfigHash(options);

    CppHeaderIndexValidation validation;
    validation.expectedCompilerBuildHash = cppHeaderIndexHashString(config_.compilerBuildId);
    validation.expectedClangVersionHash = cppHeaderIndexHashString(clangVer);
    validation.expectedConfigHash = configHash;

    // AB0 T184: "trace cpp-session-index-miss <reason> key=<key> dir=<dir> [detail]", so a full parse in a warm
    // build says why the index entry was not served.
    const auto traceSessionMiss = [&key](std::string_view reason, const std::filesystem::path& dir,
                                         std::string_view detail) {
        if (!basic::PhaseTraceLog::enabled()) return;
        const auto dirText = dir.generic_u8string();
        std::string line = "cpp-session-index-miss ";
        line += reason;
        line += " key=" + key + " dir=";
        line.append(reinterpret_cast<const char*>(dirText.data()), dirText.size());
        if (!detail.empty())
        {
            line += ' ';
            line += detail;
        }
        basic::PhaseTraceLog::record(line);
    };

    auto tryCacheDir = [&](const std::filesystem::path& dir) -> std::unique_ptr<CppInteropSession> {
        if (dir.empty()) return nullptr;
        const auto indexPath = dir / (key + ".nscppidx");
        std::error_code ec;
        if (!std::filesystem::is_regular_file(indexPath, ec) || ec)
        {
            traceSessionMiss("no-entry", dir, {});
            return nullptr;
        }
        CppHeaderIndexReader reader;
        std::string openErr;
        if (!reader.open(indexPath, validation, openErr))
        {
            traceSessionMiss("open-failed", dir, openErr);
            return nullptr;
        }
        std::string freshReason;
        // AB0 I3 (T151): symbolic dependencies resolve against this session's prefixes.
        const CppPathTokens dependencyTokens = CppPathTokens::fromSessionOptions(options);
        if (!reader.verifyDependenciesFresh(freshReason, &dependencyTokens))
        {
            traceSessionMiss("stale", dir, freshReason);
            return nullptr;
        }
        // AB0 T227: the declarations' symbolic source paths (T226) resolve against the same local table that
        //     just verified the dependencies.
        reader.setPathTokens(dependencyTokens);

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
            {
                traceSessionMiss("no-fingerprint", dir, {});
                return nullptr;
            }
        }

        std::optional<std::filesystem::path> pchPath;
        // AB0 S3 (T055): only the .pch built from these exact dependencies (see pchPathFor).
        const auto candidatePch = pchPathFor(dir, key, reader);
        if (std::filesystem::is_regular_file(candidatePch, ec) && !ec)
            pchPath = candidatePch;
        // AB0 S3 (T055): computed before the reader moves into the session.
        const basic::Sha256Digest incrementalIdentity = incrementalCacheIdentity(configHash, reader);

        std::optional<std::filesystem::path> incrementalPath;
        if (config_.localCacheDir && !config_.localCacheDir->empty())
            incrementalPath = *config_.localCacheDir / (key + ".nscppinc");

        // AB0 S0 (T015): the session is served from the header index instead of a full Clang parse.
        basic::PhaseCounters::add("cpp.session.index-hit");
        basic::DiagnosticTrace::write(basic::DiagnosticTrace::Channel::Session,
            "index-hit " + key + " pch=" + (pchPath ? "yes" : "no"));
        return std::make_unique<IndexedCppSession>(
            options, std::move(reader), indexPath, std::move(pchPath),
            std::move(incrementalPath), incrementalIdentity, underlying_);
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
    basic::DiagnosticTrace::write(basic::DiagnosticTrace::Channel::Session,
        "full-parse " + key);
    // EN: AB0 V1: the .pch this entry publishes is built from the options alone, not from the opened session, yet
    //     it used to be built only after the session had finished its own reparses (macro probes, synthetic
    //     declarations): one more full parse of the same headers at the end of the slowest session. It is built
    //     here on another thread while the session parses, into a temporary name beside the cache, and
    //     publishSessionCacheEntry moves it into place. Not with NSC_CPP_BASE_PCH, which builds it its own way.
    // ES: AB0 V1: el .pch que publica esta entrada se construye solo con las opciones; antes se construia despues de
    //     los reanalisis de la sesion, un analisis completo mas al final de la sesion mas lenta. Se construye aqui
    //     en otro hilo mientras la sesion analiza, y publishSessionCacheEntry lo mueve a su lugar.
    std::filesystem::path earlyPchPath;
    std::future<bool> earlyPch;
    if (config_.localCacheDir && !config_.localCacheDir->empty() && config_.emitPchForTemplatesOrInline &&
        !cppBasePchEnabled())
    {
        static std::atomic<std::uint64_t> earlyOrdinal{0};
        earlyPchPath = *config_.localCacheDir /
            (key + "-early-" + std::to_string(earlyOrdinal.fetch_add(1, std::memory_order_relaxed)) + ".pch");
        earlyPch = std::async(std::launch::async, [earlyOptions = options, path = earlyPchPath]() {
            std::string earlyError;
            return emitClangPrecompiledHeader(earlyOptions, path, earlyError);
        });
    }
    // The early .pch never outlives this call under its temporary name. / Nunca sobrevive con su nombre temporal.
    struct EarlyPchCleanup
    {
        std::future<bool>& pending;
        const std::filesystem::path& path;
        ~EarlyPchCleanup()
        {
            if (pending.valid()) pending.wait();
            std::error_code ignored;
            if (!path.empty()) std::filesystem::remove(path, ignored);
        }
    } earlyPchCleanup{earlyPch, earlyPchPath};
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
        // AB0 V1: the early .pch counts only if it was built and these are the options it was built from.
        const bool earlyBuilt = earlyPch.valid() && earlyPch.get();
        const bool earlyUsable = earlyBuilt &&
            computeCppHeaderCacheKey((*sessionPtr)->optionsSnapshot(), config_.compilerBuildId, clangVer) == key;
        const bool published = publishSessionCacheEntry(
            **sessionPtr, *config_.localCacheDir, config_.emitPchForTemplatesOrInline,
            config_.compilerBuildId, outKey, emittedPch, publishErr, earlyUsable ? &earlyPchPath : nullptr);
        if (published)
        {
            // AB0 S0 (T016): a new index entry reached the project-local cache.
            basic::PhaseCounters::add("cpp.session.index-publish");
        }
        basic::DiagnosticTrace::write(basic::DiagnosticTrace::Channel::Session,
            std::string("index-publish ") + outKey + (published ? " ok" : " failed: " + publishErr) +
            (emittedPch ? " with-pch" : " no-pch"));
    }

    return opened;
}
}
