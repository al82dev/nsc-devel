#pragma once

#include "nativesharp/Basic/DiagnosticTrace.h"

#include <chrono>
#include <string>
#include <string_view>
#include <utility>

namespace nativesharp::basic
{
// AB0 V1: one traced region of work. Writes "> <name>" when it is built and "< <name> <micros>us" when it is
// destroyed, so the trace of a run folds into the tree of what called what, and the innermost line still open
// at a crash names the work that was running.
//
// The name is owned, because most call sites build it from the thing they are working on (a session key, an
// adapter name, a symbol) and a string_view into a temporary would dangle before the scope ends.
//
// While no channel is enabled the whole object is two atomic loads and nothing else, so it is safe to place one
// in any path, including a hot one.
class DiagnosticTraceScope final
{
public:
    DiagnosticTraceScope(DiagnosticTrace::Channel channel, std::string name)
        : channel_(channel), name_(std::move(name)), active_(DiagnosticTrace::anyEnabled()),
          started_(active_ ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{})
    {
        if (active_)
        {
            DiagnosticTrace::enter(channel_, name_);
        }
    }

    DiagnosticTraceScope(DiagnosticTrace::Channel channel, std::string_view name)
        : DiagnosticTraceScope(channel, std::string(name))
    {
    }

    DiagnosticTraceScope(const DiagnosticTraceScope&) = delete;
    DiagnosticTraceScope& operator=(const DiagnosticTraceScope&) = delete;
    DiagnosticTraceScope(DiagnosticTraceScope&&) = delete;
    DiagnosticTraceScope& operator=(DiagnosticTraceScope&&) = delete;

    ~DiagnosticTraceScope()
    {
        if (!active_)
        {
            return;
        }
        const auto elapsed = std::chrono::steady_clock::now() - started_;
        const auto micros = std::chrono::duration_cast<std::chrono::microseconds>(elapsed).count();
        DiagnosticTrace::leave(channel_, name_, static_cast<std::uint64_t>(micros));
    }

    // Adds one line inside this scope, on the scope's own channel.
    void note(std::string_view text) const
    {
        DiagnosticTrace::write(channel_, text);
    }

private:
    DiagnosticTrace::Channel channel_;
    std::string name_;
    bool active_;
    std::chrono::steady_clock::time_point started_;
};
} // namespace nativesharp::basic
