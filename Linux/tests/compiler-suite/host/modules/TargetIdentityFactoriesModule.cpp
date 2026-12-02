#include "nsc_suite/TestRegistry.h"
#include "nativesharp/Target/TargetInfo.h"

#include <array>
#include <cstddef>
#include <string>
#include <utility>

namespace nsc::suite
{
namespace
{
using nativesharp::target::Architecture;
using nativesharp::target::CpuFeatureLevel;
using nativesharp::target::ObjectFormat;
using nativesharp::target::OperatingSystem;
using nativesharp::target::TargetInfo;

constexpr std::array kLevels{
    CpuFeatureLevel::Baseline,
    CpuFeatureLevel::X86_64_V2,
    CpuFeatureLevel::X86_64_V3,
    CpuFeatureLevel::X86_64_V4,
};

struct ExpectedIdentity
{
    Architecture architecture;
    CpuFeatureLevel requested;
    CpuFeatureLevel selected;
};

void addCase(TestRegistry& registry, std::string id, std::string profile, TestFunction function)
{
    registry.add(TestCase{std::move(id), "CF-TGT-022", "Host.Target", "unit",
        std::move(profile), {"target", "identity-factory"}, std::move(function)});
}

void expectIdentity(TestContext& context, const TargetInfo& target,
    ExpectedIdentity expected, std::string prefix)
{
    context.expect(target.architecture() == expected.architecture,
        prefix + " architecture must be exact");
    // Linux (S1-11): the x64 target is Linux/ELF (A1/A11).
    context.expect(target.operatingSystem() == OperatingSystem::Linux,
        prefix + " operating system must be Linux");
    context.expect(target.objectFormat() == ObjectFormat::ELF,
        prefix + " object format must be ELF");
    context.expect(target.requestedCpuFeatureLevel() == expected.requested,
        prefix + " requested CPU level must be exact");
    context.expect(target.cpuFeatureLevel() == expected.selected,
        prefix + " selected CPU level must be exact");
}

CpuFeatureLevel minimumLevel(CpuFeatureLevel left, CpuFeatureLevel right)
{
    return static_cast<unsigned>(left) <= static_cast<unsigned>(right) ? left : right;
}

bool sameIdentity(const TargetInfo& left, const TargetInfo& right)
{
    return left.architecture() == right.architecture() &&
           left.operatingSystem() == right.operatingSystem() &&
           left.objectFormat() == right.objectFormat() &&
           left.requestedCpuFeatureLevel() == right.requestedCpuFeatureLevel() &&
           left.cpuFeatureLevel() == right.cpuFeatureLevel();
}

void registerNominalCases(TestRegistry& registry)
{
    addCase(registry, "TF-TGT-169", "PR", [](TestContext& context) {
        expectIdentity(context, TargetInfo::DefaultX64(), {Architecture::X86_64,
            CpuFeatureLevel::Baseline, CpuFeatureLevel::Baseline}, "TF-TGT-169 default x64");
    });
    addCase(registry, "TF-TGT-170", "PR", [](TestContext& context) {
        expectIdentity(context,
            TargetInfo::DefaultX64(CpuFeatureLevel::X86_64_V3, CpuFeatureLevel::X86_64_V4),
            {Architecture::X86_64, CpuFeatureLevel::X86_64_V3, CpuFeatureLevel::X86_64_V3},
            "TF-TGT-170 custom x64");
    });
    addCase(registry, "TF-TGT-171", "PR", [](TestContext& context) {
        const TargetInfo x64 = TargetInfo::DefaultX64();
        expectIdentity(context, x64, {Architecture::X86_64,
            CpuFeatureLevel::Baseline, CpuFeatureLevel::Baseline}, "TF-TGT-171 fresh x64");
        // Linux: the Windows ARM64 assertion is removed (no Windows ARM64 target on Linux, A13).
    });
}

void registerInvariantAndBoundaryCases(TestRegistry& registry)
{
    addCase(registry, "TF-TGT-172", "PR", [](TestContext& context) {
        const TargetInfo constrained =
            TargetInfo::DefaultX64(CpuFeatureLevel::X86_64_V4, CpuFeatureLevel::Baseline);
        expectIdentity(context, constrained, {Architecture::X86_64,
            CpuFeatureLevel::X86_64_V4, CpuFeatureLevel::Baseline},
            "TF-TGT-172 constrained x64");
    });
    addCase(registry, "TF-TGT-173", "PR", [](TestContext& context) {
        expectIdentity(context,
            TargetInfo::DefaultX64(CpuFeatureLevel::Baseline, CpuFeatureLevel::X86_64_V4),
            {Architecture::X86_64, CpuFeatureLevel::Baseline, CpuFeatureLevel::Baseline},
            "TF-TGT-173 lower boundary");
        expectIdentity(context,
            TargetInfo::DefaultX64(CpuFeatureLevel::X86_64_V4, CpuFeatureLevel::X86_64_V4),
            {Architecture::X86_64, CpuFeatureLevel::X86_64_V4, CpuFeatureLevel::X86_64_V4},
            "TF-TGT-173 upper boundary");
        // Linux: the Windows ARM64 assertion is removed (no Windows ARM64 target on Linux, A13).
    });
}

void registerVariantMatrixCase(TestRegistry& registry)
{
    addCase(registry, "TF-TGT-174", "PR", [](TestContext& context) {
        for (const CpuFeatureLevel preferred : kLevels)
        {
            for (const CpuFeatureLevel available : kLevels)
            {
                expectIdentity(context, TargetInfo::DefaultX64(preferred, available),
                    {Architecture::X86_64, preferred, minimumLevel(preferred, available)},
                    "TF-TGT-174 x64 matrix entry");
            }
        }
        // Linux: the Windows ARM64 assertion is removed (no Windows ARM64 target on Linux, A13).
    });
}

void registerDeterminismCase(TestRegistry& registry)
{
    addCase(registry, "TF-TGT-175", "PR", [](TestContext& context) {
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
            const TargetInfo repeated =
                TargetInfo::DefaultX64(kLevels[index], CpuFeatureLevel::X86_64_V4);
            context.expect(sameIdentity(forward[index], reverse[index]) &&
                sameIdentity(forward[index], repeated),
                "TF-TGT-175 factory identity must be independent of order and repetition");
        }
        // Linux: the Windows ARM64 assertion is removed (no Windows ARM64 target on Linux, A13).
    });
}

void registerScaleCase(TestRegistry& registry)
{
    addCase(registry, "TF-TGT-176", "NIGHTLY", [](TestContext& context) {
        constexpr std::size_t iterationCount = 65536;
        for (std::size_t index = 0; index < iterationCount; ++index)
        {
            const CpuFeatureLevel preferred = kLevels[index % kLevels.size()];
            const CpuFeatureLevel available = kLevels[(index / kLevels.size()) % kLevels.size()];
            const TargetInfo target = TargetInfo::DefaultX64(preferred, available);
            const bool exact = target.architecture() == Architecture::X86_64 &&
                target.operatingSystem() == OperatingSystem::Linux &&
                target.objectFormat() == ObjectFormat::ELF &&
                target.requestedCpuFeatureLevel() == preferred &&
                target.cpuFeatureLevel() == minimumLevel(preferred, available);
            context.expect(exact, "TF-TGT-176 every scaled factory result must preserve identity");
        }
        // Linux: the Windows ARM64 assertion is removed (no Windows ARM64 target on Linux, A13).
    });
}
}

void registerTargetIdentityFactoriesModule(TestRegistry& registry)
{
    registerNominalCases(registry);
    registerInvariantAndBoundaryCases(registry);
    registerVariantMatrixCase(registry);
    registerDeterminismCase(registry);
    registerScaleCase(registry);
}
}
