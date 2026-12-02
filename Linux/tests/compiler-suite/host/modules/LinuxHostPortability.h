#pragma once

#include <filesystem>
#include <string>

// Linux (S1-15, PARITY.md A0): the few Win32 names that the end-to-end modules use for unique folder names and
// exit codes, with their POSIX meaning, and the suffix of the executables that `nsc build` publishes.

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

namespace nsc::suite::host_portability
{
inline constexpr const char* kExecutableSuffix = ".exe";
}
#else
#include <chrono>
#include <cstdint>

#include <dlfcn.h>
#include <unistd.h>

using DWORD = std::uint32_t;
using BOOL = int;
using HMODULE = void*;
using FARPROC = void*;

#ifndef FALSE
#define FALSE 0
#endif
#ifndef TRUE
#define TRUE 1
#endif
// The C calling convention is the only one of x86-64 Linux.
#ifndef __cdecl
#define __cdecl
#endif

// Shared libraries: LoadLibraryW/GetProcAddress/FreeLibrary are dlopen/dlsym/dlclose.
inline HMODULE LoadLibraryW(const char* path)
{
    return ::dlopen(path, RTLD_NOW | RTLD_LOCAL);
}

inline FARPROC GetProcAddress(HMODULE module, const char* name)
{
    return ::dlsym(module, name);
}

inline BOOL FreeLibrary(HMODULE module)
{
    return ::dlclose(module) == 0 ? TRUE : FALSE;
}

inline DWORD GetCurrentProcessId()
{
    return static_cast<DWORD>(::getpid());
}

inline std::uint64_t GetTickCount64()
{
    const std::chrono::steady_clock::duration elapsed = std::chrono::steady_clock::now().time_since_epoch();
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count());
}

namespace nsc::suite::host_portability
{
// Linux executables have no extension.
inline constexpr const char* kExecutableSuffix = "";
}
#endif

namespace nsc::suite::host_portability
{
// Linux (S1-18, PARITY.md A2): the end-to-end cases select NSLink, the linker the Windows suite is configured with.
// The suite linker of Linux is the one NSC_SUITE_NSLINK_EXECUTABLE names: nslink when one is configured, otherwise
// LLD (ld.lld), which `nsc build` selects as --linker LLD. On Windows the selection stays NSLink.
inline std::wstring suiteLinkerSelection(const std::filesystem::path& linker)
{
#if defined(_WIN32)
    static_cast<void>(linker);
    return L"NSLink";
#else
    return linker.stem() == "nslink" ? L"NSLink" : L"LLD";
#endif
}
}
