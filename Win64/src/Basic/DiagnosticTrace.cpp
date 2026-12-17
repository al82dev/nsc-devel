#include "nativesharp/Basic/DiagnosticTrace.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>
#include <vector>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>
#include <Psapi.h>
#endif

namespace nativesharp::basic
{
namespace
{
constexpr std::size_t kRecentLineCapacity = 512;

// AB0 V1: the environment is read through the platform call the rest of NSC uses, so that no call site needs
//     _CRT_SECURE_NO_WARNINGS and an unset variable is told apart from an empty one.
std::string environmentValue(const char* name)
{
#if defined(_WIN32)
    char value[4096]{};
    const DWORD length = GetEnvironmentVariableA(name, value, static_cast<DWORD>(sizeof(value)));
    if (length == 0U || length >= sizeof(value))
    {
        return {};
    }
    return std::string(value, length);
#else
    const char* value = std::getenv(name);
    if (value == nullptr)
    {
        return {};
    }
    return std::string(value);
#endif
}

std::uint32_t channelBit(std::string_view name)
{
    using Channel = DiagnosticTrace::Channel;
    if (name == "phase")
    {
        return static_cast<std::uint32_t>(Channel::Phase);
    }
    if (name == "scope")
    {
        return static_cast<std::uint32_t>(Channel::Scope);
    }
    if (name == "cpp")
    {
        return static_cast<std::uint32_t>(Channel::Cpp);
    }
    if (name == "session")
    {
        return static_cast<std::uint32_t>(Channel::Session);
    }
    if (name == "action")
    {
        return static_cast<std::uint32_t>(Channel::Action);
    }
    if (name == "adapter")
    {
        return static_cast<std::uint32_t>(Channel::Adapter);
    }
    if (name == "model")
    {
        return static_cast<std::uint32_t>(Channel::Model);
    }
    if (name == "compare")
    {
        return static_cast<std::uint32_t>(Channel::Compare);
    }
    if (name == "heap")
    {
        return static_cast<std::uint32_t>(Channel::Heap);
    }
    if (name == "memory")
    {
        return static_cast<std::uint32_t>(Channel::Memory);
    }
    if (name == "symbol")
    {
        return static_cast<std::uint32_t>(Channel::Symbol);
    }
    if (name == "all" || name == "1")
    {
        return static_cast<std::uint32_t>(Channel::All);
    }
    return 0U;
}

std::uint32_t parseChannelMask(const std::string& value)
{
    std::uint32_t mask = 0U;
    std::size_t start = 0U;
    while (start <= value.size())
    {
        const std::size_t separator = value.find(',', start);
        const std::size_t end = separator == std::string::npos ? value.size() : separator;
        std::string_view name(value.data() + start, end - start);
        while (!name.empty() && (name.front() == ' ' || name.front() == '\t'))
        {
            name.remove_prefix(1);
        }
        while (!name.empty() && (name.back() == ' ' || name.back() == '\t'))
        {
            name.remove_suffix(1);
        }
        mask |= channelBit(name);
        if (separator == std::string::npos)
        {
            break;
        }
        start = separator + 1U;
    }
    return mask;
}

const char* channelName(DiagnosticTrace::Channel channel)
{
    using Channel = DiagnosticTrace::Channel;
    switch (channel)
    {
    case Channel::Phase:
        return "phase";
    case Channel::Scope:
        return "scope";
    case Channel::Cpp:
        return "cpp";
    case Channel::Session:
        return "session";
    case Channel::Action:
        return "action";
    case Channel::Adapter:
        return "adapter";
    case Channel::Model:
        return "model";
    case Channel::Compare:
        return "compare";
    case Channel::Heap:
        return "heap";
    case Channel::Memory:
        return "memory";
    case Channel::Symbol:
        return "symbol";
    case Channel::None:
        return "none";
    case Channel::All:
        return "all";
    }
    return "other";
}

// AB0 V1: the mask, the file and the two numeric settings are read once, on the first trace call of the
//     process, so that a disabled channel costs one load of an already initialized static.
struct TraceSettings final
{
    std::uint32_t mask = 0U;
    std::size_t sourcePrefix = 0U;
    bool withMemory = false;
    std::string filePath;
};

const TraceSettings& settings()
{
    static const TraceSettings value = []
    {
        TraceSettings parsed;
        parsed.mask = parseChannelMask(environmentValue("NSC_TRACE"));
        const std::string source = environmentValue("NSC_TRACE_SOURCE");
        if (!source.empty() && source.find_first_not_of("0123456789") == std::string::npos)
        {
            parsed.sourcePrefix = static_cast<std::size_t>(std::strtoull(source.c_str(), nullptr, 10));
        }
        const std::string memory = environmentValue("NSC_TRACE_MEMORY");
        parsed.withMemory = !memory.empty() && memory != "0";
        parsed.filePath = environmentValue("NSC_TRACE_FILE");
        return parsed;
    }();
    return value;
}

std::chrono::steady_clock::time_point processStart()
{
    static const std::chrono::steady_clock::time_point started = std::chrono::steady_clock::now();
    return started;
}

std::mutex& sinkMutex()
{
    static std::mutex value;
    return value;
}

// AB0 V1: the recent lines a crash report prints. Bounded, because a traced cold build writes hundreds of
//     thousands of lines and only the last ones say where it died.
std::deque<std::string>& recentLineBuffer()
{
    static std::deque<std::string> value;
    return value;
}

std::FILE* traceFile()
{
    static std::FILE* const file = []() -> std::FILE*
    {
        const std::string& path = settings().filePath;
        if (path.empty())
        {
            return nullptr;
        }
#if defined(_WIN32)
        std::FILE* opened = nullptr;
        if (fopen_s(&opened, path.c_str(), "wb") != 0)
            return nullptr;
        return opened;
#else
        return std::fopen(path.c_str(), "wb");
#endif
    }();
    return file;
}

// AB0 V1: a small ordinal per thread, assigned on its first line. The operating system identifier is wider and
//     tells a reader nothing it can use.
std::uint32_t threadOrdinal()
{
    static std::atomic<std::uint32_t> next{0};
    static thread_local const std::uint32_t ordinal = next.fetch_add(1U, std::memory_order_relaxed);
    return ordinal;
}

std::vector<std::string>& scopeStack()
{
    static thread_local std::vector<std::string> value;
    return value;
}
} // namespace

bool DiagnosticTrace::enabled(Channel channel) noexcept
{
    return (settings().mask & static_cast<std::uint32_t>(channel)) != 0U;
}

bool DiagnosticTrace::anyEnabled() noexcept
{
    return settings().mask != 0U;
}

std::uint64_t DiagnosticTrace::elapsedMilliseconds() noexcept
{
    const auto elapsed = std::chrono::steady_clock::now() - processStart();
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count());
}

std::size_t DiagnosticTrace::sourcePrefixLength() noexcept
{
    return settings().sourcePrefix;
}

std::uint64_t DiagnosticTrace::workingSetBytes() noexcept
{
#if defined(_WIN32)
    PROCESS_MEMORY_COUNTERS counters{};
    counters.cb = sizeof(counters);
    if (K32GetProcessMemoryInfo(GetCurrentProcess(), &counters, static_cast<DWORD>(sizeof(counters))) != 0)
    {
        return static_cast<std::uint64_t>(counters.WorkingSetSize);
    }
#endif
    return 0U;
}

void DiagnosticTrace::write(Channel channel, std::string_view text)
{
    if (!enabled(channel))
    {
        return;
    }

    std::string line = "-- nsc ";
    line += std::to_string(elapsedMilliseconds());
    line += "ms t";
    line += std::to_string(threadOrdinal());
    line += " d";
    line += std::to_string(scopeStack().size());
    line += ' ';
    line += channelName(channel);
    line += ' ';
    line.append(text.data(), text.size());
    if (settings().withMemory)
    {
        line += " ws=";
        line += std::to_string(workingSetBytes() / 1024U / 1024U);
        line += "MB";
    }
    line += '\n';

    const std::lock_guard<std::mutex> lock(sinkMutex());
    std::fwrite(line.data(), 1, line.size(), stderr);
    std::fflush(stderr);
    if (std::FILE* const file = traceFile(); file != nullptr)
    {
        std::fwrite(line.data(), 1, line.size(), file);
        std::fflush(file);
    }
    std::deque<std::string>& recent = recentLineBuffer();
    if (!line.empty() && line.back() == '\n')
    {
        line.pop_back();
    }
    recent.push_back(std::move(line));
    while (recent.size() > kRecentLineCapacity)
    {
        recent.pop_front();
    }
}

std::size_t DiagnosticTrace::enter(Channel channel, std::string_view name)
{
    // EN: The scope is pushed even when its channel is off, so that the depth and the crash stack stay the
    //     same whichever channels the run enabled. / ES: El ambito se apila aunque su canal este apagado, para
    //     que la profundidad y la pila del fallo no dependan de los canales encendidos.
    if (!anyEnabled())
    {
        return 0U;
    }
    write(channel, std::string("> ") + std::string(name));
    scopeStack().emplace_back(name);
    return scopeStack().size();
}

void DiagnosticTrace::leave(Channel channel, std::string_view name, std::uint64_t micros)
{
    if (!anyEnabled())
    {
        return;
    }
    std::vector<std::string>& stack = scopeStack();
    const bool matched = !stack.empty() && stack.back() == name;
    if (!stack.empty())
    {
        stack.pop_back();
    }
    std::string text = "< ";
    text += std::string(name);
    text += ' ';
    text += std::to_string(micros);
    text += "us";
    if (!matched)
    {
        text += " UNBALANCED";
    }
    write(channel, text);
}

std::string DiagnosticTrace::currentStack()
{
    const std::vector<std::string>& stack = scopeStack();
    std::string joined;
    for (const std::string& name : stack)
    {
        if (!joined.empty())
        {
            joined += " / ";
        }
        joined += name;
    }
    return joined;
}

std::vector<std::string> DiagnosticTrace::recentLines()
{
    const std::lock_guard<std::mutex> lock(sinkMutex());
    const std::deque<std::string>& recent = recentLineBuffer();
    return std::vector<std::string>(recent.begin(), recent.end());
}

std::string DiagnosticTrace::sourceExcerpt(std::string_view source, std::size_t length)
{
    if (length == 0U || source.empty())
    {
        return {};
    }
    const std::size_t taken = source.size() < length ? source.size() : length;
    std::string excerpt;
    excerpt.reserve(taken + 8U);
    for (std::size_t index = 0; index < taken; ++index)
    {
        const unsigned char character = static_cast<unsigned char>(source[index]);
        excerpt.push_back(character < 0x20U || character == 0x7FU ? ' ' : static_cast<char>(character));
    }
    if (taken < source.size())
    {
        excerpt += " ...";
    }
    return excerpt;
}
} // namespace nativesharp::basic
