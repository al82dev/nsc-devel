#include "nativesharp/Basic/ArtifactTransaction.h"
#include "Internal/ArtifactCommitState.h"
#include "nativesharp/Basic/HostSystem.h"

#include <atomic>
#include <fstream>
#include <system_error>

namespace nativesharp::basic
{
namespace
{
std::atomic<unsigned long long> transactionOrdinal = 0;

std::string pathText(const std::filesystem::path& path)
{
    const std::u8string encoded = path.u8string();
    return std::string(reinterpret_cast<const char*>(encoded.data()), encoded.size());
}

bool ensureDirectory(const std::filesystem::path& directory, std::string& error)
{
    // An output named without a folder is written in the current folder, which exists.
    if (directory.empty())
    {
        return true;
    }
    std::error_code filesystemError;
    std::filesystem::create_directories(directory, filesystemError);
    if (!filesystemError) return true;
    error = "output directory creation failed for '" + pathText(directory) + "': " + filesystemError.message();
    return false;
}
bool destinationCanBeReplaced(const std::filesystem::path& path, std::string& error)
{
    std::error_code filesystemError;
    const std::filesystem::file_status status = std::filesystem::symlink_status(path, filesystemError);
    if (filesystemError == std::errc::no_such_file_or_directory) return true;
    if (filesystemError)
    {
        error = "artifact destination preflight failed for '" + pathText(path) + "': " +
            filesystemError.message();
        return false;
    }
    if (!std::filesystem::exists(status) || std::filesystem::is_regular_file(status)) return true;
    error = "artifact destination preflight failed for '" + pathText(path) +
        "': destination-not-regular";
    return false;
}
bool removeNoThrow(const std::filesystem::path& path) noexcept
{
    if (path.empty()) return true;
    std::error_code removalError;
    std::filesystem::remove(path, removalError);
    return !removalError;
}
}

std::string_view outputFailureKindName(OutputFailureKind kind) noexcept
{
    switch (kind)
    {
    case OutputFailureKind::None: return "none";
    case OutputFailureKind::PathLimit: return "path-limit";
    case OutputFailureKind::MissingComponent: return "missing-component";
    case OutputFailureKind::PermissionDenied: return "permission-denied";
    case OutputFailureKind::FileLocked: return "file-locked";
    case OutputFailureKind::InsufficientSpace: return "insufficient-space";
    case OutputFailureKind::IoError: return "io-error";
    }
    return "io-error";
}

ArtifactTransaction::ArtifactTransaction() = default;

ArtifactTransaction::~ArtifactTransaction()
{
    std::error_code ignored;
    if (!stagingRoot_.empty()) std::filesystem::remove_all(stagingRoot_, ignored);
}

bool ArtifactTransaction::ensureStaging(std::string& error)
{
    if (!stagingRoot_.empty()) return true;
    std::error_code filesystemError;
    const std::filesystem::path root = std::filesystem::temp_directory_path(filesystemError);
    if (filesystemError)
    {
        error = "cannot resolve NativeSharp artifact staging directory: " + filesystemError.message();
        return false;
    }
    const unsigned long process = hostProcessId();
    for (unsigned attempt = 0; attempt != 100; ++attempt)
    {
        stagingRoot_ = root / ("nsc-artifacts-" + std::to_string(process) + "-" +
            std::to_string(transactionOrdinal.fetch_add(1, std::memory_order_relaxed)) + "-" +
            std::to_string(attempt));
        filesystemError.clear();
        if (std::filesystem::create_directory(stagingRoot_, filesystemError)) return true;
        if (filesystemError != std::errc::file_exists) break;
    }
    error = "cannot create NativeSharp artifact staging directory: " + filesystemError.message();
    stagingRoot_.clear();
    return false;
}

bool ArtifactTransaction::add(
    const std::filesystem::path& destination, std::filesystem::path& stage, std::string& error)
{
    error.clear();
    if (destination.empty())
    {
        error = "artifact transaction destination is empty";
        return false;
    }
    if (!ensureStaging(error)) return false;
    // Linkers persist the output basename inside artifacts (the soname of a shared library, the
    // object names of an archive). Keep isolation in a per-entry directory instead of prefixing
    // the filename, otherwise a later rename publishes internally stale names such as
    // `0-libProduct.so`.
    stage = stagingRoot_ / std::to_string(entries_.size()) / destination.filename();
    if (!ensureDirectory(stage.parent_path(), error)) return false;
    entries_.push_back(Entry{destination, stage});
    return true;
}

bool ArtifactTransaction::addStaged(const std::filesystem::path& destination,
    const std::filesystem::path& stage, std::string& error)
{
    error.clear();
    if (destination.empty() || stage.empty())
    {
        error = "artifact transaction destination or stage is empty";
        return false;
    }
    entries_.push_back(Entry{destination, stage});
    return true;
}

bool ArtifactTransaction::addStagedNoReplace(const std::filesystem::path& destination,
    const std::filesystem::path& stage, std::string& error)
{
    if (!addStaged(destination, stage, error)) return false;
    entries_.back().noReplace = true;
    return true;
}

bool ArtifactTransaction::prepareCommitEntry(
    std::size_t index,
    std::vector<detail::ArtifactCommitState>& states,
    const std::string& suffix,
    std::string& error)
{
    const Entry& entry = entries_[index];
    std::error_code filesystemError;
    if (!std::filesystem::is_regular_file(entry.stage, filesystemError) || filesystemError)
    {
        error = "artifact transaction stage is missing: '" + pathText(entry.stage) + "'";
        return false;
    }
    if (!ensureDirectory(entry.destination.parent_path(), error)) return false;
    if (!destinationCanBeReplaced(entry.destination, error)) return false;
    states[index].sibling = entry.destination;
    states[index].sibling += suffix + ".new";
    states[index].backup = entry.destination;
    states[index].backup += suffix + ".old";
    std::filesystem::copy_file(
        entry.stage,
        states[index].sibling,
        std::filesystem::copy_options::overwrite_existing,
        filesystemError);
    if (!filesystemError) return true;
    error = "artifact staging copy failed for '" + pathText(entry.destination) + "': " +
        filesystemError.message();
    return false;
}

bool ArtifactTransaction::installCommitEntry(
    std::size_t index,
    std::vector<detail::ArtifactCommitState>& states,
    std::string& error)
{
    const Entry& entry = entries_[index];
    detail::ArtifactCommitState& state = states[index];
    std::error_code filesystemError;
    if (entry.noReplace)
    {
        std::filesystem::create_hard_link(state.sibling, entry.destination, filesystemError);
        if (filesystemError)
        {
            error = filesystemError.message();
            return false;
        }
        state.installed = true;
        removeNoThrow(state.sibling);
        return true;
    }
    state.hadDestination = std::filesystem::exists(entry.destination, filesystemError);
    if (state.hadDestination)
    {
        std::filesystem::rename(entry.destination, state.backup, filesystemError);
        state.backedUp = !filesystemError;
    }
    if (filesystemError)
    {
        error = filesystemError.message();
        return false;
    }
    std::filesystem::rename(state.sibling, entry.destination, filesystemError);
    if (filesystemError)
    {
        error = filesystemError.message();
        return false;
    }
    state.installed = true;
    return true;
}

void ArtifactTransaction::rollbackCommit(
    std::vector<detail::ArtifactCommitState>& states,
    std::string& error)
{
    const std::string commitError = error;
    bool rollbackFailed = false;
    for (std::size_t reverse = entries_.size(); reverse != 0; --reverse)
    {
        const std::size_t index = reverse - 1U;
        const Entry& entry = entries_[index];
        detail::ArtifactCommitState& state = states[index];
        // EN: LKF-240: a new artifact with no previous version is removed; if that fails the
        //     destination keeps the new file, so the rollback is incomplete.
        // ES: LKF-240: un artefacto nuevo sin versión anterior se elimina; si falla, el destino
        //     conserva el archivo nuevo y el rollback queda incompleto.
        if (state.installed && !removeNoThrow(entry.destination) && !state.backedUp) rollbackFailed = true;
        if (state.backedUp)
        {
            std::error_code filesystemError;
            std::filesystem::rename(state.backup, entry.destination, filesystemError);
            rollbackFailed = rollbackFailed || static_cast<bool>(filesystemError);
        }
        removeNoThrow(state.sibling);
    }
    error = commitError + (rollbackFailed ? "; rollback-incomplete" : "; rollback-complete");
}

bool ArtifactTransaction::commit(std::string& error)
{
    error.clear();
    if (committed_)
    {
        error = "artifact transaction was already committed";
        return false;
    }
    if (entries_.empty())
    {
        committed_ = true;
        return true;
    }

    std::vector<detail::ArtifactCommitState> states(entries_.size());
    // EN: LKF-241: the sibling and backup names carry the process id as well as the ordinal, so two
    //     processes publishing the same destination do not reuse each other's names.
    // ES: LKF-241: los nombres hermano y de respaldo llevan el id del proceso además del ordinal, así
    //     que dos procesos que publican el mismo destino no reutilizan los nombres del otro.
    const unsigned long suffixProcess = hostProcessId();
    const std::string suffix = ".nsc-transaction-" + std::to_string(suffixProcess) + "-" +
        std::to_string(transactionOrdinal.fetch_add(1, std::memory_order_relaxed));
    for (std::size_t index = 0; index < entries_.size(); ++index)
    {
        if (prepareCommitEntry(index, states, suffix, error)) continue;
        for (const detail::ArtifactCommitState& state : states)
        {
            removeNoThrow(state.sibling);
            removeNoThrow(state.backup);
        }
        return false;
    }

    for (std::size_t index = 0; index < entries_.size(); ++index)
    {
        if (installCommitEntry(index, states, error)) continue;
        rollbackCommit(states, error);
        return false;
    }

    for (const detail::ArtifactCommitState& state : states) removeNoThrow(state.backup);
    committed_ = true;
    return true;
}

bool writeFileTransactionally(const std::filesystem::path& destination,
    std::span<const std::uint8_t> bytes, std::string& error)
{
    ArtifactTransaction transaction;
    std::filesystem::path stage;
    if (!transaction.add(destination, stage, error)) return false;
    std::ofstream stream(stage, std::ios::binary | std::ios::trunc);
    if (!stream)
    {
        error = "cannot open staged artifact '" + pathText(stage) + "'";
        return false;
    }
    stream.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    stream.close();
    if (!stream)
    {
        error = "cannot finish staged artifact '" + pathText(stage) + "'";
        return false;
    }
    return transaction.commit(error);
}

bool writeTextTransactionally(
    const std::filesystem::path& destination, std::string_view text, std::string& error)
{
    return writeFileTransactionally(destination,
        std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(text.data()), text.size()), error);
}

bool seedArtifactStage(const std::filesystem::path& source,
    const std::filesystem::path& stage, std::string& error)
{
    error.clear();
    if (source.empty() || stage.empty())
    {
        error = "artifact seed source or stage is empty";
        return false;
    }
    // A missing source leaves nothing to seed; libstdc++ reports it with an error code, which is not a failure.
    std::error_code filesystemError;
    const std::filesystem::file_status sourceStatus = std::filesystem::status(source, filesystemError);
    if (sourceStatus.type() == std::filesystem::file_type::not_found)
    {
        return true;
    }
    if (filesystemError)
    {
        error = "artifact seed source cannot be inspected '" + pathText(source) + "': " + filesystemError.message();
        return false;
    }
    if (sourceStatus.type() != std::filesystem::file_type::regular)
    {
        return true;
    }
    if (!ensureDirectory(stage.parent_path(), error)) return false;
    std::filesystem::copy_file(source, stage,
        std::filesystem::copy_options::overwrite_existing, filesystemError);
    if (!filesystemError) return true;
    error = "artifact seed copy failed for '" + pathText(stage) + "': " + filesystemError.message();
    return false;
}
}
