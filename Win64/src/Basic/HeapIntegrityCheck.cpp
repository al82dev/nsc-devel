#include "nativesharp/Basic/HeapIntegrityCheck.h"

#include "nativesharp/Basic/DiagnosticTrace.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string>
#include <vector>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>
#include <malloc.h>
#endif

namespace nativesharp::basic
{
namespace
{
std::string environmentValue(const char* name)
{
#if defined(_WIN32)
    char value[256]{};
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

struct CheckSettings final
{
    HeapIntegrityCheck::Level level = HeapIntegrityCheck::Level::Off;
    std::uint64_t every = 1U;
    bool abortOnFailure = false;
};

const CheckSettings& settings()
{
    static const CheckSettings value = []
    {
        CheckSettings parsed;
        const std::string requested = environmentValue("NSC_HEAP_CHECK");
        if (requested == "phase" || requested == "1")
        {
            parsed.level = HeapIntegrityCheck::Level::Phase;
        }
        else if (requested == "scope")
        {
            parsed.level = HeapIntegrityCheck::Level::Scope;
        }
        else if (requested == "action")
        {
            parsed.level = HeapIntegrityCheck::Level::Action;
        }
        else if (requested == "all")
        {
            parsed.level = HeapIntegrityCheck::Level::All;
        }
        const std::string every = environmentValue("NSC_HEAP_CHECK_EVERY");
        if (!every.empty() && every.find_first_not_of("0123456789") == std::string::npos)
        {
            const auto parsedEvery = std::strtoull(every.c_str(), nullptr, 10);
            if (parsedEvery > 0U)
            {
                parsed.every = static_cast<std::uint64_t>(parsedEvery);
            }
        }
        const std::string abortRequested = environmentValue("NSC_HEAP_CHECK_ABORT");
        parsed.abortOnFailure = !abortRequested.empty() && abortRequested != "0";
        return parsed;
    }();
    return value;
}

std::atomic<std::uint64_t> gOpportunities{0};
std::atomic<std::uint64_t> gChecks{0};
std::atomic<std::uint64_t> gFailures{0};

std::mutex& failureMutex()
{
    static std::mutex value;
    return value;
}

std::string& lastFailureStatus()
{
    static std::string value;
    return value;
}

#if defined(_WIN32)
const char* crtHeapStatusName(int status)
{
    switch (status)
    {
    case _HEAPOK:
        return "_HEAPOK";
    case _HEAPEMPTY:
        return "_HEAPEMPTY";
    case _HEAPBADBEGIN:
        return "_HEAPBADBEGIN";
    case _HEAPBADNODE:
        return "_HEAPBADNODE";
    case _HEAPBADPTR:
        return "_HEAPBADPTR";
    default:
        return "unknown";
    }
}

// EN: Walks every heap the process owns, not only the C runtime's. Clang and LLVM allocate through the runtime,
//     but the parts of NSC that call Windows directly do not, and a corruption in any of them ends the process
//     the same way. / ES: Recorre todos los monticulos del proceso, no solo el del runtime de C.
bool validateEveryProcessHeap(std::string& failure)
{
    DWORD count = GetProcessHeaps(0, nullptr);
    if (count == 0U)
    {
        return true;
    }
    std::vector<HANDLE> heaps(static_cast<std::size_t>(count), nullptr);
    count = GetProcessHeaps(count, heaps.data());
    if (count == 0U)
    {
        return true;
    }
    if (static_cast<std::size_t>(count) < heaps.size())
    {
        heaps.resize(static_cast<std::size_t>(count));
    }
    for (std::size_t index = 0; index < heaps.size(); ++index)
    {
        if (heaps[index] == nullptr)
        {
            continue;
        }
        if (HeapValidate(heaps[index], 0, nullptr) == FALSE)
        {
            failure =
                "HeapValidate failed on process heap " + std::to_string(index) + " of " + std::to_string(heaps.size());
            return false;
        }
    }
    return true;
}
#endif

// EN: Checks the heaps and leaves the name of what went wrong in failure. True means consistent, or that the
//     platform cannot answer. / ES: Revisa los monticulos y deja en failure el nombre de lo que fallo.
bool heapsAreConsistent(bool everyHeap, std::string& failure)
{
#if defined(_WIN32)
    const int status = _heapchk();
    if (status != _HEAPOK && status != _HEAPEMPTY)
    {
        failure = std::string("_heapchk returned ") + crtHeapStatusName(status);
        return false;
    }
    if (everyHeap)
    {
        return validateEveryProcessHeap(failure);
    }
    return true;
#else
    (void)everyHeap;
    (void)failure;
    return true;
#endif
}

void reportFailure(std::string_view where, const std::string& failure)
{
    const std::lock_guard<std::mutex> lock(failureMutex());
    lastFailureStatus() = failure;
    std::fprintf(stderr, "\n");
    std::fprintf(stderr, "===== nsc heap corruption detected =====\n");
    std::fprintf(stderr, "check point : %.*s\n", static_cast<int>(where.size()), where.data());
    std::fprintf(stderr, "status      : %s\n", failure.c_str());
    std::fprintf(stderr, "elapsed     : %llums\n",
                 static_cast<unsigned long long>(DiagnosticTrace::elapsedMilliseconds()));
    std::fprintf(stderr, "working set : %lluMB\n",
                 static_cast<unsigned long long>(DiagnosticTrace::workingSetBytes() / 1024U / 1024U));
    const std::string stack = DiagnosticTrace::currentStack();
    std::fprintf(stderr, "open scopes : %s\n", stack.empty() ? "(none)" : stack.c_str());
    const std::vector<std::string> recent = DiagnosticTrace::recentLines();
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
    std::fprintf(stderr, "========================================\n");
    std::fflush(stderr);
}
} // namespace

HeapIntegrityCheck::Level HeapIntegrityCheck::level() noexcept
{
    return settings().level;
}

bool HeapIntegrityCheck::activeFor(Level required) noexcept
{
    return static_cast<std::uint32_t>(settings().level) >= static_cast<std::uint32_t>(required);
}

bool HeapIntegrityCheck::verify(Level required, std::string_view where)
{
    if (!activeFor(required))
    {
        return true;
    }
    const std::uint64_t opportunity = gOpportunities.fetch_add(1U, std::memory_order_relaxed);
    const std::uint64_t every = settings().every;
    if (every > 1U && opportunity % every != 0U)
    {
        return true;
    }
    return verifyNow(where);
}

bool HeapIntegrityCheck::verifyNow(std::string_view where)
{
    gChecks.fetch_add(1U, std::memory_order_relaxed);
    std::string failure;
    const bool everyHeap = settings().level == Level::All;
    if (heapsAreConsistent(everyHeap, failure))
    {
        if (DiagnosticTrace::enabled(DiagnosticTrace::Channel::Heap))
        {
            DiagnosticTrace::write(DiagnosticTrace::Channel::Heap, std::string("ok ") + std::string(where));
        }
        return true;
    }
    gFailures.fetch_add(1U, std::memory_order_relaxed);
    reportFailure(where, failure);
    if (settings().abortOnFailure)
    {
        std::abort();
    }
    return false;
}

std::uint64_t HeapIntegrityCheck::checkCount() noexcept
{
    return gChecks.load(std::memory_order_relaxed);
}

std::uint64_t HeapIntegrityCheck::failureCount() noexcept
{
    return gFailures.load(std::memory_order_relaxed);
}

std::string HeapIntegrityCheck::lastFailure()
{
    const std::lock_guard<std::mutex> lock(failureMutex());
    return lastFailureStatus();
}
} // namespace nativesharp::basic
