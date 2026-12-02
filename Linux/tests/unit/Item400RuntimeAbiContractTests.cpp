#include "nativesharp/LLVM/LlvmModule.h"
#include "nativesharp/Runtime/RuntimeAbiContract.h"
#include "nativesharp/Platform/Linux/Runtime/LinuxRuntimeBuilder.h"

#include "../support/TestContext.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>

int main()
{
    using namespace nativesharp::runtime;
    using nativesharp::llvm_backend::LlvmModule;
    using nativesharp::tests::TestContext;

    TestContext tests;
    tests.expect(kRuntimeAbiMajor == 1 && kRuntimeAbiMinor == 2,
        "runtime ABI has one authoritative semantic version");
    tests.expect(kRuntimeSymbolSetVersion == 6 && kRuntimeAbiSymbols.size() == 102,
        "runtime symbol set 6 freezes all 102 NativeSharp-prefixed exports");
    tests.expect(std::is_sorted(kRuntimeAbiSymbols.begin(), kRuntimeAbiSymbols.end(),
                     [](const RuntimeAbiSymbol& left, const RuntimeAbiSymbol& right) {
                         return left.name < right.name;
                     }),
        "runtime ABI symbols have deterministic canonical order");

    const std::string manifest = runtimeAbiContractManifest();
    tests.expect(manifest.starts_with("NSRUNTIMEABI 1.2\nsymbol_set=6\n"),
        "runtime ABI manifest carries independent ABI and symbol-set versions");
    // Linux: the runtime of the x86-64 Linux target uses the System V C calling convention, not the Win64 one.
    tests.expect(manifest.find("target=x86_64-unknown-linux-gnu\n") != std::string::npos &&
                     manifest.find("calling_convention=sysv-c\n") != std::string::npos,
        "runtime ABI manifest freezes target and calling convention");
    tests.expect(manifest.find("function __nativesharp_alloc ptr(i64)\n") != std::string::npos &&
                     manifest.find("function __nativesharp_console_readline ptr(ptr)\n") !=
                         std::string::npos &&
                     manifest.find("data __nativesharp_exception_tls_index i32\n") != std::string::npos,
        "runtime ABI manifest distinguishes exact function and data types");
    // Linux: the fingerprint of the Linux contract (target x86_64-unknown-linux-gnu) as the Linux compiler freezes it
    // today; it differs from the Windows value 2cddeff864c7dfc6 because the manifest names the Linux target.
    tests.expect(runtimeAbiContractFingerprintHex() == "4235113313b990cd",
        "runtime ABI contract fingerprint changes only with reviewed contract evidence");

    const std::filesystem::path evidence =
        nativesharp::tests::evidenceRoot("nativesharp_item400_runtime_abi_contract");
    std::error_code filesystemError;
    std::filesystem::remove_all(evidence, filesystemError);
    filesystemError.clear();
    const std::filesystem::path artifact = evidence / "nested/NativeSharpRuntime.abi";
    std::string error;
    tests.expect(writeRuntimeAbiContract(artifact, error) && error.empty(),
        "runtime ABI writer creates the canonical distributable artifact");
    tests.expect(verifyRuntimeAbiContractFile(artifact, error) && error.empty(),
        "runtime ABI artifact verifies against the compiler's exact contract");
    {
        std::ofstream altered(artifact, std::ios::binary | std::ios::app);
        altered << "function __nativesharp_future void()\n";
    }
    tests.expect(!verifyRuntimeAbiContractFile(artifact, error) &&
                         error.find("expected fingerprint 4235113313b990cd") != std::string::npos,
        "runtime ABI artifact rejects unversioned contract drift");

    LinuxRuntimeBuilder builder;
    std::unique_ptr<LlvmModule> executable = builder.build(error);
    tests.expect(executable != nullptr && error.empty(),
        "executable runtime is constructed only after formal ABI verification");
    if (executable != nullptr)
    {
        const std::string text = executable->text();
        tests.expect(verifyRuntimeAbiContract(text, RuntimeAbiImageKind::Executable, error) && error.empty(),
            "formal verifier accepts the complete executable runtime");

        // Linux: the C runtime's definition carries attributes (`define noalias noundef ptr @__nativesharp_alloc(i64
        // noundef %0)`), so the whole definition line is rewritten to return i64.
        std::string wrongType = text;
        const std::size_t lineStart = wrongType.find("\ndefine noalias noundef ptr @__nativesharp_alloc(i64");
        const std::size_t namePosition = lineStart == std::string::npos ? lineStart : wrongType.find('@', lineStart);
        if (lineStart != std::string::npos)
        {
            wrongType.replace(lineStart + 1, namePosition - lineStart - 1, "define i64 ");
        }
        tests.expect(!verifyRuntimeAbiContract(
                         wrongType, RuntimeAbiImageKind::Executable, error) &&
                         error.find("type mismatch") != std::string::npos &&
                         error.find("__nativesharp_alloc") != std::string::npos,
            "formal verifier rejects a signature drift with the symbol named");

        std::string unexpected = text;
        unexpected += "\ndefine void @__nativesharp_uncontracted() { ret void }\n";
        tests.expect(!verifyRuntimeAbiContract(
                         unexpected, RuntimeAbiImageKind::Executable, error) &&
                         error.find("uncontracted runtime ABI symbol") != std::string::npos,
            "formal verifier rejects exports absent from the versioned contract");
    }

    std::unique_ptr<LlvmModule> support = builder.buildSupport(error);
    tests.expect(support != nullptr && error.empty(),
        "support-library runtime is constructed through its explicit ABI image kind");
    if (support != nullptr)
    {
        tests.expect(verifyRuntimeAbiContract(
                         support->text(), RuntimeAbiImageKind::SupportLibrary, error) && error.empty(),
            "support-library contract permits only the separately supplied entry point to be absent");
    }

    return tests.result();
}
