#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace nativesharp::basic
{
// AB0 S0 (T010): process-wide named event counters that --time prints next to the phase timings.
//
// The --time sink (ScopedSubPhaseTimer::TimingSink) only carries a phase name and a duration, so it cannot say
// how many times something happened. PhaseCounters is that missing half: any compiler layer adds to a counter
// by name ("cpp.session.full-parse", "cpp.offer.decls", ...), and the driver dumps every counter at the end of
// the --time report as "counter <name> <value>".
//
// Each counter is an atomic 64-bit value registered on first use in a static registry. Adding is thread-safe
// and lock-free once the counter exists; only the first add of a new name takes the registry's exclusive lock.
// Counting is always on (it costs one hash lookup and one atomic add); only the printing depends on --time.
class PhaseCounters final
{
public:
    using Entry = std::pair<std::string, std::uint64_t>;

    PhaseCounters() = delete;

    // Adds amount to the counter called name, creating it at zero first if it does not exist yet.
    static void add(std::string_view name, std::uint64_t amount = 1);

    // Current value of the counter called name, or zero if nothing was ever added to it.
    static std::uint64_t get(std::string_view name);

    // Every registered counter with its current value, sorted by name.
    static std::vector<Entry> snapshot();
};
} // namespace nativesharp::basic
