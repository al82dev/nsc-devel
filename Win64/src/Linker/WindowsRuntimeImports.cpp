#include "nativesharp/Linker/WindowsRuntimeImports.h"

#include "Internal/PlannedLibrary.h"
#include "../LLVM/Internal/CacheVerifySwitch.h"

#include "nativesharp/Basic/Sha256.h"
#include "nativesharp/LLVM/CompilationArtifactCache.h"
#include "nativesharp/Linker/CoffArchiveVerifier.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <mutex>
#include <unordered_set>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>
#endif

namespace nativesharp::linker
{
namespace
{
constexpr auto kCanonicalImportLibraryNames = std::to_array<std::string_view>(
    {"KERNEL32.import.lib", "KERNELBASE.import.lib", "SHELL32.import.lib", "UCRTBASE.import.lib"});

std::filesystem::path currentExecutablePath()
{
#ifdef _WIN32
    std::wstring buffer(32768, L'\0');
    const DWORD length = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
    if (length != 0 && length < buffer.size())
    {
        buffer.resize(length);
        return std::filesystem::path(buffer);
    }
#endif
    return {};
}

std::filesystem::path canonicalImportLibraryDirectory()
{
#ifdef _WIN32
    char* overridePath = nullptr;
    std::size_t length = 0;
    if (_dupenv_s(&overridePath, &length, "NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY") == 0 &&
        overridePath != nullptr)
    {
        std::filesystem::path result(overridePath);
        std::free(overridePath);
        if (!result.empty())
        {
            return result;
        }
    }
#else
    if (const char* overridePath = std::getenv("NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY"))
    {
        if (*overridePath != '\0')
        {
            return std::filesystem::path(overridePath);
        }
    }
#endif
    const std::filesystem::path executable = currentExecutablePath();
    if (!executable.empty())
    {
        const std::filesystem::path relative =
            executable.parent_path().parent_path() / "sdk" / "win64" / "import-libraries";
        std::error_code filesystemError;
        bool complete = true;
        for (const std::string_view name : kCanonicalImportLibraryNames)
        {
            if (!std::filesystem::is_regular_file(relative / name, filesystemError))
            {
                complete = false;
                break;
            }
        }
        if (complete)
        {
            return relative;
        }
    }
#ifdef NSC_DEFAULT_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY
    return std::filesystem::path(NSC_DEFAULT_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY);
#else
    return {};
#endif
}

std::string upperAscii(std::string_view text)
{
    std::string result(text);
    std::transform(result.begin(), result.end(), result.begin(),
                   [](unsigned char c)
                   {
                       return static_cast<char>(std::toupper(c));
                   });
    return result;
}

template <std::size_t Size>
void addSymbols(std::vector<PlannedLibrary>& planned, std::vector<std::unordered_set<std::string>>& seenByLibrary,
                std::map<std::string, std::size_t>& byUpperName, std::string_view dll,
                const std::array<std::string_view, Size>& symbols)
{
    const std::string upper = upperAscii(dll);
    const auto found = byUpperName.find(upper);
    std::size_t index;
    if (found == byUpperName.end())
    {
        index = planned.size();
        planned.push_back(PlannedLibrary{std::string(dll), {}});
        seenByLibrary.emplace_back();
        byUpperName.emplace(upper, index);
    }
    else
    {
        index = found->second;
    }
    auto& seen = seenByLibrary[index];
    auto& list = planned[index].symbols;
    for (const std::string_view symbol : symbols)
    {
        std::string name(symbol);
        if (seen.insert(name).second)
        {
            list.push_back(std::move(name));
        }
    }
}

void addSymbols(std::vector<PlannedLibrary>& planned, std::vector<std::unordered_set<std::string>>& seenByLibrary,
                std::map<std::string, std::size_t>& byUpperName, std::string_view dll,
                const std::vector<std::string>& symbols)
{
    const std::string upper = upperAscii(dll);
    const auto found = byUpperName.find(upper);
    std::size_t index;
    if (found == byUpperName.end())
    {
        index = planned.size();
        planned.push_back(PlannedLibrary{std::string(dll), {}});
        seenByLibrary.emplace_back();
        byUpperName.emplace(upper, index);
    }
    else
    {
        index = found->second;
    }
    auto& seen = seenByLibrary[index];
    auto& list = planned[index].symbols;
    for (const std::string& symbol : symbols)
    {
        if (seen.insert(symbol).second)
        {
            list.push_back(symbol);
        }
    }
}

auto kernel32FoundationSymbols()
{
    return std::to_array<std::string_view>(
        {"ExitProcess", "GetProcessHeap", "HeapAlloc", "HeapReAlloc", "HeapFree", "GetLastError", "GetStdHandle",
         "WriteFile", "TlsAlloc", "TlsFree", "TlsGetValue", "GetModuleHandleExA", "GetModuleHandleExW",
         "GetModuleFileNameW", "LoadLibraryExW", "LoadLibraryA", "GetProcAddress",
         // T08-D05: the C TLS alias loader activates the isolation manifest that packaging published for an
         // alias whose homonymous transitive dependencies live in a private assembly.
         "CreateActCtxW", "ActivateActCtx", "DeactivateActCtx", "ReleaseActCtx", "TlsSetValue", "RaiseException",
         // Stage 53.1 "Time" -- NativeClock's three raw wrappers (see
         // src/Runtime/WindowsRuntimeBuilder.cpp) import these directly from KERNEL32.dll.
         "QueryPerformanceCounter", "QueryPerformanceFrequency", "GetSystemTimeAsFileTime",
         // Stage 53.2 "Environment" -- Environment.TickCount64/ProcessorCount (see
         // src/Runtime/WindowsRuntimeBuilder.cpp) import these directly from KERNEL32.dll.
         "GetTickCount64", "GetActiveProcessorCount",
         // Stage 53.2b "Environment (variables)" -- Environment.GetEnvironmentVariable/
         // SetEnvironmentVariable (see src/Runtime/WindowsRuntimeBuilder.cpp) import these
         // directly from KERNEL32.dll.
         "GetEnvironmentVariableA", "SetEnvironmentVariableA",
         // Stage 53.3/T46 "Filesystem/Paths" -- existence checks use the W variant for UTF-8
         // paths; legacy mutation operations remain listed independently.
         "GetFileAttributesA", "GetFileAttributesW", "DeleteFileA", "DeleteFileW", "CreateDirectoryA",
         "CreateDirectoryW",
         // Stage 53.3b/T46 content operations. ReadAllText uses CreateFileW; other operations keep
         // their existing CreateFileA path until the complete SH48 filesystem conversion.
         // 2026-11-14: GetSize, ReadAllBytes, ReadBytes, WriteAllBytes, WriteAllText and AppendAllText
         // use CreateFileW too; CreateFileA stays for Process.Run output redirection.
         "CreateFileA", "CreateFileW", "GetFileSizeEx", "ReadFile",
         // Redirected Console.ReadLine previews blocks without consuming the next line.
         "GetFileType", "GetNamedPipeInfo", "PeekNamedPipe", "ReOpenFile", "SetFilePointerEx", "CloseHandle",
         "SetFilePointer",
         // Stage 53.4 "Filesystem/Paths (cierre)" -- Directory.Delete/Path.GetFullPath (see
         // src/Runtime/WindowsRuntimeBuilder.cpp) import these directly from KERNEL32.dll.
         "RemoveDirectoryA", "RemoveDirectoryW", "GetFullPathNameW",
         // Bloque 4, fase A -- Environment.CurrentDirectory. ESTA LISTA ES EL DECIMO SITIO QUE HAY
         // QUE TOCAR, y no estaba en la tabla del doc 100: declarar el import con LLVMAddFunction
         // en WindowsRuntimeBuilder NO basta. Esa declaracion solo dice "existe un simbolo con
         // este nombre"; quien le dice al enlazador de que DLL sacarlo es esta lista, que alimenta
         // la biblioteca de importacion.
         //
         // Sin esta linea el compilador construye e instala sin una queja, y despues TODOS los
         // programas fallan al enlazar con "undefined symbol: GetCurrentDirectoryA" -- porque el
         // objeto de runtime va dentro de cada ejecutable, asi que un import que falta no rompe la
         // funcion que lo usa: rompe el enlace de todo. Medido el 2026-09-02: 86 de 86 trabajos
         // con "build failed".
         "GetCurrentDirectoryA",
         // Bloque 4, fase C -- Process.Run. WaitForSingleObject y CloseHandle ya estaban (los
         // hilos de Stage 54.1 los importan), asi que solo faltan estos dos.
         "CreateProcessA", "GetExitCodeProcess",
         // Stage 53.5 "Command-line arguments" -- Environment.GetCommandLineArgCount/
         // GetCommandLineArgs (see src/Runtime/WindowsRuntimeBuilder.cpp) import these directly
         // from KERNEL32.dll. CommandLineToArgvW itself lives in SHELL32.dll, not here -- see the
         // separate shell32Library block below.
         "GetCommandLineW", "WideCharToMultiByte"});
}

auto kernel32PlatformSymbols()
{
    return std::to_array<std::string_view>(
        {"MultiByteToWideChar", "LocalFree",
         // Stage 53.6 "Enumeracion de directorios" -- Directory.GetFileCount/GetFiles/
         // GetDirectoryCount/GetDirectories (see src/Runtime/WindowsRuntimeBuilder.cpp) import
         // these directly from KERNEL32.dll.
         "FindFirstFileW", "FindNextFileW", "FindClose",
         // Stage 54.1 "Threads" -- Thread's ThreadCreate/ThreadJoin/ThreadDetach (see
         // src/Runtime/WindowsRuntimeBuilder.cpp) import these directly from KERNEL32.dll.
         "CreateThread", "WaitForSingleObject",
         // Stage 54.3 "Mutex" -- Mutex's MutexCreate/MutexUnlock (see
         // src/Runtime/WindowsRuntimeBuilder.cpp) import these directly from KERNEL32.dll.
         // MutexLock/MutexClose reuse WaitForSingleObject/CloseHandle above, no new import needed.
         "CreateMutexA", "ReleaseMutex",
         // Stage 54.3 "Mutex" (fix) -- the type-initializer ("cctor") guard's same-thread-
         // recursion check (see ProjectOopLlvmLowerer.cpp's defineTypeInitializers) imports this
         // directly, independent of Mutex itself.
         "GetCurrentThreadId",
         // Stage 54.4 "Condition Variables" -- Monitor's Enter/Exit/Wait/Pulse/PulseAll (see
         // src/Runtime/WindowsRuntimeBuilder.cpp) import these directly from KERNEL32.dll.
         "AcquireSRWLockExclusive", "ReleaseSRWLockExclusive", "WakeConditionVariable", "WakeAllConditionVariable",
         "SleepConditionVariableSRW",
         // Stage 54.5 "Otras primitivas de sincronizacion" -- Semaphore's SemaphoreCreate/Release
         // and Event's EventCreate/Set/Reset (see src/Runtime/WindowsRuntimeBuilder.cpp) import
         // these directly from KERNEL32.dll. SemaphoreWait/EventWait reuse WaitForSingleObject
         // above (via the shared __nativesharp_wait_for_handle_timeout wrapper), and
         // SemaphoreClose/EventClose reuse CloseHandle above -- no new import needed for those.
         "CreateSemaphoreA", "ReleaseSemaphore", "CreateEventA", "SetEvent", "ResetEvent",
         // Stage 55.1 "Process" -- Process's five Raw getters/setter (see
         // src/Runtime/WindowsRuntimeBuilder.cpp) import these directly from KERNEL32.dll.
         // K32GetProcessMemoryInfo is the kernel32.dll-exported alias for psapi.lib's
         // GetProcessMemoryInfo (no separate psapi import library needed).
         "GetCurrentProcessId", "GetCurrentProcess", "K32GetProcessMemoryInfo", "GetProcessTimes", "GetPriorityClass",
         "SetPriorityClass",
         // Stage 55.2 "Hardware / System Info" -- SystemInfo's six Raw getters (see
         // src/Runtime/WindowsRuntimeBuilder.cpp) import these directly from KERNEL32.dll.
         "GetSystemInfo", "GlobalMemoryStatusEx",
         // Stage 55.3 "Diagnostics" -- Debug's IsDebuggerPresentRaw/CaptureStackFrameCountRaw/
         // OutputStringRaw (see src/Runtime/WindowsRuntimeBuilder.cpp) import these directly from
         // KERNEL32.dll. RtlCaptureStackBackTrace is the kernel32.dll export the Windows SDK's
         // CaptureStackBackTrace macro resolves to.
         "OutputDebugStringA", "IsDebuggerPresent", "RtlCaptureStackBackTrace",
         // Pre-Stage-56 "utilidades basicas" round (Alberto, 2026-08-29) -- Thread.SleepRaw and
         // File.CopyRaw/MoveRaw/Directory.MoveRaw (see src/Runtime/WindowsRuntimeBuilder.cpp)
         // import these directly from KERNEL32.dll. MoveFileA is shared by BOTH File.MoveRaw and
         // Directory.MoveRaw (one Win32 call, two NativeSharp-level operations).
         "Sleep", "CopyFileA", "CopyFileW", "MoveFileA", "MoveFileW"});
}

std::vector<PlannedLibrary> planCanonicalWindowsImportLibraries()
{
    std::vector<PlannedLibrary> planned;
    std::vector<std::unordered_set<std::string>> seenByLibrary;
    std::map<std::string, std::size_t> byUpperName;
    addSymbols(planned, seenByLibrary, byUpperName, "KERNEL32.dll", kernel32FoundationSymbols());
    addSymbols(planned, seenByLibrary, byUpperName, "KERNEL32.dll", kernel32PlatformSymbols());
    const auto kernelbaseSymbols = std::to_array<std::string_view>({"__chkstk"});
    // Stage 53.5 "Command-line arguments" -- CommandLineToArgvW is the one Win32 symbol the
    // runtime imports from SHELL32.dll rather than KERNEL32/KERNELBASE.
    const auto shell32Symbols = std::to_array<std::string_view>({"CommandLineToArgvW"});

    // Compiler-support imports from ucrtbase.dll, driven by what the IR actually references:
    // LLVM passes can materialize @llvm.memcpy/memset/memmove (LoopIdiomRecognize rewriting a
    // hand-rolled copy loop) or reference the SEH personality in either module, so the caller
    // hands in BOTH modules' IR text concatenated and the scan decides.
    //
    // LOS CUATRO NOMBRES DE ABAJO SE BUSCAN SIN COMILLAS, Y ESO NO ES UN DESCUIDO. LLVM
    // entrecomilla un nombre en cuanto lleva un byte que no sea alfanumerico, `-`, `.` o `_`;
    // estos cuatro son fijos y no llevan ninguno, asi que salen impresos tal cual.
    //
    // Un simbolo NUESTRO no: todo el que sale de una identidad lleva el `$3A$3A` del `::` del
    // modulo y va SIEMPRE entre comillas --ver symbolFragmentForIdentityKey en TypeIdentity.h--.
    // Si algun dia hay que decidir un import mirando uno de esos, la busqueda tiene que
    // construirse con `irTextSymbolReference`: escrita a mano encontraria cero coincidencias, y
    // aqui un cero no da un rojo, da una biblioteca de importacion a la que le falta una entrada.
    // These entries are the compiler-support closure of a final NativeSharp image. They
    // used to be selected by scanning only the two IR modules compiled in the current command.
    // That is insufficient once a precompiled static library participates: its SEH tables and
    // LLVM-generated memcpy/memset/memmove calls no longer have IR available to scan. Keeping
    // this tiny support set stable lets object-only archives compose transitively without
    // vendoring process import libraries into every .lib.
    const auto ucrtSymbols =
        std::to_array<std::string_view>({"strlen", "__C_specific_handler", "memset", "memcpy", "memmove", "fmaf"});
    addSymbols(planned, seenByLibrary, byUpperName, "KERNELBASE.dll", kernelbaseSymbols);
    addSymbols(planned, seenByLibrary, byUpperName, "SHELL32.dll", shell32Symbols);
    addSymbols(planned, seenByLibrary, byUpperName, "ucrtbase.dll", ucrtSymbols);
    return planned;
}

std::vector<PlannedLibrary> planExternalWindowsImportLibraries(std::span<const ExternalImportModule> externalImports)
{
    std::vector<PlannedLibrary> planned;
    std::vector<std::unordered_set<std::string>> seenByLibrary;
    std::map<std::string, std::size_t> byUpperName;
    for (const ExternalImportModule& module : externalImports)
    {
        if (module.dllName.empty() || module.symbols.empty())
        {
            continue;
        }
        addSymbols(planned, seenByLibrary, byUpperName, module.dllName, module.symbols);
    }
    return planned;
}

/// Identity of the linker that writes import libraries: path, size and SHA-256 of its executable.
/// Hashed once per process and executable; the import-library cache key includes it.
bool importLibraryLinkerIdentity(const LldLinker& linker, std::string& identity, std::string& error)
{
    static std::mutex mutex;
    static std::map<std::filesystem::path, std::string> identities;
    const std::lock_guard<std::mutex> lock(mutex);
    const auto found = identities.find(linker.executablePath());
    if (found != identities.end())
    {
        identity = found->second;
        return true;
    }
    basic::Sha256Digest digest{};
    std::uintmax_t size = 0;
    if (!basic::sha256File(linker.executablePath(), digest, size, error))
    {
        return false;
    }
    identity = linker.executablePath().generic_string() + ":" + std::to_string(size) + ":" + basic::sha256Hex(digest);
    identities.emplace(linker.executablePath(), identity);
    return true;
}

/// Cache key of one planned import library: fixed version, the DLL name exactly as planned (it is
/// the LIBRARY line of the .def), machine x64, the linker identity and the symbols in planned order.
std::string externalImportLibraryKey(const llvm_backend::CompilationArtifactCache& cache, const PlannedLibrary& library,
                                     std::string_view linkerIdentity)
{
    std::string material = "NativeSharp.ExternalImportLibrary.v1\n";
    material += "dll " + library.canonicalDll + "\n";
    material += "machine x64\n";
    material += "linker " + std::string(linkerIdentity) + "\n";
    for (const std::string& symbol : library.symbols)
    {
        material += "symbol " + symbol + "\n";
    }
    return cache.inputObjectKey(material, "windows-x64-import-library", "", llvm_backend::LlvmOptimizationLevel::O0,
                                llvm_backend::DebugInformationKind::None);
}

/// Writes one planned import library with the linker; the error text is the historical one.
bool createPlannedImportLibrary(const LldLinker& linker, const PlannedLibrary& library,
                                const std::filesystem::path& output, std::string& error)
{
    std::vector<std::string_view> views;
    views.reserve(library.symbols.size());
    for (const std::string& symbol : library.symbols)
    {
        views.push_back(symbol);
    }
    if (linker.createImportLibrary(library.canonicalDll, views, output, error))
    {
        return true;
    }
    error = library.canonicalDll + " import-library generation failed: " + error;
    return false;
}

/// Restores one import library from the artifact cache. An entry that is not a valid COFF archive
/// counts as a miss; the linker then writes over it.
bool restoreImportLibrary(const llvm_backend::CompilationArtifactCache& cache, std::string_view key,
                          const std::filesystem::path& output, bool& hit, std::string& error)
{
    if (!cache.restoreObject(key, output, hit, error))
    {
        return false;
    }
    if (!hit)
    {
        return true;
    }
    CoffArchiveVerifier verifier;
    if (!verifier.verify(output))
    {
        hit = false;
    }
    return true;
}

/// Validation builds only (kCacheVerifyEnabled): writes the import library again next to the
/// restored one and aborts when their contents differ.
bool verifyRestoredImportLibrary(const LldLinker& linker, const PlannedLibrary& library,
                                 const std::filesystem::path& output, std::string& error)
{
    std::filesystem::path rebuilt = output;
    rebuilt += ".verify.lib";
    if (!createPlannedImportLibrary(linker, library, rebuilt, error))
    {
        return false;
    }
    basic::Sha256Digest restoredDigest{};
    basic::Sha256Digest rebuiltDigest{};
    std::uintmax_t restoredSize = 0;
    std::uintmax_t rebuiltSize = 0;
    if (!basic::sha256File(output, restoredDigest, restoredSize, error))
    {
        return false;
    }
    if (!basic::sha256File(rebuilt, rebuiltDigest, rebuiltSize, error))
    {
        return false;
    }
    if (restoredSize == rebuiltSize && restoredDigest == rebuiltDigest)
    {
        return true;
    }
    std::fprintf(stderr, "nsc: cache verification failed: cached import library %s differs from a rebuild\n",
                 library.canonicalDll.c_str());
    std::fflush(stderr);
    std::abort();
}

/// Writes every planned import library into directory. With an active artifact cache each one is
/// restored when its key is present and stored after the linker writes it; without a cache this
/// is the historical behaviour (one linker run per DLL).
bool materializeWindowsImportLibraries(const LldLinker& linker, const llvm_backend::CompilationArtifactCache* cache,
                                       const std::filesystem::path& directory,
                                       const std::vector<PlannedLibrary>& planned,
                                       std::vector<std::filesystem::path>& libraries, std::string& error)
{
    const bool cacheEnabled = cache != nullptr && cache->enabled();
    std::string linkerIdentity;
    if (cacheEnabled && !planned.empty() && !importLibraryLinkerIdentity(linker, linkerIdentity, error))
    {
        return false;
    }
    for (const PlannedLibrary& library : planned)
    {
        std::filesystem::path stem = upperAscii(library.canonicalDll);
        stem.replace_extension();
        const std::filesystem::path output = directory / (stem.string() + ".import.lib");
        std::string key;
        bool hit = false;
        if (cacheEnabled)
        {
            key = externalImportLibraryKey(*cache, library, linkerIdentity);
            if (!restoreImportLibrary(*cache, key, output, hit, error))
            {
                return false;
            }
        }
        if (hit)
        {
            if (llvm_backend::kCacheVerifyEnabled)
            {
                if (!verifyRestoredImportLibrary(linker, library, output, error))
                {
                    return false;
                }
            }
            libraries.push_back(output);
            continue;
        }
        if (!createPlannedImportLibrary(linker, library, output, error))
        {
            return false;
        }
        if (cacheEnabled && !cache->storeObject(key, output, error))
        {
            return false;
        }
        libraries.push_back(output);
    }
    return true;
}
} // namespace

bool createCanonicalWindowsImportLibraries(const LldLinker& linker, const std::filesystem::path& directory,
                                           std::vector<std::filesystem::path>& libraries, std::string& error)
{
    libraries.clear();
    const std::vector<PlannedLibrary> planned = planCanonicalWindowsImportLibraries();
    return materializeWindowsImportLibraries(linker, llvm_backend::activeCompilationArtifactCache(), directory, planned,
                                             libraries, error);
}

bool findCanonicalWindowsImportLibraries(std::vector<std::filesystem::path>& libraries, std::string& error)
{
    libraries.clear();
    error.clear();
    const std::filesystem::path directory = canonicalImportLibraryDirectory();
    for (const std::string_view name : kCanonicalImportLibraryNames)
    {
        const std::filesystem::path library = directory / name;
        std::error_code filesystemError;
        if (!std::filesystem::is_regular_file(library, filesystemError))
        {
            error = "canonical Windows import library is missing: " + library.string();
            libraries.clear();
            return false;
        }
        libraries.push_back(library);
    }
    return true;
}

bool createWindowsImportLibraries(const LldLinker& linker, const std::filesystem::path& directory,
                                  std::string_view combinedIrText,
                                  std::span<const ExternalImportModule> externalImports,
                                  std::vector<std::filesystem::path>& libraries, std::string& error)
{
    (void)combinedIrText; // Kept in the API for compatibility; precompiled archives require a stable closure.
    // The canonical runtime tables. The KERNEL32 list's per-stage comments are the project's
    // import history and moved here verbatim from the (formerly duplicated) builder copies.
    //
    // EL TAMANO SE DEDUCE, Y ESO ES UNA CORRECCION, NO UN ADORNO. Estas tres tablas se
    // declaraban como `std::array<std::string_view, N>` con la N escrita a mano. Anadir un
    // simbolo y no tocar la N da "error: excess elements in struct initializer" apuntando al
    // ULTIMO elemento de la lista -- no al que acabas de meter -- asi que el error senala una
    // linea que no se ha cambiado en meses. Medido el 2026-09-02: las tres altas del Bloque 4
    // (GetCurrentDirectoryA, CreateProcessA, GetExitCodeProcess) dejaron la N en 62 con 65
    // entradas y tumbaron el build de LAS DOS PASADAS de all.bat. Con std::to_array la cuenta
    // la lleva el compilador y ese fallo ya no se puede escribir.
    //
    // HISTORICAL: merge runtime tables first, then the project's external imports. A DLL is matched
    // case-insensitively ("user32.dll" == "USER32.DLL"); symbols are deduplicated so a project
    // may freely re-declare something the runtime already imports (GetTickCount64, say) without
    // producing a duplicate .def entry. New DLLs keep the canonical spelling the project wrote.
    // CURRENT: the runtime closure comes from the toolchain SDK. Only explicit project imports
    // are materialized in the build directory, including additions to a canonical runtime DLL.
    if (!findCanonicalWindowsImportLibraries(libraries, error))
    {
        return false;
    }
    const std::vector<PlannedLibrary> planned = planExternalWindowsImportLibraries(externalImports);
    return materializeWindowsImportLibraries(linker, llvm_backend::activeCompilationArtifactCache(), directory, planned,
                                             libraries, error);
}
} // namespace nativesharp::linker
