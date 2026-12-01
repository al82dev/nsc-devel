#include "nativesharp/LLVM/LlvmProcessTrace.h"

#include <atomic>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <system_error>
#include <vector>

namespace nativesharp::llvm_backend
{
namespace
{
std::atomic_bool processTraceActive{false};

}

void setLlvmProcessTraceActive(bool active) noexcept
{
    processTraceActive.store(active, std::memory_order_relaxed);
}

bool llvmProcessTraceActive() noexcept
{
    return processTraceActive.load(std::memory_order_relaxed);
}

bool llvmProcessTraceRequired(std::span<const std::string_view> arguments) noexcept
{
    bool optimizedPipeline = false;
    bool traceRequested = false;
    for (const std::string_view argument : arguments)
    {
        optimizedPipeline = optimizedPipeline ||
            argument == "-O1" || argument == "-O2" || argument == "-O3";
        traceRequested = traceRequested || argument == "--llvm-pass-trace";
    }
    return optimizedPipeline && traceRequested;
}

bool runCurrentExecutableWithCapturedStandardError(
    std::string_view childArgument,
    LlvmTraceChildResult& result)
{
    result = LlvmTraceChildResult{};
    (void)childArgument;
    result.launchError = "process-boundary LLVM tracing is not used on Linux: the trace is captured in this process";
    return false;
}
}
