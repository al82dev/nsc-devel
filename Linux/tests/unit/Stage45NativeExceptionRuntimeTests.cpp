#include "nativesharp/Platform/Linux/LLVM/ElfObjectVerifier.h"
#include "nativesharp/LLVM/LlvmModule.h"
#include "nativesharp/LLVM/LlvmTargetMachine.h"
#include "nativesharp/Platform/Linux/Runtime/LinuxRuntimeBuilder.h"

#include "../support/LinuxParity.h"
#include "../support/TestContext.h"

#include <filesystem>
#include <memory>
#include <string>

int main()
{
    using nativesharp::llvm_backend::ElfObjectVerifier;
    using nativesharp::llvm_backend::LlvmCodeGenFileType;
    using nativesharp::llvm_backend::LlvmModule;
    using nativesharp::llvm_backend::LlvmTargetMachine;
    using nativesharp::runtime::LinuxRuntimeBuilder;
    using nativesharp::tests::TestContext;

    TestContext tests;
    LinuxRuntimeBuilder builder;
    std::string error;
    std::unique_ptr<LlvmModule> module = builder.build(error);
    tests.expect(module != nullptr, "Stage 45.8 builds the native Linux exception runtime");
    tests.expect(error.empty(), "Stage 45.8 runtime construction keeps the diagnostic empty");
    if (module == nullptr)
    {
        return tests.result();
    }

    std::string verificationError;
    tests.expect(module->verify(verificationError), "Stage 45.8 runtime passes LLVMVerifyModule");
    tests.expect(verificationError.empty(), "verified Stage 45.8 runtime has no LLVM diagnostic");

    const std::string text = module->text();
    using nativesharp::tests::linux_parity::irCalls;
    using nativesharp::tests::linux_parity::irDeclares;
    using nativesharp::tests::linux_parity::irDefines;
    // Linux: the runtime keeps the current exception in a thread_local variable of its own (no Win32 TLS slot); the
    // contract still requires the index data symbol, kept with the "no index" value.
    tests.expect(text.find("@__nativesharp_exception_tls_index = global i32 -1") != std::string::npos,
        "runtime stores the process-wide TLS slot index with TLS_OUT_OF_INDEXES sentinel");
    tests.expect(text.find("@nsrt_current_exception = internal thread_local") != std::string::npos,
        "runtime keeps the current exception in thread-local storage");
    tests.expect(irDeclares(text, "_Unwind_RaiseException"),
        "runtime imports _Unwind_RaiseException of the system unwinder");
    tests.expect(irDeclares(text, "_Unwind_DeleteException"),
        "runtime imports _Unwind_DeleteException of the system unwinder");

    tests.expect(irDefines(text, "__nativesharp_eh_init"),
        "runtime defines explicit EH/TLS initialization");
    tests.expect(irDefines(text, "__nativesharp_exception_current"),
        "runtime exposes the current NativeSharp exception for the executing thread");
    tests.expect(irDefines(text, "__nativesharp_exception_clear"),
        "runtime exposes deterministic clearing of the current exception");
    tests.expect(irDefines(text, "__nativesharp_throw"),
        "runtime defines the native throw ABI");
    tests.expect(irDefines(text, "__nativesharp_eh_filter"),
        "runtime defines the exception filter ABI");
    tests.expect(irDefines(text, "__nsrt_personality_v0"),
        "runtime defines the NativeSharp Itanium personality (L14)");

    tests.expect(irCalls(text, "llvm.threadlocal.address.p0"),
        "throw/clear/current publish exception state through thread-local storage, not a process-global pointer");
    tests.expect(irCalls(text, "_Unwind_RaiseException"),
        "throw transfers control through the system unwinder (_Unwind_RaiseException)");
    tests.expect(irCalls(text, "__nativesharp_eh_init"),
        "native process startup initializes exception state before user Main can create threads");
    tests.expect(text.find("@nsrt_terminate(i32 noundef 253)") != std::string::npos,
        "runtime failure terminates deterministically instead of entering reachable LLVM unreachable UB");
    // Linux: the Windows SEH exception code 0xE04E5301 and the RaiseException argument layout become the Itanium
    // exception class "NSHPNSEX" of the unwind header.
    tests.expect(text.find("5643934267774027096") != std::string::npos,
        "runtime embeds the NativeSharp exception class NSHPNSEX in the unwind header");
    // Linux: the startup panic funclet of the Windows x64 personality (__C_specific_handler, catchswitch/catchpad)
    // has no counterpart; an unhandled panic is ended by the forced unwinding of the runtime (exit code 142).
    tests.expect(irDefines(text, "__nativesharp_panic_eh_filter") && irDefines(text, "nsrt_panic_stop"),
        "runtime contains the dedicated NativeSharp panic filter and the stop function of unhandled panics");
    tests.expect(text.find("catchswitch") == std::string::npos && text.find("cleanuppad") == std::string::npos,
        "the Linux runtime uses no Windows funclets");

    std::string targetError;
    std::unique_ptr<LlvmTargetMachine> target = LlvmTargetMachine::createDefaultX64(targetError);
    tests.expect(target != nullptr, "Stage 45.8 obtains the x86-64 Linux target machine");
    tests.expect(targetError.empty(), "x86-64 Linux target creation has no diagnostic");
    if (target != nullptr)
    {
        const std::filesystem::path objectPath =
            std::filesystem::temp_directory_path() / "nativesharp_stage45_8_runtime.o";
        std::error_code cleanupError;
        std::filesystem::remove(objectPath, cleanupError);
        std::string emissionError;
        tests.expect(target->emit(*module, objectPath, LlvmCodeGenFileType::Object, emissionError),
            "Stage 45.8 native exception runtime emits a real x86-64 ELF object");
        tests.expect(emissionError.empty(), "Stage 45.8 ELF emission keeps the diagnostic empty");
        ElfObjectVerifier verifier;
        tests.expect(verifier.verify(objectPath),
            "ELF object verifier accepts the Stage 45.8 runtime object");
        std::filesystem::remove(objectPath, cleanupError);
    }

    return tests.result();
}
