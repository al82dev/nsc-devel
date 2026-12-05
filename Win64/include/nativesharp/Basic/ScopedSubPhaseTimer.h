#pragma once

#include <chrono>
#include <functional>
#include <string_view>

namespace nativesharp::basic
{
class ScopedSubPhaseTimer final
{
public:
    using TimingSink = std::function<void(std::string_view, std::chrono::nanoseconds)>;

    ScopedSubPhaseTimer(const TimingSink& sink, std::string_view phase) noexcept
        : sink_(sink ? &sink : nullptr),
          phase_(phase),
          started_(sink_ != nullptr ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{})
    {
    }

    ScopedSubPhaseTimer(const TimingSink* sink, std::string_view phase) noexcept
        : sink_(sink != nullptr && *sink ? sink : nullptr),
          phase_(phase),
          started_(sink_ != nullptr ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{})
    {
    }

    ScopedSubPhaseTimer(const ScopedSubPhaseTimer&) = delete;
    ScopedSubPhaseTimer& operator=(const ScopedSubPhaseTimer&) = delete;

    ~ScopedSubPhaseTimer()
    {
        if (sink_ != nullptr && *sink_)
        {
            (*sink_)(phase_, std::chrono::steady_clock::now() - started_);
        }
    }

private:
    const TimingSink* sink_ = nullptr;
    std::string_view phase_;
    std::chrono::steady_clock::time_point started_;
};
} // namespace nativesharp::basic
