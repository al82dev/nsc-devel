#include "nativesharp/Basic/ArtifactTransaction.h"
#include "Internal/ArtifactCommitState.h"
#include "nativesharp/Basic/HostSystem.h"

#include <atomic>
#include <cerrno>
#include <fstream>
#include <system_error>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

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
// EN: Removes a file the transaction may have left (a sibling or a backup). Like DeleteFileW in the Windows tree it
//     never removes a directory, so an unrelated directory that occupies the name stays for the caller to see.
// ES: Elimina un archivo que la transaccion pudo dejar (un hermano o un respaldo). Como DeleteFileW en el arbol de
//     Windows nunca elimina un directorio, asi que un directorio ajeno que ocupa el nombre queda a la vista.
bool removeNoThrow(const std::filesystem::path& path) noexcept
{
    if (path.empty()) return true;
    if (::unlink(path.c_str()) == 0) return true;
    return errno == ENOENT;
}

// EN: The categories of the contract for a POSIX error: the remedy the user needs, as the Windows tree classifies
//     its Win32 errors. A directory where a file is written (EISDIR) is refused like ERROR_ACCESS_DENIED there.
// ES: Las categorias del contrato para un error POSIX: el remedio que necesita el usuario, como el arbol de Windows
//     clasifica sus errores Win32. Un directorio donde se escribe un archivo (EISDIR) se rechaza como alla.
OutputFailureKind classifyPosixOutputError(int code) noexcept
{
    switch (code)
    {
    case ENAMETOOLONG: return OutputFailureKind::PathLimit;
    case ENOENT:
    case ENOTDIR: return OutputFailureKind::MissingComponent;
    case EACCES:
    case EPERM:
    case EROFS:
    case EISDIR: return OutputFailureKind::PermissionDenied;
    case ETXTBSY:
    case EBUSY: return OutputFailureKind::FileLocked;
    case ENOSPC:
    case EDQUOT:
    case EFBIG: return OutputFailureKind::InsufficientSpace;
    default: return OutputFailureKind::IoError;
    }
}

bool failPosix(std::string_view operation, const std::filesystem::path& path, int code, std::string& error)
{
    error = std::string(operation) + " failed for '" + pathText(path) + "': " +
        std::string(outputFailureKindName(classifyPosixOutputError(code))) + " (errno " + std::to_string(code) +
        ")";
    return false;
}

// EN: Copies `source` over `destination` and flushes it to the device, as CopyFileW and FlushFileBuffers do in
//     the Windows tree, so a failure keeps its errno (std::filesystem::copy_file reports EINVAL for a directory on
//     either side). Returns 0 or the errno of the failed step.
// ES: Copia `source` sobre `destination` y la vacia al dispositivo, como CopyFileW y FlushFileBuffers en el arbol
//     de Windows, para que una falla conserve su errno (std::filesystem::copy_file reporta EINVAL para un
//     directorio en cualquier lado). Devuelve 0 o el errno del paso que fallo.
int copyFileFlushed(const std::filesystem::path& source, const std::filesystem::path& destination) noexcept
{
    const int input = ::open(source.c_str(), O_RDONLY | O_CLOEXEC);
    if (input < 0) return errno;
    struct stat sourceStatus{};
    if (::fstat(input, &sourceStatus) != 0)
    {
        const int code = errno;
        ::close(input);
        return code;
    }
    if (!S_ISREG(sourceStatus.st_mode))
    {
        ::close(input);
        return S_ISDIR(sourceStatus.st_mode) ? EISDIR : EINVAL;
    }
    const int output = ::open(destination.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC,
        sourceStatus.st_mode & 0777);
    if (output < 0)
    {
        const int code = errno;
        ::close(input);
        return code;
    }
    int code = 0;
    char buffer[65536];
    for (;;)
    {
        const ssize_t got = ::read(input, buffer, sizeof(buffer));
        if (got == 0) break;
        if (got < 0)
        {
            if (errno == EINTR) continue;
            code = errno;
            break;
        }
        ssize_t written = 0;
        while (written < got)
        {
            const ssize_t step = ::write(output, buffer + written, static_cast<std::size_t>(got - written));
            if (step < 0)
            {
                if (errno == EINTR) continue;
                code = errno;
                break;
            }
            written += step;
        }
        if (code != 0) break;
    }
    if (code == 0)
    {
        if (::fsync(output) != 0) code = errno;
    }
    ::close(input);
    if (::close(output) != 0)
    {
        if (code == 0) code = errno;
    }
    return code;
}

bool copyToSibling(const std::filesystem::path& source, const std::filesystem::path& destination,
    std::string& error)
{
    const int code = copyFileFlushed(source, destination);
    if (code == 0) return true;
    return failPosix("artifact staging copy", destination, code, error);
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
    removeNoThrow(states[index].sibling);
    removeNoThrow(states[index].backup);
    return copyToSibling(entry.stage, states[index].sibling, error);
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
    // A missing source leaves nothing to seed; any other source is copied, and a source that is not a file fails
    // the copy with its classified error, as in the Windows tree.
    struct stat sourceStatus{};
    if (::stat(source.c_str(), &sourceStatus) != 0)
    {
        const int code = errno;
        if (code == ENOENT) return true;
        return failPosix("artifact inspection", source, code, error);
    }
    if (!ensureDirectory(stage.parent_path(), error)) return false;
    return copyToSibling(source, stage, error);
}
}
