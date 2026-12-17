#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <memory>

namespace nativesharp::runtime
{
class WindowsRuntimeBuilder;
}

namespace nativesharp::llvm_backend
{
class LlvmLowerer;
class LlvmModuleInspector;
class LlvmNativeSanitizer;
class ProjectOopLlvmLowerer;
class LlvmOptimizer;
class LlvmTargetMachine;
class ThinLtoBackend;

class LlvmModule final
{
public:
    LlvmModule(const LlvmModule&) = delete;
    LlvmModule& operator=(const LlvmModule&) = delete;
    ~LlvmModule();

    static std::unique_ptr<LlvmModule> parseText(std::string_view ir, std::string& error);
    static std::unique_ptr<LlvmModule> parseBitcode(std::span<const std::uint8_t> bitcode, std::string& error);
    bool verify(std::string& error) const;
    std::string text() const;
    bool streamTextSha256(std::string& hexDigest, std::uint64_t& byteCount) const;

private:
    friend class LlvmLowerer;
    // EN: Freeze DEC-05: read-only CFG, dominance and SSA inspection of the module.
    // ES: Congelamiento DEC-05: inspeccion de solo lectura de CFG, dominancia y SSA del modulo.
    friend class LlvmModuleInspector;
    friend class LlvmNativeSanitizer;
    friend class ProjectOopLlvmLowerer;
    friend class LlvmOptimizer;
    friend class LlvmTargetMachine;
    friend class runtime::WindowsRuntimeBuilder;
    friend class ThinLtoBackend;

    LlvmModule(void* context, void* module) noexcept;

    void* context_ = nullptr;
    void* module_ = nullptr;
};
} // namespace nativesharp::llvm_backend
