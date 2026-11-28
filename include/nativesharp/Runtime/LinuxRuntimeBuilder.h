#pragma once

#include <memory>
#include <string>
#include <string_view>

namespace nativesharp::llvm_backend
{
class LlvmModule;
}

namespace nativesharp::runtime
{
// Builds the LLVM modules of the linux-x64 runtime: the `__nativesharp_*` surface of the runtime ABI
// contract over the static C library, plus the program entry.
//
// The support functions are written in C (src/Runtime/Linux) and compiled to LLVM IR when nsc is
// built; this class parses that IR. The entry module defines `main`, which the C library startup calls,
// and `__nativesharp_start`; both run the NativeSharp entry method through the runtime.
//
// Every module is verified by LLVM and against the runtime ABI contract before it is returned.
class LinuxRuntimeBuilder final
{
public:
    // The entry method receives the command-line arguments (string[]) when enabled.
    void setMainArguments(bool enabled) noexcept { mainArguments_ = enabled; }

    // Support functions and entry in one module, for an executable whose entry method is `Main`.
    std::unique_ptr<llvm_backend::LlvmModule> build(std::string& error) const;
    std::unique_ptr<llvm_backend::LlvmModule> build(
        std::string_view mainSymbol,
        std::string& error) const;
    // Support functions only, for a runtime library.
    std::unique_ptr<llvm_backend::LlvmModule> buildSupport(std::string& error) const;
    // Entry only, for an executable linked with a runtime library.
    std::unique_ptr<llvm_backend::LlvmModule> buildEntry(
        std::string_view mainSymbol,
        std::string& error) const;

private:
    std::string entryText(std::string_view mainSymbol, bool declareRuntime) const;

    bool mainArguments_ = false;
};
}
