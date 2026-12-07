#pragma once

#include <string>
#include <string_view>

namespace nativesharp::driver
{
// AB0 V1: what nsc says when it dies from a fault instead of a diagnostic.
//
// runWithCrashBoundary catches C++ exceptions, which covers a defect that throws. It cannot see a hardware or
// operating-system fault: an access violation, a stack overflow, a failed security check. Those end the process
// with nothing on the console, and the only trace left is the exit status.
//
// install() puts nsc's own report in front of that: the fault code and address, the scopes the DiagnosticTrace
// had open on the faulting thread, the last trace lines, the working set, and, when NSC_CRASH_DUMP asks for it,
// a minidump written with the dbghelp that ships with Windows, so the state can be opened in a debugger later
// without the Debugging Tools being installed.
//
// One fault it deliberately does not promise to catch is heap corruption. The allocator reports a damaged block
// through the fail-fast path, which ends the process without running any handler at all -- no structured, no
// vectored, no terminate. Status 0xC0000374 therefore arrives here only in the cases the runtime chooses to
// raise instead of fail fast. For the rest, HeapIntegrityCheck looks at the heap at points of our choosing,
// before the allocator trips over the damage, and that is the mechanism that locates such a corruption.
//
// Environment:
//     NSC_CRASH_DUMP=<path>     write a minidump there on a fault; "1" writes nsc-crash-<pid>.dmp next to the
//                               working directory. Without it no dump is written.
//     NSC_CRASH_DUMP_FULL=1     ask for a dump with the full memory of the process instead of the small one.
//     NSC_CRASH_VECTORED=1      also report the first chance at a hard fault, before any handler inside Clang
//                               or LLVM can swallow it. Off by default, because code that recovers from a
//                               fault on purpose would then report one that never reached the user.
class CrashDiagnostics final
{
  public:
    CrashDiagnostics() = delete;

    // Installs the handlers. Safe to call more than once; only the first call does anything.
    static void install();

    // Writes the same report the handlers write, without a fault, for a caller that wants the state named in
    // its own diagnostic. `reason` heads the report.
    static void report(std::string_view reason);

    // The path of the minidump written by the last fault, or an empty string when none was.
    static std::string lastDumpPath();
};
} // namespace nativesharp::driver
