#include "DriverPhaseTimer.h"

#include "DriverExecutionScope.h"

#include "nativesharp/Basic/DiagnosticTrace.h"
#include "nativesharp/Basic/HeapIntegrityCheck.h"

#include <string>

namespace nativesharp::driver
{
DriverPhaseTimer::DriverPhaseTimer(std::string_view phase)
    : scope_(activeExecutionScope != nullptr &&
                     (activeExecutionScope->reportTiming || activeExecutionScope->reportProgress)
                 ? activeExecutionScope
                 : nullptr),
      phase_(phase), started_(std::chrono::steady_clock::now())
{
    // AB0 V1: the trace and the heap check do not depend on --time or --progress. A run that crashes is often a
    //     run nobody asked timings of, and the phase it died in is the first thing to know.
    basic::DiagnosticTrace::enter(basic::DiagnosticTrace::Channel::Phase, phase_);
    basic::HeapIntegrityCheck::verify(basic::HeapIntegrityCheck::Level::Phase,
                                      std::string("phase-enter ") + std::string(phase_));
    if (scope_ != nullptr)
    {
        scope_->writeProgress({basic::CompilationEventKind::PhaseStarted, phase_, {}, 0, 0, {}});
    }
}

DriverPhaseTimer::~DriverPhaseTimer()
{
    const auto elapsed =
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - started_);
    basic::HeapIntegrityCheck::verify(basic::HeapIntegrityCheck::Level::Phase,
                                      std::string("phase-leave ") + std::string(phase_));
    basic::DiagnosticTrace::leave(
        basic::DiagnosticTrace::Channel::Phase, phase_,
        static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(elapsed).count()));
    if (scope_ == nullptr)
    {
        return;
    }
    scope_->recordPhase(phase_, elapsed);
    scope_->writeProgress({basic::CompilationEventKind::PhaseFinished, phase_, {}, 0, 0, elapsed});
}
} // namespace nativesharp::driver
