#include "nativesharp/LLVM/LlvmModule.h"

#include "nativesharp/Basic/Sha256.h"
#include "nativesharp/LLVM/LlvmVersion.h"

#include "LlvmCApi.h"
#include "../Basic/PhaseTraceLog.h"
#include <chrono>
#include <limits>

#if !defined(NSC_THINLTO_UNAVAILABLE)
#include "llvm/IR/Module.h"
#include "llvm/Support/SHA256.h"
#include "llvm/Support/raw_ostream.h"
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <bcrypt.h>
#pragma comment(lib, "bcrypt.lib")
#endif
#endif

namespace nativesharp::llvm_backend
{
#if !defined(NSC_THINLTO_UNAVAILABLE)
namespace
{
using Clock = std::chrono::steady_clock;
#if defined(_WIN32) && defined(BCRYPT_SHA256_ALG_HANDLE)
class SystemSha256Stream final : public llvm::raw_ostream
{
public:
    SystemSha256Stream()
    {
        valid_ = BCryptCreateHash(BCRYPT_SHA256_ALG_HANDLE, &handle_, nullptr, 0, nullptr, 0, 0) >= 0;
    }

    ~SystemSha256Stream() override
    {
        flush();
        if (handle_)
        {
            BCryptDestroyHash(handle_);
        }
    }

    bool valid() const noexcept
    {
        return valid_;
    }

    bool finish(std::string& hex, std::uint64_t& bytes)
    {
        flush();
        basic::Sha256Digest digest{};
        if (!valid_ || BCryptFinishHash(handle_, digest.data(), static_cast<ULONG>(digest.size()), 0) < 0)
        {
            return false;
        }
        hex = basic::sha256Hex(digest);
        bytes = size_;
        return true;
    }

private:
    void write_impl(const char* ptr, std::size_t size) override
    {
        size_ += size;
        if (valid_ && size)
        {
            valid_ = size <= std::numeric_limits<ULONG>::max() &&
                     BCryptHashData(handle_, reinterpret_cast<PUCHAR>(const_cast<char*>(ptr)), static_cast<ULONG>(size),
                                    0) >= 0;
        }
    }

    std::uint64_t current_pos() const override
    {
        return size_;
    }

    BCRYPT_HASH_HANDLE handle_ = nullptr;
    std::uint64_t size_ = 0;
    bool valid_ = false;
};
#endif

class Sha256RawOstream final : public llvm::raw_ostream
{
public:
    Sha256RawOstream() : llvm::raw_ostream(/*unbuffered=*/false)
    {
    }

    std::uint64_t byteCount() const noexcept
    {
        return byteCount_;
    }

    std::string finalizeHex()
    {
        flush();
        const std::array<std::uint8_t, 32> digest = hasher_.final();
        return basic::sha256Hex(digest);
    }

private:
    void write_impl(const char* ptr, std::size_t size) override
    {
        if (size == 0)
        {
            return;
        }
        hasher_.update(llvm::StringRef(ptr, size));
        byteCount_ += static_cast<std::uint64_t>(size);
    }

    std::uint64_t current_pos() const override
    {
        return byteCount_;
    }

    llvm::SHA256 hasher_;
    std::uint64_t byteCount_ = 0;
};
} // namespace
#endif
LlvmModule::LlvmModule(void* context, void* module) noexcept : context_(context), module_(module)
{
}

LlvmModule::~LlvmModule()
{
    if (module_ != nullptr)
    {
        llvm_api::LLVMDisposeModule(static_cast<llvm_api::LLVMModuleRef>(module_));
    }
    if (context_ != nullptr)
    {
        llvm_api::LLVMContextDispose(static_cast<llvm_api::LLVMContextRef>(context_));
    }
}

std::unique_ptr<LlvmModule> LlvmModule::parseText(std::string_view ir, std::string& error)
{
    error.clear();
    if (!verifyLoadedLlvmVersion(error))
    {
        return nullptr;
    }
    auto context = llvm_api::LLVMContextCreate();
    if (!context)
    {
        error = "cannot create LLVM context";
        return nullptr;
    }
    auto buffer = llvm_api::LLVMCreateMemoryBufferWithMemoryRangeCopy(ir.data(), ir.size(), "nsc.cpp.ir");
    if (!buffer)
    {
        llvm_api::LLVMContextDispose(context);
        error = "cannot create LLVM IR buffer";
        return nullptr;
    }
    llvm_api::LLVMModuleRef module = nullptr;
    char* message = nullptr;
    // LLVMParseIRInContext consumes the memory buffer on success and failure.
    const int failed = llvm_api::LLVMParseIRInContext(context, buffer, &module, &message);
    if (message)
    {
        error.assign(message);
        llvm_api::LLVMDisposeMessage(message);
    }
    if (failed || !module)
    {
        if (module)
        {
            llvm_api::LLVMDisposeModule(module);
        }
        llvm_api::LLVMContextDispose(context);
        if (error.empty())
        {
            error = "cannot parse LLVM IR";
        }
        return nullptr;
    }
    auto result = std::unique_ptr<LlvmModule>(new LlvmModule(context, module));
    if (!result->verify(error))
    {
        return nullptr;
    }
    return result;
}

std::unique_ptr<LlvmModule> LlvmModule::parseBitcode(std::span<const std::uint8_t> bitcode, std::string& error)
{
    error.clear();
    if (!verifyLoadedLlvmVersion(error))
    {
        return nullptr;
    }
    if (bitcode.empty())
    {
        error = "LLVM bitcode buffer is empty";
        return nullptr;
    }
    auto context = llvm_api::LLVMContextCreate();
    if (!context)
    {
        error = "cannot create LLVM context";
        return nullptr;
    }
    auto buffer = llvm_api::LLVMCreateMemoryBufferWithMemoryRangeCopy(reinterpret_cast<const char*>(bitcode.data()),
                                                                      bitcode.size(), "nsc.cpp.bc");
    if (!buffer)
    {
        llvm_api::LLVMContextDispose(context);
        error = "cannot create LLVM bitcode buffer";
        return nullptr;
    }
    llvm_api::LLVMModuleRef module = nullptr;
    const int failed = llvm_api::LLVMParseBitcodeInContext2(context, buffer, &module);
    llvm_api::LLVMDisposeMemoryBuffer(buffer);
    if (failed || !module)
    {
        if (module)
        {
            llvm_api::LLVMDisposeModule(module);
        }
        llvm_api::LLVMContextDispose(context);
        error = "cannot parse LLVM bitcode";
        return nullptr;
    }
    auto result = std::unique_ptr<LlvmModule>(new LlvmModule(context, module));
    if (!result->verify(error))
    {
        return nullptr;
    }
    return result;
}

bool LlvmModule::verify(std::string& error) const
{
    error.clear();
    if (!verifyLoadedLlvmVersion(error))
    {
        return false;
    }
    if (module_ == nullptr)
    {
        error = "LLVM module is null";
        return false;
    }

    char* message = nullptr;
    const int broken = llvm_api::LLVMVerifyModule(static_cast<llvm_api::LLVMModuleRef>(module_),
                                                  llvm_api::LLVMReturnStatusAction, &message);
    if (message != nullptr)
    {
        error.assign(message);
        llvm_api::LLVMDisposeMessage(message);
    }
    return broken == 0;
}

std::string LlvmModule::text() const
{
    if (module_ == nullptr)
    {
        return {};
    }

    char* message = llvm_api::LLVMPrintModuleToString(static_cast<llvm_api::LLVMModuleRef>(module_));
    if (message == nullptr)
    {
        return {};
    }

    std::string result(message);
    llvm_api::LLVMDisposeMessage(message);
    return result;
}

bool LlvmModule::streamTextSha256(std::string& hexDigest, std::uint64_t& byteCount) const
{
    hexDigest.clear();
    byteCount = 0;
    if (module_ == nullptr)
    {
        return false;
    }
#if !defined(NSC_THINLTO_UNAVAILABLE)
    const auto* llvmModule = reinterpret_cast<const llvm::Module*>(module_);
    const bool trace = basic::PhaseTraceLog::enabled();
    const auto start = trace ? Clock::now() : Clock::time_point{};
    const auto report = [&](const char* backend)
    {
        if (trace)
        {
            const auto micros = std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - start).count();
            basic::PhaseTraceLog::record("llvm-ir-identity module=" + llvmModule->getModuleIdentifier() +
                                         " backend=" + backend + " bytes=" + std::to_string(byteCount) +
                                         " us=" + std::to_string(micros));
        }
    };
#if defined(_WIN32) && defined(BCRYPT_SHA256_ALG_HANDLE)
    // Keep the byte stream and cache keys unchanged. On any provider failure
    // replay the complete printer into LLVM's SHA-256 implementation.
    SystemSha256Stream system;
    if (system.valid())
    {
        llvmModule->print(system, nullptr);
        if (system.finish(hexDigest, byteCount))
        {
            report("cng");
            return true;
        }
    }
#endif
    Sha256RawOstream stream;
    llvmModule->print(stream, nullptr);
    hexDigest = stream.finalizeHex();
    byteCount = stream.byteCount();
    report("llvm");
    return true;
#else
    const std::string printed = text();
    byteCount = static_cast<std::uint64_t>(printed.size());
    const auto bytes =
        std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(printed.data()), printed.size());
    hexDigest = basic::sha256Hex(basic::sha256(bytes));
    return true;
#endif
}
} // namespace nativesharp::llvm_backend
