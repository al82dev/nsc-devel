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
#include "nativesharp/Interop/CppInteropProjectCache.h"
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
    {
        return true;
    }
    if (const auto records = session.recordsSnapshotShared())
    {
        for (const auto& r : *records)
        {
            if (r.hasConstructorTemplates)
            {
                return true;
            }
            if (r.isCxx && !r.methods.empty())
            {
                return true;
            }
        }
    }
    if (const auto functions = session.freeFunctionsSnapshotShared())
    {
        for (const auto& fn : *functions)
        {
            if (fn.isCStaticInlineDefinition || fn.cppInternalDefinition)
            {
                return true;
            }
        }
    }
    return false;
}

std::filesystem::path libraryPchPathFor(const std::filesystem::path& libraryDir, const CppHeaderIndexReader& reader)
{
    const std::string digestHex = basic::sha256Hex(reader.dependencyTableDigest());
    return libraryDir / ("session-" + digestHex.substr(0, 16) + ".pch");
}

std::filesystem::path flatPchPathFor(const std::filesystem::path& dir, std::string_view key,
                                     const CppHeaderIndexReader& reader)
{
    const std::string digestHex = basic::sha256Hex(reader.dependencyTableDigest());
    return dir / (std::string(key) + "-" + digestHex.substr(0, 16) + ".pch");
}

CppInteropDeclarationSummary summarizeDeclarations(const CppHeaderIndexReader& reader, std::string_view indexFile,
                                                   std::string_view pchFile)
{
    CppInteropDeclarationSummary summary;
    summary.indexFile = std::string(indexFile);
    summary.pchFile = std::string(pchFile);
    if (const auto* hdr = reader.header())
    {
        summary.recordCount = hdr->sections[static_cast<std::size_t>(CppHeaderIndexSection::RecordSummaryTable)].count;
        summary.functionCount = hdr->sections[static_cast<std::size_t>(CppHeaderIndexSection::FunctionTable)].count;
        summary.enumCount = hdr->sections[static_cast<std::size_t>(CppHeaderIndexSection::EnumTable)].count;
        summary.typeAliasCount = hdr->sections[static_cast<std::size_t>(CppHeaderIndexSection::TypeAliasTable)].count;
        summary.globalCount = hdr->sections[static_cast<std::size_t>(CppHeaderIndexSection::GlobalAndMacroTable)].count;
        summary.templateCount =
            hdr->sections[static_cast<std::size_t>(CppHeaderIndexSection::TemplateSummaryTable)].count;
        summary.macroCount = reader.readAllMacros().size();
    }
    return summary;
}

basic::Sha256Digest incrementalCacheIdentity(const basic::Sha256Digest& configHash, std::string_view headersHashHex,
                                             std::string_view compilerBuildId, std::string_view clangVer)
{
    std::vector<std::uint8_t> bytes;
    const std::string_view tag = "NativeSharp.CppIncrementalIdentity.v9";
    bytes.insert(bytes.end(), tag.begin(), tag.end());
    bytes.insert(bytes.end(), compilerBuildId.begin(), compilerBuildId.end());
    bytes.push_back('|');
    bytes.insert(bytes.end(), clangVer.begin(), clangVer.end());
    bytes.push_back('|');
    bytes.insert(bytes.end(), configHash.begin(), configHash.end());
    bytes.insert(bytes.end(), headersHashHex.begin(), headersHashHex.end());
    return basic::sha256(bytes);
}
} // namespace

CppCachedSessionFactory::CppCachedSessionFactory(std::shared_ptr<CppInteropSessionFactory> underlying,
                                                 CppHeaderCacheConfig config)
    : underlying_(std::move(underlying)), config_(std::move(config))
{
    if (config_.compilerBuildId.empty())
    {
        config_.compilerBuildId = std::string(kCompilerReleaseVersion);
    }
}

bool CppCachedSessionFactory::publishSessionCacheEntry(const CppInteropSession& session,
                                                       const std::filesystem::path& outDir, bool emitPch,
                                                       std::string_view compilerBuildId, std::string& outKey,
                                                       bool& outEmittedPch, std::string& error,
                                                       const std::filesystem::path* prebuiltPch,
                                                       CppInteropLibraryIdentity* outIdentity)
{
    outKey.clear();
    outEmittedPch = false;
    error.clear();
    if (outDir.empty())
    {
        error = "cache output directory is empty";
        return false;
    }

    const auto buildId = compilerBuildId.empty() ? kCompilerReleaseVersion : compilerBuildId;
    const auto clangVer = cppHeaderIndexClangVersion();
    const auto options = session.optionsSnapshot();
    outKey = computeCppHeaderCacheKey(options, buildId, clangVer);

    const auto libraryDir = CppInteropProjectCache::libraryDirectoryFor(outDir, options, outKey);
    std::error_code dirEc;
    std::filesystem::create_directories(libraryDir, dirEc);
    if (dirEc)
    {
        error = "failed to create CppInterop library cache directory: " + dirEc.message();
        return false;
    }

    const auto indexPath = libraryDir / std::string(CppInteropProjectCache::kDeclarationsFileName);
    if (!CppHeaderIndexWriter::writeFromSession(session, indexPath, buildId, clangVer, error))
    {
        return false;
    }

    // Load written index bytes into memory (populating the experimental RAM store and keeping the file unlocked).
    std::vector<std::uint8_t> indexBytes;
    std::string readErr;
    CppHeaderIndexReader writtenIndex;
    bool indexOpened = false;
    if (CppInteropProjectCache::readFileBytes(indexPath, indexBytes, readErr))
    {
        CppInteropProjectCache::putIndexBytes(indexPath, indexBytes);
        indexOpened = writtenIndex.openFromBytes(std::move(indexBytes), CppHeaderIndexValidation{}, readErr);
    }

    std::string pchFileName;
    if (indexOpened && emitPch && sessionHasTemplatesOrInlineCode(session))
    {
        const auto pchPath = libraryPchPathFor(libraryDir, writtenIndex);
        std::error_code ec;
        if (!std::filesystem::is_regular_file(pchPath, ec) || ec)
        {
            std::string pchError;
            bool stacked = false;
            if (prebuiltPch != nullptr && !prebuiltPch->empty() && !cppBasePchEnabled())
            {
                std::error_code renameError;
                std::filesystem::rename(*prebuiltPch, pchPath, renameError);
                if (!renameError)
                {
                    basic::PhaseCounters::add("cpp.session.pch-prebuilt");
                    outEmittedPch = true;
                }
            }
            if (!outEmittedPch && cppBasePchEnabled())
            {
                if (const auto plan = planCppBasePch(options, buildId, clangVer))
                {
                    const auto basePath = cppBasePchPath(outDir, *plan);
                    bool baseBuilt = false;
                    std::string stackError;
                    stacked = ensureCppBasePch(options, *plan, basePath, baseBuilt, stackError) &&
                              emitStackedCppGroupPch(options, *plan, basePath, pchPath, stackError);
                    if (!stacked)
                    {
                        basic::PhaseCounters::add("cpp.base-pch.fallback");
                    }
                }
                else
                {
                    basic::PhaseCounters::add("cpp.base-pch.no-base");
                }
            }
            if (!outEmittedPch)
            {
                if (stacked)
                {
                    outEmittedPch = true;
                }
                else if (emitClangPrecompiledHeader(options, pchPath, pchError))
                {
                    outEmittedPch = true;
                }
            }
        }
        else
        {
            outEmittedPch = true;
        }
        if (outEmittedPch)
        {
            const auto pchU8 = pchPath.filename().u8string();
            pchFileName.assign(reinterpret_cast<const char*>(pchU8.data()), pchU8.size());
        }
    }

    if (indexOpened)
    {
        const std::string optionsHash = basic::sha256Hex(computeCppHeaderConfigHash(options));
        const std::string headersHash = basic::sha256Hex(writtenIndex.dependencyTableDigest());
        const auto identity = CppInteropProjectCache::makeLibraryIdentity(outDir, options, outKey, optionsHash,
                                                                          headersHash, clangVer, buildId);
        const auto headers = writtenIndex.readDependencies();
        const auto summary =
            summarizeDeclarations(writtenIndex, CppInteropProjectCache::kDeclarationsFileName, pchFileName);
        writtenIndex.close();
        CppInteropProjectCache::syncLibraryManifest(identity, headers, summary);
        if (outIdentity)
        {
            *outIdentity = identity;
        }
    }
    return true;
}

CppSessionOpenResult CppCachedSessionFactory::open(CppSessionOptions options, CppCancellationToken cancellation)
{
    if (!underlying_)
    {
        return CppSessionOpenFailure{"factory", "underlying C/C++ session factory is null", {}};
    }

    // Bypass header index cache for specialized preprocessing-trace or macro-expansion-only sessions.
    // AB0 S1 (T038): only macro-expansion-only sessions bypass the cache now. A session that captures its
    // preprocessing fingerprint (the default whenever the artifact cache is on) goes through the index like any
    // other; the hit path below checks that the entry carries the fingerprint and dependencies it needs.
    if (options.macroExpansionOnly)
    {
        if (basic::PhaseTraceLog::enabled())
        {
            basic::PhaseTraceLog::record("cpp-session full-parse library=" +
                                         CppInteropProjectCache::deriveLibraryName(options) + " reason=macro-only");
        }
        // AB0 S0 (T014): every underlying open is a full Clang parse of the session's headers.
        basic::PhaseCounters::add("cpp.session.full-parse");
        return underlying_->open(std::move(options), std::move(cancellation));
    }

    const auto clangVer = cppHeaderIndexClangVersion();
    const auto key = computeCppHeaderCacheKey(options, config_.compilerBuildId, clangVer);
    std::filesystem::path localLibraryDir;
    if (config_.localCacheDir && !config_.localCacheDir->empty())
    {
        localLibraryDir = CppInteropProjectCache::libraryDirectoryFor(*config_.localCacheDir, options, key);
        options.snippetCacheDirectory = localLibraryDir / "snippets";
    }
    // AB0 V1: opening a session is the single most expensive thing in a cold build, and the trace needs
    //     to name which session it was, not only that one was opened. The key is what the caches are
    //     indexed by, so it is the name a reader can follow across the counters and the cache files.
    const basic::DiagnosticTraceScope openScope(basic::DiagnosticTrace::Channel::Session, "open " + key);
    const auto configHash = computeCppHeaderConfigHash(options);
    const std::string optionsHashHex = basic::sha256Hex(configHash);

    CppHeaderIndexValidation validation;
    validation.expectedCompilerBuildHash = cppHeaderIndexHashString(config_.compilerBuildId);
    validation.expectedClangVersionHash = cppHeaderIndexHashString(clangVer);
    validation.expectedConfigHash = configHash;

    // AB0 T184: "trace cpp-session-index-miss <reason> key=<key> dir=<dir> [detail]", so a full parse in a warm
    // build says why the index entry was not served.
    std::string_view lastMiss = "no-cache-directory";
    const auto traceSessionMiss =
        [&key, &options, &lastMiss](std::string_view reason, const std::filesystem::path& dir, std::string_view detail)
    {
        if (!basic::PhaseTraceLog::enabled())
        {
            return;
        }
        lastMiss = reason;
        const auto dirText = dir.generic_u8string();
        std::string line = "cpp-session-index-miss ";
        line += reason;
        line += " key=" + key + " dir=";
        line.append(reinterpret_cast<const char*>(dirText.data()), dirText.size());
        line += " library=" + CppInteropProjectCache::deriveLibraryName(options);
        if (!detail.empty())
        {
            line += ' ';
            line += detail;
        }
        basic::PhaseTraceLog::record(line);
    };

    auto tryCacheDir = [&](const std::filesystem::path& dir, bool isLocalRoot) -> std::unique_ptr<CppInteropSession>
    {
        if (dir.empty())
        {
            return nullptr;
        }
        std::error_code ec;
        const auto libDir = CppInteropProjectCache::libraryDirectoryFor(dir, options, key);
        const auto structuredIndexPath = libDir / std::string(CppInteropProjectCache::kDeclarationsFileName);
        const auto legacyFlatIndexPath = dir / (key + ".nscppidx");
        bool structuredLayout = false;
        std::filesystem::path indexPath;
        if (std::filesystem::is_regular_file(structuredIndexPath, ec) && !ec)
        {
            structuredLayout = true;
            indexPath = structuredIndexPath;
        }
        else if (!isLocalRoot && std::filesystem::is_regular_file(legacyFlatIndexPath, ec) && !ec)
        {
            indexPath = legacyFlatIndexPath;
        }
        else
        {
            traceSessionMiss("no-entry", dir, {});
            return nullptr;
        }

        CppHeaderIndexReader reader;
        std::string openErr;
        if (auto indexBytes = CppInteropProjectCache::loadIndexBytes(indexPath))
        {
            if (!reader.openFromBytes(std::move(*indexBytes), validation, openErr))
            {
                traceSessionMiss("open-failed", dir, openErr);
                basic::PhaseCounters::add("cpp.interop-cache.fallback");
                return nullptr;
            }
        }
        else if (!reader.open(indexPath, validation, openErr))
        {
            traceSessionMiss("open-failed", dir, openErr);
            basic::PhaseCounters::add("cpp.interop-cache.fallback");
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
        const auto candidatePch =
            structuredLayout ? libraryPchPathFor(libDir, reader) : flatPchPathFor(dir, key, reader);
        if (std::filesystem::is_regular_file(candidatePch, ec) && !ec)
        {
            pchPath = candidatePch;
        }

        const std::string headersHashHex = basic::sha256Hex(reader.dependencyTableDigest());
        const basic::Sha256Digest incrementalIdentity =
            incrementalCacheIdentity(configHash, headersHashHex, config_.compilerBuildId, clangVer);

        std::optional<std::filesystem::path> incrementalPath;
        std::optional<CppInteropLibraryIdentity> identity;
        if (config_.localCacheDir && !config_.localCacheDir->empty())
        {
            incrementalPath = localLibraryDir / std::string(CppInteropProjectCache::kSpecializationsFileName);
            identity = CppInteropProjectCache::makeLibraryIdentity(*config_.localCacheDir, options, key, optionsHashHex,
                                                                   headersHashHex, clangVer, config_.compilerBuildId);
            std::string pchFileName;
            if (pchPath)
            {
                const auto u8 = pchPath->filename().u8string();
                pchFileName.assign(reinterpret_cast<const char*>(u8.data()), u8.size());
            }
            const auto summary =
                summarizeDeclarations(reader, CppInteropProjectCache::kDeclarationsFileName, pchFileName);
            CppInteropProjectCache::syncLibraryManifest(*identity, reader.readDependencies(), summary);
        }

        // AB0 S0 (T015): the session is served from the header index instead of a full Clang parse.
        basic::PhaseCounters::add("cpp.session.index-hit");
        if (basic::PhaseTraceLog::enabled())
        {
            basic::PhaseTraceLog::record(
                "cpp-session index-hit library=" + CppInteropProjectCache::deriveLibraryName(options) + " key=" + key +
                (pchPath ? " pch=available" : " pch=absent"));
        }
        basic::DiagnosticTrace::write(basic::DiagnosticTrace::Channel::Session,
                                      "index-hit " + key + " pch=" + (pchPath ? "yes" : "no"));
        auto session =
            std::make_unique<IndexedCppSession>(options, std::move(reader), indexPath, std::move(pchPath),
                                                std::move(incrementalPath), incrementalIdentity, underlying_);
        if (identity)
        {
            session->setCacheIdentity(std::move(*identity));
        }
        return session;
    };

    // Level 1: read-only shared SDK header caches (--cpp-header-cache).
    for (const auto& dir : config_.readOnlyCacheDirs)
    {
        if (auto hit = tryCacheDir(dir, false))
        {
            return hit;
        }
    }

    // Level 2: project-local CppInterop cache (<artifacts>/CppInterop/<lib>-<key8>/).
    if (config_.localCacheDir)
    {
        if (auto hit = tryCacheDir(*config_.localCacheDir, true))
        {
            return hit;
        }
    }

    // Cache miss: open live ClangSession via underlying factory.
    if (basic::PhaseTraceLog::enabled())
    {
        basic::PhaseTraceLog::record(
            "cpp-session full-parse library=" + CppInteropProjectCache::deriveLibraryName(options) + " key=" + key +
            " reason=" + std::string(lastMiss));
    }
    // AB0 S0 (T014): every underlying open is a full Clang parse of the session's headers.
    basic::PhaseCounters::add("cpp.session.full-parse");
    basic::DiagnosticTrace::write(basic::DiagnosticTrace::Channel::Session, "full-parse " + key);
    std::filesystem::path earlyPchPath;
    std::future<bool> earlyPch;
    if (!localLibraryDir.empty() && config_.emitPchForTemplatesOrInline && !cppBasePchEnabled())
    {
        std::error_code dirEc;
        std::filesystem::create_directories(localLibraryDir, dirEc);
        static std::atomic<std::uint64_t> earlyOrdinal{0};
        earlyPchPath =
            localLibraryDir /
            ("session-early-" + std::to_string(earlyOrdinal.fetch_add(1, std::memory_order_relaxed)) + ".pch");
        earlyPch = std::async(std::launch::async,
                              [earlyOptions = options, path = earlyPchPath]()
                              {
                                  std::string earlyError;
                                  return emitClangPrecompiledHeader(earlyOptions, path, earlyError);
                              });
    }

    struct EarlyPchCleanup
    {
        std::future<bool>& pending;
        const std::filesystem::path& path;

        ~EarlyPchCleanup()
        {
            if (pending.valid())
            {
                pending.wait();
            }
            std::error_code ignored;
            if (!path.empty())
            {
                std::filesystem::remove(path, ignored);
            }
        }
    } earlyPchCleanup{earlyPch, earlyPchPath};

    auto opened = underlying_->open(options, std::move(cancellation));
    auto* sessionPtr = std::get_if<std::unique_ptr<CppInteropSession>>(&opened);
    if (!sessionPtr || !*sessionPtr)
    {
        return opened;
    }

    // An unstable expansion cannot establish a reusable session identity, even for
    // downstream projection/object caches that do not read the driver sidecar.
    if (options.capturePreprocessingFingerprint && !(*sessionPtr)->preprocessingFingerprint())
    {
        if (basic::PhaseTraceLog::enabled())
        {
            basic::PhaseTraceLog::record("cpp-session uncached library=" +
                                         CppInteropProjectCache::deriveLibraryName(options) + " reason=no-fingerprint");
        }
        return opened;
    }
    // Publish atomically into Level 2 local cache (best-effort; never fail compilation on cache write error).
    if (config_.localCacheDir && !config_.localCacheDir->empty() && (*sessionPtr)->state() == CppSessionState::Ready)
    {
        std::string outKey;
        bool emittedPch = false;
        std::string publishErr;
        CppInteropLibraryIdentity publishedIdentity;
        const bool earlyBuilt = earlyPch.valid() && earlyPch.get();
        const bool earlyUsable = earlyBuilt && computeCppHeaderCacheKey((*sessionPtr)->optionsSnapshot(),
                                                                        config_.compilerBuildId, clangVer) == key;
        const bool published = publishSessionCacheEntry(
            **sessionPtr, *config_.localCacheDir, config_.emitPchForTemplatesOrInline, config_.compilerBuildId, outKey,
            emittedPch, publishErr, earlyUsable ? &earlyPchPath : nullptr, &publishedIdentity);
        if (published)
        {
            if (!publishedIdentity.libraryDir.empty())
            {
                const auto indexPath =
                    publishedIdentity.libraryDir / std::string(CppInteropProjectCache::kDeclarationsFileName);
                const auto incrementalPath =
                    publishedIdentity.libraryDir / std::string(CppInteropProjectCache::kSpecializationsFileName);
                const auto incIdentity = incrementalCacheIdentity(configHash, publishedIdentity.headersHash,
                                                                  config_.compilerBuildId, clangVer);
                auto wrapped = std::make_unique<IndexedCppSession>(options, std::move(*sessionPtr), indexPath,
                                                                   incrementalPath, incIdentity);
                wrapped->setCacheIdentity(std::move(publishedIdentity));
                *sessionPtr = std::move(wrapped);
            }
            basic::PhaseCounters::add("cpp.session.index-publish");
        }
        basic::DiagnosticTrace::write(basic::DiagnosticTrace::Channel::Session,
                                      std::string("index-publish ") + outKey +
                                          (published ? " ok" : " failed: " + publishErr) +
                                          (emittedPch ? " with-pch" : " no-pch"));
    }

    return opened;
}
} // namespace nativesharp::interop
