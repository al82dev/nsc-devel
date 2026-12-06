#include "PhaseTraceLog.h"

#include <atomic>
#include <mutex>

namespace nativesharp::basic
{
namespace
{
// AB0 S9 (T045): the storage behind PhaseTraceLog. Leaked on purpose, like the counter registry, because worker
// threads may still record while static destructors run.
struct TraceStorage final
{
    std::atomic<bool> enabled{false};
    std::mutex mutex;
    std::vector<std::string> lines;
};

TraceStorage& storage()
{
    static TraceStorage* const instance = new TraceStorage();
    return *instance;
}
} // namespace

void PhaseTraceLog::setEnabled(bool enabled)
{
    storage().enabled.store(enabled, std::memory_order_release);
}

bool PhaseTraceLog::enabled()
{
    return storage().enabled.load(std::memory_order_acquire);
}

void PhaseTraceLog::record(std::string_view line)
{
    TraceStorage& traces = storage();
    if (!traces.enabled.load(std::memory_order_acquire))
    {
        return;
    }
    const std::lock_guard<std::mutex> lock(traces.mutex);
    traces.lines.emplace_back(line);
}

std::vector<std::string> PhaseTraceLog::snapshot()
{
    TraceStorage& traces = storage();
    const std::lock_guard<std::mutex> lock(traces.mutex);
    return traces.lines;
}
} // namespace nativesharp::basic
