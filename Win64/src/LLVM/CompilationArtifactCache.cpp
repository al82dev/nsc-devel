#include "nativesharp/LLVM/CompilationArtifactCache.h"

#include "../Frontend/Cache/CacheEntryStore.h"
#include "Internal/ArtifactCacheFilesystemPath.h"
#include "Internal/CacheEntryLock.h"
#include "Internal/CachePruneIndex.h"
#include "Internal/CachePruneEntry.h"
#include "Internal/CachePruneMeasurement.h"
#include "Internal/ObjectCachePublication.h"

#include "nativesharp/Basic/Sha256.h"
#include "nativesharp/LLVM/DebugInformationKind.h"
#include "nativesharp/LLVM/FloatingPointMode.h"
#include "nativesharp/LLVM/LinkTimeOptimizationMode.h"
#include "nativesharp/LLVM/LlvmOptimizationLevel.h"
#include "nativesharp/LLVM/LlvmVersion.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <limits>
#include <span>
#include <system_error>
#include <vector>

namespace nativesharp::llvm_backend
{
namespace
{
// EN: UTF-8 text of a cache path and the path of its entry lock. The narrow `path::string()` used before
//     threw for cache directories the active code page cannot spell (T08-002-09m7c0g2b).
// ES: Texto UTF-8 de una ruta del cache y la ruta de su candado. `path::string()`, usado antes, lanzaba con
//     directorios de cache que la pagina de codigos activa no puede escribir (T08-002-09m7c0g2b).
std::string cachePathText(const std::filesystem::path& path)
{
    const std::u8string encoded = path.u8string();
    return std::string(reinterpret_cast<const char*>(encoded.data()), encoded.size());
}

std::filesystem::path entryLockPath(std::filesystem::path path)
{
    path += ".lock";
    return path;
}

thread_local const CompilationArtifactCache* activeCache = nullptr;
std::atomic<unsigned long long> temporaryOrdinal = 0;
frontend::internal::CacheEntryStore objectEntryStore(temporaryOrdinal, "NSCOBJ 1", "artifact-cache", "artifact-cache",
                                                     false, true);
frontend::internal::CacheEntryStore codePartitionEntryStore(temporaryOrdinal, "NSCPART 1", "code-partition",
                                                            "artifact-cache", false, true);

std::filesystem::path objectDirectory(const std::filesystem::path& root, std::string_view key)
{
    return root / "objects" / std::string(key.substr(0, 2));
}

std::filesystem::path objectPath(const std::filesystem::path& root, std::string_view key)
{
    return objectDirectory(root, key) / (std::string(key) + ".obj");
}

std::filesystem::path metadataPath(const std::filesystem::path& root, std::string_view key)
{
    return objectDirectory(root, key) / (std::string(key) + ".meta");
}

std::filesystem::path codePartitionDirectory(const std::filesystem::path& root, std::string_view key)
{
    return root / "partitions" / std::string(key.substr(0, 2));
}

std::filesystem::path codePartitionPayloadPath(const std::filesystem::path& root, std::string_view key)
{
    return codePartitionDirectory(root, key) / (std::string(key) + ".plan");
}

std::filesystem::path codePartitionMetadataPath(const std::filesystem::path& root, std::string_view key)
{
    return codePartitionDirectory(root, key) / (std::string(key) + ".meta");
}

void quarantineInvalidEntry(const std::filesystem::path& root, std::string_view key,
                            const std::filesystem::path& object, const std::filesystem::path& metadata) noexcept
{
    std::error_code filesystemError;
    const std::filesystem::path quarantine = root / "quarantine";
    std::filesystem::create_directories(quarantine, filesystemError);
    if (filesystemError)
    {
        return;
    }
    const std::string suffix = std::to_string(temporaryOrdinal.fetch_add(1, std::memory_order_relaxed));
    const std::filesystem::path quarantinedMetadata = quarantine / (std::string(key) + "." + suffix + ".meta");
    const std::filesystem::path quarantinedObject = quarantine / (std::string(key) + "." + suffix + ".obj");
    filesystemError.clear();
    std::filesystem::rename(cacheFilesystemPath(metadata), cacheFilesystemPath(quarantinedMetadata), filesystemError);
    filesystemError.clear();
    std::filesystem::rename(cacheFilesystemPath(object), cacheFilesystemPath(quarantinedObject), filesystemError);
}

void quarantineInvalidCodePartitionPlan(const std::filesystem::path& root, std::string_view key,
                                        const std::filesystem::path& payload,
                                        const std::filesystem::path& metadata) noexcept
{
    std::error_code filesystemError;
    const std::filesystem::path quarantine = root / "quarantine";
    std::filesystem::create_directories(quarantine, filesystemError);
    if (filesystemError)
    {
        return;
    }
    const std::string suffix = std::to_string(temporaryOrdinal.fetch_add(1, std::memory_order_relaxed));
    filesystemError.clear();
    std::filesystem::rename(cacheFilesystemPath(metadata),
                            cacheFilesystemPath(quarantine / (std::string(key) + "." + suffix + ".partition.meta")),
                            filesystemError);
    filesystemError.clear();
    std::filesystem::rename(cacheFilesystemPath(payload),
                            cacheFilesystemPath(quarantine / (std::string(key) + "." + suffix + ".partition.plan")),
                            filesystemError);
}

bool cacheEntryFilesAvailable(const std::filesystem::path& cachedObject, const std::filesystem::path& cachedMetadata,
                              CacheMissReason* reason)
{
    std::error_code filesystemError;
    if (!std::filesystem::is_regular_file(cacheFilesystemPath(cachedObject), filesystemError) || filesystemError)
    {
        return false;
    }
    filesystemError.clear();
    if (std::filesystem::is_regular_file(cacheFilesystemPath(cachedMetadata), filesystemError) && !filesystemError)
    {
        return true;
    }
    if (reason != nullptr)
    {
        *reason = CacheMissReason::IncompletePublication;
    }
    return false;
}

/// The second key may use a private link to the first key's exact generation. Never
/// look up the first public name after releasing its lock: another writer may replace it.
class PendingObjectLink final
{
public:
    PendingObjectLink() = default;
    PendingObjectLink(const PendingObjectLink&) = delete;
    PendingObjectLink& operator=(const PendingObjectLink&) = delete;

    ~PendingObjectLink()
    {
        if (path_.empty())
        {
            return;
        }
        std::error_code ignored;
        std::filesystem::remove(path_, ignored);
    }

    /// Pin only the private cache copy. The caller's source and restored objects stay independent.
    void pin(const std::filesystem::path& object)
    {
        auto temporary = cacheFilesystemPath(objectEntryStore.temporarySibling(object));
        temporary += ".shared";
        std::error_code failure;
        std::filesystem::create_hard_link(cacheFilesystemPath(object), temporary, failure);
        if (!failure)
        {
            path_ = std::move(temporary);
        }
    }

    /// A volume without hard links, or a destination on another volume, uses the usual copy.
    bool stage(const std::filesystem::path& destination)
    {
        if (path_.empty())
        {
            return false;
        }
        std::error_code failure;
        std::filesystem::rename(path_, cacheFilesystemPath(destination), failure);
        if (failure)
        {
            return false;
        }
        path_.clear();
        return true;
    }

private:
    std::filesystem::path path_;
};

/// Publishes one object entry under its entry lock: stages the payload, invalidates the
/// metadata, replaces the payload, then writes the metadata (moved out of storeObject so the
/// lock is released before the prune index is updated).
bool publishObjectEntry(std::string_view key, const std::filesystem::path& cachedObject,
                        const std::filesystem::path& cachedMetadata, const std::filesystem::path& source,
                        const basic::Sha256Digest& digest, std::uintmax_t size, PendingObjectLink& shared,
                        bool pinForNextKey, std::string& error)
{
    std::error_code filesystemError;
    CacheEntryLock entryLock;
    if (!entryLock.acquire(entryLockPath(cachedObject), error))
    {
        return false;
    }
    const std::filesystem::path temporaryObject = objectEntryStore.temporarySibling(cachedObject);
    if (!shared.stage(temporaryObject))
    {
        // A stale stage from a reused process ID can still share a committed payload.
        // Never truncate it in place.
        const auto temporary = cacheFilesystemPath(temporaryObject);
        std::filesystem::copy_file(cacheFilesystemPath(source), temporary, filesystemError);
        if (filesystemError == std::errc::file_exists)
        {
            std::filesystem::remove(temporary, filesystemError);
            if (!filesystemError)
            {
                std::filesystem::copy_file(cacheFilesystemPath(source), temporary, filesystemError);
            }
        }
    }
    if (filesystemError)
    {
        error = "cannot stage cached object '" + cachePathText(cachedObject) + "': " + filesystemError.message();
        return false;
    }
    std::filesystem::remove(cacheFilesystemPath(cachedMetadata), filesystemError);
    if (filesystemError)
    {
        std::error_code ignored;
        std::filesystem::remove(cacheFilesystemPath(temporaryObject), ignored);
        error = "cannot invalidate artifact-cache metadata '" + cachePathText(cachedMetadata) +
                "': " + filesystemError.message();
        return false;
    }
    filesystemError.clear();
    if (!objectEntryStore.replaceFileAtomically(temporaryObject, cachedObject, error))
    {
        return false;
    }
    if (!objectEntryStore.writeMetadataAtomically(cachedMetadata, key, basic::sha256Hex(digest), size, error))
    {
        return false;
    }
    if (pinForNextKey)
    {
        shared.pin(cachedObject);
    }
    return true;
}

/// Publishes one code-partition plan under its entry lock (moved out of storeCodePartitionPlan
/// so the lock is released before the prune index is updated).
bool publishCodePartitionEntry(const std::filesystem::path& payloadFile, const std::filesystem::path& metadataFile,
                               std::string_view key, std::string_view payload, std::string& error)
{
    std::error_code filesystemError;
    CacheEntryLock entryLock;
    if (!entryLock.acquire(entryLockPath(payloadFile), error))
    {
        return false;
    }
    const std::filesystem::path temporary = codePartitionEntryStore.temporarySibling(payloadFile);
    {
        std::ofstream stream(cacheFilesystemPath(temporary), std::ios::binary | std::ios::trunc);
        if (!stream)
        {
            error = "cannot open code-partition payload temporary '" + cachePathText(temporary) + "'";
            return false;
        }
        stream.write(payload.data(), static_cast<std::streamsize>(payload.size()));
        if (!stream)
        {
            std::error_code ignored;
            std::filesystem::remove(cacheFilesystemPath(temporary), ignored);
            error = "cannot write code-partition payload '" + cachePathText(temporary) + "'";
            return false;
        }
    }
    std::filesystem::remove(cacheFilesystemPath(metadataFile), filesystemError);
    if (filesystemError)
    {
        std::error_code ignored;
        std::filesystem::remove(cacheFilesystemPath(temporary), ignored);
        error = "cannot invalidate code-partition metadata '" + cachePathText(metadataFile) +
                "': " + filesystemError.message();
        return false;
    }
    if (!codePartitionEntryStore.replaceFileAtomically(temporary, payloadFile, error))
    {
        return false;
    }
    const std::span<const std::uint8_t> bytes(reinterpret_cast<const std::uint8_t*>(payload.data()), payload.size());
    return codePartitionEntryStore.writeMetadataAtomically(metadataFile, key, basic::sha256Hex(basic::sha256(bytes)),
                                                           payload.size(), error);
}

/// Appends a publication to the prune index of `root`. When that fails the index is marked
/// stale, so the next prune walks the folders. The entry is published either way: the index
/// only saves work, so this never fails the store.
void recordPrunePublication(const std::filesystem::path& root, char kind, std::string_view key,
                            const std::filesystem::path& metadata, std::uintmax_t size)
{
    const CachePruneIndex index(root);
    CachePruneIndexRecord record;
    record.kind = kind;
    record.key = std::string(key);
    record.size = size;
    std::error_code filesystemError;
    record.publication = std::filesystem::last_write_time(cacheFilesystemPath(metadata), filesystemError);
    std::string ignored;
    if (!filesystemError && index.appendPublication(record, ignored))
    {
        return;
    }
    index.markStale(ignored);
}

/// Materialize paths only when the validated index exceeds the eviction budget.
void appendIndexedEntries(const std::filesystem::path& root, const CachePruneIndexSnapshot& snapshot,
                          std::vector<CachePruneEntry>& entries)
{
    entries.reserve(entries.size() + snapshot.records.size());
    for (const CachePruneIndexRecord& record : snapshot.records)
    {
        const bool plan = record.kind == 'p';
        entries.push_back({record.key, plan ? codePartitionPayloadPath(root, record.key) : objectPath(root, record.key),
                           plan ? codePartitionMetadataPath(root, record.key) : metadataPath(root, record.key),
                           record.publication, record.size});
    }
}

/// Rewrites the prune index with the entries prune kept (and whatever other processes appended
/// meanwhile). A failure only costs a later walk of the folders, so it is not reported.
void rewritePruneIndex(const CachePruneIndex& index, const CachePruneIndexSnapshot& snapshot,
                       const std::vector<CachePruneEntry>& entries, const std::vector<bool>& removed, bool walked)
{
    std::vector<CachePruneIndexRecord> kept;
    kept.reserve(entries.size());
    for (std::size_t position = 0; position < entries.size(); ++position)
    {
        if (removed[position])
        {
            continue;
        }
        const CachePruneEntry& entry = entries[position];
        CachePruneIndexRecord record;
        record.kind = entry.payload.extension() == ".plan" ? 'p' : 'o';
        record.key = entry.key;
        record.publication = entry.publication;
        record.size = entry.size;
        kept.push_back(std::move(record));
    }
    std::string ignored;
    index.rewrite(snapshot, kept, walked, ignored);
}

/// Verifies and copies one cached object under its entry lock (moved out of restoreObject so
/// the lock is released before the prune index is updated). `quarantined` tells whether the
/// entry was moved to quarantine.
bool restoreObjectEntry(const std::filesystem::path& root, std::string_view key,
                        const std::filesystem::path& cachedObject, const std::filesystem::path& cachedMetadata,
                        const std::filesystem::path& destination, bool& hit, std::string& error,
                        CacheMissReason* reason, bool& quarantined)
{
    std::error_code filesystemError;
    CacheEntryLock entryLock;
    if (!entryLock.acquire(entryLockPath(cachedObject), error))
    {
        return false;
    }
    if (!cacheEntryFilesAvailable(cachedObject, cachedMetadata, reason))
    {
        return true;
    }

    frontend::internal::CacheMetadata metadata;
    if (!objectEntryStore.readMetadata(cachedMetadata, metadata) || metadata.key != key)
    {
        if (reason != nullptr)
        {
            *reason = CacheMissReason::Corruption;
        }
        quarantineInvalidEntry(root, key, cachedObject, cachedMetadata);
        quarantined = true;
        return true;
    }
    basic::Sha256Digest digest{};
    std::uintmax_t size = 0;
    std::string hashError;
    if (!basic::sha256File(cacheFilesystemPath(cachedObject), digest, size, hashError))
    {
        return true;
    }
    if (size != metadata.size || basic::sha256Hex(digest) != metadata.digest)
    {
        if (reason != nullptr)
        {
            *reason = CacheMissReason::Corruption;
        }
        quarantineInvalidEntry(root, key, cachedObject, cachedMetadata);
        quarantined = true;
        return true;
    }

    std::filesystem::copy_file(cacheFilesystemPath(cachedObject), cacheFilesystemPath(destination),
                               std::filesystem::copy_options::overwrite_existing, filesystemError);
    if (filesystemError)
    {
        error = "cannot restore cached object '" + cachePathText(cachedObject) + "' to '" + cachePathText(destination) +
                "': " + filesystemError.message();
        return false;
    }
    hit = true;
    if (reason != nullptr)
    {
        *reason = CacheMissReason::Hit;
    }
    return true;
}

/// Verifies and reads one cached code-partition plan under its entry lock (moved out of
/// restoreCodePartitionPlan so the lock is released before the prune index is updated).
/// `quarantined` tells whether the plan was moved to quarantine.
bool restoreCodePartitionEntry(const std::filesystem::path& root, std::string_view key,
                               const std::filesystem::path& payloadFile, const std::filesystem::path& metadataFile,
                               std::string& payload, bool& hit, std::string& error, bool& quarantined)
{
    std::error_code filesystemError;
    CacheEntryLock entryLock;
    if (!entryLock.acquire(entryLockPath(payloadFile), error))
    {
        return false;
    }
    frontend::internal::CacheMetadata metadata;
    if (!codePartitionEntryStore.readMetadata(metadataFile, metadata) || metadata.key != key)
    {
        quarantineInvalidCodePartitionPlan(root, key, payloadFile, metadataFile);
        quarantined = true;
        return true;
    }
    const std::uintmax_t size = std::filesystem::file_size(cacheFilesystemPath(payloadFile), filesystemError);
    if (filesystemError || size != metadata.size || size > std::numeric_limits<std::size_t>::max())
    {
        quarantineInvalidCodePartitionPlan(root, key, payloadFile, metadataFile);
        quarantined = true;
        return true;
    }
    std::ifstream stream(cacheFilesystemPath(payloadFile), std::ios::binary);
    payload.resize(static_cast<std::size_t>(size));
    if (!stream.read(payload.data(), static_cast<std::streamsize>(size)))
    {
        payload.clear();
        quarantineInvalidCodePartitionPlan(root, key, payloadFile, metadataFile);
        quarantined = true;
        return true;
    }
    const std::span<const std::uint8_t> bytes(reinterpret_cast<const std::uint8_t*>(payload.data()), payload.size());
    if (basic::sha256Hex(basic::sha256(bytes)) != metadata.digest)
    {
        payload.clear();
        quarantineInvalidCodePartitionPlan(root, key, payloadFile, metadataFile);
        quarantined = true;
        return true;
    }
    hit = true;
    return true;
}

/// Appends the removal of a quarantined entry to the prune index of `root`; when that fails
/// the index is marked stale so the next prune walks the folders.
void recordPruneRemoval(const std::filesystem::path& root, char kind, std::string_view key)
{
    const CachePruneIndex index(root);
    std::string ignored;
    if (!index.appendRemoval(kind, key, ignored))
    {
        index.markStale(ignored);
    }
}

bool collectPrunableEntries(const std::filesystem::path& directory, std::string_view payloadExtension,
                            std::vector<CachePruneEntry>& entries, std::uintmax_t& totalBytes, std::string& error)
{
    std::error_code filesystemError;
    const bool exists = std::filesystem::is_directory(directory, filesystemError);
    if (filesystemError)
    {
        if (filesystemError == std::errc::no_such_file_or_directory)
        {
            return true;
        }
        error = "cannot inspect artifact cache for eviction: " + filesystemError.message();
        return false;
    }
    if (!exists)
    {
        return true;
    }
    std::filesystem::recursive_directory_iterator iterator(
        directory, std::filesystem::directory_options::skip_permission_denied, filesystemError);
    const std::filesystem::recursive_directory_iterator end;
    while (!filesystemError && iterator != end)
    {
        const std::filesystem::directory_entry entry = *iterator;
        iterator.increment(filesystemError);
        const bool regular = entry.is_regular_file(filesystemError);
        if (filesystemError)
        {
            filesystemError.clear();
            continue;
        }
        if (!regular || entry.path().extension() != ".meta")
        {
            continue;
        }
        const std::string key = cachePathText(entry.path().stem());
        if (!frontend::internal::CacheEntryStore::validKey(key))
        {
            continue;
        }
        std::filesystem::path payload = entry.path();
        payload.replace_extension(payloadExtension);
        const std::uintmax_t size = std::filesystem::file_size(payload, filesystemError);
        if (filesystemError)
        {
            filesystemError.clear();
            continue;
        }
        const auto publication = entry.last_write_time(filesystemError);
        if (filesystemError)
        {
            filesystemError.clear();
            continue;
        }
        entries.push_back({key, std::move(payload), entry.path(), publication, size});
        totalBytes += size;
    }
    if (!filesystemError)
    {
        return true;
    }
    error = "cannot enumerate artifact cache for eviction: " + filesystemError.message();
    return false;
}
} // namespace

std::string codeGenerationPolicyIdentity(LinkTimeOptimizationMode linkTimeOptimization)
{
    const FloatingPointState state = captureFloatingPointState();
    return "fp-mode=" + std::string(floatingPointModeName(state.mode)) +
           ";fma-contract=" + std::string(fmaContractPolicyName(state.fmaContractPolicy)) +
           ";rounding=" + std::string(floatingPointRoundingModeName(state.roundingMode)) +
           ";denormal=" + std::string(floatingPointDenormalModeName(state.denormalMode)) +
           ";lto=" + std::string(linkTimeOptimizationModeName(linkTimeOptimization));
}

const char* cacheMissReasonName(CacheMissReason reason) noexcept
{
    switch (reason)
    {
    case CacheMissReason::Hit:
        return "hit";
    case CacheMissReason::Disabled:
        return "disabled";
    case CacheMissReason::KeyMismatch:
        return "key-mismatch";
    case CacheMissReason::Cold:
        return "cold";
    case CacheMissReason::IncompletePublication:
        return "incomplete-publication";
    case CacheMissReason::Corruption:
        return "corruption";
    }
    return "unknown";
}

std::filesystem::path defaultProjectArtifactCacheRoot(const std::filesystem::path& projectFile)
{
    // Builder sets this only for its children. Explicit cache options bypass this default.
    wchar_t value[512]{};
    std::size_t length = 0;
    if (_wgetenv_s(&length, value, 512, L"NSC_BUILDER_CACHE_ROOT") == 0 && length > 1)
    {
        const std::filesystem::path root(value);
        if (root.is_absolute())
        {
            const auto key = cachePathText(projectFile.lexically_normal());
            const std::span<const std::uint8_t> bytes(reinterpret_cast<const std::uint8_t*>(key.data()), key.size());
            return root / basic::sha256Hex(basic::sha256(bytes)) / "artifact-cache";
        }
    }
    return (projectFile.lexically_normal().parent_path() / "obj" / "nativesharp" / "artifact-cache").lexically_normal();
}

void CompilationArtifactCache::setRoot(std::filesystem::path root)
{
    root_ = std::move(root).lexically_normal();
}

void CompilationArtifactCache::setCodegenIdentity(std::string identity)
{
    codegenIdentity_ = std::move(identity);
}

bool CompilationArtifactCache::enabled() const noexcept
{
    return !root_.empty();
}

const std::filesystem::path& CompilationArtifactCache::root() const noexcept
{
    return root_;
}

std::string CompilationArtifactCache::objectKey(std::string_view optimizedLlvm, std::string_view targetTriple,
                                                std::string_view dataLayout, std::string_view codeGenerationPolicy,
                                                LlvmOptimizationLevel optimization,
                                                DebugInformationKind debugInformation) const
{
    const LlvmVersion llvm = loadedLlvmVersion();
    std::string material = "NSCOBJKEY 4\n";
    material += "codegen " + codegenIdentity_ + "\n";
    material += "llvm " + llvmVersionString(llvm) + "\n";
    material += "target " + std::string(targetTriple) + "\n";
    material += "layout " + std::string(dataLayout) + "\n";
    material += "codegen " + std::string(codeGenerationPolicy) + "\n";
    material += "optimization " + std::string(llvmOptimizationLevelName(optimization)) + "\n";
    material += "pipeline " + std::string(llvmOptimizationPipelineName(optimization)) + "\n";
    material += "pipeline-version " + std::to_string(llvmOptimizationPipelineVersion(optimization)) + "\n";
    material += "debug " + std::string(debugInformationKindName(debugInformation)) + "\n";
    material += "ir-size " + std::to_string(optimizedLlvm.size()) + "\n";
    material.append(optimizedLlvm);
    const auto bytes = std::span(reinterpret_cast<const std::uint8_t*>(material.data()), material.size());
    return basic::sha256Hex(basic::sha256(bytes));
}

std::string CompilationArtifactCache::inputObjectKey(std::string_view mirIdentity, std::string_view targetIdentity,
                                                     std::string_view codeGenerationPolicy,
                                                     LlvmOptimizationLevel optimization,
                                                     DebugInformationKind debugInformation) const
{
    const LlvmVersion llvm = loadedLlvmVersion();
    std::string material = "NSCOBJINPUTKEY 4\n";
    material += "codegen " + codegenIdentity_ + "\n";
    material += "llvm " + llvmVersionString(llvm) + "\n";
    material += "target " + std::string(targetIdentity) + "\n";
    material += "codegen " + std::string(codeGenerationPolicy) + "\n";
    material += "optimization " + std::string(llvmOptimizationLevelName(optimization)) + "\n";
    material += "pipeline " + std::string(llvmOptimizationPipelineName(optimization)) + "\n";
    material += "pipeline-version " + std::to_string(llvmOptimizationPipelineVersion(optimization)) + "\n";
    material += "debug " + std::string(debugInformationKindName(debugInformation)) + "\n";
    material += "mir-size " + std::to_string(mirIdentity.size()) + "\n";
    material.append(mirIdentity);
    const auto bytes = std::span(reinterpret_cast<const std::uint8_t*>(material.data()), material.size());
    return basic::sha256Hex(basic::sha256(bytes));
}

bool CompilationArtifactCache::restoreObject(std::string_view key, const std::filesystem::path& destination, bool& hit,
                                             std::string& error, CacheMissReason* reason) const
{
    hit = false;
    error.clear();
    if (reason != nullptr)
    {
        *reason = CacheMissReason::Cold;
    }
    if (!enabled() || !frontend::internal::CacheEntryStore::validKey(key))
    {
        if (!enabled())
        {
            if (reason != nullptr)
            {
                *reason = CacheMissReason::Disabled;
            }
            return true;
        }
        if (reason != nullptr)
        {
            *reason = CacheMissReason::KeyMismatch;
        }
        error = "artifact-cache object key is not canonical SHA-256";
        return false;
    }
    const std::filesystem::path cachedObject = objectPath(root_, key);
    const std::filesystem::path cachedMetadata = metadataPath(root_, key);
    if (!cacheEntryFilesAvailable(cachedObject, cachedMetadata, reason))
    {
        return true;
    }

    bool quarantined = false;
    const bool restored =
        restoreObjectEntry(root_, key, cachedObject, cachedMetadata, destination, hit, error, reason, quarantined);
    // The entry lock is released here: a quarantined entry leaves the prune index.
    if (quarantined)
    {
        recordPruneRemoval(root_, 'o', key);
    }
    return restored;
}

bool CompilationArtifactCache::storeObject(std::string_view key, const std::filesystem::path& source,
                                           std::string& error) const
{
    return storeGeneratedObject(*this, key, {}, source, error);
}

bool storeGeneratedObject(const CompilationArtifactCache& cache, std::string_view inputKey, std::string_view irKey,
                          const std::filesystem::path& source, std::string& error)
{
    error.clear();
    if (!cache.enabled())
    {
        return true;
    }
    if (!frontend::internal::CacheEntryStore::validKey(inputKey))
    {
        error = "artifact-cache object key is not canonical SHA-256";
        return false;
    }
    basic::Sha256Digest digest{};
    std::uintmax_t size = 0;
    if (!basic::sha256File(cacheFilesystemPath(source), digest, size, error))
    {
        return false;
    }

    PendingObjectLink shared;
    const auto publish = [&](std::string_view key, bool pinForNextKey)
    {
        const auto directory = objectDirectory(cache.root(), key);
        std::error_code filesystemError;
        std::filesystem::create_directories(directory, filesystemError);
        if (filesystemError)
        {
            error = "cannot create artifact-cache directory '" + cachePathText(directory) +
                    "': " + filesystemError.message();
            return false;
        }
        const auto metadata = metadataPath(cache.root(), key);
        // Drop the entry lock before acquiring the prune index lock.
        if (!publishObjectEntry(key, objectPath(cache.root(), key), metadata, source, digest, size, shared,
                                pinForNextKey, error))
        {
            return false;
        }
        // The quota and telemetry count logical entries. Unlinking the last name
        // releases the physical storage, including when pruning between publications.
        recordPrunePublication(cache.root(), 'o', key, metadata, size);
        return true;
    };
    if (!publish(inputKey, !irKey.empty() && irKey != inputKey))
    {
        return false;
    }
    if (irKey.empty())
    {
        return true;
    }
    if (!frontend::internal::CacheEntryStore::validKey(irKey))
    {
        error = "artifact-cache object key is not canonical SHA-256";
        return false;
    }
    return publish(irKey, false);
}

bool CompilationArtifactCache::restoreCodePartitionPlan(std::string_view key, std::string& payload, bool& hit,
                                                        std::string& error) const
{
    hit = false;
    payload.clear();
    error.clear();
    if (!enabled())
    {
        return true;
    }
    if (!frontend::internal::CacheEntryStore::validKey(key))
    {
        error = "code-partition plan key is not canonical SHA-256";
        return false;
    }
    const std::filesystem::path payloadFile = codePartitionPayloadPath(root_, key);
    const std::filesystem::path metadataFile = codePartitionMetadataPath(root_, key);
    std::error_code filesystemError;
    if (!std::filesystem::is_regular_file(cacheFilesystemPath(payloadFile), filesystemError) || filesystemError)
    {
        return true;
    }

    bool quarantined = false;
    const bool restored =
        restoreCodePartitionEntry(root_, key, payloadFile, metadataFile, payload, hit, error, quarantined);
    // The entry lock is released here: a quarantined plan leaves the prune index.
    if (quarantined)
    {
        recordPruneRemoval(root_, 'p', key);
    }
    return restored;
}

bool CompilationArtifactCache::storeCodePartitionPlan(std::string_view key, std::string_view payload,
                                                      std::string& error) const
{
    error.clear();
    if (!enabled())
    {
        return true;
    }
    if (!frontend::internal::CacheEntryStore::validKey(key))
    {
        error = "code-partition plan key is not canonical SHA-256";
        return false;
    }
    const std::filesystem::path payloadFile = codePartitionPayloadPath(root_, key);
    const std::filesystem::path metadataFile = codePartitionMetadataPath(root_, key);
    std::error_code filesystemError;
    std::filesystem::create_directories(payloadFile.parent_path(), filesystemError);
    if (filesystemError)
    {
        error = "cannot create code-partition cache directory '" + cachePathText(payloadFile.parent_path()) +
                "': " + filesystemError.message();
        return false;
    }
    if (!publishCodePartitionEntry(payloadFile, metadataFile, key, payload, error))
    {
        return false;
    }
    recordPrunePublication(root_, 'p', key, metadataFile, payload.size());
    return true;
}

bool CompilationArtifactCache::prune(std::uintmax_t maximumBytes, std::size_t& evictedEntries,
                                     std::uintmax_t& evictedBytes, std::string& error) const
{
    const CachePruneMeasurement measurement(lastPruneTelemetry_);
    evictedEntries = 0;
    evictedBytes = 0;
    error.clear();
    if (!enabled())
    {
        return true;
    }
    // The prune index lists what a walk of objects/ and partitions/ would find. When it cannot
    // be read or is not valid, the folders are walked as before.
    const CachePruneIndex index(root_);
    CachePruneIndexSnapshot snapshot;
    std::string indexError;
    if (!index.read(snapshot, indexError))
    {
        snapshot = CachePruneIndexSnapshot{};
    }
    std::vector<CachePruneEntry> entries;
    std::uintmax_t totalBytes = 0;
    if (snapshot.valid)
    {
        for (const CachePruneIndexRecord& record : snapshot.records)
        {
            totalBytes += record.size;
        }
    }
    else if (!collectPrunableEntries(root_ / "objects", ".obj", entries, totalBytes, error) ||
             !collectPrunableEntries(root_ / "partitions", ".plan", entries, totalBytes, error))
    {
        return false;
    }
    lastPruneTelemetry_.inspectedEntries = snapshot.valid ? snapshot.records.size() : entries.size();
    lastPruneTelemetry_.inspectedBytes = totalBytes;
    if (totalBytes <= maximumBytes)
    {
        // A directory walk must still repair the index, even with nothing to evict.
        if (!snapshot.valid)
        {
            rewritePruneIndex(index, snapshot, entries, std::vector<bool>(entries.size()), true);
        }
        return true;
    }
    if (snapshot.valid)
    {
        appendIndexedEntries(root_, snapshot, entries);
    }
    std::ranges::sort(entries,
                      [](const CachePruneEntry& left, const CachePruneEntry& right)
                      {
                          if (left.publication != right.publication)
                          {
                              return left.publication < right.publication;
                          }
                          return left.key < right.key;
                      });
    std::error_code filesystemError;
    // Entries evicted here or found gone; the index is rewritten without them.
    std::vector<bool> removed(entries.size(), false);
    for (std::size_t position = 0; position < entries.size(); ++position)
    {
        const CachePruneEntry& entry = entries[position];
        if (totalBytes <= maximumBytes)
        {
            break;
        }
        CacheEntryLock entryLock;
        if (!entryLock.acquire(entryLockPath(entry.payload), error))
        {
            return false;
        }
        filesystemError.clear();
        const std::uintmax_t currentSize = std::filesystem::file_size(entry.payload, filesystemError);
        if (filesystemError)
        {
            filesystemError.clear();
            // An indexed entry that is gone (removed by hand or by another process) stops counting,
            // as a walk of the folders would not have counted it.
            if (snapshot.valid)
            {
                totalBytes = entry.size > totalBytes ? 0 : totalBytes - entry.size;
            }
            removed[position] = true;
            continue;
        }
        std::filesystem::remove(entry.metadata, filesystemError);
        if (filesystemError)
        {
            error = "cannot evict artifact-cache metadata '" + cachePathText(entry.metadata) +
                    "': " + filesystemError.message();
            return false;
        }
        std::filesystem::remove(entry.payload, filesystemError);
        if (filesystemError)
        {
            error = "cannot evict artifact-cache payload '" + cachePathText(entry.payload) +
                    "': " + filesystemError.message();
            return false;
        }
        totalBytes = currentSize > totalBytes ? 0 : totalBytes - currentSize;
        removed[position] = true;
        ++evictedEntries;
        evictedBytes += currentSize;
        lastPruneTelemetry_.evictedEntries = evictedEntries;
        lastPruneTelemetry_.evictedBytes = evictedBytes;
    }
    // After a walk the index is regenerated from what the walk found; otherwise it is rewritten
    // only when entries left.
    if (!snapshot.valid || std::ranges::find(removed, true) != removed.end())
    {
        rewritePruneIndex(index, snapshot, entries, removed, !snapshot.valid);
    }
    return true;
}

const CachePruneTelemetry& CompilationArtifactCache::lastPruneTelemetry() const noexcept
{
    return lastPruneTelemetry_;
}

CompilationArtifactCacheScope::CompilationArtifactCacheScope(const CompilationArtifactCache& cache) noexcept
    : previous_(activeCache)
{
    activeCache = &cache;
}

CompilationArtifactCacheScope::~CompilationArtifactCacheScope()
{
    activeCache = previous_;
}

const CompilationArtifactCache* activeCompilationArtifactCache() noexcept
{
    return activeCache;
}
} // namespace nativesharp::llvm_backend
