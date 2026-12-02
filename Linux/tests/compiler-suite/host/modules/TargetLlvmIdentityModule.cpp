#include "nsc_suite/TestRegistry.h"
#include "nsc_suite/LinuxNotApplicable.h"
#include "nativesharp/Target/TargetInfo.h"

#include <array>
#include <cstddef>
#include <string>
#include <string_view>
#include <utility>

namespace nsc::suite
{
namespace
{
using nativesharp::target::CpuFeatureLevel;
using nativesharp::target::TargetInfo;

constexpr std::array kLevels{
    CpuFeatureLevel::Baseline,
    CpuFeatureLevel::X86_64_V2,
    CpuFeatureLevel::X86_64_V3,
    CpuFeatureLevel::X86_64_V4,
};

struct ExpectedLlvmIdentity
{
    std::string_view triple;
    std::string_view abi;
};

void addCase(TestRegistry& registry, std::string id, std::string profile, TestFunction function)
{
    registry.add(TestCase{std::move(id), "CF-TGT-025", "Host.Target", "unit",
        std::move(profile), {"target", "llvm-identity"}, std::move(function)});
}

void expectLlvmIdentity(TestContext& context, const TargetInfo& target,
    ExpectedLlvmIdentity expected, std::string prefix)
{
    context.expect(target.llvmTriple() == expected.triple, prefix + " LLVM triple must be exact");
    context.expect(target.abiName() == expected.abi, prefix + " ABI name must be exact");
}

bool sameLlvmIdentity(const TargetInfo& left, const TargetInfo& right)
{
    return left.llvmTriple() == right.llvmTriple() && left.abiName() == right.abiName();
}

// Linux (S1-11): the x64 target is x86_64-unknown-linux-gnu with the System V AMD64 ABI (A11,
// src/Target/TargetInfo.cpp).
void registerNominalCases(TestRegistry& registry)
{
    addCase(registry, "TF-TGT-193", "PR", [](TestContext& context) {
        expectLlvmIdentity(context, TargetInfo::DefaultX64(),
            {"x86_64-unknown-linux-gnu", "System V AMD64 ABI"}, "TF-TGT-193 x64");
    });
    addCase(registry, "TF-TGT-194", "PR", [](TestContext& context) {
#if defined(_WIN32)
        expectLlvmIdentity(context, TargetInfo::WindowsArm64(),
            {"aarch64-pc-windows-msvc", "Microsoft Windows ARM64 ABI"}, "TF-TGT-194 ARM64");
#else
        // Linux (S1-11): the whole case is the Windows ARM64 target (A13).
        notApplicableOnLinux(context, "TF-TGT-194",
            "LLVM identity of the Windows ARM64 target; Linux destination: none (x86-64 only, TF-TGT-193)");
#endif
    });
    addCase(registry, "TF-TGT-195", "PR", [](TestContext& context) {
        const TargetInfo fresh = TargetInfo::DefaultX64();
        expectLlvmIdentity(context, fresh,
            {"x86_64-unknown-linux-gnu", "System V AMD64 ABI"}, "TF-TGT-195 fresh target");
    });
}

void registerInvariantAndBoundaryCases(TestRegistry& registry)
{
    addCase(registry, "TF-TGT-196", "PR", [](TestContext& context) {
        const TargetInfo constrained =
            TargetInfo::DefaultX64(CpuFeatureLevel::X86_64_V4, CpuFeatureLevel::Baseline);
        expectLlvmIdentity(context, constrained,
            {"x86_64-unknown-linux-gnu", "System V AMD64 ABI"},
            "TF-TGT-196 CPU-constrained x64");
    });
    addCase(registry, "TF-TGT-197", "PR", [](TestContext& context) {
        const TargetInfo x64 = TargetInfo::DefaultX64();
        // Linux: the Windows ARM64 assertions are removed (no Windows ARM64 target on Linux, A13).
        // Linux (S1-11): "x86_64-unknown-linux-gnu" has 24 characters and "System V AMD64 ABI" 18 (A11).
        context.expect(x64.llvmTriple().size() == 24,
            "TF-TGT-197 LLVM triple lengths must be exact");
        context.expect(x64.abiName().size() == 18,
            "TF-TGT-197 ABI name lengths must be exact");
        context.expect(!x64.llvmTriple().empty() && !x64.abiName().empty(),
            "TF-TGT-197 target-machine identity strings must not be empty");
    });
}

void registerVariantMatrixCase(TestRegistry& registry)
{
    addCase(registry, "TF-TGT-198", "PR", [](TestContext& context) {
        for (const CpuFeatureLevel preferred : kLevels)
            for (const CpuFeatureLevel available : kLevels)
                expectLlvmIdentity(context, TargetInfo::DefaultX64(preferred, available),
                    {"x86_64-unknown-linux-gnu", "System V AMD64 ABI"},
                    "TF-TGT-198 x64 matrix entry");
        // Linux: the Windows ARM64 assertions are removed (no Windows ARM64 target on Linux, A13).
    });
}

void registerDeterminismCase(TestRegistry& registry)
{
    addCase(registry, "TF-TGT-199", "PR", [](TestContext& context) {
        std::array<TargetInfo, kLevels.size()> forward{
            TargetInfo::DefaultX64(), TargetInfo::DefaultX64(),
            TargetInfo::DefaultX64(), TargetInfo::DefaultX64()};
        std::array<TargetInfo, kLevels.size()> reverse{
            TargetInfo::DefaultX64(), TargetInfo::DefaultX64(),
            TargetInfo::DefaultX64(), TargetInfo::DefaultX64()};
        for (std::size_t index = 0; index < kLevels.size(); ++index)
            forward[index] = TargetInfo::DefaultX64(kLevels[index], CpuFeatureLevel::X86_64_V4);
        for (std::size_t index = kLevels.size(); index-- > 0;)
            reverse[index] = TargetInfo::DefaultX64(kLevels[index], CpuFeatureLevel::X86_64_V4);
        for (std::size_t index = 0; index < kLevels.size(); ++index)
        {
            context.expect(sameLlvmIdentity(forward[index], reverse[index]) &&
                sameLlvmIdentity(forward[index],
                    TargetInfo::DefaultX64(kLevels[index], CpuFeatureLevel::X86_64_V4)),
                "TF-TGT-199 LLVM identity must be independent of order and repetition");
        }
        // Linux: the Windows ARM64 assertions are removed (no Windows ARM64 target on Linux, A13).
    });
}

void registerScaleCase(TestRegistry& registry)
{
    addCase(registry, "TF-TGT-200", "NIGHTLY", [](TestContext& context) {
        constexpr std::size_t iterationCount = 65536;
        for (std::size_t index = 0; index < iterationCount; ++index)
        {
            if ((index & 1U) == 0)
            {
                const TargetInfo target = TargetInfo::DefaultX64(
                    kLevels[index % kLevels.size()], kLevels[(index / kLevels.size()) % kLevels.size()]);
                context.expect(target.llvmTriple() == "x86_64-unknown-linux-gnu" &&
                    target.abiName() == "System V AMD64 ABI",
                    "TF-TGT-200 every scaled x64 LLVM identity must be exact");
            }
            // Linux: the Windows ARM64 half of the iterations is removed (A13).
        }
    });
}
}

void registerTargetLlvmIdentityModule(TestRegistry& registry)
{
    registerNominalCases(registry);
    registerInvariantAndBoundaryCases(registry);
    registerVariantMatrixCase(registry);
    registerDeterminismCase(registry);
    registerScaleCase(registry);
}
}
