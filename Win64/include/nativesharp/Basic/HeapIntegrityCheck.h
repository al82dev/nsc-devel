#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace nativesharp::basic
{
// AB0 V1: on-demand validation of the process heaps, for the faults no handler can catch.
//
// A heap corruption on Windows does not arrive as an exception. The allocator detects the damaged block header
// and calls the fail-fast path, which bypasses every structured handler, every vectored handler and every C++
// catch, and the process is gone with status 0xC0000374 and nothing written. The only way to see it from inside
// the compiler is to look at the heap at points we choose, before the allocator trips over the damage itself.
//
// That is what this class does: verify() walks the heaps and says whether they are still consistent. Calling it
// at the boundaries of the work narrows a corruption to the region between the last check that passed and the
// first that failed, which is what a debugger would otherwise be needed for.
//
// Environment:
//     NSC_HEAP_CHECK=<level>   off (default), phase, scope, action, all. Each level includes the ones before
//                              it: "phase" checks at driver phase boundaries, "scope" also at every sub-phase
//                              timer, "action" also at every Clang parse, "all" also validates every heap of
//                              the process instead of the C runtime's own.
//     NSC_HEAP_CHECK_EVERY=<n> check only one opportunity in n (default 1). A check walks every live block, so
//                              it costs time proportional to the heap: on a build that holds several gigabytes
//                              a single check is not free, and the finer levels need this to stay usable.
//     NSC_HEAP_CHECK_ABORT=1   abort the process at the first failed check, so that the post-mortem debugger or
//                              Windows Error Reporting captures the state at the point of detection instead of
//                              wherever the allocator would have tripped later.
//
// A failed check writes its report to stderr whatever the trace channels are, because it is the answer to the
// question the run was asking.
class HeapIntegrityCheck final
{
  public:
    // The levels, ordered: a level is active when the configured level is at least as high.
    enum class Level : std::uint32_t
    {
        Off = 0,
        Phase = 1,
        Scope = 2,
        Action = 3,
        All = 4
    };

    HeapIntegrityCheck() = delete;

    // The configured level, read once from NSC_HEAP_CHECK on the first call of the process.
    static Level level() noexcept;

    // Whether a check at this level runs at all. One comparison once the level is known.
    static bool activeFor(Level required) noexcept;

    // Verifies the heaps if level is active and this opportunity is not skipped by NSC_HEAP_CHECK_EVERY.
    // Returns false only when a check actually ran and found the heap damaged; a skipped check returns true.
    // `where` names the point being checked and is printed in the report.
    static bool verify(Level required, std::string_view where);

    // Verifies the heaps unconditionally, whatever the configured level, and reports a failure. For the few
    // places that must look even in a run that did not ask for the periodic checks.
    static bool verifyNow(std::string_view where);

    // How many checks ran and how many failed, for the end-of-run report.
    static std::uint64_t checkCount() noexcept;
    static std::uint64_t failureCount() noexcept;

    // The name of the last failure's heap status, or an empty string while nothing failed.
    static std::string lastFailure();
};
} // namespace nativesharp::basic
