#include "CacheEntryLock.h"

#include "ArtifactCacheFilesystemPath.h"

#include <chrono>
#include <system_error>
#include <thread>

namespace nativesharp::llvm_backend
{
CacheEntryLock::~CacheEntryLock()
{
#if defined(_WIN32)
    if (handle_ != INVALID_HANDLE_VALUE)
    {
        ::CloseHandle(handle_);
    }
#endif
}

namespace
{
// EN: UTF-8 text for diagnostics; `path::string()` threw for names outside the active code page (T08-002).
// ES: Texto UTF-8 para diagnosticos; `path::string()` lanzaba con nombres fuera de la pagina activa (T08-002).
[[maybe_unused]] std::string lockPathText(const std::filesystem::path& path)
{
    const std::u8string encoded = path.u8string();
    return std::string(reinterpret_cast<const char*>(encoded.data()), encoded.size());
}
} // namespace

bool CacheEntryLock::acquire(const std::filesystem::path& path, std::string& error)
{
#if defined(_WIN32)
    // Tie removal to our exclusive handle. A path-based delete after CloseHandle
    // races the next owner and can remove a path even when acquisition failed.
    const auto lockPath = extendedWindowsPath(path);
    constexpr unsigned attempts = 3000;
    for (unsigned attempt = 0; attempt < attempts; ++attempt)
    {
        handle_ = ::CreateFileW(lockPath.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS,
                                FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
        if (handle_ != INVALID_HANDLE_VALUE)
        {
            return true;
        }
        const unsigned long failure = ::GetLastError();
        // During the last close Windows can briefly report access denied instead
        // of a sharing violation. Attribute queries can also fail while the
        // lock is delete-pending. Use the same timeout as for sharing violations.
        if (failure == ERROR_ACCESS_DENIED)
        {
            const DWORD attributes = ::GetFileAttributesW(lockPath.c_str());
            if (attributes == INVALID_FILE_ATTRIBUTES ||
                ((attributes & FILE_ATTRIBUTE_TEMPORARY) != 0 &&
                 (attributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_READONLY)) == 0))
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
                continue;
            }
        }
        if (failure != ERROR_SHARING_VIOLATION && failure != ERROR_LOCK_VIOLATION)
        {
            error = "cannot lock artifact-cache entry '" + lockPathText(path) + "' (Win32 error " +
                    std::to_string(failure) + ")";
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    error = "timed out waiting for artifact-cache entry '" + lockPathText(path) + "'";
    return false;
#else
    lock_ = std::unique_lock(globalMutex_);
    (void)path;
    (void)error;
    return true;
#endif
}
} // namespace nativesharp::llvm_backend
