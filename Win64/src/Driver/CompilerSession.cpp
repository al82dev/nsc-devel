#include "Internal/DriverInternal.h"
#include "Internal/ProjectCommandSupport.h"
#include "../Basic/PhaseTraceLog.h"
#include "nativesharp/Target/TargetInfo.h"
#if defined(NSC_ENABLE_CPP_INTEROP)
#include "nativesharp/Interop/CppCachedSessionFactory.h"
#include "nativesharp/Interop/CppClangSessionFactory.h"
#endif

namespace nativesharp::driver
{
using target::BuiltinLayoutKind;

#if 0  // INSTRUMENTATION CODE: enable only for an explicitly authorized diagnostic build.
constexpr char kTemporaryDefaultGenericsTracePath[] =
    R"(A:\temp\nsc-generics-trace.log)";
#endif // INSTRUMENTATION CODE

#if 0  // INSTRUMENTATION CODE: exact file-open effects for the parked CLI parser.
ExitCode openCompilerGenericsTrace(
    const std::filesystem::path& path,
    std::string_view displayPath,
    bool automatic,
    std::ostream& error)
{
    const std::filesystem::path tracePath = automatic
        ? std::filesystem::path(kTemporaryDefaultGenericsTracePath)
        : path;
    if (activeExecutionScope != nullptr && activeExecutionScope->openGenericsTrace(tracePath))
        return ExitCode::Success;
    if (automatic)
    {
        error << "nsc: error: could not open temporary generics trace file '"
              << kTemporaryDefaultGenericsTracePath << "'\n";
        return ExitCode::CompilationError;
    }
    error << "nsc: error: could not open generics trace file '"
          << displayPath << "'\n";
    return ExitCode::CommandLineError;
}
#endif // INSTRUMENTATION CODE

ExitCode parseAndConfigureInvocation(std::span<const std::string_view> arguments, DriverExecutionScope& executionScope,
                                     CompilationJobPolicy& jobPolicy, CompilerInvocation& invocation,
                                     std::ostream& error)
{
    const ExitCode result = parseCompilerInvocation(arguments, executionScope.projectLoader, invocation, error);
    executionScope.reportTiming = invocation.reportTiming;
    // AB0 S9 (T045): trace lines from the interop layers are kept only when --time will print them.
    basic::PhaseTraceLog::setEnabled(invocation.reportTiming);
    executionScope.reportProgress = invocation.reportProgress;
    executionScope.validateSystemImports = invocation.validateSystemImports;
    executionScope.crtStartup = invocation.crtStartup;
    executionScope.addressSanitizerClang = invocation.addressSanitizerClang;
    executionScope.addressSanitizerRuntime = invocation.addressSanitizerRuntime;
    executionScope.genei = invocation.genei;
    executionScope.geneiAppId = invocation.geneiAppId;
    executionScope.progressFormat = invocation.progressFormat;
    executionScope.projectLoadOptions = invocation.projectLoadOptions;
    executionScope.cppHeaderCacheDirs = invocation.cppHeaderCacheDirs;
    executionScope.cppHeaderCacheDisabled = invocation.cppHeaderCacheDisabled;
    if (invocation.timeoutMilliseconds.has_value())
    {
        executionScope.deadline = executionScope.started + std::chrono::milliseconds(*invocation.timeoutMilliseconds);
    }
    if (invocation.optimizationBudgetMilliseconds.has_value())
    {
        executionScope.o2Budget.setBudgetMilliseconds(*invocation.optimizationBudgetMilliseconds);
    }
    if (invocation.requestedJobs.has_value())
    {
        jobPolicy.setRequestedJobs(*invocation.requestedJobs);
    }
    if (invocation.reservedCores.has_value())
    {
        jobPolicy.setReservedCores(*invocation.reservedCores);
    }
    executionScope.compilationLifetime.setWorkerCount(jobPolicy.effectiveJobs());
    return result;
}

void installAndReportFloatingPoint(const CompilerInvocation& invocation,
                                   llvm_backend::FloatingPointModeScope& floatingPointModeScope, std::ostream& output)
{
    floatingPointModeScope.set(invocation.floatingPointMode);
    floatingPointModeScope.setFmaContractPolicy(invocation.fmaContractPolicy);
    floatingPointModeScope.setRoundingMode(invocation.floatingPointRoundingMode);
    floatingPointModeScope.setDenormalMode(invocation.floatingPointDenormalMode);
    if (invocation.floatingPointModeSeen)
    {
        output << "floating-point-mode: " << llvm_backend::floatingPointModeName(invocation.floatingPointMode) << '\n';
    }
    if (invocation.fmaContractPolicySeen)
    {
        output << "fma-contract-policy: " << llvm_backend::fmaContractPolicyName(invocation.fmaContractPolicy) << '\n';
    }
    if (invocation.floatingPointRoundingModeSeen)
    {
        output << "floating-point-rounding: "
               << llvm_backend::floatingPointRoundingModeName(invocation.floatingPointRoundingMode) << '\n';
    }
    if (invocation.floatingPointDenormalModeSeen)
    {
        output << "floating-point-denormal: "
               << llvm_backend::floatingPointDenormalModeName(invocation.floatingPointDenormalMode) << '\n';
    }
}

ExitCode pruneInvocationArtifactCache(const CompilerInvocation& invocation,
                                      llvm_backend::CompilationArtifactCache& artifactCache, std::ostream& output,
                                      std::ostream& error)
{
    if (invocation.artifactCacheRoot.has_value())
    {
        artifactCache.setRoot(*invocation.artifactCacheRoot);
    }
    if (!invocation.artifactCacheMaximumSeen && !invocation.defaultArtifactCache)
    {
        return ExitCode::Success;
    }
    std::size_t evictedEntries = 0;
    std::uintmax_t evictedBytes = 0;
    std::string pruneError;
    if (!artifactCache.prune(invocation.artifactCacheMaximumBytes, evictedEntries, evictedBytes, pruneError))
    {
        error << "nsc: error: artifact-cache eviction failed: " << pruneError << '\n';
        return ExitCode::CompilationError;
    }
    output << "artifact-cache-evicted-entries: " << evictedEntries << '\n'
           << "artifact-cache-evicted-bytes: " << evictedBytes << '\n';
    return ExitCode::Success;
}

ExitCode validateInvocationAndCache(CompilerInvocation& invocation,
                                    llvm_backend::CompilationArtifactCache& artifactCache, std::ostream& output,
                                    std::ostream& error)
{
    if (invocation.arguments.empty())
    {
        error << "nsc: error: compilation options require an action or input file\n";
        return ExitCode::CommandLineError;
    }
    ExitCode result = validateCompilerInvocation(invocation, error);
    if (result != ExitCode::Success)
    {
        return result;
    }
    result = pruneInvocationArtifactCache(invocation, artifactCache, output, error);
    if (result != ExitCode::Success)
    {
        return result;
    }
    return validateCompilerLinkOptions(invocation, error);
}

void reportCompilationProfile(const CompilerInvocation& invocation, std::ostream& output)
{
    if (!invocation.compilationProfile.has_value())
    {
        return;
    }
    output << "compilation-profile: " << compilationProfileName(*invocation.compilationProfile) << '\n'
           << "profile-optimization: " << llvm_backend::llvmOptimizationLevelName(invocation.optimizationLevel) << '\n'
           << "profile-debug-information: " << llvm_backend::debugInformationKindName(invocation.debugInformation)
           << '\n';
}

ExitCode executeCompilerSession(const Driver& driver, std::span<const std::string_view> arguments,
                                DriverExecutionScope& executionScope, CompilationJobPolicy& jobPolicy,
                                llvm_backend::CompilationArtifactCache& artifactCache,
                                llvm_backend::FloatingPointModeScope& floatingPointModeScope, std::ostream& output,
                                std::ostream& error)
{
    if (arguments.empty())
    {
        CompilerActionDispatcher::showHelp(output);
        return ExitCode::Success;
    }
    CompilerInvocation invocation;
    ExitCode result = parseAndConfigureInvocation(arguments, executionScope, jobPolicy, invocation, error);
    if (result != ExitCode::Success)
    {
        return result;
    }
    if (!invocation.cppSystemIncludes.empty() && !invocation.cppClangRoot.has_value())
    {
        error << "nsc: error: --cpp-system-include requires --cpp-clang-root\n";
        return ExitCode::CommandLineError;
    }
    // EN: T19-036. The CPU level selected for every target machine and C/C++ session of this compilation.
    // ES: T19-036. El nivel de CPU de todas las maquinas destino y sesiones C/C++ de esta compilacion.
    target::CpuFeatureLevel cpuLevel = target::CpuFeatureLevel::Baseline;
    if (invocation.cpuLevel.has_value())
    {
        const auto parsed = target::parseCpuFeatureLevel(*invocation.cpuLevel);
        if (!parsed.has_value())
        {
            error << "nsc: error: CPU level must be 'x86-64', 'x86-64-v2', 'x86-64-v3', or 'x86-64-v4'\n";
            return ExitCode::CommandLineError;
        }
        cpuLevel = *parsed;
    }
    target::CpuFeatureLevelScope cpuLevelScope(cpuLevel);
#if defined(NSC_ENABLE_CPP_INTEROP)
    auto cppFactory = std::make_shared<interop::CppClangSessionFactory>();
    std::unique_ptr<interop::CppCachedSessionFactory> cachedCppFactory;
    if (invocation.cppClangRoot.has_value())
    {
        std::error_code ec;
        auto workingDirectory = std::filesystem::current_path(ec);
        if (ec)
        {
            error << "nsc: error: cannot determine the C/C++ working directory\n";
            return ExitCode::CommandLineError;
        }
        const auto& root = *invocation.cppClangRoot;
        // AB0 I3 (T140): the driver reference is only recorded now (the driver runs as "clang", T142), but the
        //     .cppdeps record and the build manifest still list it as an input file. A root without bin\clang.exe
        //     (the nsc installation, T140) records nsc.exe instead, a file that exists and that the build id
        //     already identifies.
        std::filesystem::path driverReference = root / "bin" / "clang.exe";
        std::error_code driverError;
        if (!std::filesystem::is_regular_file(driverReference, driverError) || driverError)
        {
            const std::filesystem::path compiler = compilerExecutablePath();
            if (!compiler.empty())
            {
                driverReference = compiler;
            }
        }
        executionScope.cppSessionEnvironment = interop::CppProjectSessionEnvironment{
            std::string(target::TargetInfo::WindowsX64().llvmTriple()), std::move(driverReference),
            root / "lib" / "clang" / "23", std::move(workingDirectory), invocation.cppSystemIncludes};
        if (cpuLevel != target::CpuFeatureLevel::Baseline)
        {
            executionScope.cppSessionEnvironment->targetCpu =
                std::string(target::TargetInfo::WindowsX64(cpuLevel, cpuLevel).llvmCpuName());
        }
    }
#else
    if (invocation.cppClangRoot.has_value())
    {
        error << "nsc: error: this compiler was built without C/C++ interoperability\n";
        return ExitCode::CommandLineError;
    }
#endif
    installAndReportFloatingPoint(invocation, floatingPointModeScope, output);
    result = validateInvocationAndCache(invocation, artifactCache, output, error);
    if (result != ExitCode::Success)
    {
        return result;
    }
#if defined(NSC_ENABLE_CPP_INTEROP)
    if (invocation.cppClangRoot.has_value())
    {
        if (!invocation.cppHeaderCacheDisabled &&
            !(invocation.arguments.size() >= 1U && invocation.arguments[0] == "--build-cpp-cache"))
        {
            interop::CppHeaderCacheConfig cacheConfig;
            cacheConfig.readOnlyCacheDirs = invocation.cppHeaderCacheDirs;
            cacheConfig.emitPchForTemplatesOrInline = true;
            cacheConfig.compilerBuildId = std::string(kCompilerReleaseVersion);
            if (!invocation.artifactCacheDisabled && invocation.artifactCacheRoot &&
                !invocation.artifactCacheRoot->empty())
            {
                cacheConfig.localCacheDir = (*invocation.artifactCacheRoot / "CppInterop").lexically_normal();
            }
            else
            {
                for (std::size_t idx = 1U; idx < invocation.arguments.size(); ++idx)
                {
                    const std::filesystem::path candidate(
                        std::u8string(invocation.arguments[idx].begin(), invocation.arguments[idx].end()));
                    if (candidate.extension() == ".nsproj")
                    {
                        std::error_code pathEc;
                        const auto absProject = std::filesystem::absolute(candidate, pathEc);
                        if (!pathEc && absProject.has_parent_path())
                        {
                            cacheConfig.localCacheDir =
                                (absProject.parent_path() / "obj" / "nativesharp" / "CppInterop").lexically_normal();
                        }
                        break;
                    }
                }
            }
            cachedCppFactory = std::make_unique<interop::CppCachedSessionFactory>(cppFactory, std::move(cacheConfig));
            executionScope.cppSessionFactory = cachedCppFactory.get();
        }
        else
        {
            executionScope.cppSessionFactory = cppFactory.get();
        }
    }
#endif
    reportCompilationProfile(invocation, output);
    return CompilerActionDispatcher(driver, invocation.arguments, invocation, jobPolicy,
                                    executionScope.projectLoadOptions, kCompilerStage, output, error)
        .dispatch();
}

ExitCode runCompilerSession(const Driver& driver, std::span<const std::string_view> arguments, std::ostream& output,
                            std::ostream& error, compilation::CompilationInputManifest* preparedInputManifest)
{
    DriverExecutionScope executionScope(output, error);
    executionScope.preparedInputManifest = preparedInputManifest;
    llvm_backend::LlvmOptimizationBudgetScope optimizationBudgetScope(executionScope.o2Budget);
    CompilationJobPolicy jobPolicy;
    CompilationJobPolicyScope jobPolicyScope(jobPolicy);
    llvm_backend::CompilationArtifactCache artifactCache;
    artifactCache.setCodegenIdentity(std::string(llvm_backend::kCodegenCacheIdentity));
    llvm_backend::CompilationArtifactCacheScope artifactCacheScope(artifactCache);
    llvm_backend::FloatingPointModeScope floatingPointModeScope;
    DriverExecutionScope* previousScope = activeExecutionScope;
    activeExecutionScope = &executionScope;
    try
    {
        const ExitCode result = executeCompilerSession(driver, arguments, executionScope, jobPolicy, artifactCache,
                                                       floatingPointModeScope, output, error);
        activeExecutionScope = previousScope;
        return result;
    }
    catch (...)
    {
        activeExecutionScope = previousScope;
        throw;
    }
}
} // namespace nativesharp::driver
