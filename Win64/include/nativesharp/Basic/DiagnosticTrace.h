#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace nativesharp::basic
{
// AB0 V1: streaming diagnostic trace of what the compiler is doing, written as it happens.
//
// PhaseTraceLog keeps its lines in memory and the driver prints them at the end of the --time report, so a run
// that dies takes the whole trace with it. This class is the opposite trade: every line reaches stderr, and the
// file named by NSC_TRACE_FILE, before the call that wrote it returns. A crash therefore leaves behind the trace
// of everything that ran up to the fault, which is the only way to locate a fault that no handler can catch.
//
// Environment:
//     NSC_TRACE=<channels>   comma-separated channel names, or "all" (also "1") for every channel. Unknown
//                            names are ignored, so a typo turns a channel off instead of failing the build.
//     NSC_TRACE_FILE=<path>  receives the same lines as stderr, truncated at the first write of the run.
//     NSC_TRACE_SOURCE=<n>   how many characters of the C++ source of each Clang action to print (0: none).
//     NSC_TRACE_MEMORY=1     appends the process working set to every line.
//
// Line shape:
//     -- nsc <elapsed-ms> t<thread> d<depth> <channel> <text>
// where <depth> is the number of scopes open on this thread, so the trace folds into a tree, and <thread> is a
// small ordinal given to each thread on its first line, because the operating system identifier is noise here.
//
// Every method is safe to call from any thread and from a disabled channel: a disabled channel costs one atomic
// load. Nothing here throws.
class DiagnosticTrace final
{
  public:
    // The channels, as bits of one mask, so that enabled() is a single test.
    enum class Channel : std::uint32_t
    {
        None = 0U,
        // Driver phases: every measureDriverPhase of the driver, entered and left.
        Phase = 1U << 0,
        // Sub-phase timers: every ScopedSubPhaseTimer of the frontend and the backend.
        Scope = 1U << 1,
        // C/C++ interop decisions that are neither a session nor an action.
        Cpp = 1U << 2,
        // Session lifetime: cache hit and miss, opening, materializing a live Clang session.
        Session = 1U << 3,
        // Every Clang parse, with the bytes it parsed and the time it took.
        Action = 1U << 4,
        // Interface adapters: the request, its methods, and the three subphases of its emission.
        Adapter = 1U << 5,
        // Frontend model rebuilds, which are the allocation-heavy part of the deduction rounds.
        Model = 1U << 6,
        // Record comparisons, and which side answered them.
        Compare = 1U << 7,
        // Heap integrity checks and their result.
        Heap = 1U << 8,
        // Working set samples.
        Memory = 1U << 9,
        // Symbol demands and the definitions offered for them.
        Symbol = 1U << 10,
        All = 0x7FFU
    };

    DiagnosticTrace() = delete;

    // Whether channel writes anything. One atomic load after the first call of the process.
    static bool enabled(Channel channel) noexcept;

    // Whether any channel at all is on, for callers that would build an expensive message first.
    static bool anyEnabled() noexcept;

    // Writes one line on channel, flushed before returning. Does nothing while channel is off.
    static void write(Channel channel, std::string_view text);

    // Writes "> <name>" and makes name the innermost open scope of this thread. The returned depth is the
    // nesting after the entry, which the caller passes back to leave() so an unbalanced pair is visible.
    static std::size_t enter(Channel channel, std::string_view name);

    // Writes "< <name> <micros>us" and closes the innermost open scope of this thread. A name that does not
    // match the innermost scope is reported, because it means a scope was left without being closed.
    static void leave(Channel channel, std::string_view name, std::uint64_t micros);

    // The scopes open on this thread, outermost first, joined by " / ". Empty between phases. This is what a
    // crash report prints: it names the exact work that was running.
    static std::string currentStack();

    // The last lines written by any thread, oldest first, at most 512 of them. A crash report prints these
    // after the stack, because the lines that led to the fault are usually more telling than the fault itself.
    static std::vector<std::string> recentLines();

    // Milliseconds since the first use of the trace in this process.
    static std::uint64_t elapsedMilliseconds() noexcept;

    // NSC_TRACE_SOURCE, or zero when it was not set. Call sites use it to decide how much source to quote.
    static std::size_t sourcePrefixLength() noexcept;

    // The process working set in bytes, or zero where the platform does not report it.
    static std::uint64_t workingSetBytes() noexcept;

    // One line of text with the first length characters of source, control characters folded to spaces, so that
    // a multi-line C++ snippet stays on one trace line.
    static std::string sourceExcerpt(std::string_view source, std::size_t length);
};
} // namespace nativesharp::basic
