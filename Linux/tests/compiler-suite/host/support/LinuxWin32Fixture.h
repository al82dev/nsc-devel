#pragma once

// Linux (S1-12): the Win32 file calls that the Host.Basic and Host.Source fixtures use to create, read and clean up
// their own fixture files, with their POSIX meaning (as tests/support/LinuxPortability.h does for the C runtime,
// docs/PARITY.md A0). They prepare and inspect fixtures only; the product under test is never routed through them.
// Linux has no share modes: the share argument is ignored, and the cases whose subject is an exclusive share-mode lock
// are n/a in their modules. A HANDLE carries a file descriptor plus one; INVALID_HANDLE_VALUE is (HANDLE)-1.

#if defined(_WIN32)
#error "LinuxWin32Fixture.h is the Linux stand-in of Windows.h for the suite fixtures"
#endif

#include <cerrno>
#include <cstdint>
#include <filesystem>
#include <string>
#include <system_error>

#include <fcntl.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

using DWORD = std::uint32_t;
using BOOL = int;
using HANDLE = void*;
using LONG = long;

struct LARGE_INTEGER
{
    long long QuadPart = 0;
};

#ifndef TRUE
#define TRUE 1
#endif
#ifndef FALSE
#define FALSE 0
#endif

inline HANDLE const INVALID_HANDLE_VALUE = reinterpret_cast<HANDLE>(static_cast<std::intptr_t>(-1));

// The legacy Win32 path limit; the long-path cases of the fixtures exceed it on Linux too.
constexpr DWORD MAX_PATH = 260U;
constexpr DWORD GENERIC_READ = 0x80000000U;
constexpr DWORD GENERIC_WRITE = 0x40000000U;
constexpr DWORD FILE_SHARE_READ = 0x1U;
constexpr DWORD FILE_SHARE_WRITE = 0x2U;
constexpr DWORD FILE_SHARE_DELETE = 0x4U;
constexpr DWORD CREATE_NEW = 1U;
constexpr DWORD CREATE_ALWAYS = 2U;
constexpr DWORD OPEN_EXISTING = 3U;
constexpr DWORD OPEN_ALWAYS = 4U;
constexpr DWORD FILE_ATTRIBUTE_DIRECTORY = 0x10U;
constexpr DWORD FILE_ATTRIBUTE_NORMAL = 0x80U;
constexpr DWORD INVALID_FILE_ATTRIBUTES = 0xFFFFFFFFU;
constexpr DWORD MOVEFILE_REPLACE_EXISTING = 0x1U;
constexpr DWORD MOVEFILE_WRITE_THROUGH = 0x8U;
constexpr DWORD ERROR_SUCCESS = 0U;
constexpr DWORD ERROR_FILE_NOT_FOUND = 2U;
constexpr DWORD ERROR_PATH_NOT_FOUND = 3U;
constexpr DWORD ERROR_ACCESS_DENIED = 5U;
constexpr DWORD ERROR_WRITE_FAULT = 29U;
constexpr DWORD ERROR_ALREADY_EXISTS = 183U;

namespace nsc::suite::linux_win32
{
inline DWORD& lastError() noexcept
{
    thread_local DWORD value = ERROR_SUCCESS;
    return value;
}

// The Win32 code of the errno values the fixtures can meet; any other value is reported as the errno itself.
inline DWORD fromErrno(int value) noexcept
{
    switch (value)
    {
    case ENOENT: return ERROR_FILE_NOT_FOUND;
    case ENOTDIR: return ERROR_PATH_NOT_FOUND;
    case EACCES: return ERROR_ACCESS_DENIED;
    case EPERM: return ERROR_ACCESS_DENIED;
    case EEXIST: return ERROR_ALREADY_EXISTS;
    case EIO: return ERROR_WRITE_FAULT;
    default: return static_cast<DWORD>(value);
    }
}

inline BOOL failWithErrno() noexcept
{
    lastError() = fromErrno(errno);
    return FALSE;
}

inline std::string narrow(const wchar_t* path)
{
    return std::filesystem::path(path).string();
}

inline int descriptorOf(HANDLE handle) noexcept
{
    return static_cast<int>(reinterpret_cast<std::intptr_t>(handle)) - 1;
}

inline HANDLE handleOf(int descriptor) noexcept
{
    return reinterpret_cast<HANDLE>(static_cast<std::intptr_t>(descriptor) + 1);
}
}

inline DWORD GetLastError() noexcept
{
    return nsc::suite::linux_win32::lastError();
}

inline void SetLastError(DWORD value) noexcept
{
    nsc::suite::linux_win32::lastError() = value;
}

inline HANDLE CreateFileW(const char* path, DWORD access, DWORD, void*, DWORD disposition, DWORD, void*)
{
    int flags = O_CLOEXEC;
    if ((access & GENERIC_READ) != 0 && (access & GENERIC_WRITE) != 0)
    {
        flags |= O_RDWR;
    }
    else if ((access & GENERIC_WRITE) != 0)
    {
        flags |= O_WRONLY;
    }
    else
    {
        flags |= O_RDONLY;
    }
    if (disposition == CREATE_ALWAYS)
    {
        flags |= O_CREAT | O_TRUNC;
    }
    else if (disposition == CREATE_NEW)
    {
        flags |= O_CREAT | O_EXCL;
    }
    else if (disposition == OPEN_ALWAYS)
    {
        flags |= O_CREAT;
    }
    const int descriptor = ::open(path, flags, 0666);
    if (descriptor < 0)
    {
        nsc::suite::linux_win32::failWithErrno();
        return INVALID_HANDLE_VALUE;
    }
    struct stat status{};
    if (::fstat(descriptor, &status) == 0 && S_ISDIR(status.st_mode))
    {
        ::close(descriptor);
        nsc::suite::linux_win32::lastError() = ERROR_ACCESS_DENIED;
        return INVALID_HANDLE_VALUE;
    }
    return nsc::suite::linux_win32::handleOf(descriptor);
}

inline HANDLE CreateFileW(const wchar_t* path, DWORD access, DWORD share, void* security, DWORD disposition,
    DWORD attributes, void* templateFile)
{
    return CreateFileW(nsc::suite::linux_win32::narrow(path).c_str(), access, share, security, disposition,
        attributes, templateFile);
}

inline BOOL CloseHandle(HANDLE handle) noexcept
{
    if (::close(nsc::suite::linux_win32::descriptorOf(handle)) != 0)
    {
        return nsc::suite::linux_win32::failWithErrno();
    }
    return TRUE;
}

inline BOOL ReadFile(HANDLE handle, void* buffer, DWORD count, DWORD* read, void*) noexcept
{
    std::size_t total = 0;
    auto* bytes = static_cast<char*>(buffer);
    while (total < count)
    {
        const ssize_t result = ::read(nsc::suite::linux_win32::descriptorOf(handle), bytes + total, count - total);
        if (result < 0 && errno == EINTR)
        {
            continue;
        }
        if (result < 0)
        {
            return nsc::suite::linux_win32::failWithErrno();
        }
        if (result == 0)
        {
            break;
        }
        total += static_cast<std::size_t>(result);
    }
    if (read != nullptr)
    {
        *read = static_cast<DWORD>(total);
    }
    return TRUE;
}

inline BOOL WriteFile(HANDLE handle, const void* buffer, DWORD count, DWORD* written, void*) noexcept
{
    std::size_t total = 0;
    const auto* bytes = static_cast<const char*>(buffer);
    while (total < count)
    {
        const ssize_t result = ::write(nsc::suite::linux_win32::descriptorOf(handle), bytes + total, count - total);
        if (result < 0 && errno == EINTR)
        {
            continue;
        }
        if (result < 0)
        {
            return nsc::suite::linux_win32::failWithErrno();
        }
        total += static_cast<std::size_t>(result);
    }
    if (written != nullptr)
    {
        *written = static_cast<DWORD>(total);
    }
    return TRUE;
}

inline BOOL FlushFileBuffers(HANDLE handle) noexcept
{
    if (::fsync(nsc::suite::linux_win32::descriptorOf(handle)) != 0)
    {
        return nsc::suite::linux_win32::failWithErrno();
    }
    return TRUE;
}

inline BOOL GetFileSizeEx(HANDLE handle, LARGE_INTEGER* size) noexcept
{
    struct stat status{};
    if (::fstat(nsc::suite::linux_win32::descriptorOf(handle), &status) != 0)
    {
        return nsc::suite::linux_win32::failWithErrno();
    }
    size->QuadPart = static_cast<long long>(status.st_size);
    return TRUE;
}

inline DWORD GetFileAttributesW(const char* path) noexcept
{
    struct stat status{};
    if (::lstat(path, &status) != 0)
    {
        nsc::suite::linux_win32::failWithErrno();
        return INVALID_FILE_ATTRIBUTES;
    }
    return S_ISDIR(status.st_mode) ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL;
}

inline DWORD GetFileAttributesW(const wchar_t* path)
{
    return GetFileAttributesW(nsc::suite::linux_win32::narrow(path).c_str());
}

inline BOOL DeleteFileW(const char* path) noexcept
{
    if (::unlink(path) != 0)
    {
        return nsc::suite::linux_win32::failWithErrno();
    }
    return TRUE;
}

inline BOOL RemoveDirectoryW(const char* path) noexcept
{
    if (::rmdir(path) != 0)
    {
        return nsc::suite::linux_win32::failWithErrno();
    }
    return TRUE;
}

inline BOOL CreateDirectoryW(const char* path, void*) noexcept
{
    if (::mkdir(path, 0777) != 0)
    {
        return nsc::suite::linux_win32::failWithErrno();
    }
    return TRUE;
}

// MOVEFILE_REPLACE_EXISTING is what rename does; without it an existing destination is refused, as on Windows.
inline BOOL MoveFileExW(const char* source, const char* destination, DWORD flags) noexcept
{
    if ((flags & MOVEFILE_REPLACE_EXISTING) == 0)
    {
        struct stat status{};
        if (::lstat(destination, &status) == 0)
        {
            nsc::suite::linux_win32::lastError() = ERROR_ALREADY_EXISTS;
            return FALSE;
        }
    }
    if (::rename(source, destination) != 0)
    {
        return nsc::suite::linux_win32::failWithErrno();
    }
    return TRUE;
}

inline DWORD GetCurrentProcessId() noexcept
{
    return static_cast<DWORD>(::getpid());
}

inline unsigned long long GetTickCount64() noexcept
{
    timespec now{};
    ::clock_gettime(CLOCK_MONOTONIC, &now);
    return static_cast<unsigned long long>(now.tv_sec) * 1000ULL +
        static_cast<unsigned long long>(now.tv_nsec) / 1000000ULL;
}

// Without an attached debugger OutputDebugStringA shows nothing; the fixtures use it only for diagnostics.
inline void OutputDebugStringA(const char*) noexcept
{
}

// The standard handles are descriptors 0, 1 and 2.
constexpr DWORD STD_INPUT_HANDLE = static_cast<DWORD>(-10);
constexpr DWORD STD_OUTPUT_HANDLE = static_cast<DWORD>(-11);
constexpr DWORD STD_ERROR_HANDLE = static_cast<DWORD>(-12);

inline HANDLE GetStdHandle(DWORD which) noexcept
{
    if (which == STD_INPUT_HANDLE)
    {
        return nsc::suite::linux_win32::handleOf(STDIN_FILENO);
    }
    if (which == STD_OUTPUT_HANDLE)
    {
        return nsc::suite::linux_win32::handleOf(STDOUT_FILENO);
    }
    return nsc::suite::linux_win32::handleOf(STDERR_FILENO);
}

// ExitProcess ends the process with the code and without returning; _exit is its POSIX form.
[[noreturn]] inline void ExitProcess(DWORD code) noexcept
{
    ::_exit(static_cast<int>(code & 0xFFU));
}

// SetErrorMode suppresses the Windows error dialogs of a crashing child; Linux shows none, so it does nothing.
constexpr DWORD SEM_FAILCRITICALERRORS = 0x0001U;
constexpr DWORD SEM_NOGPFAULTERRORBOX = 0x0002U;
constexpr DWORD SEM_NOOPENFILEERRORBOX = 0x8000U;

inline DWORD SetErrorMode(DWORD) noexcept
{
    return 0;
}
