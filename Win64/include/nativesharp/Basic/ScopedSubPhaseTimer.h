#pragma once

#include "nativesharp/Basic/DiagnosticTrace.h"
#include "nativesharp/Basic/HeapIntegrityCheck.h"

#include <chrono>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>

namespace nativesharp::basic
{
class ScopedSubPhaseTimer final
{
public:
    using TimingSink = std::function<void(std::string_view, std::chrono::nanoseconds)>;

    ScopedSubPhaseTimer(const TimingSink& sink, std::string_view phase) noexcept
        : sink_(sink ? &sink : nullptr), phase_(phase),
          traced_(DiagnosticTrace::anyEnabled() || HeapIntegrityCheck::activeFor(HeapIntegrityCheck::Level::Scope)),
          started_(sink_ != nullptr || traced_ ? std::chrono::steady_clock::now()
                                               : std::chrono::steady_clock::time_point{})
    {
        enterTrace();
    }

    ScopedSubPhaseTimer(const TimingSink* sink, std::string_view phase) noexcept
        : sink_(sink != nullptr && *sink ? sink : nullptr), phase_(phase),
          traced_(DiagnosticTrace::anyEnabled() || HeapIntegrityCheck::activeFor(HeapIntegrityCheck::Level::Scope)),
          started_(sink_ != nullptr || traced_ ? std::chrono::steady_clock::now()
                                               : std::chrono::steady_clock::time_point{})
    {
        enterTrace();
    }

    ScopedSubPhaseTimer(const ScopedSubPhaseTimer&) = delete;
    ScopedSubPhaseTimer& operator=(const ScopedSubPhaseTimer&) = delete;

    ~ScopedSubPhaseTimer()
    {
        const auto elapsed = sink_ != nullptr || traced_ ? std::chrono::steady_clock::now() - started_
                                                         : std::chrono::steady_clock::duration{};
        if (sink_ != nullptr && *sink_)
        {
            (*sink_)(phase_, elapsed);
        }
        if (!traced_)
        {
            return;
        }
        // AB0 V1: every sub-phase already placed in the compiler becomes a traced region, so the
        //     trace folds into the tree of the work without a call site having to ask for it.
        HeapIntegrityCheck::verify(HeapIntegrityCheck::Level::Scope, std::string("scope-leave ") + std::string(phase_));
        DiagnosticTrace::leave(
            DiagnosticTrace::Channel::Scope, phase_,
            static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(elapsed).count()));
    }

private:
    void enterTrace() noexcept
    {
        if (!traced_)
        {
            return;
        }
        DiagnosticTrace::enter(DiagnosticTrace::Channel::Scope, phase_);
        HeapIntegrityCheck::verify(HeapIntegrityCheck::Level::Scope, std::string("scope-enter ") + std::string(phase_));
    }

    const TimingSink* sink_ = nullptr;
    std::string_view phase_;
    bool traced_ = false;
    std::chrono::steady_clock::time_point started_;
};
} // namespace nativesharp::basic
