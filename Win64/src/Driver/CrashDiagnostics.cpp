#include "nativesharp/Driver/CrashDiagnostics.h"

#include "nativesharp/Basic/DiagnosticTrace.h"
#include "nativesharp/Basic/HeapIntegrityCheck.h"

#include <atomic>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <mutex>
#include <string>
#include <vector>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>
#include <process.h>
#endif

namespace nativesharp::driver
{
namespace
{
std::atomic<bool> gInstalled{false};
std::atomic<bool> gReported{false};

std::mutex& dumpMutex()
{
    static std::mutex value;
    return value;
}

std::string& lastDump()
{
    static std::string value;
    return value;
}

std::string environmentValue(const char* name)
{
#if defined(_WIN32)
    char value[4096]{};
    const DWORD length = GetEnvironmentVariableA(name, value, static_cast<DWORD>(sizeof(value)));
    if (length == 0U || length >= sizeof(value))
    {
        return {};
    }
    return std::string(value, length);
#else
    const char* value = std::getenv(name);
    if (value == nullptr)
    {
        return {};
    }
    return std::string(value);
#endif
}

#if defined(_WIN32)
const char* faultName(DWORD code)
{
    switch (code)
    {
    case EXCEPTION_ACCESS_VIOLATION:
        return "access violation";
    case EXCEPTION_ARRAY_BOUNDS_EXCEEDED:
        return "array bounds exceeded";
    case EXCEPTION_DATATYPE_MISALIGNMENT:
        return "datatype misalignment";
    case EXCEPTION_FLT_DIVIDE_BY_ZERO:
        return "floating-point divide by zero";
    case EXCEPTION_ILLEGAL_INSTRUCTION:
        return "illegal instruction";
    case EXCEPTION_IN_PAGE_ERROR:
        return "in-page error";
    case EXCEPTION_INT_DIVIDE_BY_ZERO:
        return "integer divide by zero";
    case EXCEPTION_PRIV_INSTRUCTION:
        return "privileged instruction";
    case EXCEPTION_STACK_OVERFLOW:
        return "stack overflow";
    case 0xC0000374U:
        return "heap corruption";
    case 0xC0000409U:
        return "failed security check or fail-fast";
    case 0xE06D7363U:
        return "unhandled C++ exception";
    default:
        return "fault";
    }
}

// EN: Only the codes that always end the run. A first-chance report of anything else would name faults that
//     Clang or LLVM recover from on purpose. / ES: Solo los codigos que siempre terminan la ejecucion.
bool isFatalFault(DWORD code)
{
    switch (code)
    {
    case EXCEPTION_ACCESS_VIOLATION:
    case EXCEPTION_ARRAY_BOUNDS_EXCEEDED:
    case EXCEPTION_DATATYPE_MISALIGNMENT:
    case EXCEPTION_ILLEGAL_INSTRUCTION:
    case EXCEPTION_IN_PAGE_ERROR:
    case EXCEPTION_PRIV_INSTRUCTION:
    case EXCEPTION_STACK_OVERFLOW:
    case 0xC0000374U:
    case 0xC0000409U:
        return true;
    default:
        return false;
    }
}

using MiniDumpWriteDumpFunction = BOOL(WINAPI*)(HANDLE, DWORD, HANDLE, DWORD, void*, void*, void*);

// EN: dbghelp.dll ships with Windows, so a minidump needs no Debugging Tools installed. Loading it by name at
//     the moment of the fault keeps nsc from depending on it in a normal run.
// ES: dbghelp.dll viene con Windows, asi que un minidump no necesita las Debugging Tools instaladas.
std::string writeMinidump(EXCEPTION_POINTERS* pointers)
{
    const std::string requested = environmentValue("NSC_CRASH_DUMP");
    if (requested.empty())
    {
        return {};
    }
    std::string path = requested;
    if (path == "1")
    {
        path = "nsc-crash-" + std::to_string(static_cast<unsigned>(_getpid())) + ".dmp";
    }
    const HMODULE library = LoadLibraryA("dbghelp.dll");
    if (library == nullptr)
    {
        return {};
    }
    const auto writeDump = reinterpret_cast<MiniDumpWriteDumpFunction>(GetProcAddress(library, "MiniDumpWriteDump"));
    if (writeDump == nullptr)
    {
        return {};
    }
    const HANDLE file =
        CreateFileA(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE)
    {
        return {};
    }

    // MINIDUMP_EXCEPTION_INFORMATION is { DWORD ThreadId; PEXCEPTION_POINTERS; BOOL ClientPointers; } with the
    // pointer aligned to eight bytes on x64. It is spelled out here so that dbghelp.h is not needed to build.
    struct ExceptionInformation final
    {
        DWORD threadId;
        DWORD padding;
        EXCEPTION_POINTERS* pointers;
        BOOL clientPointers;
    };

    ExceptionInformation information{};
    information.threadId = GetCurrentThreadId();
    information.pointers = pointers;
    information.clientPointers = FALSE;

    const std::string full = environmentValue("NSC_CRASH_DUMP_FULL");
    // MiniDumpWithFullMemory | MiniDumpWithHandleData | MiniDumpWithThreadInfo, or the small dump with the
    // data segments and the handles, which is enough to read the stacks.
    const DWORD type = !full.empty() && full != "0" ? 0x00001042U : 0x00001040U;
    const BOOL written = writeDump(GetCurrentProcess(), GetCurrentProcessId(), file, type,
                                   pointers != nullptr ? &information : nullptr, nullptr, nullptr);
    CloseHandle(file);
    if (written == FALSE)
    {
        return {};
    }
    const std::lock_guard<std::mutex> lock(dumpMutex());
    lastDump() = path;
    return path;
}
#endif

void writeReport(std::string_view reason, const void* faultAddress, unsigned long long code)
{
    std::fprintf(stderr, "\n");
    std::fprintf(stderr, "===== nsc internal fault =====\n");
    std::fprintf(stderr, "reason      : %.*s\n", static_cast<int>(reason.size()), reason.data());
    if (code != 0U)
    {
        std::fprintf(stderr, "code        : 0x%08llX\n", code);
    }
    if (faultAddress != nullptr)
    {
        std::fprintf(stderr, "address     : %p\n", faultAddress);
    }
    std::fprintf(stderr, "elapsed     : %llums\n",
                 static_cast<unsigned long long>(basic::DiagnosticTrace::elapsedMilliseconds()));
    std::fprintf(stderr, "working set : %lluMB\n",
                 static_cast<unsigned long long>(basic::DiagnosticTrace::workingSetBytes() / 1024U / 1024U));
    std::fprintf(stderr, "heap checks : %llu run, %llu failed%s\n",
                 static_cast<unsigned long long>(basic::HeapIntegrityCheck::checkCount()),
                 static_cast<unsigned long long>(basic::HeapIntegrityCheck::failureCount()),
                 basic::HeapIntegrityCheck::failureCount() == 0U ? "" : " (see the report above)");
    const std::string stack = basic::DiagnosticTrace::currentStack();
    std::fprintf(stderr, "open scopes : %s\n",
                 stack.empty() ? "(none; set NSC_TRACE=all to record them)" : stack.c_str());
    const std::vector<std::string> recent = basic::DiagnosticTrace::recentLines();
    if (recent.empty())
    {
        std::fprintf(stderr, "recent trace: (none; set NSC_TRACE=all to record it)\n");
    }
    else
    {
        std::fprintf(stderr, "recent trace (%zu lines, oldest first):\n", recent.size());
        for (const std::string& line : recent)
        {
            std::fprintf(stderr, "  %s\n", line.c_str());
        }
    }
    std::fprintf(stderr, "==============================\n");
    std::fflush(stderr);
}

#if defined(_WIN32)
void reportFault(EXCEPTION_POINTERS* pointers, const char* origin)
{
    if (gReported.exchange(true))
    {
        return;
    }
    const DWORD code =
        pointers != nullptr && pointers->ExceptionRecord != nullptr ? pointers->ExceptionRecord->ExceptionCode : 0U;
    const void* address = pointers != nullptr && pointers->ExceptionRecord != nullptr
                              ? pointers->ExceptionRecord->ExceptionAddress
                              : nullptr;
    const std::string reason = std::string(origin) + ": " + faultName(code);
    writeReport(reason, address, static_cast<unsigned long long>(code));
    if (const std::string dump = writeMinidump(pointers); !dump.empty())
    {
        std::fprintf(stderr, "nsc: minidump written to %s\n", dump.c_str());
        std::fflush(stderr);
    }
}

LONG WINAPI unhandledFaultFilter(EXCEPTION_POINTERS* pointers)
{
    reportFault(pointers, "unhandled fault");
    return EXCEPTION_EXECUTE_HANDLER;
}

LONG WINAPI vectoredFaultHandler(EXCEPTION_POINTERS* pointers)
{
    if (pointers == nullptr || pointers->ExceptionRecord == nullptr)
    {
        return EXCEPTION_CONTINUE_SEARCH;
    }
    if (!isFatalFault(pointers->ExceptionRecord->ExceptionCode))
    {
        return EXCEPTION_CONTINUE_SEARCH;
    }
    reportFault(pointers, "first chance at a fault");
    return EXCEPTION_CONTINUE_SEARCH;
}
#endif

void reportTerminate()
{
    if (!gReported.exchange(true))
    {
        writeReport("std::terminate", nullptr, 0U);
    }
    std::abort();
}

extern "C" void reportAbort(int)
{
    if (!gReported.exchange(true))
    {
        writeReport("abort", nullptr, 0U);
    }
    // EN: The default behaviour must still happen, or an aborted run would exit as a success.
    std::signal(SIGABRT, SIG_DFL);
    std::raise(SIGABRT);
}
} // namespace

void CrashDiagnostics::install()
{
    if (gInstalled.exchange(true))
    {
        return;
    }
#if defined(_WIN32)
    SetUnhandledExceptionFilter(&unhandledFaultFilter);
    const std::string vectored = environmentValue("NSC_CRASH_VECTORED");
    if (!vectored.empty() && vectored != "0")
    {
        AddVectoredExceptionHandler(1U, &vectoredFaultHandler);
    }
#endif
    std::set_terminate(&reportTerminate);
    std::signal(SIGABRT, &reportAbort);
    std::signal(SIGSEGV, &reportAbort);
}

void CrashDiagnostics::report(std::string_view reason)
{
    writeReport(reason, nullptr, 0U);
}

std::string CrashDiagnostics::lastDumpPath()
{
    const std::lock_guard<std::mutex> lock(dumpMutex());
    return lastDump();
}
} // namespace nativesharp::driver
