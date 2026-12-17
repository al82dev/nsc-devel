#include "PhaseCounters.h"

#include "nativesharp/Basic/TransparentStringHash.h"

#include <algorithm>
#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <unordered_map>

namespace nativesharp::basic
{
namespace
{
// AB0 S0 (T011): the registry behind PhaseCounters. Counters are heap cells so that their address never
// changes when the map rehashes; a reader that found a cell under the shared lock can add to it freely.
struct CounterRegistry final
{
    std::shared_mutex mutex;
    std::unordered_map<std::string, std::unique_ptr<std::atomic<std::uint64_t>>, TransparentStringHash, std::equal_to<>>
        counters;
};

CounterRegistry& registry()
{
    // Leaked on purpose: counters may still be added by worker threads while static destructors run.
    static CounterRegistry* const instance = new CounterRegistry();
    return *instance;
}

std::atomic<std::uint64_t>* findCounter(CounterRegistry& counters, std::string_view name)
{
    const auto found = counters.counters.find(name);
    if (found == counters.counters.end())
    {
        return nullptr;
    }
    return found->second.get();
}
} // namespace

void PhaseCounters::add(std::string_view name, std::uint64_t amount)
{
    CounterRegistry& counters = registry();
    {
        const std::shared_lock<std::shared_mutex> readLock(counters.mutex);
        std::atomic<std::uint64_t>* const cell = findCounter(counters, name);
        if (cell != nullptr)
        {
            cell->fetch_add(amount, std::memory_order_relaxed);
            return;
        }
    }

    const std::unique_lock<std::shared_mutex> writeLock(counters.mutex);
    std::atomic<std::uint64_t>* cell = findCounter(counters, name);
    if (cell == nullptr)
    {
        auto created = std::make_unique<std::atomic<std::uint64_t>>(0);
        cell = created.get();
        counters.counters.emplace(std::string(name), std::move(created));
    }
    cell->fetch_add(amount, std::memory_order_relaxed);
}

std::uint64_t PhaseCounters::get(std::string_view name)
{
    CounterRegistry& counters = registry();
    const std::shared_lock<std::shared_mutex> readLock(counters.mutex);
    const std::atomic<std::uint64_t>* const cell = findCounter(counters, name);
    if (cell == nullptr)
    {
        return 0;
    }
    return cell->load(std::memory_order_relaxed);
}

std::vector<PhaseCounters::Entry> PhaseCounters::snapshot()
{
    CounterRegistry& counters = registry();
    std::vector<Entry> entries;
    {
        const std::shared_lock<std::shared_mutex> readLock(counters.mutex);
        entries.reserve(counters.counters.size());
        for (const auto& [name, cell] : counters.counters)
        {
            entries.emplace_back(name, cell->load(std::memory_order_relaxed));
        }
    }
    std::sort(entries.begin(), entries.end(),
              [](const Entry& left, const Entry& right)
              {
                  return left.first < right.first;
              });
    return entries;
}
} // namespace nativesharp::basic
