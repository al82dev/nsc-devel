#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace nativesharp::basic
{
// AB0 S9 (T045): process-wide "trace ..." lines of the --time report that come from layers which cannot reach
// the driver's output stream (the C/C++ interop sessions, for instance).
//
// The driver enables the log when --time is on and prints every recorded line at the end of the report, before
// the counters. While the log is disabled, record() is one atomic load and nothing is kept, so call sites do not
// need to test anything themselves. Lines are kept in the order they were recorded; record() is thread-safe.
class PhaseTraceLog final
{
public:
    PhaseTraceLog() = delete;

    static void setEnabled(bool enabled);
    static bool enabled();

    // Records "trace <line>" if the log is enabled.
    static void record(std::string_view line);

    // Every recorded line, without the "trace " prefix, in recording order.
    static std::vector<std::string> snapshot();
};
} // namespace nativesharp::basic
