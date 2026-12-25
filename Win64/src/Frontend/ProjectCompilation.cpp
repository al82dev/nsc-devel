#include "nativesharp/Interop/CppInteropSession.h"
#include "nativesharp/Frontend/ProjectCompilation.h"
#include "nativesharp/Frontend/PrecompiledTemplateSources.h"
#include "Cache/CachePayloadReader.h"
#include "Cache/CachePayloadWriter.h"
#include "Cache/SyntaxProductCacheCodec.h"
#include "Cache/SourceSyntaxCache.h"
#include "Cache/FunctionProducts.h"
#include "Bodies/ProjectBodyStore.h"
#include "Internal/ProjectPhaseTimer.h"
#include "../Basic/PhaseCounters.h"
#include "../Basic/PhaseTraceLog.h"
#include "nativesharp/Basic/ScopedSubPhaseTimer.h"
#include "nativesharp/Basic/DiagnosticTrace.h"
#include "Internal/IndexShadowCheckSwitch.h"
#include "Internal/IndexShadowMismatch.h"
#include "nativesharp/Frontend/ComptimeEngine.h"
#include "nativesharp/Frontend/CppMemberProjectionCache.h"
#include "nativesharp/Frontend/CppParserProjectInventory.h"
#include "nativesharp/Frontend/CppScopedTypeNames.h"
#include "nativesharp/Frontend/ProjectOopHirNode.h"
#include "nativesharp/Frontend/TemplateParseCache.h"

#include "nativesharp/Basic/Sha256.h"
#include "nativesharp/Basic/TransparentStringHash.h"
#include "nativesharp/Basic/Version.h"
#include "nativesharp/Compilation/ProjectGraphLoader.h"
#include "nativesharp/Driver/CompilationWorkerPool.h"
#include "nativesharp/AST/AstArena.h"
#include "nativesharp/AST/AstNode.h"
#include "nativesharp/AST/TypeSyntax.h"
#include "nativesharp/Language/CallableSemantics.h"
#include "nativesharp/Language/GenericSemantics.h"
#include "nativesharp/Parser/Parser.h"
#include "nativesharp/Lexer/TokenKind.h"
#include "nativesharp/Source/SourceFile.h"
#include "nativesharp/Source/SourcePosition.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cctype>
#include <cstdint>
#include <exception>
#include <functional>
#include <map>
#include <set>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <cstdlib>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>

namespace nativesharp::frontend
{
namespace
{
// NT1: the containing types of a mirrored NativeSharp struct as identity segments. / Los tipos contenedores de un
//     struct NativeSharp espejado como segmentos de identidad.
std::vector<compilation::TypeNameSegment> mirrorContainingTypes(const std::vector<std::string>& containingTypes)
{
    std::vector<compilation::TypeNameSegment> segments;
    segments.reserve(containingTypes.size());
    for (const auto& name : containingTypes)
    {
        segments.push_back({name, 0});
    }
    return segments;
}
} // namespace

void ProjectCompilation::setLifetime(ProjectCompilationLifetime& lifetime) noexcept
{
    lifetime_ = &lifetime;
    lifetime_->setWorkerCount(compilationJobs_);
}

bool ProjectCompilation::setCppInteropSession(std::unique_ptr<interop::CppInteropSession> session, std::string& error)
{
    if (compilationAttempted_)
    {
        error = "C/C++ interoperability session must be set before compilation starts";
        return false;
    }
    if (session && session->state() != interop::CppSessionState::Ready)
    {
        error = "C/C++ interoperability session must be ready";
        return false;
    }
    cppInteropSession_ = std::move(session);
    error.clear();
    return true;
}

interop::CppInteropSession* ProjectCompilation::cppInteropSession() const noexcept
{
    return cppInteropSession_.get();
}

bool ProjectCompilation::setCppImportedFunctions(std::vector<NamespaceFunctionSymbol> functions, std::string& error)
{
    if (compilationAttempted_)
    {
        error = "C/C++ functions must be set before compilation starts";
        return false;
    }
    if (cppFunctionProvider_)
    {
        error = "C/C++ functions and a function provider cannot both be configured";
        return false;
    }
    ProjectNamespaceFunctionModel validation;
    if (!validation.setCppImportedFunctions(functions, error))
    {
        return false;
    }
    cppImportedFunctions_ = std::move(functions);
    cppImportedFunctionsConfigured_ = true;
    error.clear();
    return true;
}

bool ProjectCompilation::setCppVariadicCallPlanProvider(CppVariadicCallPlanProvider provider, std::string& error)
{
    if (compilationAttempted_)
    {
        error = "C/C++ variadic plan provider must be set before compilation starts";
        return false;
    }
    cppVariadicCallPlanProvider_ = std::move(provider);
    error.clear();
    return true;
}

bool ProjectCompilation::setCppFunctionPointerPlanProvider(CppFunctionPointerPlanProvider provider, std::string& error)
{
    if (compilationAttempted_)
    {
        error = "C/C++ function pointer plan provider must be set before compilation starts";
        return false;
    }
    cppFunctionPointerPlanProvider_ = std::move(provider);
    error.clear();
    return true;
}

bool ProjectCompilation::setCppVariadicFunctionPointerPlanProvider(CppVariadicFunctionPointerPlanProvider provider,
                                                                   std::string& error)
{
    if (compilationAttempted_)
    {
        error = "C/C++ variadic function pointer plan provider must be set before compilation starts";
        return false;
    }
    cppVariadicFunctionPointerPlanProvider_ = std::move(provider);
    error.clear();
    return true;
}

bool ProjectCompilation::setExperimentalCppImportedStates(std::vector<NamespaceStateSymbol> states, std::string& error)
{
    if (compilationAttempted_)
    {
        error = "experimental C/C++ globals must be set before compilation starts";
        return false;
    }
    ProjectNamespaceFunctionModel validation;
    if (!validation.setCppImportedStates(states, error))
    {
        return false;
    }
    experimentalCppImportedStates_ = std::move(states);
    return true;
}

bool ProjectCompilation::setExperimentalCppImportedTypes(std::vector<CppImportedTypeDeclaration> types,
                                                         std::string& error)
{
    if (compilationAttempted_)
    {
        error = "experimental C/C++ types must be set before compilation starts";
        return false;
    }
    if (experimentalCppTypeProvider_)
    {
        error = "experimental C/C++ types and a type provider cannot both be configured";
        return false;
    }
    experimentalCppImportedTypes_ = std::move(types);
    experimentalCppImportedTypesConfigured_ = true;
    error.clear();
    return true;
}

bool ProjectCompilation::setCppTypeAliasProvider(CppTypeAliasProvider provider, std::string& error)
{
    if (compilationAttempted_)
    {
        error = "C/C++ type alias provider must be set before compilation starts";
        return false;
    }
    cppTypeAliasProvider_ = std::move(provider);
    error.clear();
    return true;
}

bool ProjectCompilation::setExperimentalCppTypeProvider(ExperimentalCppTypeProvider provider, std::string& error)
{
    if (compilationAttempted_)
    {
        error = "experimental C/C++ type provider must be set before compilation starts";
        return false;
    }
    if (provider && experimentalCppImportedTypesConfigured_)
    {
        error = "experimental C/C++ types and a type provider cannot both be configured";
        return false;
    }
    experimentalCppTypeProvider_ = std::move(provider);
    error.clear();
    return true;
}

bool ProjectCompilation::setExperimentalCppTypeSelector(ExperimentalCppTypeSelector selector, std::string& error)
{
    if (compilationAttempted_)
    {
        error = "experimental C/C++ type selector must be set before compilation starts";
        return false;
    }
    experimentalCppTypeSelector_ = std::move(selector);
    error.clear();
    return true;
}

bool ProjectCompilation::setCppPrecompiledParserTypeProvider(CppPrecompiledParserTypeProvider provider,
                                                             std::string& error)
{
    if (compilationAttempted_)
    {
        error = "precompiled C parser type provider must be set before compilation starts";
        return false;
    }
    cppPrecompiledParserTypeProvider_ = std::move(provider);
    error.clear();
    return true;
}

bool ProjectCompilation::setExperimentalCppInstanceMethodProvider(ExperimentalCppInstanceMethodProvider provider,
                                                                  std::string& error)
{
    if (compilationAttempted_)
    {
        error = "experimental C++ instance method provider must be set before compilation starts";
        return false;
    }
    experimentalCppInstanceMethodProvider_ = std::move(provider);
    error.clear();
    return true;
}

bool ProjectCompilation::setExperimentalCppLifetimeMethodProvider(ExperimentalCppLifetimeMethodProvider provider,
                                                                  std::string& error)
{
    if (compilationAttempted_)
    {
        error = "experimental C++ lifetime provider must be set before compilation starts";
        return false;
    }
    experimentalCppLifetimeMethodProvider_ = std::move(provider);
    error.clear();
    return true;
}

bool ProjectCompilation::enableExperimentalCppLifetimeAnalysisForTests(std::string& error)
{
    if (compilationAttempted_)
    {
        error = "experimental C++ lifetime analysis must be enabled before compilation starts";
        return false;
    }
    if (!experimentalCppLifetimeMethodProvider_)
    {
        error = "experimental C++ lifetime analysis requires a lifetime provider";
        return false;
    }
    experimentalCppLifetimeAnalysisForTests_ = true;
    error.clear();
    return true;
}

bool ProjectCompilation::enableExperimentalCppLocalLifetimeAnalysisForTests(std::string& error)
{
    if (!enableExperimentalCppLifetimeAnalysisForTests(error))
    {
        return false;
    }
    experimentalCppLocalLifetimeAnalysisForTests_ = true;
    return true;
}

bool ProjectCompilation::enableCppImportedNoexceptLocalLifetime(std::string& error)
{
    if (!enableExperimentalCppLocalLifetimeAnalysisForTests(error))
    {
        return false;
    }
    cppNoexceptLocalLifetimeOnly_ = true;
    return true;
}

bool ProjectCompilation::enableExperimentalCppDiscardedLifetimeLoweringForTests(std::string& error)
{
    if (!enableExperimentalCppLifetimeAnalysisForTests(error))
    {
        return false;
    }
    experimentalCppDiscardedLifetimeLoweringForTests_ = true;
    return true;
}

bool ProjectCompilation::enableExperimentalCppInstanceMethodLoweringForTests(std::string& error)
{
    return enableCppImportedMethodLowering(error);
}

bool ProjectCompilation::enableCppImportedMethodLowering(std::string& error)
{
    if (compilationAttempted_)
    {
        error = "experimental C++ instance method lowering must be enabled before compilation starts";
        return false;
    }
    experimentalCppInstanceMethodLoweringForTests_ = true;
    error.clear();
    return true;
}

bool ProjectCompilation::setExperimentalCppInstanceFieldProvider(ExperimentalCppInstanceFieldProvider provider,
                                                                 std::string& error)
{
    if (compilationAttempted_)
    {
        error = "experimental C++ instance field provider must be set before compilation starts";
        return false;
    }
    experimentalCppInstanceFieldProvider_ = std::move(provider);
    error.clear();
    return true;
}

bool ProjectCompilation::setExperimentalCppStaticMethodProvider(ExperimentalCppStaticMethodProvider provider,
                                                                std::string& error)
{
    if (compilationAttempted_)
    {
        error = "experimental C++ static method provider must be set before compilation starts";
        return false;
    }
    experimentalCppStaticMethodProvider_ = std::move(provider);
    error.clear();
    return true;
}

bool ProjectCompilation::enableExperimentalCppInstanceFieldLoweringForTests(std::string& error)
{
    return enableCppImportedFieldLowering(error);
}

bool ProjectCompilation::enableCppImportedFieldLowering(std::string& error)
{
    if (compilationAttempted_)
    {
        error = "experimental C++ instance field lowering must be enabled before compilation starts";
        return false;
    }
    experimentalCppInstanceFieldLoweringForTests_ = true;
    error.clear();
    return true;
}

bool ProjectCompilation::setExperimentalCppStaticFieldProvider(ExperimentalCppStaticFieldProvider provider,
                                                               std::string& error)
{
    if (compilationAttempted_)
    {
        error = "experimental C++ static field provider must be set before compilation starts";
        return false;
    }
    experimentalCppStaticFieldProvider_ = std::move(provider);
    error.clear();
    return true;
}

bool ProjectCompilation::setCppFunctionProvider(CppFunctionProvider provider, std::string& error)
{
    if (compilationAttempted_)
    {
        error = "C/C++ function provider must be set before compilation starts";
        return false;
    }
    if (provider && cppImportedFunctionsConfigured_)
    {
        error = "C/C++ functions and a function provider cannot both be configured";
        return false;
    }
    cppFunctionProvider_ = std::move(provider);
    error.clear();
    return true;
}

bool ProjectCompilation::setCppNamespaceProvider(CppNamespaceProvider provider, std::string& error)
{
    if (compilationAttempted_)
    {
        error = "C/C++ namespace provider must be set before compilation starts";
        return false;
    }
    cppNamespaceProvider_ = std::move(provider);
    error.clear();
    return true;
}

bool ProjectCompilation::setCppGlobalProvider(CppGlobalProvider provider, std::string& error)
{
    if (compilationAttempted_)
    {
        error = "C/C++ global provider must be set before compilation starts";
        return false;
    }
    cppGlobalProvider_ = std::move(provider);
    error.clear();
    return true;
}

bool ProjectCompilation::setCppRecordObserver(CppRecordObserver observer, std::string& error)
{
    if (compilationAttempted_)
    {
        error = "C/C++ record observer must be set before compilation starts";
        return false;
    }
    cppRecordObserver_ = std::move(observer);
    error.clear();
    return true;
}

bool ProjectCompilation::setCppMetadataCatalogProvider(CppMetadataCatalogProvider provider, std::string& error)
{
    if (compilationAttempted_)
    {
        error = "C metadata catalog provider must be set before compilation starts";
        return false;
    }
    cppMetadataCatalogProvider_ = std::move(provider);
    error.clear();
    return true;
}

bool ProjectCompilation::collectCppMetadataCatalog(const interop::LibraryMetadata& metadata,
                                                   std::vector<std::uint8_t>& output, std::string& error) const
{
    std::vector<std::uint8_t> result;
    if (cppMetadataCatalogProvider_ && !cppMetadataCatalogProvider_(*this, metadata, result, error))
    {
        return false;
    }
    output = std::move(result);
    error.clear();
    return true;
}

bool ProjectCompilation::setCppProjectSessions(std::vector<interop::CppProjectSessions> sessions, std::string& error)
{
    if (compilationAttempted_)
    {
        error = "C/C++ project sessions must be set before compilation starts";
        return false;
    }
    for (std::size_t index = 0; index < sessions.size(); ++index)
    {
        auto& group = sessions[index];
        std::error_code ec;
        if (!group.projectFile.is_absolute() || !std::filesystem::is_regular_file(group.projectFile, ec) || ec)
        {
            error = "C/C++ session owner must be an existing absolute project path";
            return false;
        }
        for (std::size_t previous = 0; previous < index; ++previous)
        {
            ec.clear();
            const bool same = std::filesystem::equivalent(group.projectFile, sessions[previous].projectFile, ec);
            if (ec || same)
            {
                error = ec ? "cannot compare C/C++ session project paths" : "duplicate C/C++ session project";
                return false;
            }
        }
        for (const auto& session : group.sessions)
        {
            if (!session || session->state() != interop::CppSessionState::Ready)
            {
                error = "C/C++ project sessions must be non-null and ready";
                return false;
            }
        }
    }
    cppProjectSessions_ = std::move(sessions);
    error.clear();
    return true;
}

bool ProjectCompilation::appendCppProjectSessions(std::vector<interop::CppProjectSessions> sessions, std::string& error)
{
    std::vector<interop::CppProjectSessions> combined;
    combined.reserve(cppProjectSessions_.size() + sessions.size());
    for (auto& group : cppProjectSessions_)
    {
        combined.push_back(std::move(group));
    }
    for (auto& group : sessions)
    {
        combined.push_back(std::move(group));
    }
    cppProjectSessions_.clear();
    if (setCppProjectSessions(std::move(combined), error))
    {
        return true;
    }
    return false;
}

std::span<const interop::CppProjectSessions> ProjectCompilation::cppProjectSessions() const noexcept
{
    return cppProjectSessions_;
}

void ProjectCompilation::setCompilationJobs(std::size_t jobs) noexcept
{
    compilationJobs_ = std::max<std::size_t>(1, jobs);
    lifetime_->setWorkerCount(compilationJobs_);
}

void ProjectCompilation::setProjectLoadOptions(compilation::ProjectLoadOptions options)
{
    projectLoadOptions_ = std::move(options);
}

void ProjectCompilation::setTemplateCacheRoot(std::filesystem::path root)
{
    templateCacheRoot_ = std::move(root);
    precompiledProductCacheRoot_ =
        templateCacheRoot_.empty() ? std::filesystem::path{} : templateCacheRoot_ / "precompiled-products";
    lifetime_->metadataRepository().setCacheRoot(
        templateCacheRoot_.empty() ? std::filesystem::path{} : templateCacheRoot_ / "verified-nsmeta-models");
}

const std::filesystem::path& ProjectCompilation::precompiledProductCacheRoot() const noexcept
{
    return precompiledProductCacheRoot_;
}

void ProjectCompilation::setCancellationCheck(std::function<bool()> check)
{
    cancellationCheck_ = std::move(check);
}

void ProjectCompilation::setSourceBufferProvider(SourceBufferProvider provider)
{
    sourceBufferProvider_ = std::move(provider);
}

void ProjectCompilation::setPhaseTimingSink(std::function<void(std::string_view, std::chrono::nanoseconds)> sink)
{
    phaseTimingSink_ = std::move(sink);
}

void ProjectCompilation::setProgressSink(std::function<void(const basic::CompilationEvent&)> sink)
{
    progressSink_ = std::move(sink);
}

void ProjectCompilation::setCppRuntimeIsolationResolver(CppRuntimeIsolationResolver resolver)
{
    cppRuntimeIsolationResolver_ = std::move(resolver);
}

#if 0  // INSTRUMENTATION CODE: detailed generics trace support.
void ProjectCompilation::setDetailedProgressSink(
    std::function<void(const basic::CompilationEvent&)> sink)
{
    detailedProgressSink_ = std::move(sink);
}
#endif // INSTRUMENTATION CODE

void ProjectCompilation::describeUnreportedFailure(std::string& loadError) const
{
    if (!loadError.empty() || diagnostics_.hasErrors())
    {
        return;
    }
    loadError = "internal error: the compilation failed";
    if (!startedPhase_.empty())
    {
        loadError += " during phase '" + std::string(startedPhase_) + "'";
    }
    loadError += " without reporting a diagnostic";
}

bool ProjectCompilation::cancellationRequested(std::string& loadError, std::string_view nextPhase) const
{
    if (!cancellationCheck_ || !cancellationCheck_())
    {
        return false;
    }
    loadError = "compilation cancelled before phase '" + std::string(nextPhase) + "'";
    return true;
}

namespace
{
// EN: CO2. Whether an imported type of this origin takes the C++ construction, copy and cleanup rules: a C++ record,
//     and a record whose origin is unknown because its references disagree (kept under those rules
//     conservatively). A C struct, a C union and an enum never do.
bool cppLifetimeOrigin(CppImportedTypeOrigin origin)
{
    return origin == CppImportedTypeOrigin::CppRecord || origin == CppImportedTypeOrigin::Unknown;
}

// EN: T08-D26. A precompiled producer publishes its member signatures with its own C type keys; the consumer binds
//     the reconciled ones to the canonical type. Each whole `type:` key (not a prefix of a longer or nested name)
//     is replaced by its canonical key before comparing signatures.
// ES: T08-D26. Un productor precompilado publica las firmas de sus miembros con sus propias claves de tipo C; el
//     consumidor asocia las conciliadas al tipo canonico. Cada clave `type:` completa (no el prefijo de un nombre
//     mas largo o anidado) se sustituye por su clave canonica antes de comparar firmas.
void canonicalizeReconciledTypeKeys(std::string& value, std::span<const std::pair<std::string, std::string>> keys)
{
    for (const auto& [local, canonical] : keys)
    {
        std::size_t cursor = 0;
        while ((cursor = value.find(local, cursor)) != std::string::npos)
        {
            const std::size_t end = cursor + local.size();
            const bool whole = end == value.size() || !(std::isalnum(static_cast<unsigned char>(value[end])) ||
                                                        value[end] == '_' || value[end] == '.' || value[end] == '`');
            if (!whole)
            {
                cursor = end;
                continue;
            }
            value.replace(cursor, local.size(), canonical);
            cursor += canonical.size();
        }
    }
}

std::string utf8Path(const std::filesystem::path& path)
{
    const auto encoded = path.generic_u8string();
    return std::string(reinterpret_cast<const char*>(encoded.data()), encoded.size());
}

using lexer::Token;
using lexer::TokenKind;

using internal::ProjectPhaseTimer;

constexpr std::string_view templateParseProductSchema = "nsc-template-parse-product-v1";

// EN: The whole-corpus parse cache stays disconnected. Its key hashes every source buffer of the
//     corpus, the precompiled surfaces included, and a miss publishes the complete parsed corpus
//     (tens of MB for a library over NativeSharpCore) with a SHA-256 of it, on every build whose
//     sources changed. It can only hit when every source is identical, and then the compilation
//     bundle cache already answers the whole compilation. The per-module precompiled syntax cache
//     (`precompiledProductCacheRoot_`) is independent and stays on. With the key left empty,
//     restoreTemplateParseProduct, publishTemplateParseProduct and the corpus snapshots are skipped.
// ES: La caché de parseo del corpus completo queda desconectada. Su clave hashea cada buffer fuente
//     del corpus, incluidas las superficies precompiladas, y un fallo publica el corpus analizado
//     completo (decenas de MB para una biblioteca sobre NativeSharpCore) con su SHA-256, en cada build
//     cuyas fuentes cambiaron. Solo puede acertar cuando todas las fuentes son idénticas, y entonces la
//     caché de bundles de compilación ya responde la compilación completa. La caché de sintaxis
//     precompilada por módulo (`precompiledProductCacheRoot_`) es independiente y sigue activa. Con la
//     clave vacía se omiten restoreTemplateParseProduct, publishTemplateParseProduct y las fotografías
//     del corpus.
constexpr bool kTemplateParseCorpusCacheEnabled = false;

// Appends one length-delimited field to the cache identity. Length framing prevents different
// sequences of module names, ordinals or digests from producing the same unhashed material.
void appendTemplateParseCacheKeyField(std::string& material, std::string_view value)
{
    material += std::to_string(value.size());
    material.push_back(':');
    material.append(value);
    material.push_back(';');
}

// Hashes one source buffer without copying it into the aggregate key material. The returned text
// has a fixed width, so the aggregate identity remains small even for large precompiled sources.
std::string templateParseSourceDigest(std::string_view source)
{
    const std::span<const std::uint8_t> bytes{reinterpret_cast<const std::uint8_t*>(source.data()), source.size()};
    return basic::sha256Hex(basic::sha256(bytes));
}

std::string precompiledSyntaxCacheKey(std::string_view productCacheKey, std::size_t sourceOrdinal,
                                      std::span<const CppImportedTypeDeclaration> importedTypes)
{
    if (productCacheKey.empty())
    {
        return {};
    }
    // The experimental scoped parser depends on project visibility and unit-specific imports.
    // Its complete cache identity is not defined yet; do not restore or publish stale products.
    if (!importedTypes.empty())
    {
        return {};
    }
    std::string material;
    // EN: v2 retires every v1 entry: v1 published trees already rewritten by the generic pass.
    // ES: v2 retira toda entrada v1: v1 publicaba árboles ya reescritos por el pase genérico.
    appendTemplateParseCacheKeyField(material, "nsc-precompiled-syntax-v2");
    appendTemplateParseCacheKeyField(material, productCacheKey);
    appendTemplateParseCacheKeyField(material, std::to_string(sourceOrdinal));
    return templateParseSourceDigest(material);
}

// Reads and validates the stable identity of one syntax unit. A mismatch is a cache miss because
// installing the tree into a different ordinal or FileId would change lookup and diagnostics.
bool readTemplateParseUnitIdentity(internal::CachePayloadReader& reader, const ProjectSyntaxUnit& unit)
{
    std::uint64_t projectOrdinal = 0;
    std::uint64_t sourceOrdinal = 0;
    std::string moduleName;
    std::uint32_t fileId = 0;
    std::uint8_t precompiled = 0;
    return reader.u64(projectOrdinal) && reader.u64(sourceOrdinal) && reader.string(moduleName) && reader.u32(fileId) &&
           reader.byte(precompiled) && projectOrdinal == unit.projectOrdinal() &&
           sourceOrdinal == unit.sourceOrdinal() && moduleName == unit.moduleName() &&
           fileId == unit.fileId().value() && (precompiled != 0U) == unit.isPrecompiled();
}

void reportSourceProgress(const std::function<void(const basic::CompilationEvent&)>& sink, std::string_view phase,
                          const std::filesystem::path& path, std::size_t completed, std::size_t total)
{
    if (!sink)
    {
        return;
    }
    const std::string detail = utf8Path(path);
    sink({basic::CompilationEventKind::WorkFinished, phase, detail, completed, total, {}});
}

bool isMetadataBackedVirtualSource(const std::filesystem::path& path)
{
    const std::string sourcePath = utf8Path(path);
    return sourcePath.ends_with(".nsmeta.public-api.ns") || sourcePath.ends_with(".nsmeta.public-templates.ns");
}

bool sourceMayRequireComptime(std::string_view source) noexcept
{
    return source.find('#') != std::string_view::npos || source.find("comptime") != std::string_view::npos ||
           source.find("__nsc_macro_") != std::string_view::npos ||
           source.find("[no_alloc") != std::string_view::npos || source.find("[zero_leak") != std::string_view::npos ||
           source.find("[budget") != std::string_view::npos;
}

ComptimeResult makePassthroughComptimeResult(std::string_view source)
{
    ComptimeResult result;
    const ComptimeLimits limits;
    if (source.size() > limits.maximumSourceBytes)
    {
        result.error = "comptime source byte limit exceeded";
        return result;
    }
    if (source.size() > limits.maximumMemoryBytes)
    {
        result.error = "comptime memory budget exceeded by source buffer";
        return result;
    }

    constexpr std::string_view DigestPrefix = "nativesharp-comptime-result-v1\n";
    std::string digestMaterial;
    digestMaterial.reserve(DigestPrefix.size() + source.size() + 1U);
    digestMaterial.append(DigestPrefix);
    digestMaterial.append(source);
    digestMaterial.push_back('\n');
    const std::span<const std::uint8_t> bytes{reinterpret_cast<const std::uint8_t*>(digestMaterial.data()),
                                              digestMaterial.size()};
    result.reproducibilityDigest = basic::sha256Hex(basic::sha256(bytes));
    result.memoryUsed = source.size();
    result.success = true;
    return result;
}

std::size_t visibleSourceCount(const std::vector<std::unique_ptr<ProjectSyntaxUnit>>& units,
                               const source::SourceManager& sourceManager)
{
    std::size_t count = 0;
    for (const std::unique_ptr<ProjectSyntaxUnit>& unit : units)
    {
        const auto sourcePath = sourceManager.getPath(SourceLocation(unit->fileId(), 0U));
        const std::filesystem::path path(std::u8string(sourcePath.begin(), sourcePath.end()));
        if (!isMetadataBackedVirtualSource(path))
        {
            ++count;
        }
    }
    return count;
}

bool waitForSyntaxWorkers(driver::CompilationWorkerPool& pool, std::string_view phase, std::string& error)
{
    try
    {
        pool.wait();
        return true;
    }
    catch (const std::exception& exception)
    {
        error = "parallel " + std::string(phase) + " failed: " + exception.what();
    }
    catch (...)
    {
        error = "parallel " + std::string(phase) + " failed with a non-standard exception";
    }
    return false;
}

std::string joinName(std::span<const std::string> prefix, std::string_view name)
{
    std::string result;
    for (const std::string& segment : prefix)
    {
        if (!result.empty())
        {
            result.push_back('.');
        }
        result += segment;
    }
    if (!result.empty() && !name.empty())
    {
        result.push_back('.');
    }
    result += name;
    return result;
}

bool readQualifiedName(std::span<const Token> tokens, std::size_t& index, std::vector<std::string>& segments)
{
    segments.clear();
    if (index >= tokens.size() || tokens[index].kind() != TokenKind::Identifier)
    {
        return false;
    }

    segments.emplace_back(tokens[index].lexeme());
    ++index;
    while (index + 1 < tokens.size() && tokens[index].kind() == TokenKind::Dot &&
           tokens[index + 1].kind() == TokenKind::Identifier)
    {
        segments.emplace_back(tokens[index + 1].lexeme());
        index += 2;
    }
    return true;
}

void skipBalancedBlock(std::span<const Token> tokens, std::size_t& index)
{
    if (index >= tokens.size() || tokens[index].kind() != TokenKind::LeftBrace)
    {
        return;
    }

    int depth = 0;
    while (index < tokens.size())
    {
        if (tokens[index].kind() == TokenKind::LeftBrace)
        {
            ++depth;
        }
        else if (tokens[index].kind() == TokenKind::RightBrace)
        {
            --depth;
            ++index;
            if (depth == 0)
            {
                return;
            }
            continue;
        }
        else if (tokens[index].kind() == TokenKind::EndOfFile)
        {
            return;
        }
        ++index;
    }
}

// NSC-LIMIT-009. Las formas bajo las que un tipo puede escribirse, sembradas todas. Para un tipo
// de namespace son las dos de siempre --`Item` y `ns.Item`--; para uno ANIDADO son ademas las
// intermedias, `Outer.Item` y `ns.Outer.Item`, porque el nombre fuente de un anidado lleva punto y
// el parser tiene que reconocerlo escrito desde dentro del contenedor y desde fuera.
//
// Aqui NO hay identidad canonica: esto es la lista de nombres con la que el parser desambigua
// `Foo x;` de una expresion, y nada mas. La identidad --con `+`-- la construye TypeIdentity, en
// otra fase y a partir del arbol, no de esta tabla.
void insertTypeSeeds(std::set<std::string>& names, const std::vector<std::string>& namespacePrefix,
                     const std::vector<std::string>& typeChain)
{
    if (typeChain.empty())
    {
        return;
    }
    for (std::size_t start = 0; start < typeChain.size(); ++start)
    {
        std::string spelling;
        for (std::size_t index = start; index < typeChain.size(); ++index)
        {
            if (!spelling.empty())
            {
                spelling.push_back('.');
            }
            spelling += typeChain[index];
        }
        names.insert(spelling);
        names.insert(joinName(namespacePrefix, spelling));
    }
}

void collectTypeSeedsInScope(std::span<const Token> tokens, std::size_t& index,
                             const std::vector<std::string>& namespacePrefix,
                             const std::vector<std::string>& containingTypes, TokenKind terminator,
                             std::set<std::string>& names);

bool collectNamespaceTypeSeeds(std::span<const Token> tokens, std::size_t& index,
                               const std::vector<std::string>& namespacePrefix,
                               const std::vector<std::string>& containingTypes, TokenKind terminator,
                               std::set<std::string>& names, bool& terminateScope)
{
    if (tokens[index].kind() != TokenKind::KwNamespace)
    {
        return false;
    }
    ++index;
    std::vector<std::string> declaredSegments;
    if (!readQualifiedName(tokens, index, declaredSegments))
    {
        return true;
    }

    std::vector<std::string> nested = namespacePrefix;
    nested.insert(nested.end(), declaredSegments.begin(), declaredSegments.end());
    if (index < tokens.size() && tokens[index].kind() == TokenKind::Semicolon)
    {
        ++index;
        collectTypeSeedsInScope(tokens, index, nested, containingTypes, terminator, names);
        terminateScope = true;
        return true;
    }
    if (index < tokens.size() && tokens[index].kind() == TokenKind::LeftBrace)
    {
        ++index;
        collectTypeSeedsInScope(tokens, index, nested, containingTypes, TokenKind::RightBrace, names);
        if (index < tokens.size() && tokens[index].kind() == TokenKind::RightBrace)
        {
            ++index;
        }
    }
    return true;
}

bool collectDeclaredTypeSeed(std::span<const Token> tokens, std::size_t& index,
                             const std::vector<std::string>& namespacePrefix,
                             const std::vector<std::string>& containingTypes, std::set<std::string>& names)
{
    const bool opaqueType = tokens[index].kind() == TokenKind::Identifier && tokens[index].lexeme() == "opaque" &&
                            index + 1U < tokens.size() && tokens[index + 1U].kind() == TokenKind::Identifier &&
                            tokens[index + 1U].lexeme() == "type";
    const bool traitType = tokens[index].kind() == TokenKind::Identifier && tokens[index].lexeme() == "trait" &&
                           index + 1U < tokens.size() && tokens[index + 1U].kind() == TokenKind::Identifier;
    const bool variantType = tokens[index].kind() == TokenKind::Identifier && tokens[index].lexeme() == "variant" &&
                             index + 1U < tokens.size() && tokens[index + 1U].kind() == TokenKind::Identifier;
    const bool typeDeclaration = tokens[index].kind() == TokenKind::KwStruct ||
                                 (tokens[index].kind() == TokenKind::Identifier && tokens[index].lexeme() == "union") ||
                                 traitType || variantType || opaqueType || tokens[index].kind() == TokenKind::KwClass ||
                                 tokens[index].kind() == TokenKind::KwInterface ||
                                 tokens[index].kind() == TokenKind::KwEnum;
    if (!typeDeclaration)
    {
        return false;
    }

    index += opaqueType ? 2U : 1U;
    std::vector<std::string> chain = containingTypes;
    if (index < tokens.size() && tokens[index].kind() == TokenKind::Identifier)
    {
        chain.emplace_back(tokens[index].lexeme());
        insertTypeSeeds(names, namespacePrefix, chain);
        ++index;
    }
    // NSC-LIMIT-009. Avanzar HASTA el cuerpo, y despues BAJAR a el.
    //
    // Las dos mitades importan. La primera porque entre el nombre y el `{` cabe una lista
    // de parametros genericos, una lista de bases, el tipo subyacente de un enum y una
    // clausula `where`: la version anterior solo miraba si el token siguiente al nombre
    // era `{`, de modo que en `class C<T> : Base { ... }` no reconocia el cuerpo y seguia
    // leyendo sus tokens en linea recta, como si fueran declaraciones del namespace.
    //
    // Y la segunda porque un cuerpo de tipo YA NO se salta: dentro puede haber otro tipo.
    // Bajar es lo unico que hace que `Outer.Item` exista para el parser. Los cuerpos de
    // metodo de dentro se saltan solos: los cierra la rama `LeftBrace` de mas abajo.
    while (index < tokens.size() && tokens[index].kind() != TokenKind::LeftBrace &&
           tokens[index].kind() != TokenKind::Semicolon && tokens[index].kind() != TokenKind::RightBrace &&
           tokens[index].kind() != TokenKind::EndOfFile)
    {
        ++index;
    }
    if (index < tokens.size() && tokens[index].kind() == TokenKind::LeftBrace)
    {
        ++index;
        collectTypeSeedsInScope(tokens, index, namespacePrefix, chain, TokenKind::RightBrace, names);
        if (index < tokens.size() && tokens[index].kind() == TokenKind::RightBrace)
        {
            ++index;
        }
    }
    return true;
}

bool collectDelegateTypeSeed(std::span<const Token> tokens, std::size_t& index,
                             const std::vector<std::string>& namespacePrefix,
                             const std::vector<std::string>& containingTypes, std::set<std::string>& names)
{
    if (tokens[index].kind() != TokenKind::KwDelegate)
    {
        return false;
    }
    // Stage 52 fix: this scanner previously only seeded class/struct/interface/enum
    // names, never delegate names. That is invisible within a single file, because the
    // real parser (Parser::parseDelegateDeclaration) inserts the delegate's name into
    // its OWN incrementally-built knownTypeNames_ the moment it parses the declaration,
    // so a later use in the SAME translation unit already sees it. But a project that
    // only *references* another project's delegate (e.g. this package's own
    // `HashFunc<T>`/`Comparison<T>`/`Predicate<T>`/`Action<T>` from Delegates.ns, used by
    // a consuming project via <ProjectReference>) never physically parses that
    // declaration itself -- it relies entirely on this cross-file seed list, which was
    // missing the name. The concrete, reliably reproducible symptom: `Predicate<int> p =
    // someMethod;` in a project referencing this one failed to parse ("expected
    // expression") for a builtin type argument specifically (a class type argument
    // happened to disambiguate through a different path and did not expose the gap).
    //
    // A delegate declaration has the shape `delegate ReturnType Name<TParams>(params);`
    // (or `delegate ReturnType Name(params);` for a non-generic delegate) -- ReturnType
    // can itself be an arbitrary type, including a generic one, so the delegate's own
    // name is identified here as the first identifier directly followed by '<' or '('
    // (its generic-parameter list or its parameter list), skipping over any balanced
    // '<...>' the return type itself contributes first.
    ++index;
    while (index < tokens.size() && tokens[index].kind() != TokenKind::Semicolon &&
           tokens[index].kind() != TokenKind::LeftBrace)
    {
        if (tokens[index].kind() == TokenKind::Identifier && index + 1 < tokens.size() &&
            (tokens[index + 1].kind() == TokenKind::Less || tokens[index + 1].kind() == TokenKind::LeftParen))
        {
            std::vector<std::string> chain = containingTypes;
            chain.emplace_back(tokens[index].lexeme());
            insertTypeSeeds(names, namespacePrefix, chain);
            ++index;
            break;
        }
        if (tokens[index].kind() == TokenKind::Less)
        {
            int depth = 1;
            ++index;
            while (index < tokens.size() && depth > 0 && tokens[index].kind() != TokenKind::Semicolon &&
                   tokens[index].kind() != TokenKind::LeftBrace)
            {
                if (tokens[index].kind() == TokenKind::Less)
                {
                    ++depth;
                }
                else if (tokens[index].kind() == TokenKind::Greater)
                {
                    --depth;
                }
                ++index;
            }
            continue;
        }
        ++index;
    }
    while (index < tokens.size() && tokens[index].kind() != TokenKind::Semicolon &&
           tokens[index].kind() != TokenKind::LeftBrace)
    {
        ++index;
    }
    if (index < tokens.size() && tokens[index].kind() == TokenKind::Semicolon)
    {
        ++index;
    }
    return true;
}

void collectTypeSeedsInScope(std::span<const Token> tokens, std::size_t& index,
                             const std::vector<std::string>& namespacePrefix,
                             const std::vector<std::string>& containingTypes, TokenKind terminator,
                             std::set<std::string>& names)
{
    while (index < tokens.size() && tokens[index].kind() != TokenKind::EndOfFile)
    {
        if (terminator != TokenKind::Invalid && tokens[index].kind() == terminator)
        {
            return;
        }

        bool terminateScope = false;
        if (collectNamespaceTypeSeeds(tokens, index, namespacePrefix, containingTypes, terminator, names,
                                      terminateScope))
        {
            if (terminateScope)
            {
                return;
            }
            continue;
        }
        if (collectDeclaredTypeSeed(tokens, index, namespacePrefix, containingTypes, names))
        {
            continue;
        }
        if (collectDelegateTypeSeed(tokens, index, namespacePrefix, containingTypes, names))
        {
            continue;
        }

        if (tokens[index].kind() == TokenKind::LeftBrace)
        {
            skipBalancedBlock(tokens, index);
            continue;
        }
        ++index;
    }
}

void collectUsingAliases(std::span<const Token> tokens, std::vector<std::pair<std::string, std::string>>& aliases)
{
    std::size_t index = 0;
    while (index + 3 < tokens.size())
    {
        if (tokens[index].kind() == TokenKind::KwUsing && tokens[index + 1].kind() == TokenKind::Identifier &&
            tokens[index + 2].kind() == TokenKind::Equal)
        {
            const std::string alias(tokens[index + 1].lexeme());
            index += 3;
            std::vector<std::string> targetSegments;
            if (readQualifiedName(tokens, index, targetSegments))
            {
                aliases.emplace_back(alias, joinName(targetSegments, ""));
            }
            continue;
        }
        ++index;
    }
}

std::vector<std::string> collectParserKnownTypeNames(std::span<const std::unique_ptr<ProjectSyntaxUnit>> units,
                                                     std::span<const CppImportedTypeDeclaration> importedTypes = {})
{
    std::set<std::string> names;
    for (const auto& imported : importedTypes)
    {
        names.insert(imported.identity.name());
        names.insert(imported.identity.fullyQualifiedName());
    }
    std::vector<std::pair<std::string, std::string>> aliases;
    for (const std::unique_ptr<ProjectSyntaxUnit>& unit : units)
    {
        if (unit == nullptr || !unit->isLexicallyValid())
        {
            continue;
        }
        std::size_t index = 0;
        collectTypeSeedsInScope(unit->tokens(), index, {}, {}, TokenKind::Invalid, names);
        collectUsingAliases(unit->tokens(), aliases);
    }

    // baseNames comes from the std::set, so it is sorted and unique: the target itself is a binary
    // search and the names that start with "target." are one contiguous run beginning at the
    // lower bound of that prefix. The same names are inserted as by comparing every alias with
    // every name, and the result is the same sorted set.
    const std::vector<std::string> baseNames(names.begin(), names.end());
    for (const auto& [alias, target] : aliases)
    {
        if (std::binary_search(baseNames.begin(), baseNames.end(), target))
        {
            names.insert(alias);
        }
        const std::string prefix = target + ".";
        for (auto known = std::lower_bound(baseNames.begin(), baseNames.end(), prefix);
             known != baseNames.end() && known->starts_with(prefix); ++known)
        {
            names.insert(alias + known->substr(target.size()));
        }
    }
    return std::vector<std::string>(names.begin(), names.end());
}

// Imported names can change the grammar of `T * value;`. Only expose a C++ name to a unit
// when its project can see the owning project through the same reference closure as name lookup.
std::vector<std::shared_ptr<const parser::KnownTypeNameSet>>
parserTypeIndexesByProject(const compilation::ProjectGraph& graph,
                           std::span<const std::unique_ptr<ProjectSyntaxUnit>> units,
                           std::span<const CppImportedTypeDeclaration> importedTypes)
{
    const auto projects = graph.projects();
    const auto nativeNames = collectParserKnownTypeNames(units);
    const auto nativeIndex =
        std::make_shared<const parser::KnownTypeNameSet>(parser::buildKnownTypeNameSet(nativeNames));
    if (importedTypes.empty())
    {
        return std::vector<std::shared_ptr<const parser::KnownTypeNameSet>>(projects.size(), nativeIndex);
    }
    auto pathKey = [](const std::filesystem::path& path)
    {
        std::error_code error;
        auto canonical = std::filesystem::weakly_canonical(path, error);
        if (error)
        {
            canonical = std::filesystem::absolute(path).lexically_normal();
        }
        auto key = utf8Path(canonical);
        std::transform(key.begin(), key.end(), key.begin(),
                       [](unsigned char value)
                       {
                           return static_cast<char>(std::tolower(value));
                       });
        return key;
    };
    std::unordered_map<std::string, std::size_t> projectByPath;
    for (std::size_t index = 0; index < projects.size(); ++index)
    {
        projectByPath.emplace(pathKey(projects[index].projectFile()), index);
    }
    std::vector<std::vector<std::size_t>> dependencies(projects.size());
    for (std::size_t owner = 0; owner < projects.size(); ++owner)
    {
        for (const auto& reference : projects[owner].projectReferences())
        {
            if (const auto target = projectByPath.find(pathKey(reference)); target != projectByPath.end())
            {
                dependencies[owner].push_back(target->second);
            }
        }
    }
    std::vector<std::shared_ptr<const parser::KnownTypeNameSet>> indexes;
    indexes.reserve(projects.size());
    for (std::size_t owner = 0; owner < projects.size(); ++owner)
    {
        std::vector<bool> visible(projects.size(), false);
        std::vector<std::size_t> pending{owner};
        visible[owner] = true;
        while (!pending.empty())
        {
            const auto current = pending.back();
            pending.pop_back();
            for (const auto target : dependencies[current])
            {
                if (!visible[target])
                {
                    visible[target] = true;
                    pending.push_back(target);
                }
            }
        }
        std::vector<CppImportedTypeDeclaration> accessible;
        for (const auto& imported : importedTypes)
        {
            if (imported.projectOrdinal < visible.size() && visible[imported.projectOrdinal])
            {
                accessible.push_back(imported);
            }
        }
        if (accessible.empty())
        {
            indexes.push_back(nativeIndex);
        }
        else
        {
            const auto names = collectParserKnownTypeNames(units, accessible);
            indexes.push_back(std::make_shared<const parser::KnownTypeNameSet>(parser::buildKnownTypeNameSet(names)));
        }
    }
    return indexes;
}

bool prepareCppScopedParserNames(const compilation::ProjectGraph& graph,
                                 std::span<const std::unique_ptr<ProjectSyntaxUnit>> units,
                                 std::span<const CppImportedTypeDeclaration> types,
                                 std::span<const std::pair<std::size_t, std::string>> cppNamespaces,
                                 std::span<const CppImportedTypeAlias> aliases,
                                 std::vector<std::optional<parser::ScopedKnownTypeNames>>& output, std::string& error)
{
    output.clear();
    output.resize(units.size());
    if (types.empty() && aliases.empty())
    {
        return true;
    }
    std::vector<std::vector<parser::LexicalNamespaceScope>> unitScopes;
    const auto inventories = cppParserProjectInventories(graph, units, types, cppNamespaces, aliases, &unitScopes);
    if (!inventories)
    {
        error = "cannot prepare C/C++ parser project visibility";
        return false;
    }
    std::vector<std::optional<CppScopedNameIndex>> projectIndexes(inventories->size());
    CppScopeOverlayCache overlayCache;
    for (std::size_t i = 0; i < units.size(); ++i)
    {
        const auto& unit = units[i];
        if (!unit || !unit->isLexicallyValid())
        {
            continue;
        }
        const std::size_t projectOrdinal = unit->projectOrdinal();
        const auto& inventory = inventories->at(projectOrdinal);
        if (inventory.cppTypes.empty())
        {
            continue;
        }
        if (!projectIndexes[projectOrdinal].has_value())
        {
            projectIndexes[projectOrdinal] = buildCppScopedNameIndex(inventory.namespaces, inventory.cppTypes);
            if (!projectIndexes[projectOrdinal].has_value())
            {
                error = "cannot build C/C++ parser type index for project " + std::to_string(projectOrdinal);
                return false;
            }
        }
        const auto& scopes = unitScopes[i];
        auto names = cppScopedTypeNamesFromIndex(projectOrdinal, scopes, inventory.namespaces,
                                                 *projectIndexes[projectOrdinal], &overlayCache);
        if (!names)
        {
            // EN: L-009. The message names the using directives of the file and the usual cause: a `using` of a
            //     namespace no referenced project provides (an explicit .nsproj references NativeSharpCore only when
            //     it lists it), so the failure no longer looks like an internal error without a location.
            // ES: L-009. El mensaje nombra las directivas using del archivo y la causa habitual: un `using` de un
            //     namespace que ningun proyecto referido provee (un .nsproj explicito referencia NativeSharpCore solo
            //     si lo enumera), asi la falla ya no parece un error interno sin ubicacion.
            std::string directives;
            for (const auto& scope : scopes)
            {
                for (const auto& directive : scope.directives)
                {
                    std::string target;
                    for (const auto& segment : directive.target)
                    {
                        target += (target.empty() ? "" : ".") + segment;
                    }
                    if (!directive.alias.empty())
                    {
                        target = directive.alias + " = " + target;
                    }
                    directives += (directives.empty() ? "" : ", ") + target;
                }
            }
            error = "cannot prepare scoped C/C++ type names for source unit " + std::to_string(i) +
                    ": namespace or alias requires unsupported resolution (using directives of the file: " +
                    (directives.empty() ? std::string("none") : directives) +
                    "); each `using` must name a namespace of this project or of a referenced library, and an explicit "
                    ".nsproj references NativeSharpCore only when it lists NativeSharpCore.lib";
            return false;
        }
        output[i] = std::move(*names);
    }
    return true;
}
} // namespace

bool ProjectCompilation::setPrecompiledModules(std::vector<PrecompiledSyntaxModule> modules, std::string& error)
{
    error.clear();
    if (projectGraph_.has_value() || !units_.empty())
    {
        error = "precompiled modules must be configured before project compilation starts";
        return false;
    }
    precompiledModules_ = std::move(modules);
    return true;
}

bool ProjectCompilation::setPreloadedProjectGraph(compilation::ProjectGraph graph, std::string& error)
{
    error.clear();
    if (projectGraph_.has_value() || !units_.empty() || genericModel_ != nullptr || nameLookup_ != nullptr ||
        memberModel_ != nullptr || namespaceFunctionModel_ != nullptr)
    {
        error = "project graph must be configured before project compilation starts";
        return false;
    }
    if (graph.rootProject() == nullptr)
    {
        error = "preloaded project graph has no root project";
        return false;
    }
    projectGraph_ = std::move(graph);
    return true;
}

bool ProjectCompilation::compileProjectSyntax(const std::filesystem::path& projectFile, std::string& loadError)
{
    return compileSyntaxCore(projectFile, loadError);
}

bool ProjectCompilation::compileProjectNames(const std::filesystem::path& projectFile, std::string& loadError)
{
    if (!compileProjectGenerics(projectFile, loadError))
    {
        return false;
    }
    if (cancellationRequested(loadError, "names"))
    {
        return false;
    }

    const ProjectPhaseTimer timing(phaseTimingSink_, progressSink_, startedPhase_, "names");
    if (cppRecordObserver_)
    {
        cppRecordObserver_(*this);
    }
    nameLookup_ = std::make_unique<ProjectNameLookup>(lifetime_->indexes());
    std::vector<std::pair<std::size_t, std::string>> importedNamespaces;
    for (const auto& function : cppImportedFunctions_)
    {
        if (!function.namespaceName.empty())
        {
            if (function.projectOrdinal >= projectGraph_->projects().size() ||
                projectGraph_->projects()[function.projectOrdinal].moduleName() != function.moduleName)
            {
                loadError = "imported C/C++ namespace has an invalid project owner";
                return false;
            }
            importedNamespaces.emplace_back(function.projectOrdinal, function.namespaceName);
        }
    }
    for (const auto& state : experimentalCppImportedStates_)
    {
        if (state.projectOrdinal >= projectGraph_->projects().size() ||
            projectGraph_->projects()[state.projectOrdinal].moduleName() != state.moduleName)
        {
            loadError = "imported C/C++ global has an invalid project owner";
            return false;
        }
        if (!state.namespaceName.empty())
        {
            importedNamespaces.emplace_back(state.projectOrdinal, state.namespaceName);
        }
    }
    if (cppNamespaceProvider_ &&
        !cppNamespaceProvider_(*projectGraph_, cppProjectSessions_, importedNamespaces, loadError))
    {
        return false;
    }
    if (!nameLookup_->setImportedNamespaces(std::move(importedNamespaces)))
    {
        return false;
    }
    std::vector<CppImportedTypeDeclaration> selectedCppTypes = experimentalCppImportedTypes_;
    if (experimentalCppTypeSelector_ && !experimentalCppTypeSelector_(*this, selectedCppTypes, loadError))
    {
        return false;
    }
    if (!nameLookup_->setCppImportedTypes(std::move(selectedCppTypes)))
    {
        loadError = "cannot configure experimental C/C++ types";
        return false;
    }
    nameLookup_->setCppNativeMirrorTypes(cppNativeMirrorTypes_);
    if (!nameLookup_->setCppImportedTypeAliases(cppImportedTypeAliases_))
    {
        loadError = "cannot configure imported C/C++ type aliases";
        return false;
    }
    nameLookup_->setGenericModel(genericModel_.get());
    nameLookup_->setPrecompiledSnapshots(precompiledSnapshots_);
    if (!experimentalCppLifetimeMethodProvider_ && !experimentalCppInstanceMethodProvider_ &&
        !experimentalCppInstanceFieldProvider_ && !experimentalCppStaticMethodProvider_ &&
        !experimentalCppStaticFieldProvider_ && precompiledSnapshotCapture_.has_value())
    {
        nameLookup_->setPrecompiledSnapshotCaptureUnit(precompiledSnapshotCapture_->unitOrdinal);
    }
    if (!nameLookup_->build(*projectGraph_, units_, diagnostics_, compilationJobs_, &lifetime_->workerPool()))
    {
        return false;
    }
    if (reportSink_ && !precompiledSnapshots_.empty())
    {
        reportSink_("precompiled-snapshot-install: names=" + std::to_string(nameLookup_->installedSnapshotUnitCount()) +
                    " name-declarations=" + std::to_string(nameLookup_->installedDeclarationUnitCount()));
    }
    return enterStage(CompilationStage::Binding, loadError);
}

namespace
{
// EN: NSC-STRUCT-BASE. `struct Derived : Base` where Base is a struct of the source corpus is C/C++
//     struct inheritance: Derived begins with Base's members, so Base's layout is a prefix of
//     Derived's and Base's fields and instance methods are reached through Derived. The members are
//     copied (instance fields, instance methods, properties and indexers, in declaration order,
//     the base's own bases first) to the front of Derived and Base leaves the list of traits.
//     Static members, constants, constructors and destructors are not copied: in C++ they are not
//     inherited as members of the derived object. A base that is not a source struct (a trait, an
//     interface, a precompiled type) is left untouched.
// ES: NSC-STRUCT-BASE. `struct Derivado : Base` con Base un struct del corpus fuente es la herencia
//     de structs de C/C++: Derivado empieza con los miembros de Base, de modo que el layout de Base
//     es prefijo del de Derivado. Se copian al inicio de Derivado los campos y metodos de instancia
//     (y propiedades e indexadores), en orden, y Base sale de la lista de traits. No se copian
//     estaticos, constantes, constructores ni destructores. Una base que no es un struct fuente se
//     deja intacta.
struct SourceStructDeclaration final
{
    ast::AstNode* node = nullptr;
    std::string qualifiedName;
    std::string namespaceName;
    ast::AstArena* arena = nullptr;
};

void collectSourceStructs(ast::AstNode* node, const std::string& namespaceName, ast::AstArena& arena,
                          std::vector<SourceStructDeclaration>& out)
{
    if (node == nullptr)
    {
        return;
    }
    if (node->kind() == ast::AstNodeKind::NamespaceDeclaration)
    {
        const std::string nested = namespaceName.empty() ? node->text() : namespaceName + "." + node->text();
        for (ast::AstNode* child : node->children())
        {
            collectSourceStructs(child, nested, arena, out);
        }
        return;
    }
    if (node->kind() == ast::AstNodeKind::StructDeclaration)
    {
        out.push_back(
            {node, namespaceName.empty() ? node->text() : namespaceName + "." + node->text(), namespaceName, &arena});
        return;
    }
    if (node->kind() == ast::AstNodeKind::CompilationUnit || node->kind() == ast::AstNodeKind::BlockStatement)
    {
        for (ast::AstNode* child : node->children())
        {
            collectSourceStructs(child, namespaceName, arena, out);
        }
    }
}

struct StructLookup
{
    std::unordered_map<std::string_view, const SourceStructDeclaration*> qualified;
    std::unordered_map<std::string_view, const SourceStructDeclaration*> simple;

    explicit StructLookup(const std::vector<SourceStructDeclaration>& declarations)
    {
        qualified.reserve(declarations.size());
        simple.reserve(declarations.size());
        for (const auto& declaration : declarations)
        {
            qualified.try_emplace(declaration.qualifiedName, &declaration);
            const auto [it, inserted] = simple.try_emplace(declaration.node->text(), &declaration);
            if (!inserted)
            {
                it->second = nullptr;
            }
        }
    }

    const SourceStructDeclaration* find(const SourceStructDeclaration& derived, const std::string& name) const
    {
        const bool explicitName = name.find('.') != std::string::npos;
        const auto local =
            qualified.find(explicitName || derived.namespaceName.empty() ? name : derived.namespaceName + "." + name);
        if (local != qualified.end())
        {
            return local->second;
        }
        if (explicitName)
        {
            return nullptr;
        }
        const auto unique = simple.find(name);
        return unique == simple.end() ? nullptr : unique->second;
    }
};

bool isInheritedStructMember(const ast::AstNode* member)
{
    if (member == nullptr || member->hasModifier(lexer::TokenKind::KwStatic) ||
        member->hasModifier(lexer::TokenKind::KwConst))
    {
        return false;
    }
    return member->kind() == ast::AstNodeKind::FieldDeclaration ||
           member->kind() == ast::AstNodeKind::MethodDeclaration ||
           member->kind() == ast::AstNodeKind::PropertyDeclaration ||
           member->kind() == ast::AstNodeKind::IndexerDeclaration;
}

struct StructExpansion
{
    const SourceStructDeclaration* declaration;
    std::size_t next = 0;
    const SourceStructDeclaration* pendingBase = nullptr;
    std::vector<ast::TypeSyntax*> remaining;
    std::vector<ast::AstNode*> inherited;
    bool hasBase = false;

    explicit StructExpansion(const SourceStructDeclaration& source) : declaration(&source)
    {
    }

    void inherit()
    {
        for (const ast::AstNode* member : pendingBase->node->children())
        {
            if (isInheritedStructMember(member))
            {
                inherited.push_back(parser::cloneSyntaxSubtree(*declaration->arena, member));
            }
        }
        pendingBase = nullptr;
    }

    void finish() const
    {
        if (!hasBase)
        {
            return;
        }
        auto* node = declaration->node;
        node->clearTypeSyntaxes();
        node->setTypeSyntax(remaining.empty() ? nullptr : remaining.front());
        for (auto* type : remaining)
        {
            node->addTypeSyntax(type);
        }
        node->prependChildren(inherited);
    }
};

void expandStructBases(const std::vector<SourceStructDeclaration>& structs,
                       std::unordered_map<const ast::AstNode*, const ast::AstNode*>& structBaseNodes)
{
    // Presence covers both active and completed nodes. The stack owns active frames.
    std::unordered_set<const ast::AstNode*> visited;
    std::optional<StructLookup> lookup;
    std::vector<StructExpansion> stack;
    for (const auto& root : structs)
    {
        if (root.node->typeSyntaxes().empty() || !visited.insert(root.node).second)
        {
            continue;
        }
        if (!lookup)
        {
            lookup.emplace(structs);
        }
        stack.emplace_back(root);
        while (!stack.empty())
        {
            auto& frame = stack.back();
            const auto& derived = *frame.declaration;
            if (frame.pendingBase)
            {
                frame.inherit();
            }
            const auto& types = derived.node->typeSyntaxes();
            if (frame.next == types.size())
            {
                frame.finish();
                stack.pop_back();
                continue;
            }
            auto* type = types[frame.next++];
            const auto* base = type && type->typeArguments().empty() && type->modifiers().empty()
                                   ? lookup->find(derived, type->baseName())
                                   : nullptr;
            if (!base || base->node == derived.node)
            {
                frame.remaining.push_back(type);
                continue;
            }
            frame.hasBase = true;
            structBaseNodes.try_emplace(derived.node, base->node);
            frame.pendingBase = base;
            // An active base is a back edge. As in the recursive walk, inherit
            // its current members without descending into the cycle again.
            if (!base->node->typeSyntaxes().empty() && visited.insert(base->node).second)
            {
                stack.emplace_back(*base);
            }
        }
    }
}
} // namespace

bool ProjectCompilation::compileProjectGenerics(const std::filesystem::path& projectFile, std::string& loadError)
{
    if (!compileSyntaxCore(projectFile, loadError))
    {
        return false;
    }
    if (cancellationRequested(loadError, "generics"))
    {
        return false;
    }
    {
        // NSC-STRUCT-BASE: expanded once on the parsed corpus, before generics, names and members.
        structBaseNodes_.clear();
        std::vector<SourceStructDeclaration> structs;
        for (const auto& unit : units_)
        {
            if (unit != nullptr && unit->syntaxTree() != nullptr)
            {
                collectSourceStructs(unit->syntaxTree(), std::string(), unit->arena(), structs);
            }
        }
        expandStructBases(structs, structBaseNodes_);
    }

    const ProjectPhaseTimer timing(phaseTimingSink_, progressSink_, startedPhase_, "generics");
    genericModel_ = std::make_unique<ProjectGenericModel>(
        lifetime_->indexes(),
        projectLoadOptions_.genericInstantiationDepth.value_or(ProjectGenericModel::DefaultMaximumInstantiationDepth),
        projectLoadOptions_.genericInstantiationCount.value_or(ProjectGenericModel::DefaultMaximumInstantiationCount));
    genericModel_->setCaptureForeignReferenceCandidates(!cppProjectSessions_.empty());
    {
        std::vector<ProjectGenericModel::ImportedEnumConstant> constants;
        std::vector<ProjectGenericModel::ImportedTypeOrigin> origins;
        for (const auto& type : experimentalCppImportedTypes_)
        {
            if (type.accessibility == NamedTypeAccessibility::Public && type.deferredImportError.empty())
            {
                std::string ns;
                for (const auto& segment : type.identity.namespaceSegments())
                {
                    if (!ns.empty())
                    {
                        ns += '.';
                    }
                    ns += segment;
                }
                origins.push_back({type.projectOrdinal, type.identity.fullyQualifiedName(), ns, type.identity.key(),
                                   type.clangUsr.value_or(type.identity.key())});
            }
            if (type.origin != CppImportedTypeOrigin::CppEnum || !type.cppEnumScoped.has_value() ||
                *type.cppEnumScoped || !type.enumBase || type.isIncomplete || !type.deferredImportError.empty() ||
                type.accessibility != NamedTypeAccessibility::Public)
            {
                continue;
            }
            for (const auto& member : type.scopedEnumMembers)
            {
                constants.push_back({type.projectOrdinal, type.identity.fullyQualifiedName() + "." + member.name,
                                     "builtin:" + type.enumBase->name, member.bits,
                                     member.clangUsr.value_or(type.identity.key() + "." + member.name)});
            }
        }
        genericModel_->setImportedEnumConstants(std::move(constants));
        genericModel_->setImportedTypeOrigins(std::move(origins));
    }
    {
        std::set<std::string> names;
        for (const auto& [project, qualified] : cppFunctionTemplates_)
        {
            for (const auto& name : qualified)
            {
                names.insert(name.substr(name.rfind("::") == std::string::npos ? 0 : name.rfind("::") + 2));
            }
        }
        // X2: a member function template called with explicit arguments (`m.add<double>(1)`) is no missing
        //     generic method of a published template. / Una plantilla miembro con argumentos explicitos no es un
        //     metodo generico faltante de una plantilla publicada.
        for (const auto& group : cppProjectSessions_)
        {
            for (const auto& session : group.sessions)
            {
                if (session)
                {
                    for (auto& name : session->memberTemplateNames())
                    {
                        names.insert(std::move(name));
                    }
                }
            }
        }
        genericModel_->setCppFunctionTemplateNames(std::move(names));
        std::set<std::string> classNames;
        for (const auto& [project, dottedNames] : cppClassTemplates_)
        {
            for (const auto& name : dottedNames)
            {
                classNames.insert(name);
            }
        }
        genericModel_->setCppClassTemplateNames(std::move(classNames));
    }
    // EN: L-126. The C++ scalar values generic inference may type (ProjectGenericModel::setCppScalarTypeProvider),
    //     read from the session snapshots on first use.
    // ES: L-126. Los valores escalares C++ que la inferencia generica puede tipar, leidos de las sesiones al primer
    // uso.
    if (!cppProjectSessions_.empty())
    {
        struct ScalarIndex
        {
            bool built = false;
            std::vector<std::shared_ptr<const std::vector<interop::CppRecordDeclaration>>> recordSnapshots;
            std::multimap<std::string, const interop::CppRecordDeclaration*> records;
            std::multimap<std::string, std::string> globals;
        };

        auto index = std::make_shared<ScalarIndex>();
        const auto keyword = [](const interop::CppType& type) -> std::string
        {
            static const std::map<std::string, std::string, std::less<>> scalars{{"bool", "bool"},
                                                                                 {"signed char", "sbyte"},
                                                                                 {"unsigned char", "byte"},
                                                                                 {"short", "short"},
                                                                                 {"unsigned short", "ushort"},
                                                                                 {"int", "int"},
                                                                                 {"unsigned int", "uint"},
                                                                                 {"long", "int"},
                                                                                 {"unsigned long", "uint"},
                                                                                 {"long long", "long"},
                                                                                 {"unsigned long long", "ulong"},
                                                                                 {"float", "float"},
                                                                                 {"double", "double"},
                                                                                 {"wchar_t", "char"},
                                                                                 {"char16_t", "char"}};
            if (type.kind != interop::CppTypeKind::Boolean && type.kind != interop::CppTypeKind::SignedInteger &&
                type.kind != interop::CppTypeKind::UnsignedInteger && type.kind != interop::CppTypeKind::Floating)
            {
                return {};
            }
            const auto found = scalars.find(type.unqualifiedCanonicalSpelling);
            return found == scalars.end() ? std::string() : found->second;
        };
        const auto dotted = [](std::string name)
        {
            for (std::size_t at = 0; (at = name.find("::", at)) != std::string::npos;)
            {
                name.replace(at, 2, ".");
            }
            return name;
        };
        genericModel_->setCppScalarTypeProvider(
            [this, index, keyword, dotted](const std::string& owner, const std::string& name,
                                           std::optional<std::size_t> callArguments) -> std::string
            {
                if (!index->built)
                {
                    index->built = true;
                    for (const auto& group : cppProjectSessions_)
                    {
                        for (const auto& session : group.sessions)
                        {
                            if (!session)
                            {
                                continue;
                            }
                            if (auto records = session->recordsSnapshotShared())
                            {
                                for (const auto& record : *records)
                                {
                                    index->records.emplace(dotted(record.qualifiedName), &record);
                                }
                                index->recordSnapshots.push_back(std::move(records));
                            }
                            if (const auto globals = session->globalsSnapshotShared())
                            {
                                for (const auto& global : *globals)
                                {
                                    index->globals.emplace(dotted(global.qualifiedName), keyword(global.type));
                                }
                            }
                        }
                    }
                }
                std::string result;
                const auto agree = [&](const std::string& candidate)
                {
                    if (candidate.empty() || (!result.empty() && result != candidate))
                    {
                        return false;
                    }
                    result = candidate;
                    return true;
                };
                if (!callArguments)
                {
                    const auto [begin, end] = index->globals.equal_range(owner + "." + name);
                    for (auto it = begin; it != end; ++it)
                    {
                        if (!agree(it->second))
                        {
                            return {};
                        }
                    }
                    return result;
                }
                // The record and its bases, breadth first. / El record y sus bases, a lo ancho.
                std::vector<std::string> pending{owner};
                std::set<std::string> seen{owner};
                for (std::size_t at = 0; at < pending.size() && at < 64U; ++at)
                {
                    const auto [begin, end] = index->records.equal_range(pending[at]);
                    bool declared = false;
                    for (auto it = begin; it != end; ++it)
                    {
                        for (const auto& method : it->second->methods)
                        {
                            if (method.name == name && method.parameters.size() >= *callArguments)
                            {
                                declared = true;
                                if (!agree(keyword(method.returnType)))
                                {
                                    return {};
                                }
                            }
                        }
                        for (const auto& base : it->second->bases)
                        {
                            if (base.type.recordIdentity)
                            {
                                std::string qualified;
                                for (const auto& segment : base.type.recordIdentity->namespaceSegments)
                                {
                                    qualified += segment + ".";
                                }
                                for (const auto& segment : base.type.recordIdentity->containingRecords)
                                {
                                    qualified += segment + ".";
                                }
                                qualified += base.type.recordIdentity->name;
                                if (seen.insert(qualified).second)
                                {
                                    pending.push_back(qualified);
                                }
                            }
                        }
                    }
                    if (declared)
                    {
                        break; // a derived declaration hides the bases'. / Oculta las de las bases.
                    }
                }
                return result;
            });
    }
    // EN: The generic model's C1 record cache and C3 clone cache stay disconnected. C3 persists a
    //     clone after its nested references were rewritten, keys it only
    //     by the specialization key (self-references inside a restored clone keep the producer's
    //     spelling), and its hit path in executeTypeDemand returns without rewriting the requesting
    //     syntax; resolved argument identities are not persisted either. C1 rebinds every field on
    //     a hit but keeps dependency lists computed by another compilation. Both therefore change
    //     the specializations and metadata that a cold build produces.
    // ES: La caché C1 de registros y la caché C3 de clones del modelo genérico siguen
    //     desconectadas. C3 persiste un clon después de reescribir sus
    //     referencias anidadas, lo indexa sólo por la clave de especialización (las autorreferencias
    //     del clon restaurado conservan la escritura del productor) y su ruta de hit en
    //     executeTypeDemand regresa sin reescribir la sintaxis que lo pidió; tampoco persiste las
    //     identidades resueltas de los argumentos. C1 reenlaza todos los campos en un hit, pero
    //     conserva listas de dependencias calculadas por otra compilación. Por eso ambas cambian las
    //     especializaciones y la metadata que produce una compilación en frío.
    // NSC305-P01. The generic telemetry is a no-op unless a phase timing sink is wired (which the
    // driver only does for `--time` / `--time-trace`). It forwards sub-phase and per-template
    // timings through the same channel as the parent `generics` timer and never touches
    // diagnostics, dumps or emitted artifacts.
    GenericTelemetry& telemetry = genericModel_->telemetry();
    telemetry.timingSink = phaseTimingSink_;
#if 0  // INSTRUMENTATION CODE
    telemetry.progressSink = detailedProgressSink_;
#endif // INSTRUMENTATION CODE
    telemetry.enabled = static_cast<bool>(phaseTimingSink_);
    telemetry.detailed = telemetry.enabled;
    telemetry.ownUnits = units_.size();
    std::vector<PrecompiledGenericSpecialization> precompiledSpecializations;
    for (const PrecompiledSyntaxModule& module : precompiledModules_)
    {
        telemetry.templateSourceBytes += module.templateSourceText.size();
        genericModel_->addPrecompiledFieldCertificates(module.fieldCertificates);
        genericModel_->addPrecompiledTemplateFieldCertificates(module.templateFieldCertificates);
        precompiledSpecializations.insert(precompiledSpecializations.end(), module.genericSpecializations.begin(),
                                          module.genericSpecializations.end());
    }
    if (!genericModel_->build(*projectGraph_, units_, precompiledSpecializations, diagnostics_))
    {
        return false;
    }
    if (!instantiateCppTemplatesAfterGenerics(loadError))
    {
        return false;
    }
    publishPrecompiledSyntaxProducts();
    publishTemplateParseProduct();
    releasePristineSyntaxProducts();
    return true;
}

bool ProjectCompilation::compileProjectMembers(const std::filesystem::path& projectFile, std::string& loadError)
{
    if (!compileProjectNames(projectFile, loadError))
    {
        return false;
    }
    if (cancellationRequested(loadError, "members"))
    {
        return false;
    }

    const ProjectPhaseTimer timing(phaseTimingSink_, progressSink_, startedPhase_, "members");
    // AB0 V1 (B4): the members phase was one number. These two are the parts that come before the long
    //     reconciliation of precompiled members and generic specializations below, so what is left of the
    //     phase total after them is that reconciliation.
    {
        const basic::ScopedSubPhaseTimer memberTimer(phaseTimingSink_, "members.member-model");
        if (!buildMemberModel(loadError))
        {
            return false;
        }
    }
    {
        const basic::ScopedSubPhaseTimer planTimer(phaseTimingSink_, "members.module-initialization-plan");
        if (!memberModel_->buildModuleInitializationPlan(*projectGraph_, loadError))
        {
            return false;
        }
    }

    if (!bindPrecompiledMembers(loadError))
    {
        return false;
    }
    return buildNamespaceFunctions(loadError);
}

bool ProjectCompilation::bindPrecompiledMembers(std::string& loadError)
{
    std::vector<PrecompiledMemberIdentity> precompiledMembers;
    std::vector<std::pair<std::string, std::string>> specializationTypeAliases;
    std::unordered_map<std::string_view, const GenericSpecializationRecord*> localSpecializationsByKey;
    std::unordered_map<std::string_view, std::vector<const GenericSpecializationRecord*>>
        localSpecializationsByTemplateKey;
    localSpecializationsByKey.reserve(genericModel_->specializations().size());
    for (const GenericSpecializationRecord& specialization : genericModel_->specializations())
    {
        localSpecializationsByKey.emplace(specialization.specializationKey, &specialization);
        if (specialization.kind != GenericTemplateKind::Method)
        {
            localSpecializationsByTemplateKey[specialization.templateKey].push_back(&specialization);
        }
    }
    const auto typeKey = [](std::string_view templateKey, std::string_view specializedName)
    {
        const std::size_t moduleSeparator = templateKey.find("::");
        if (moduleSeparator == std::string_view::npos)
        {
            return std::string{};
        }
        const std::size_t terminal = templateKey.find_last_of(".+");
        const std::size_t terminalBegin = terminal == std::string_view::npos || terminal < moduleSeparator + 2U
                                              ? moduleSeparator + 2U
                                              : terminal + 1U;
        if (templateKey.find('`', terminalBegin) == std::string_view::npos)
        {
            return std::string{};
        }
        return "type:" + std::string(templateKey.substr(0, terminalBegin)) + std::string(specializedName);
    };
    const auto specializationStem = [](std::string_view key)
    {
        if (!key.starts_with("type:"))
        {
            return std::string_view{};
        }
        const std::size_t generic = key.rfind("__g");
        const std::size_t hash = key.rfind("__h");
        if (generic == std::string_view::npos || hash == std::string_view::npos || generic >= hash ||
            hash + 3U + 16U != key.size())
        {
            return std::string_view{};
        }
        return key.substr(0, hash);
    };

    struct LocalStemEntry
    {
        std::string localTypeKey;
        bool ambiguous = false;
    };

    std::unordered_map<std::string, LocalStemEntry, basic::TransparentStringHash, std::equal_to<>> localTypeKeyByStem;
    for (const GenericSpecializationRecord& local : genericModel_->specializations())
    {
        if (local.kind == GenericTemplateKind::Method)
        {
            continue;
        }
        std::string candidate = typeKey(local.templateKey, local.specializedName);
        const std::string_view stem = specializationStem(candidate);
        if (stem.empty())
        {
            continue;
        }
        auto [it, inserted] = localTypeKeyByStem.try_emplace(std::string(stem));
        if (inserted)
        {
            it->second.localTypeKey = std::move(candidate);
        }
        else if (it->second.localTypeKey != candidate)
        {
            it->second.ambiguous = true;
        }
    }
    for (const PrecompiledSyntaxModule& module : precompiledModules_)
    {
        precompiledMembers.insert(precompiledMembers.end(), module.members.begin(), module.members.end());
        for (const std::string& key : module.trivialCleanupRootTypeKeys)
        {
            memberModel_->addTrivialCleanupRootTypeKey(key);
        }
        for (const std::string& key : module.nonEscapingLifecycleTypeKeys)
        {
            memberModel_->addNonEscapingLifecycleTypeKey(key);
        }
        for (const std::string& key : module.identitySafeLifecycleTypeKeys)
        {
            memberModel_->addIdentitySafeLifecycleTypeKey(key);
        }
        std::error_code metadataPathError;
        const std::filesystem::path canonicalMetadata =
            std::filesystem::weakly_canonical(module.metadataPath, metadataPathError);
        const std::optional<std::size_t> moduleProjectOrdinal =
            metadataPathError ? std::optional<std::size_t>{} : precompiledProjectOrdinal(canonicalMetadata);
        const std::string publishedTypePrefix = "type:" + module.moduleName + "::";
        const auto argumentMatches = [&](std::string_view localArgument, std::string_view publishedArgument)
        {
            if (localArgument == publishedArgument)
            {
                return true;
            }
            if (!moduleProjectOrdinal.has_value() || !localArgument.starts_with("type:") ||
                !publishedArgument.starts_with(publishedTypePrefix))
            {
                return false;
            }
            const std::size_t localModuleSeparator = localArgument.find("::", 5U);
            if (localModuleSeparator == std::string_view::npos ||
                localArgument.substr(localModuleSeparator + 2U) != publishedArgument.substr(publishedTypePrefix.size()))
            {
                return false;
            }
            const std::string_view localIdentity = localArgument.substr(5U);
            if (const auto ordinal = nameLookup_->typeOrdinalForIdentity(localIdentity))
            {
                const auto& type = nameLookup_->namedTypes()[*ordinal];
                if (type.isPrecompiled && type.projectOrdinal == *moduleProjectOrdinal)
                {
                    return true;
                }
            }
            return false;
        };
        for (const PrecompiledGenericSpecialization& imported : module.genericSpecializations)
        {
            if (imported.kind == GenericTemplateKind::Method)
            {
                continue;
            }
            const std::string publishedTypeKey = typeKey(imported.templateKey, imported.specializedName);
            if (publishedTypeKey.empty())
            {
                continue;
            }
            const auto appendAlias = [&](const GenericSpecializationRecord& local)
            {
                const std::string localTypeKey = typeKey(local.templateKey, local.specializedName);
                if (!localTypeKey.empty())
                {
                    specializationTypeAliases.emplace_back(localTypeKey, publishedTypeKey);
                }
            };
            const auto exact = localSpecializationsByKey.find(imported.specializationKey);
            if (exact != localSpecializationsByKey.end())
            {
                appendAlias(*exact->second);
            }
            const auto byTemplate = localSpecializationsByTemplateKey.find(imported.templateKey);
            if (byTemplate == localSpecializationsByTemplateKey.end())
            {
                continue;
            }
            for (const GenericSpecializationRecord* localPtr : byTemplate->second)
            {
                const GenericSpecializationRecord& local = *localPtr;
                if ((exact != localSpecializationsByKey.end() && exact->second == &local) ||
                    local.kind != imported.kind || local.typeArguments.size() != imported.typeArguments.size())
                {
                    continue;
                }
                bool sameArguments = true;
                for (std::size_t index = 0; index < local.typeArguments.size(); ++index)
                {
                    if (!argumentMatches(local.typeArguments[index], imported.typeArguments[index]))
                    {
                        sameArguments = false;
                        break;
                    }
                }
                if (sameArguments)
                {
                    appendAlias(local);
                }
            }
        }
        // Provider-owned closed generics are recorded as external type keys rather than as
        // generic-specialization records. Match their structural name only when it identifies one
        // local specialization; the producer's suffix then restores the signature published in NSMETA.
        for (const std::string& externalTypeKey : module.externalTypeKeys)
        {
            const std::string_view externalStem = specializationStem(externalTypeKey);
            if (externalStem.empty())
            {
                continue;
            }
            const auto found = localTypeKeyByStem.find(externalStem);
            if (found != localTypeKeyByStem.end() && !found->second.ambiguous && !found->second.localTypeKey.empty())
            {
                specializationTypeAliases.emplace_back(found->second.localTypeKey, externalTypeKey);
            }
        }
    }
    const auto reconciledTypeKeys = nameLookup_->reconciledCppTypeKeys();
    if (!reconciledTypeKeys.empty())
    {
        for (PrecompiledMemberIdentity& identity : precompiledMembers)
        {
            canonicalizeReconciledTypeKeys(identity.declaringTypeKey, reconciledTypeKeys);
            canonicalizeReconciledTypeKeys(identity.signatureKey, reconciledTypeKeys);
        }
    }
    if (!memberModel_->bindPrecompiledPhysicalNames(precompiledMembers, specializationTypeAliases, loadError))
    {
        return false;
    }

    return true;
}

// T13-005: also run again with the deduced C++ function template specializations.
// T13-005: tambien se repite con las especializaciones deducidas de plantillas de funcion C++.
// EN: AB0 S3 (T216-T219). NSC_CPP_INCREMENTAL_DEDUCTION set to a value other than 0 turns on the verification of
//     the incremental namespace model and the counting of the re-analysis subset in the deduction rounds; the
//     rounds still rebuild and re-analyze everything, so the output does not change.
// ES: AB0 S3 (T216-T219). La bandera de verificacion del modelo incremental; no cambia la salida.
static bool cppIncrementalDeductionEnabled()
{
#ifdef _WIN32
    char* value = nullptr;
    std::size_t length = 0;
    const bool enabled = _dupenv_s(&value, &length, "NSC_CPP_INCREMENTAL_DEDUCTION") == 0 && value != nullptr &&
                         value[0] != '\0' && value[0] != '0';
    std::free(value);
    return enabled;
#else
    const char* value = std::getenv("NSC_CPP_INCREMENTAL_DEDUCTION");
    return value != nullptr && value[0] != '\0' && value[0] != '0';
#endif
}

bool ProjectCompilation::buildNamespaceFunctions(std::string& loadError)
{
    const auto reconciledTypeKeys = nameLookup_->reconciledCppTypeKeys();
    if (!buildNamespaceFunctionModel(loadError))
    {
        return false;
    }
    std::vector<PrecompiledNamespaceFunctionIdentity> precompiledNamespaceFunctions;
    for (const PrecompiledSyntaxModule& module : precompiledModules_)
    {
        precompiledNamespaceFunctions.insert(precompiledNamespaceFunctions.end(), module.namespaceFunctions.begin(),
                                             module.namespaceFunctions.end());
    }
    for (PrecompiledNamespaceFunctionIdentity& identity : precompiledNamespaceFunctions)
    {
        canonicalizeReconciledTypeKeys(identity.signatureKey, reconciledTypeKeys);
    }
    return namespaceFunctionModel_->bindPrecompiledEscapeSummaries(precompiledNamespaceFunctions, loadError);
}

bool ProjectCompilation::compileProjectInheritance(const std::filesystem::path& projectFile, std::string& loadError)
{
    if (!compileProjectMembers(projectFile, loadError))
    {
        return false;
    }
    if (experimentalCppLifetimeMethodProvider_ && !experimentalCppLifetimeAnalysisForTests_)
    {
        loadError = "C++ lifetime members are not yet supported beyond experimental member indexing";
        return false;
    }
    if ((experimentalCppInstanceFieldProvider_ || experimentalCppStaticFieldProvider_) &&
        !experimentalCppInstanceFieldLoweringForTests_ && memberModel_ &&
        std::any_of(memberModel_->members().begin(), memberModel_->members().end(),
                    [](const auto& member)
                    {
                        return member.isCppExternal && member.kind == ClassMemberKind::Field;
                    }))
    {
        loadError = "C++ fields are not yet supported beyond experimental member indexing";
        return false;
    }
    if ((experimentalCppInstanceMethodProvider_ || experimentalCppStaticMethodProvider_) &&
        !experimentalCppInstanceMethodLoweringForTests_ && memberModel_ &&
        std::any_of(memberModel_->members().begin(), memberModel_->members().end(),
                    [](const auto& member)
                    {
                        return member.isCppExternal;
                    }))
    {
        loadError = "C++ instance methods are not yet supported beyond experimental member indexing";
        return false;
    }
    if (cancellationRequested(loadError, "inheritance"))
    {
        return false;
    }

    const ProjectPhaseTimer timing(phaseTimingSink_, progressSink_, startedPhase_, "inheritance");
    return buildInheritanceModel();
}

// NSC-LIMIT-007. LOS CONSTRAINTS SE VALIDAN AQUI, y este es el unico punto posible de toda la
// cadena. La materializacion generica corre en la fase 2 --antes que nombres, miembros, herencia
// e interfaces-- asi que no puede validar; y si se dejara para despues, los cuerpos ya se habrian
// analizado sobre una especializacion invalida y el error saldria de DENTRO del cuerpo sustituido,
// apuntando a las tripas de la biblioteca en vez de al sitio de la llamada.
//
// Es una FASE, no un trozo de la de cuerpos, y la diferencia es medible: `--check-project-generic-
// constraints` tiene que poder fallar por un `where` y solo por un `where`. Cuando la validacion
// vivia dentro de `compileProjectMethodBodies`, esa entrada analizaba ademas cada cuerpo del
// proyecto y devolvia rojo por errores ajenos al ID.
bool ProjectCompilation::buildGenericConstraintModel()
{
    const ProjectPhaseTimer timing(phaseTimingSink_, progressSink_, startedPhase_, "generic-constraints");
    genericConstraintModel_ = std::make_unique<ProjectGenericConstraintModel>();
    return genericConstraintModel_->build(*genericModel_, *nameLookup_, *memberModel_, *inheritanceModel_,
                                          *interfaceModel_, diagnostics_);
}

bool ProjectCompilation::compileProjectGenericConstraints(const std::filesystem::path& projectFile,
                                                          std::string& loadError)
{
    if (!compileProjectInterfaces(projectFile, loadError))
    {
        return false;
    }
    if (cancellationRequested(loadError, "generic-constraints"))
    {
        return false;
    }
    return buildGenericConstraintModel();
}

// EN: T13-005. Each recorded call is offered to the sessions of the project that declares the template, with
//     the C++ type of each argument: a builtin type, a pointer to one, or an imported C/C++ type by its Clang
//     identity. A call whose deduction Clang rejects keeps the rejection only when no other function can be
//     called there.
// ES: T13-005. Cada llamada registrada se ofrece a las sesiones del proyecto que declara la plantilla, con el
//     tipo C++ de cada argumento: un tipo basico, un puntero a uno o un tipo C/C++ importado por su identidad
//     de Clang. Una llamada cuya deduccion rechaza Clang conserva el rechazo solo si no hay otra funcion que
//     llamar ahi.
// EN: T19-040. The text of an argument as the call wrote it: its tokens, with one space where the source
//     separated them, as C writes an argument for `#`.
// ES: T19-040. El texto de un argumento tal como lo escribio la llamada: sus tokens, con un espacio donde la fuente
//     los separaba, como C escribe un argumento para `#`.
bool ProjectCompilation::macroArgumentSideEffectFree(const ast::AstNode* argument) const
{
    if (!argument)
    {
        return false;
    }
    switch (argument->kind())
    {
    case ast::AstNodeKind::IntegerLiteralExpression:
    case ast::AstNodeKind::FloatingLiteralExpression:
    case ast::AstNodeKind::CharacterLiteralExpression:
    case ast::AstNodeKind::StringLiteralExpression:
    case ast::AstNodeKind::BooleanLiteralExpression:
    case ast::AstNodeKind::NullLiteralExpression:
    case ast::AstNodeKind::SizeofTypeExpression:
    case ast::AstNodeKind::AlignofTypeExpression:
    case ast::AstNodeKind::OffsetofExpression:
        return true;
    case ast::AstNodeKind::IdentifierExpression:
        // A volatile C/C++ global is read once per evaluation in C. / Una global C/C++ volatile se lee una vez
        //     por evaluacion en C.
        if (namespaceFunctionModel_)
        {
            for (const auto& state : namespaceFunctionModel_->states())
            {
                if (state.isCppExternal && state.name == argument->text() &&
                    (state.isVolatile || state.cppAtomicStorage))
                {
                    return false;
                }
            }
        }
        return true;
    case ast::AstNodeKind::UnaryExpression:
        // MA1: a dereference (`*p`, and the `p->field` access the parser writes as `(*p).field`) only reads the
        //     pointed object, as an index does (`p[0]`), so it has no side effect when its operand has none.
        if (argument->tokenKind() == lexer::TokenKind::PlusPlus ||
            argument->tokenKind() == lexer::TokenKind::MinusMinus)
        {
            return false;
        }
        return macroArgumentSideEffectFree(argument->first());
    case ast::AstNodeKind::BinaryExpression:
        return macroArgumentSideEffectFree(argument->first()) && macroArgumentSideEffectFree(argument->second());
    case ast::AstNodeKind::ConditionalExpression:
        return macroArgumentSideEffectFree(argument->first()) && macroArgumentSideEffectFree(argument->second()) &&
               macroArgumentSideEffectFree(argument->third());
    case ast::AstNodeKind::CastExpression:
    case ast::AstNodeKind::MemberExpression:
        return macroArgumentSideEffectFree(argument->first());
    case ast::AstNodeKind::IndexExpression:
        if (!macroArgumentSideEffectFree(argument->first()))
        {
            return false;
        }
        for (const ast::AstNode* index : argument->children())
        {
            if (!macroArgumentSideEffectFree(index))
            {
                return false;
            }
        }
        return true;
    default:
        return false;
    }
}

std::string ProjectCompilation::argumentSpelling(const ast::AstNode* argument) const
{
    if (argument == nullptr || !argument->range().isValid())
    {
        return {};
    }
    // EN: T19-042. A type argument is written as its C type: `long` is `long long`, `byte` is `unsigned char`. A
    //     NativeSharp type with no C spelling (`char`, `string`) has none.
    // ES: T19-042. Un argumento de tipo se escribe como su tipo C: `long` es `long long`, `byte` es `unsigned char`.
    //     Un tipo NativeSharp sin escritura C (`char`, `string`) no tiene ninguna.
    if (argument->kind() == ast::AstNodeKind::TypeArgumentExpression)
    {
        std::string text;
        for (const auto& unit : units_)
        {
            if (!unit || !(unit->fileId() == argument->range().begin().fileId()))
            {
                continue;
            }
            for (const auto& token : unit->tokens())
            {
                if (token.range().begin().offset() < argument->range().begin().offset())
                {
                    continue;
                }
                if (token.range().end().offset() > argument->range().end().offset())
                {
                    break;
                }
                using lexer::TokenKind;
                std::string_view spelling;
                switch (token.kind())
                {
                case TokenKind::KwBool:
                    spelling = "_Bool";
                    break;
                case TokenKind::KwSByte:
                    spelling = "signed char";
                    break;
                case TokenKind::KwByte:
                    spelling = "unsigned char";
                    break;
                case TokenKind::KwShort:
                    spelling = "short";
                    break;
                case TokenKind::KwUShort:
                    spelling = "unsigned short";
                    break;
                case TokenKind::KwChar:
                    spelling = "wchar_t";
                    break; // NS char is UTF-16: Windows wchar_t
                case TokenKind::KwInt:
                    spelling = "int";
                    break;
                case TokenKind::KwUInt:
                    spelling = "unsigned int";
                    break;
                case TokenKind::KwLong:
                case TokenKind::KwNInt:
                    spelling = "long long";
                    break;
                case TokenKind::KwULong:
                case TokenKind::KwNUInt:
                    spelling = "unsigned long long";
                    break;
                case TokenKind::KwFloat:
                    spelling = "float";
                    break;
                case TokenKind::KwDouble:
                    spelling = "double";
                    break;
                case TokenKind::KwVoid:
                    spelling = "void";
                    break;
                case TokenKind::Star:
                    spelling = "*";
                    break;
                default:
                    return {};
                }
                text += spelling;
            }
            return text;
        }
        return {};
    }
    const auto range = argument->range();
    for (const auto& unit : units_)
    {
        if (!unit || !(unit->fileId() == range.begin().fileId()))
        {
            continue;
        }
        std::string text;
        std::uint32_t previousEnd = 0;
        for (const auto& token : unit->tokens())
        {
            const auto tokenRange = token.range();
            if (tokenRange.begin().offset() < range.begin().offset())
            {
                continue;
            }
            if (tokenRange.end().offset() > range.end().offset())
            {
                break;
            }
            if (!text.empty() && tokenRange.begin().offset() > previousEnd)
            {
                text += ' ';
            }
            text += std::string(token.lexeme());
            previousEnd = tokenRange.end().offset();
        }
        return text;
    }
    return {};
}

// EN: T5. Attaches to each record argument without a description the one a session of the project gives for its
//     USR (describeRecordSpecialization).
void ProjectCompilation::describeCppRecordArguments(std::size_t projectOrdinal,
                                                    std::vector<interop::CppTemplateArgument>& arguments,
                                                    std::vector<interop::CppTemplateArgument>& explicitArguments) const
{
    if (projectOrdinal >= projectGraph_->projects().size())
    {
        return;
    }
    for (const auto& group : cppProjectSessions_)
    {
        std::error_code ec;
        if (!std::filesystem::equivalent(group.projectFile, projectGraph_->projects()[projectOrdinal].projectFile(),
                                         ec) ||
            ec)
        {
            continue;
        }
        for (std::vector<interop::CppTemplateArgument>* list : {&arguments, &explicitArguments})
        {
            for (interop::CppTemplateArgument& argument : *list)
            {
                if (!argument.recordUsr || argument.recordSpecialization)
                {
                    continue;
                }
                for (const auto& session : group.sessions)
                {
                    if (!session)
                    {
                        continue;
                    }
                    auto description = session->describeRecordSpecialization(*argument.recordUsr);
                    if (!description)
                    {
                        continue;
                    }
                    argument.recordSpecialization =
                        std::make_shared<const interop::CppRecordSpecialization>(std::move(*description));
                    break;
                }
            }
        }
    }
}

bool ProjectCompilation::deduceCppTemplateCalls(std::span<const CppTemplateDeductionRequest> requests)
{
    static const std::map<std::string, std::string, std::less<>> builtins{{"bool", "bool"},
                                                                          {"sbyte", "signed char"},
                                                                          {"byte", "unsigned char"},
                                                                          {"short", "short"},
                                                                          {"ushort", "unsigned short"},
                                                                          {"int", "int"},
                                                                          {"uint", "unsigned int"},
                                                                          {"long", "long long"},
                                                                          {"ulong", "unsigned long long"},
                                                                          {"nint", "long long"},
                                                                          {"nuint", "unsigned long long"},
                                                                          {"float", "float"},
                                                                          {"double", "double"},
                                                                          {"char", "wchar_t"}};
    bool ok = true;
    std::set<std::pair<const ast::AstNode*, bool>> seen;
    // EN: T19-003. The macro calls go first: in C++ the wrapper of one replaces the translation unit, and the
    //     deductions made after it stay in the new one.
    // ES: T19-003. Las llamadas a macros van primero: en C++ el envoltorio de una reemplaza la unidad, y las
    //     deducciones hechas despues quedan en la nueva.
    std::vector<CppTemplateDeductionRequest> ordered(requests.begin(), requests.end());
    std::stable_partition(ordered.begin(), ordered.end(),
                          [](const CppTemplateDeductionRequest& request)
                          {
                              return request.functionMacro;
                          });

    // T06-01: Pre-index project sessions, function-like macros, and function templates once per round.
    const std::size_t projectCount = projectGraph_ ? projectGraph_->projects().size() : 0;
    // AB0 S3d (T086): the index is kept between rounds and rebuilt only when a session or its generation changed.
    std::vector<std::pair<const void*, std::uint64_t>> indexKey;
    for (const auto& group : cppProjectSessions_)
    {
        for (const auto& session : group.sessions)
        {
            indexKey.emplace_back(session.get(), session ? session->astGeneration() : 0);
        }
    }
    const bool indexReused = cppDeductionSessionIndex_ && cppDeductionSessionIndex_->key == indexKey &&
                             cppDeductionSessionIndex_->projectCount == projectCount;
    if (indexReused)
    {
        basic::PhaseCounters::add("cpp.deduction.index-reused");
    }
    else
    {
        cppDeductionSessionIndex_.emplace();
        cppDeductionSessionIndex_->key = std::move(indexKey);
        cppDeductionSessionIndex_->projectCount = projectCount;
        cppDeductionSessionIndex_->sessionsByProject.resize(projectCount);
        cppDeductionSessionIndex_->macroSessionsByProject.resize(projectCount);
        cppDeductionSessionIndex_->templateSessionsByProject.resize(projectCount);
    }
    auto& sessionsByProject = cppDeductionSessionIndex_->sessionsByProject;
    auto& macroSessionsByProject = cppDeductionSessionIndex_->macroSessionsByProject;
    auto& templateSessionsByProject = cppDeductionSessionIndex_->templateSessionsByProject;
    // AB0 S3d (T087): one table of canonical project paths instead of std::filesystem::equivalent per pair. For
    // an existing file canonical() is its real path (links resolved, on-disk spelling), so equal canonical paths
    // are the same file; a path that cannot be resolved matches nothing, as equivalent() failing did.
    if (cppSessionGroupsByProject_.size() != projectCount ||
        cppSessionGroupsByProjectGroups_ != cppProjectSessions_.size())
    {
        const auto canonicalOf = [](const std::filesystem::path& path) -> std::optional<std::filesystem::path>
        {
            std::error_code canonicalError;
            auto canonical = std::filesystem::canonical(path, canonicalError);
            if (canonicalError)
            {
                return std::nullopt;
            }
            return canonical;
        };
        std::vector<std::optional<std::filesystem::path>> groupPaths;
        groupPaths.reserve(cppProjectSessions_.size());
        for (const auto& group : cppProjectSessions_)
        {
            groupPaths.push_back(canonicalOf(group.projectFile));
        }
        cppSessionGroupsByProject_.assign(projectCount, {});
        for (std::size_t proj = 0; proj < projectCount; ++proj)
        {
            const auto projectPath = canonicalOf(projectGraph_->projects()[proj].projectFile());
            if (!projectPath)
            {
                continue;
            }
            for (std::size_t group = 0; group < groupPaths.size(); ++group)
            {
                if (groupPaths[group] && *groupPaths[group] == *projectPath)
                {
                    cppSessionGroupsByProject_[proj].push_back(group);
                }
            }
        }
        cppSessionGroupsByProjectGroups_ = cppProjectSessions_.size();
    }
    for (std::size_t proj = 0; proj < projectCount && !indexReused; ++proj)
    {
        for (const auto groupIndex : cppSessionGroupsByProject_[proj])
        {
            const auto& group = cppProjectSessions_[groupIndex];
            for (const auto& session : group.sessions)
            {
                if (!session)
                {
                    continue;
                }
                auto* ptr = session.get();
                sessionsByProject[proj].push_back(ptr);
                for (const auto& macro : ptr->macrosSnapshot())
                {
                    if (macro.functionLike)
                    {
                        macroSessionsByProject[proj][macro.name].push_back(ptr);
                    }
                }
                for (const auto& tmpl : ptr->templatesSnapshot())
                {
                    if (tmpl.function)
                    {
                        templateSessionsByProject[proj][tmpl.qualifiedName].push_back(ptr);
                    }
                }
            }
        }
    }

    struct PreparedDeduction
    {
        std::size_t orderedIndex = 0;
        std::vector<interop::CppTemplateArgument> arguments;
        std::vector<interop::CppTemplateArgument> explicitArguments;
        interop::CppMacroCallSite site;
        bool mapped = true;
        bool memberTemplate = false;
        bool operatorTemplate = false;
        bool constructorTemplate = false;
        bool deduced = false;
        bool answered = false;
        std::vector<std::string> notes;
    };

    std::vector<PreparedDeduction> prepared;
    prepared.reserve(ordered.size());

    for (std::size_t ordIndex = 0; ordIndex < ordered.size(); ++ordIndex)
    {
        const auto& request = ordered[ordIndex];
        const bool memberOperator =
            request.syntax != nullptr && request.syntax->kind() == ast::AstNodeKind::BinaryExpression &&
            !request.qualifiedNames.empty() && request.qualifiedNames.front().starts_with("@member:") &&
            request.qualifiedNames.front().find("::operator") != std::string::npos;
        if (!seen.emplace(request.syntax, memberOperator).second)
        {
            continue;
        }
        PreparedDeduction item;
        item.orderedIndex = ordIndex;
        auto& arguments = item.arguments;
        bool& mapped = item.mapped;
        for (std::size_t index = 0; index < request.argumentTypeKeys.size(); ++index)
        {
            const auto& key = request.argumentTypeKeys[index];
            interop::CppTemplateArgument argument;
            // T19-040: the text of the argument, for `#` and `##`. / El texto del argumento, para `#` y `##`.
            if (request.functionMacro && request.syntax && index < request.syntax->children().size())
            {
                argument.sourceSpelling = argumentSpelling(request.syntax->children()[index]);
                argument.sideEffectFree = macroArgumentSideEffectFree(request.syntax->children()[index]);
            }
            if (key == "token:")
            {
                argument.token = true;
                arguments.push_back(std::move(argument));
                continue;
            }
            std::string_view base(key);
            std::optional<language::FunctionType> function =
                language::isFunctionTypeIdentity(base) ? language::parseFunctionTypeIdentity(base) : std::nullopt;
            // B-T01-01: a non-capturing lambda passed to a C++ function template (e.g. std::lower_bound)
            // deduces as a C function pointer of its signature, matching ConversionAndPassKindChecks Item 7.1.
            if (!function)
            {
                if (const auto lambda = language::parseAnonymousLambdaTypeIdentity(base))
                {
                    function = lambda->signature;
                    function->carrier = language::FunctionCarrier::Pointer;
                    function->callingConvention = language::CallingConvention::C;
                }
            }
            if (function)
            {
                const auto mapPart = [&](std::string_view part, interop::CppTemplateArgument& out)
                {
                    if (part.starts_with("cpointee:"))
                    {
                        out.pointeeConst = true;
                        part.remove_prefix(9);
                    }
                    while (part.ends_with('*'))
                    {
                        ++out.pointerDepth;
                        part.remove_suffix(1);
                    }
                    if (part == "builtin:void")
                    {
                        out.builtin = "void";
                        return true;
                    }
                    if (part.starts_with("builtin:"))
                    {
                        const auto found = builtins.find(part.substr(8));
                        if (found == builtins.end())
                        {
                            return false;
                        }
                        out.builtin = found->second;
                        return true;
                    }
                    if (!part.starts_with("type:") || !nameLookup_)
                    {
                        return false;
                    }
                    const auto ordinal = nameLookup_->typeOrdinalForIdentity(part.substr(5));
                    const auto* imported = ordinal ? nameLookup_->cppImportedType(*ordinal) : nullptr;
                    if (imported && imported->clangUsr)
                    {
                        out.recordUsr = imported->clangUsr;
                        return true;
                    }
                    // B-T01-01: allow NativeSharp struct / opaque class* parameters inside callable signatures.
                    std::string path(part.substr(5));
                    if (const auto module = path.find("::"); module != std::string::npos)
                    {
                        path.erase(0, module + 2);
                    }
                    const auto native =
                        resolveCppNativeStruct(request.projectOrdinal, path, {}, 0, out.pointerDepth > 0);
                    if (!native || !std::holds_alternative<std::shared_ptr<const interop::CppNativeStruct>>(*native))
                    {
                        return false;
                    }
                    out.kind = interop::CppTemplateArgument::Kind::NativeStruct;
                    out.nativeStruct = std::get<std::shared_ptr<const interop::CppNativeStruct>>(*native);
                    return true;
                };
                argument.kind = interop::CppTemplateArgument::Kind::FunctionPointer;
                argument.functionParts.emplace_back();
                mapped = mapPart(function->result, argument.functionParts.back());
                if (mapped && function->resultPointeeReadonly && argument.functionParts.back().pointerDepth > 0)
                {
                    argument.functionParts.back().pointeeConst = true;
                }
                for (std::size_t pIndex = 0; pIndex < function->parameters.size(); ++pIndex)
                {
                    if (!mapped)
                    {
                        break;
                    }
                    argument.functionParts.emplace_back();
                    mapped = mapPart(function->parameters[pIndex], argument.functionParts.back());
                    if (mapped && pIndex < function->parameterPointeeReadonly.size() &&
                        function->parameterPointeeReadonly[pIndex] && argument.functionParts.back().pointerDepth > 0)
                    {
                        argument.functionParts.back().pointeeConst = true;
                    }
                }
                if (!mapped)
                {
                    break;
                }
                arguments.push_back(std::move(argument));
                continue;
            }
            if (request.functionMacro && base == "builtin:null")
            {
                argument.token = true;
                argument.sourceSpelling = "nullptr";
                arguments.push_back(std::move(argument));
                continue;
            }
            if (base.starts_with("lvalue:"))
            {
                argument.lvalue = true;
                base.remove_prefix(7);
            }
            if (base.starts_with("clvalue:"))
            {
                argument.lvalue = argument.constQualified = true;
                base.remove_prefix(8);
            }
            if (base.starts_with("prvalue:"))
            {
                argument.prvalue = true;
                base.remove_prefix(8);
            }
            if (base == "string-literal")
            {
                argument.builtin = "const char";
                argument.pointerDepth = 1;
                arguments.push_back(std::move(argument));
                continue;
            }
            if (base.starts_with("csigned:"))
            {
                argument.cSignedChar = true;
                base.remove_prefix(8);
            }
            if (base.starts_with("cpointee:"))
            {
                argument.pointeeConst = true;
                base.remove_prefix(9);
            }
            while (base.ends_with('*'))
            {
                ++argument.pointerDepth;
                base.remove_suffix(1);
            }
            if (base.starts_with("builtin:"))
            {
                const auto found = builtins.find(base.substr(8));
                if (found == builtins.end())
                {
                    mapped = false;
                    break;
                }
                argument.builtin = found->second;
            }
            else if (base.starts_with("type:") && nameLookup_)
            {
                const auto ordinal = nameLookup_->typeOrdinalForIdentity(base.substr(5));
                const auto* imported = ordinal ? nameLookup_->cppImportedType(*ordinal) : nullptr;
                if (imported && imported->clangUsr)
                {
                    argument.recordUsr = imported->clangUsr;
                }
                else if (request.functionMacro && argument.pointerDepth == 0 && ordinal &&
                         *ordinal < nameLookup_->namedTypes().size() &&
                         nameLookup_->namedTypes()[*ordinal].kind == NamedTypeDeclarationKind::Class)
                {
                    argument.builtin = "void";
                    argument.pointerDepth = 1;
                }
                else
                {
                    std::string path(base.substr(5));
                    if (const auto module = path.find("::"); module != std::string::npos)
                    {
                        path.erase(0, module + 2);
                    }
                    // L-112: a NativeSharp class value is its object pointer (`Mirror*`); `NsClass*` is `Mirror**`.
                    //     / Un valor de clase NativeSharp es el puntero a su objeto.
                    const bool nativeClass =
                        ordinal && *ordinal < nameLookup_->namedTypes().size() &&
                        nameLookup_->namedTypes()[*ordinal].kind == NamedTypeDeclarationKind::Class;
                    const auto native = resolveCppNativeStruct(request.projectOrdinal, path, {}, 0,
                                                               argument.pointerDepth > 0 || nativeClass);
                    if (!native || !std::holds_alternative<std::shared_ptr<const interop::CppNativeStruct>>(*native))
                    {
                        mapped = false;
                        break;
                    }
                    argument.kind = interop::CppTemplateArgument::Kind::NativeStruct;
                    argument.nativeStruct = std::get<std::shared_ptr<const interop::CppNativeStruct>>(*native);
                    if (nativeClass)
                    {
                        ++argument.pointerDepth;
                    }
                }
            }
            else
            {
                mapped = false;
                break;
            }
            arguments.push_back(std::move(argument));
        }
        auto& explicitArguments = item.explicitArguments;
        for (const auto& key : request.explicitTemplateTypeKeys)
        {
            interop::CppTemplateArgument argument;
            std::string_view base(key);
            while (base.ends_with('*'))
            {
                ++argument.pointerDepth;
                base.remove_suffix(1);
            }
            if (base.starts_with("builtin:"))
            {
                const auto found = builtins.find(base.substr(8));
                if (found == builtins.end())
                {
                    mapped = false;
                    break;
                }
                argument.builtin = found->second;
            }
            else if (base.starts_with("type:") && nameLookup_)
            {
                const auto ordinal = nameLookup_->typeOrdinalForIdentity(base.substr(5));
                const auto* imported = ordinal ? nameLookup_->cppImportedType(*ordinal) : nullptr;
                if (!imported || !imported->clangUsr)
                {
                    mapped = false;
                    break;
                }
                argument.recordUsr = imported->clangUsr;
            }
            else
            {
                mapped = false;
                break;
            }
            explicitArguments.push_back(std::move(argument));
        }
        item.memberTemplate = !request.qualifiedNames.empty() && request.qualifiedNames.front().starts_with("@member:");
        item.operatorTemplate =
            !request.qualifiedNames.empty() && request.qualifiedNames.front().starts_with("@operator:");
        item.constructorTemplate =
            !request.qualifiedNames.empty() && request.qualifiedNames.front().starts_with("@constructor:");
        if (request.functionMacro && request.syntax)
        {
            const auto begin = request.syntax->range().begin();
            item.site.file = std::string(sourceManager_.getPath(begin));
            item.site.line = sourceManager_.getPosition(begin).line;
        }
        if (mapped && !request.functionMacro)
        {
            describeCppRecordArguments(request.projectOrdinal, arguments, explicitArguments);
        }
        prepared.push_back(std::move(item));
    }

    cppHasLastDeductionRound_ = true;
    cppLastRoundDeducedOperators_ = false;
    cppLastRoundDeducedFunctionNames_.clear();

    const auto recordDeducedBaseName = [&](std::string_view raw)
    {
        if (raw.empty())
        {
            return;
        }
        if (const auto sep = raw.rfind("::"); sep != std::string_view::npos)
        {
            raw = raw.substr(sep + 2);
        }
        if (const auto angle = raw.find('<'); angle != std::string_view::npos)
        {
            raw = raw.substr(0, angle);
        }
        if (!raw.empty())
        {
            cppLastRoundDeducedFunctionNames_.emplace(raw);
        }
    };

    const auto applyInstantiationResult = [&](PreparedDeduction& item, interop::CppInteropSession* session,
                                              const interop::CppTemplateInstantiation& result)
    {
        const auto& request = ordered[item.orderedIndex];
        item.answered = true;
        if (result.instantiated)
        {
            item.deduced = true;
        }
        if (result.instantiated && !item.constructorTemplate)
        {
            if (item.operatorTemplate || (item.memberTemplate && request.syntax != nullptr &&
                                          request.syntax->kind() == ast::AstNodeKind::BinaryExpression))
            {
                cppLastRoundDeducedOperators_ = true;
            }
            else
            {
                recordDeducedBaseName(result.name);
                for (const auto& qname : request.qualifiedNames)
                {
                    recordDeducedBaseName(qname);
                }
            }
        }
        if (result.instantiated)
        {
            for (const auto& layout : session->nativeStructLayoutsSnapshot())
            {
                cppNativeMirrorLayouts_.emplace(cppNativeMirrorLayoutKey(layout), layout);
            }
            if (nameLookup_)
            {
                nameLookup_->setCppNativeMirrorTypes(cppNativeMirrorTypes_);
            }
        }
        if (result.instantiated && item.constructorTemplate)
        {
            cppConstructorTemplatesDeduced_ = true;
        }
        if (result.instantiated && !request.functionMacro)
        {
            cppClassTemplateSessions_.emplace(request.projectOrdinal, session);
        }
        if (result.instantiated && item.memberTemplate && result.memberNamespace && request.syntax)
        {
            CppFunctionDemand demand;
            demand.projectOrdinal = request.projectOrdinal;
            demand.syntax = request.syntax->first();
            demand.writtenName = result.name;
            demand.lookupName = result.name;
            std::string dotted;
            for (const auto& segment : *result.memberNamespace)
            {
                dotted += (dotted.empty() ? "" : ".") + segment;
            }
            demand.lookupNamespaces = {dotted};
            demand.visibleProjects = {request.projectOrdinal};
            cppMemberTemplateDemands_.push_back(std::move(demand));
            if (result.clangUsr)
            {
                cppMemberTemplateSelections_[request.syntax->first()] = *result.clangUsr + "#member-template";
            }
        }
        if (result.instantiated && !result.cMacroWrapper.empty())
        {
            CppMacroCallWrapper wrapper{result.cMacroWrapper, {}};
            for (std::size_t index = 0; index < item.arguments.size(); ++index)
            {
                if (item.arguments[index].token)
                {
                    wrapper.tokenArguments.push_back(index);
                }
            }
            cppMacroCallWrappers_[request.syntax] = std::move(wrapper);
        }
        else
        {
            item.notes.insert(item.notes.end(), result.diagnostics.begin(), result.diagnostics.end());
        }
    };

    // T06-06 + T06-02: Group all function-like macro requests by session (skipping duplicate provenance headers)
    // and dispatch each session's requests in a single deduceFunctionMacroCallsBatch call.
    struct MacroBatchEntry
    {
        std::size_t preparedIndex = 0;
        interop::CppMacroCallRequest request;
    };

    std::vector<interop::CppInteropSession*> macroBatchSessionOrder;
    std::unordered_map<interop::CppInteropSession*, std::vector<MacroBatchEntry>> macroBatchesBySession;
    for (std::size_t pIdx = 0; pIdx < prepared.size(); ++pIdx)
    {
        const auto& item = prepared[pIdx];
        const auto& request = ordered[item.orderedIndex];
        if (!request.functionMacro || !item.mapped || request.projectOrdinal >= projectCount)
        {
            continue;
        }
        const auto& macroMap = macroSessionsByProject[request.projectOrdinal];
        const auto& tmplMap = templateSessionsByProject[request.projectOrdinal];
        for (const auto& name : request.qualifiedNames)
        {
            std::unordered_set<interop::CppInteropSession*> candidates;
            if (const auto it = macroMap.find(name); it != macroMap.end())
            {
                candidates.insert(it->second.begin(), it->second.end());
            }
            if (const auto it = tmplMap.find(name); it != tmplMap.end())
            {
                candidates.insert(it->second.begin(), it->second.end());
            }
            if (candidates.empty())
            {
                continue;
            }
            std::unordered_set<std::string> seenProvenances;
            for (auto* session : sessionsByProject[request.projectOrdinal])
            {
                if (!candidates.contains(session))
                {
                    continue;
                }
                if (const auto provenance = session->macroDefinitionProvenance(name))
                {
                    if (!seenProvenances.insert(*provenance).second)
                    {
                        continue;
                    }
                }
                auto [batchIt, inserted] = macroBatchesBySession.try_emplace(session);
                if (inserted)
                {
                    macroBatchSessionOrder.push_back(session);
                }
                batchIt->second.push_back({pIdx, interop::CppMacroCallRequest{name, item.arguments, item.site}});
            }
        }
    }
    for (auto* session : macroBatchSessionOrder)
    {
        const auto& entries = macroBatchesBySession.at(session);
        std::vector<interop::CppMacroCallRequest> batchRequests;
        batchRequests.reserve(entries.size());
        for (const auto& entry : entries)
        {
            batchRequests.push_back(entry.request);
        }
        const auto batchResults = session->deduceFunctionMacroCallsBatch(batchRequests);
        for (std::size_t i = 0; i < entries.size() && i < batchResults.size(); ++i)
        {
            if (batchResults[i])
            {
                applyInstantiationResult(prepared[entries[i].preparedIndex], session, *batchResults[i]);
            }
        }
    }

    // T06-01 + T06-02: Function template calls (indexed by template name, short-circuiting identical provenance).
    for (auto& item : prepared)
    {
        const auto& request = ordered[item.orderedIndex];
        if (request.functionMacro || !item.mapped || request.projectOrdinal >= projectCount)
        {
            continue;
        }
        const bool specialScoped = item.memberTemplate || item.operatorTemplate || item.constructorTemplate;
        const auto& tmplMap = templateSessionsByProject[request.projectOrdinal];
        for (const auto& name : request.qualifiedNames)
        {
            const std::vector<interop::CppInteropSession*>* sessionList = nullptr;
            if (specialScoped)
            {
                sessionList = &sessionsByProject[request.projectOrdinal];
            }
            else
            {
                const auto it = tmplMap.find(name);
                if (it == tmplMap.end())
                {
                    continue;
                }
                sessionList = &it->second;
            }
            std::unordered_set<std::string> succeededProvenances;
            for (auto* session : *sessionList)
            {
                std::optional<std::string> provenance;
                if (!specialScoped)
                {
                    provenance = session->functionTemplateProvenance(name);
                    if (provenance && succeededProvenances.contains(*provenance))
                    {
                        continue;
                    }
                }
                if (const auto result =
                        session->deduceFunctionTemplateCallWithExplicit(name, item.arguments, item.explicitArguments))
                {
                    applyInstantiationResult(item, session, *result);
                    if (result->instantiated && provenance)
                    {
                        succeededProvenances.insert(*provenance);
                    }
                }
            }
        }
    }

    for (auto& item : prepared)
    {
        const auto& request = ordered[item.orderedIndex];
        const bool memberOperator = item.memberTemplate && request.syntax != nullptr &&
                                    request.syntax->kind() == ast::AstNodeKind::BinaryExpression;
        if (item.deduced || (item.memberTemplate && !item.answered) || item.operatorTemplate || memberOperator ||
            item.constructorTemplate ||
            (namespaceFunctionModel_ && namespaceFunctionModel_->referenceBinding(request.syntax)))
        {
            // T19-003: not deduced again in a later round. / No se deduce otra vez en otra ronda.
            cppDeducedTemplateCalls_.insert(request.syntax);
            continue;
        }
        if (!item.mapped)
        {
            item.notes.push_back(request.functionMacro ? "an argument has no C type"
                                                       : "an argument has no C++ type that a template can deduce");
        }
        // T19-003: a macro Clang cannot expand with these types. / Una macro que Clang no expande con estos tipos.
        diagnostics_.reportStructured(
            diagnostics::DiagnosticId::InvalidCall, diagnostics::DiagnosticSeverity::Error, request.range,
            request.functionMacro ? "Clang cannot expand the C/C++ function-like macro '" +
                                        request.qualifiedNames.front() + "' with the argument types of this call"
                                  : "Clang cannot deduce the template arguments of the C++ function template '" +
                                        request.qualifiedNames.front() + "' from this call",
            {}, std::move(item.notes));
        ok = false;
    }
    return ok;
}

// Incorporate return records discovered by Clang during template deduction.
// Existing type ordinals remain stable; dependent models are rebuilt before
// resolving the newly deduced call and reanalysing its body.
bool ProjectCompilation::incorporateDeducedCppTypes(std::string& loadError)
{
    if (!experimentalCppTypeSelector_ || !nameLookup_)
    {
        return true;
    }
    std::vector<CppImportedTypeDeclaration> types;
    if (!experimentalCppTypeSelector_(*this, types, loadError))
    {
        return false;
    }
    bool added = false;
    if (!nameLookup_->appendDeducedCppTypes(types, added))
    {
        loadError = "cannot incorporate C++ types discovered during template deduction";
        return false;
    }
    if (!added)
    {
        return true;
    }
    methodBodyModel_.reset();
    namespaceFunctionModel_.reset();
    cppObserverDemands_.reset();
    if (!buildMemberModel(loadError) || !memberModel_->buildModuleInitializationPlan(*projectGraph_, loadError) ||
        !bindPrecompiledMembers(loadError) || !buildInheritanceModel() || !buildInterfaceModel() ||
        !buildGenericConstraintModel())
    {
        return false;
    }
    return true;
}

// EN: T6. The C++ lifetime members are projected again from the sessions, whose record snapshots now carry the
//     constructor template specializations deduced in this round (CppRecordDeclaration::deducedConstructors); only
//     those specializations are taken, and ProjectMemberModel::appendCppLifetimeMethods appends the ones not yet
//     members, so no existing member ordinal changes. The method body model is built again afterwards.
bool ProjectCompilation::incorporateDeducedCppConstructors(std::string& loadError)
{
    if (!experimentalCppLifetimeMethodProvider_ || !memberModel_ || !nameLookup_ || !projectGraph_)
    {
        return true;
    }
    const ScopedCppRecordInventoryCacheSlot recordCacheScope(*this);
    CppMemberProjectionBundle bundle;
    if (!projectCppMembersPerLibrary(static_cast<std::uint8_t>(0x01U), bundle, loadError))
    {
        return false;
    }
    std::vector<CppImportedLifetimeMethod> deduced;
    for (CppImportedLifetimeMethod& method : bundle.lifetimeMethods)
    {
        // T6 / X2-05: deduced constructor templates and deduced factory function templates
        // (such as `std::operator+(const std::string&, ...)`) join their record as constructors.
        if (method.templateSpecialization || method.factory)
        {
            deduced.push_back(std::move(method));
        }
    }
    memberModel_->appendCppLifetimeMethods(deduced, *nameLookup_);
    return true;
}

// Publishing detached semantic and IR records costs more than it saves in
// the measured edit workloads. Keep the experiment separate from both the
// editor's in-memory replay and the regular source syntax cache.
static bool incrementalFunctionExperiment()
{
#ifdef _WIN32
    char* value = nullptr;
    std::size_t length = 0;
    const bool enabled =
        _dupenv_s(&value, &length, "NSC_INCREMENTAL_FUNCTIONS") == 0 && value && std::string_view(value) == "1";
    std::free(value);
    return enabled;
#else
    const char* value = std::getenv("NSC_INCREMENTAL_FUNCTIONS");
    return value && std::string_view(value) == "1";
#endif
}

bool ProjectCompilation::compileProjectMethodBodies(const std::filesystem::path& projectFile, std::string& loadError)
{
    if (templateCacheRoot_.empty() || !incrementalFunctionExperiment())
    {
        return compileEditorMethodBodies(projectFile, loadError, nullptr);
    }
    internal::ProjectBodyStore store(templateCacheRoot_, projectFile);
    ProjectBodyReuse reuse{*this, store.load(), {}};
    const bool ok = compileEditorMethodBodies(projectFile, loadError, &reuse);
    if (reuse.current && methodBodyModel_ && methodBodyModel_->isBuilt())
    {
        const auto& stats = methodBodyModel_->callableAnalysisStatistics();
        if (reportSink_)
        {
            reportSink_("source-body-cache: analyzed=" + std::to_string(stats.callablesAnalyzed) +
                        " reused=" + std::to_string(stats.callablesReused) +
                        " invalidated-projects=" + std::to_string(reuse.invalidatedProjects));
        }
        if (ok && !diagnostics_.hasErrors())
        {
            store.publish(*reuse.current);
        }
    }
    return ok;
}

bool ProjectCompilation::compileEditorMethodBodies(const std::filesystem::path& projectFile, std::string& loadError,
                                                   ProjectBodyReuse* reuse)
{
    // LA CADENA SE ENCADENA POR `compileProjectInterfaces`, NO POR LA FASE DE CONSTRAINTS, y la
    // distincion no es de estilo: la fase de constraints devuelve `false` tambien cuando el
    // programa es valido en todo salvo en un `where`, y eso NO es motivo para parar --se sigue
    // analizando el resto del fichero, o un solo `Caja<int>` mal escrito ocultaria todos los
    // demas diagnosticos--. Encadenar por su valor de retorno confundia las dos cosas: cuando
    // una fase ANTERIOR fallaba sin dejar `loadError` --un error de diagnostico, no de carga--
    // se seguia adelante con los modelos sin construir, y el modelo de cuerpos deferenciaba un
    // puntero nulo. Medido: segfault en ProjectMemberModel::isBuilt.
    if (!compileProjectInterfaces(projectFile, loadError))
    {
        return false;
    }
    if (cancellationRequested(loadError, "method-bodies"))
    {
        return false;
    }
    buildGenericConstraintModel();

    const ProjectPhaseTimer timing(phaseTimingSink_, progressSink_, startedPhase_, "method-bodies");
    const auto bodiesDiagnosticsBegin = diagnostics_.diagnostics().size();
    // AB0 S3 (T217/T219): with NSC_CPP_INCREMENTAL_DEDUCTION, the callables of the round's deduced calls, handed
    //     to the body model only to be counted (ProjectMethodBodyBuildOptions::cppReanalysisSubset).
    const bool cppIncrementalDeduction = cppIncrementalDeductionEnabled();
    std::unordered_set<const ast::AstNode*> cppReanalysisSubset;
    bool cppReanalysisSubsetActive = false;
    const auto analyzeBodies = [&]() -> bool
    {
        // AB0 S0 (T021): one full analysis of every method body (the first one plus one per deduction round).
        basic::PhaseCounters::add("frontend.analyze-bodies");
        // AB0 V1 (B4): the body model is thrown away and rebuilt whole on every round. The trace names
        //     each rebuild, because a round is both the longest stretch of work in the phase and the
        //     largest single churn of the heap in the whole compiler.
        basic::DiagnosticTrace::write(basic::DiagnosticTrace::Channel::Model,
                                      "rebuild method-body-model round=" +
                                          std::to_string(basic::PhaseCounters::get("frontend.analyze-bodies")));
        methodBodyModel_ = std::make_unique<ProjectMethodBodyModel>();
        if (experimentalCppLifetimeAnalysisForTests_ && experimentalCppLifetimeMethodProvider_)
        {
            methodBodyModel_->enableCppLifetimeAnalysisForTests();
        }
        if (experimentalCppLocalLifetimeAnalysisForTests_)
        {
            methodBodyModel_->enableCppLocalLifetimeAnalysisForTests();
        }
        std::optional<std::size_t> publicSurfaceProjectOrdinal;
        if (projectGraph_.has_value() && projectGraph_->rootProject() != nullptr &&
            projectGraph_->rootProject()->outputKind() != compilation::ProjectOutputKind::Executable)
        {
            publicSurfaceProjectOrdinal = projectGraph_->projects().size() - 1U;
        }
        ProjectMethodBodyBuildOptions methodBodyOptions;
        methodBodyOptions.workerCount = compilationJobs_;
        methodBodyOptions.workerPool = &lifetime_->workerPool();
        methodBodyOptions.cancellationCheck = cancellationCheck_;
        methodBodyOptions.phaseTimingSink = phaseTimingSink_;
        methodBodyOptions.executionError = &loadError;
        if (cppReanalysisSubsetActive)
        {
            methodBodyOptions.cppReanalysisSubset = &cppReanalysisSubset; // T219
        }
        // EN: Freeze (item 130a): previews constructor selection while the bodies are analyzed.
        // ES: Congelamiento (elemento 130a): anticipa la eleccion de constructores mientras se analizan
        //     los cuerpos.
        ProjectConstructionModel constructorDemandResolver;
        constructorDemandResolver.attachDemandResolver(*nameLookup_, *memberModel_, *inheritanceModel_,
                                                       *interfaceModel_, *methodBodyModel_, *namespaceFunctionModel_);
        methodBodyOptions.constructorDemandResolver = &constructorDemandResolver;
        if (!methodBodyModel_->buildWithReuse(reuse, *nameLookup_, *memberModel_, *namespaceFunctionModel_,
                                              *inheritanceModel_, *interfaceModel_, genericModel_.get(), diagnostics_,
                                              genericConstraintModel_.get(), publicSurfaceProjectOrdinal,
                                              methodBodyOptions))
        {
            return false;
        }
        return true;
    };
    bool bodiesAnalyzed = analyzeBodies();
    // EN: T13-005. Calls to C++ function templates recorded their argument types: Clang deduces the template
    //     arguments, the namespace functions are built again with the deduced specializations, and the bodies
    //     are analyzed again; the first analysis leaves no diagnostics.
    // ES: T13-005. Las llamadas a plantillas de funcion C++ registraron los tipos de sus argumentos: Clang
    //     deduce los argumentos de plantilla, las funciones de namespace se construyen otra vez con las
    //     especializaciones deducidas y los cuerpos se analizan otra vez; el primer analisis no deja diagnosticos.
    // EN: T19-003. Again while a round leaves calls to deduce, such as a call whose argument is a call deduced
    //     in the previous round.
    // ES: T19-003. Otra vez mientras una ronda deje llamadas por deducir, como una cuyo argumento es una llamada
    //     deducida en la ronda anterior.
    std::size_t roundBodiesBegin = bodiesDiagnosticsBegin;
    while (cppTemplateDeductionRound_ < kCppTemplateDeductionRounds && namespaceFunctionModel_)
    {
        std::vector<CppTemplateDeductionRequest> requests;
        for (auto& request : namespaceFunctionModel_->cppTemplateDeductions())
        {
            if (!cppDeducedTemplateCalls_.contains(request.syntax))
            {
                requests.push_back(std::move(request));
            }
        }
        if (requests.empty())
        {
            break;
        }
        {
            ++cppTemplateDeductionRound_;
            // AB0 S0 (T018): one more C++ template deduction round (each one rebuilds and re-analyzes).
            basic::PhaseCounters::add("cpp.deduction.rounds");
            // AB0 S3c (T090, bounded option): the callables whose bodies hold the calls deduced in this round
            //     (CppTemplateDeductionRequest::callableSyntax, T089). Every body is still analyzed again and the
            //     diagnostic ranges below are unchanged; this is the set a bounded re-analysis would start from.
            {
                std::set<const ast::AstNode*> callables;
                std::size_t unattributed = 0;
                for (const auto& request : requests)
                {
                    if (request.callableSyntax)
                    {
                        callables.insert(request.callableSyntax);
                    }
                    else
                    {
                        ++unattributed;
                    }
                }
                basic::PhaseCounters::add("cpp.deduction.reanalysis-callables", callables.size());
                // AB0 S3c (T218): the graph, kept across rounds.
                for (const auto& request : requests)
                {
                    if (request.callableSyntax && request.syntax)
                    {
                        cppDeductionCallsByCallable_[request.callableSyntax].push_back(request.syntax);
                        cppDeductionCallableByCall_[request.syntax] = request.callableSyntax;
                    }
                }
                // AB0 S3c (T219): a subset only when every deduced call has its callable.
                if (cppIncrementalDeduction)
                {
                    cppReanalysisSubset.clear();
                    cppReanalysisSubset.insert(callables.begin(), callables.end());
                    cppReanalysisSubsetActive = unattributed == 0;
                    if (!cppReanalysisSubsetActive)
                    {
                        basic::PhaseCounters::add("cpp.deduction.subset-unattributed");
                    }
                }
                if (basic::PhaseTraceLog::enabled())
                {
                    basic::PhaseTraceLog::record("cpp-reanalysis round=" + std::to_string(cppTemplateDeductionRound_) +
                                                 " requests=" + std::to_string(requests.size()) +
                                                 " callables=" + std::to_string(callables.size()) +
                                                 " unattributed=" + std::to_string(unattributed));
                }
            }
            const std::vector<diagnostics::Diagnostic> previous = diagnostics_.diagnostics();
            const auto namespaceBegin = std::min(namespaceDiagnosticsBegin_, previous.size());
            const auto namespaceEnd = std::min(std::max(namespaceDiagnosticsEnd_, namespaceBegin), previous.size());
            const auto bodiesBegin = std::min(std::max(roundBodiesBegin, namespaceEnd), previous.size());
            // SF1: The diagnostics of the bodies analyzed before the deduction are dropped before deducing. Left
            //     in place they could reach the error limit, which then suppressed the rejection of the deduction, and
            //     the failure was left without any diagnostic.
            diagnostics_.clear();
            for (std::size_t index = 0; index < bodiesBegin; ++index)
            {
                diagnostics_.append(previous[index]);
            }
            bool deduced = false;
            {
                const basic::ScopedSubPhaseTimer deduceTimer(phaseTimingSink_, "method-bodies.deduce-cpp-calls");
                deduced = deduceCppTemplateCalls(requests);
            }
            const std::vector<diagnostics::Diagnostic> rejections(diagnostics_.diagnostics().begin() +
                                                                      static_cast<std::ptrdiff_t>(bodiesBegin),
                                                                  diagnostics_.diagnostics().end());
            diagnostics_.clear();
            if (!deduced)
            {
                for (std::size_t index = 0; index < bodiesBegin; ++index)
                {
                    diagnostics_.append(previous[index]);
                }
                for (const auto& rejection : rejections)
                {
                    diagnostics_.append(rejection);
                }
                return false;
            }
            for (std::size_t index = 0; index < namespaceBegin; ++index)
            {
                diagnostics_.append(previous[index]);
            }
            loadError.clear();
            if (!incorporateDeducedCppTypes(loadError))
            {
                return false;
            }
            // T6 / X2-05: deduced constructor templates and deduced factory function templates
            // join their records before the bodies are analyzed again.
            {
                const basic::ScopedSubPhaseTimer ctorTimer(phaseTimingSink_, "method-bodies.incorporate-cpp-ctors");
                if (!incorporateDeducedCppConstructors(loadError))
                {
                    return false;
                }
            }
            cppConstructorTemplatesDeduced_ = false;
            // AB0 S3b (T217): with NSC_CPP_INCREMENTAL_DEDUCTION the model of the previous round is kept, and after
            //     the complete rebuild (which is still the one used) the incremental API completes the old model
            //     with the new imported functions; the two are compared. The rebuild is not skipped: the API does
            //     not bind the call references again (ProjectNamespaceFunctionModel::appendCppImportedFunctions).
            std::unique_ptr<ProjectNamespaceFunctionModel> previousNamespaceModel;
            if (cppIncrementalDeduction)
            {
                previousNamespaceModel = std::move(namespaceFunctionModel_);
            }
            {
                const basic::ScopedSubPhaseTimer nsTimer(phaseTimingSink_, "method-bodies.rebuild-ns-functions");
                if (!buildNamespaceFunctions(loadError))
                {
                    return false;
                }
            }
            if (previousNamespaceModel && previousNamespaceModel->isBuilt() && namespaceFunctionModel_)
            {
                const auto functionKey = [](const NamespaceFunctionSymbol& function)
                {
                    return std::to_string(function.projectOrdinal) + '\x1f' + function.namespaceName + '\x1f' +
                           function.name + '\x1f' + function.signatureKey + '\x1f' + function.mangledName;
                };
                std::unordered_set<std::string> previousKeys;
                for (const auto& function : previousNamespaceModel->functions())
                {
                    previousKeys.insert(functionKey(function));
                }
                std::vector<NamespaceFunctionSymbol> added;
                for (const auto& function : namespaceFunctionModel_->functions())
                {
                    if (!function.cppCanonicalIdentity.empty() && !previousKeys.contains(functionKey(function)))
                    {
                        added.push_back(function);
                    }
                }
                basic::PhaseCounters::add("cpp.deduction.incremental-added", added.size());
                std::string appendError;
                if (!previousNamespaceModel->appendCppImportedFunctions(std::move(added), *nameLookup_, appendError))
                {
                    basic::PhaseCounters::add("cpp.deduction.incremental-rejected");
                }
                else
                {
                    const auto incremental = previousNamespaceModel->functions();
                    const auto rebuilt = namespaceFunctionModel_->functions();
                    bool same = incremental.size() == rebuilt.size();
                    for (std::size_t index = 0; same && index < rebuilt.size(); ++index)
                    {
                        same = functionKey(incremental[index]) == functionKey(rebuilt[index]);
                    }
                    basic::PhaseCounters::add(same ? "cpp.deduction.incremental-match"
                                                   : "cpp.deduction.incremental-mismatch");
                }
            }
            for (std::size_t index = namespaceEnd; index < bodiesBegin; ++index)
            {
                diagnostics_.append(previous[index]);
            }
            roundBodiesBegin = diagnostics_.diagnostics().size();
            bodiesAnalyzed = analyzeBodies();
        }
    }
    if (!bodiesAnalyzed)
    {
        return false;
    }
    if (!enterStage(CompilationStage::TypeChecking, loadError))
    {
        return false;
    }
    return enterStage(CompilationStage::Comptime, loadError);
}

bool ProjectCompilation::compileProjectInterfaces(const std::filesystem::path& projectFile, std::string& loadError)
{
    if (!compileProjectInheritance(projectFile, loadError))
    {
        return false;
    }
    if (cancellationRequested(loadError, "interfaces"))
    {
        return false;
    }

    const ProjectPhaseTimer timing(phaseTimingSink_, progressSink_, startedPhase_, "interfaces");
    return buildInterfaceModel();
}

bool ProjectCompilation::compileProjectVirtualDispatch(const std::filesystem::path& projectFile, std::string& loadError)
{
    if (!compileProjectMethodBodies(projectFile, loadError))
    {
        return false;
    }
    if (cancellationRequested(loadError, "virtual-dispatch"))
    {
        return false;
    }

    const ProjectPhaseTimer timing(phaseTimingSink_, progressSink_, startedPhase_, "virtual-dispatch");
    return buildVirtualDispatchModel();
}

bool ProjectCompilation::compileProjectDestruction(const std::filesystem::path& projectFile, std::string& loadError)
{
    if (!compileProjectVirtualDispatch(projectFile, loadError))
    {
        return false;
    }
    if (cancellationRequested(loadError, "destruction"))
    {
        return false;
    }

    const ProjectPhaseTimer timing(phaseTimingSink_, progressSink_, startedPhase_, "destruction");
    return buildDestructionModel();
}

bool ProjectCompilation::compileProjectConstructions(const std::filesystem::path& projectFile, std::string& loadError)
{
    if (!compileProjectDestruction(projectFile, loadError))
    {
        return false;
    }
    if (cancellationRequested(loadError, "construction"))
    {
        return false;
    }

    const ProjectPhaseTimer timing(phaseTimingSink_, progressSink_, startedPhase_, "construction");
    return buildConstructionModel();
}

bool ProjectCompilation::compileProjectObjectLayouts(const std::filesystem::path& projectFile, std::string& loadError)
{
    if (!compileProjectConstructions(projectFile, loadError))
    {
        return false;
    }
    if (experimentalCppLifetimeAnalysisForTests_ && !experimentalCppDiscardedLifetimeLoweringForTests_ &&
        !experimentalCppLocalLifetimeAnalysisForTests_)
    {
        loadError = "experimental C++ lifetime analysis cannot proceed to layout or code generation";
        return false;
    }
    if (cancellationRequested(loadError, "layout"))
    {
        return false;
    }

    const ProjectPhaseTimer timing(phaseTimingSink_, progressSink_, startedPhase_, "layout");
    if (!buildObjectLayoutModel())
    {
        return false;
    }
    metaprogrammingModel_ = std::make_unique<ProjectMetaprogrammingModel>();
    if (!metaprogrammingModel_->build(*nameLookup_, *memberModel_, *methodBodyModel_, *objectLayoutModel_,
                                      comptimeRecords_, diagnostics_))
    {
        loadError = metaprogrammingModel_->error();
        return false;
    }
    return true;
}

namespace
{
// EN: BM1. The method a HIR node or an interface slot names, when it is a method declared without a definition.
const ClassMemberSymbol* undefinedMethod(const ProjectMemberModel& memberModel, std::optional<std::size_t> ordinal)
{
    if (!ordinal.has_value() || *ordinal >= memberModel.members().size())
    {
        return nullptr;
    }
    const ClassMemberSymbol& member = memberModel.members()[*ordinal];
    return ProjectMemberModel::isUndefinedMethodDeclaration(member) ? &member : nullptr;
}

std::string undefinedMethodName(const ProjectNameLookup& nameLookup, const ClassMemberSymbol& member)
{
    if (member.declaringTypeOrdinal >= nameLookup.namedTypes().size())
    {
        return member.name;
    }
    return nameLookup.namedTypes()[member.declaringTypeOrdinal].identity.fullyQualifiedName() + "." + member.name;
}

std::string sourceLocationPrefix(const source::SourceManager& sources, const SourceRange& range)
{
    if (!range.isValid())
    {
        return {};
    }
    const std::string_view path = sources.getPath(range.begin());
    if (path.empty())
    {
        return {};
    }
    const source::SourcePosition position = sources.getPosition(range.begin());
    return std::string(path) + ':' + std::to_string(position.line) + ':' + std::to_string(position.column) + ": ";
}

// EN: BM1. A method declared without a definition has no code, so the first use of one is an error: a call, a
//     delegate or function pointer that names it, a contract the lowering calls through (dispose, result), or an
//     interface slot it fills. A declaration nothing uses compiles and leaves no reference behind.
std::string undefinedMethodUse(const ProjectOopHirModel& hir, const ProjectMemberModel& memberModel,
                               const ProjectInterfaceModel& interfaceModel, const ProjectNameLookup& nameLookup,
                               const source::SourceManager& sources)
{
    std::vector<const ProjectOopHirNode*> pending;
    for (const ProjectOopHirFunction& function : hir.functions())
    {
        if (function.body)
        {
            pending.push_back(function.body.get());
        }
    }
    while (!pending.empty())
    {
        const ProjectOopHirNode* node = pending.back();
        pending.pop_back();
        for (const auto& child : node->children)
        {
            if (child)
            {
                pending.push_back(child.get());
            }
        }
        const std::optional<std::size_t> referenced[] = {node->memberOrdinal,
                                                         node->secondaryMemberOrdinal,
                                                         node->resultSuccessTestMemberOrdinal,
                                                         node->resultSuccessExtractorMemberOrdinal,
                                                         node->resultErrorExtractorMemberOrdinal,
                                                         node->resultErrorFactoryMemberOrdinal,
                                                         node->resultErrorConversionMemberOrdinal,
                                                         node->disposeContractMemberOrdinal,
                                                         node->disposeImplementationMemberOrdinal,
                                                         node->allocatorDeallocateMemberOrdinal};
        for (const std::optional<std::size_t>& ordinal : referenced)
        {
            const ClassMemberSymbol* member = undefinedMethod(memberModel, ordinal);
            if (member == nullptr)
            {
                continue;
            }
            const SourceRange range = node->syntax != nullptr ? node->syntax->range() : SourceRange{};
            return sourceLocationPrefix(sources, range) + "method '" + undefinedMethodName(nameLookup, *member) +
                   "' is declared without a definition and cannot be used";
        }
    }
    for (const ClassInterfaceTablePlan& plan : interfaceModel.tablePlans())
    {
        for (const std::optional<std::size_t>& ordinal : plan.implementationMemberOrdinals)
        {
            const ClassMemberSymbol* member = undefinedMethod(memberModel, ordinal);
            if (member == nullptr)
            {
                continue;
            }
            return sourceLocationPrefix(sources, member->range) + "method '" +
                   undefinedMethodName(nameLookup, *member) +
                   "' is declared without a definition and cannot implement an interface member";
        }
    }
    return {};
}
} // namespace

bool ProjectCompilation::compileProjectOopHir(const std::filesystem::path& projectFile, std::string& loadError)
{
    if (!compileProjectObjectLayouts(projectFile, loadError))
    {
        return false;
    }
    if (cancellationRequested(loadError, "oop-hir"))
    {
        return false;
    }

    // EN: T08-D13. The volatile mode of C storage, and of every NativeSharp alias of it, is the VolatileMode of
    //     the CppLibraryReference that declares it, never a mode of the consuming project; the project property
    //     is therefore rejected.
    // ES: T08-D13. El modo volatile del almacenamiento C, y de todo alias NativeSharp suyo, es el VolatileMode de
    //     la CppLibraryReference que lo declara, nunca un modo del proyecto consumidor; por eso se rechaza la
    //     propiedad del proyecto.
    for (const auto& project : projectGraph_->projects())
    {
        if (project.cppConsumerVolatileMode().has_value())
        {
            loadError = "CppConsumerVolatileMode is not supported: the volatile mode of C storage and of its "
                        "aliases is the VolatileMode of its CppLibraryReference: " +
                        project.projectFile().string();
            return false;
        }
    }

    const ProjectPhaseTimer timing(phaseTimingSink_, progressSink_, startedPhase_, "oop-hir");
    oopHirModel_ = std::make_unique<ProjectOopHirModel>(lifetime_->indexes());
    oopHirModel_->setCppVariadicCallPlanProvider(cppVariadicCallPlanProvider_);
    oopHirModel_->setCppFunctionPointerPlanProvider(cppFunctionPointerPlanProvider_);
    oopHirModel_->setCppVariadicFunctionPointerPlanProvider(cppVariadicFunctionPointerPlanProvider_);
    std::unordered_map<std::uint32_t, compilation::CppConsumerVolatileMode> cppConsumerModes;
    for (const auto& unit : units_)
    {
        if (!unit || !unit->fileId().isValid() || unit->projectOrdinal() >= projectGraph_->projects().size())
        {
            continue;
        }
        const auto mode = projectGraph_->projects()[unit->projectOrdinal()].cppConsumerVolatileMode();
        if (mode)
        {
            cppConsumerModes.emplace(unit->fileId().value(), *mode);
        }
    }
    oopHirModel_->setCppConsumerVolatileModes(std::move(cppConsumerModes));
    // EN: T08-D05b. DLLs whose TLS aliases must isolate homonymous dependencies, resolved by the driver.
    // ES: T08-D05b. DLL cuyos alias TLS deben aislar dependencias homonimas, resueltas por el driver.
    if (cppRuntimeIsolationResolver_)
    {
        std::unordered_set<std::string> isolated;
        if (!cppRuntimeIsolationResolver_(*this, isolated, loadError))
        {
            return false;
        }
        oopHirModel_->setCppIsolatedDllIdentities(std::move(isolated));
    }
    internal::FunctionProducts localProducts(*this);
    auto* parentProducts = internal::FunctionProducts::pending(*this);
    auto& products = parentProducts ? *parentProducts : localProducts;
    if (!templateCacheRoot_.empty() && incrementalFunctionExperiment())
    {
        products.initialize(templateCacheRoot_);
    }
    internal::FunctionProducts::Binding productBinding(&products);
    if (oopHirModel_->build(*nameLookup_, *memberModel_, *inheritanceModel_, *interfaceModel_, *methodBodyModel_,
                            *constructionModel_, *objectLayoutModel_, loadError, genericConstraintModel_.get(),
                            compilationJobs_, namespaceFunctionModel_.get(), metaprogrammingModel_.get(),
                            &lifetime_->workerPool()))
    {
        // EN: C5-07. The plan of a sysv_abi callback comes from a C typedef of the same pointer type: any one of them
        //     names the same canonical function type, so Clang classifies it once.
        // ES: C5-07. El plan de un callback sysv_abi viene de un typedef C del mismo tipo de puntero: cualquiera nombra
        //     el mismo tipo de funcion canonico, asi que Clang lo clasifica una vez.
        std::unordered_map<std::string, std::shared_ptr<const interop::abi_plan::Plan>> sysvPlans;
        if (!oopHirModel_->attachSysVCallbackPlans(
                [&](std::string_view typeKey)
                {
                    const std::string key(typeKey);
                    if (const auto found = sysvPlans.find(key); found != sysvPlans.end())
                    {
                        return found->second;
                    }
                    std::shared_ptr<const interop::abi_plan::Plan> plan;
                    for (const auto& alias : cppImportedTypeAliases_)
                    {
                        const auto& pointer = alias.declaration.underlyingType;
                        if (!cppFunctionPointerPlanProvider_ || pointer.kind != interop::CppTypeKind::Pointer ||
                            !pointer.element || !pointer.element->function ||
                            pointer.element->function->callingConvention != "sysv_abi")
                        {
                            continue;
                        }
                        if ((plan = cppFunctionPointerPlanProvider_(alias, typeKey)))
                        {
                            break;
                        }
                    }
                    sysvPlans.emplace(key, plan);
                    return plan;
                },
                loadError))
        {
            return false;
        }
        oopHirModel_->ownCppTemporaries(); // X2-05
        // EN: BM1. Any use of a method declared without a definition.
        loadError = undefinedMethodUse(*oopHirModel_, *memberModel_, *interfaceModel_, *nameLookup_, sourceManager_);
        if (!loadError.empty())
        {
            return false;
        }
        if (experimentalCppDiscardedLifetimeLoweringForTests_ || experimentalCppLocalLifetimeAnalysisForTests_)
        {
            using HirNode = ProjectOopHirNode;
            // The source position of a node, before the message, as for a HIR lowering error. / La posicion del
            //     nodo, antes del mensaje, como en un error de bajada a HIR.
            const auto located = [&](const HirNode* at, std::string message)
            {
                if (at == nullptr || at->syntax == nullptr || !at->syntax->range().isValid())
                {
                    return message;
                }
                const auto begin = at->syntax->range().begin();
                const std::string_view path = sourceManager_.getPath(begin);
                if (path.empty())
                {
                    return message;
                }
                const source::SourcePosition position = sourceManager_.getPosition(begin);
                return std::string(path) + ':' + std::to_string(position.line) + ':' + std::to_string(position.column) +
                       ": " + message;
            };
            const auto unwrapFullExpressionCleanup = [](const HirNode* candidate)
            {
                while (candidate != nullptr && candidate->kind == ProjectOopHirNodeKind::FullExpressionCleanup &&
                       candidate->children.size() == 1 && candidate->children[0])
                {
                    candidate = candidate->children[0].get();
                }
                return candidate;
            };
            std::vector<std::pair<const HirNode*, const HirNode*>> pending;
            for (const auto& function : oopHirModel_->functions())
            {
                if (function.body)
                {
                    pending.emplace_back(function.body.get(), nullptr);
                }
            }
            while (!pending.empty())
            {
                const auto [node, parent] = pending.back();
                pending.pop_back();
                const HirNode* childParent = node->kind == ProjectOopHirNodeKind::FullExpressionCleanup ? parent : node;
                for (const auto& child : node->children)
                {
                    if (child)
                    {
                        pending.emplace_back(child.get(), childParent);
                    }
                }
                const auto valueOrdinal =
                    node->typeKey.starts_with("type:")
                        ? nameLookup_->typeOrdinalForIdentity(std::string_view(node->typeKey).substr(5))
                        : std::nullopt;
                const auto* importedValue = valueOrdinal ? nameLookup_->cppImportedType(*valueOrdinal) : nullptr;
                // EN: CO1. Only a C++ record has constructors, copies and a destructor whose lifetime these checks
                //     govern. A C struct or union is plain storage (`new S()` is its zero value, T19-002), and a C or
                //     C++ enum is a scalar, so neither takes the C++ construction and cleanup rules.
                // CO2: a record whose origin is unknown (the references disagree) keeps the C++ rules, conservatively.
                const bool cppValue = importedValue && cppLifetimeOrigin(importedValue->origin);
                const bool guardedCppValue = cppValue && !nameLookup_->cppTrivialValueEligible(*valueOrdinal);
                // EN: Item 10.1. A local of a C++ type whose default constructor is not trivial
                //     (`ImVec2() : x(0), y(0) {}`) cannot be default-initialized as bytes: it is constructed
                //     explicitly (`V v = new V();`) or initialized from a value.
                // ES: Item 10.1. Un local de un tipo C++ cuyo constructor por defecto no es trivial no se puede
                //     inicializar por defecto como bytes: se construye explicitamente o se inicializa con un valor.
                if (cppValue && !guardedCppValue && importedValue->cppValueTraits &&
                    !importedValue->cppValueTraits->trivialDefaultConstructor &&
                    node->kind == ProjectOopHirNodeKind::LocalDeclaration && !node->referenceLocal &&
                    (node->children.empty() || !node->children[0] ||
                     node->children[0]->kind == ProjectOopHirNodeKind::DefaultValue))
                {
                    loadError = "C++ type '" + importedValue->identity.fullyQualifiedName() +
                                "' has a non-trivial "
                                "default constructor; initialize the local with 'new " +
                                importedValue->identity.fullyQualifiedName() + "()' or with a value";
                    return false;
                }
                if (experimentalCppLocalLifetimeAnalysisForTests_ && guardedCppValue &&
                    node->kind == ProjectOopHirNodeKind::LocalDeclaration && !node->referenceLocal)
                {
                    const HirNode* init =
                        node->children.size() == 1 ? unwrapFullExpressionCleanup(node->children[0].get()) : nullptr;
                    // X2-05: or the call of a NativeSharp function that constructs it there. / O la llamada de una
                    //     funcion NativeSharp que lo construye alli.
                    // X2-05: also an instance method or a property getter. / Tambien un metodo de instancia o un
                    // getter.
                    const bool constructedCall = init != nullptr &&
                                                 (init->kind == ProjectOopHirNodeKind::StaticCall ||
                                                  init->kind == ProjectOopHirNodeKind::InstanceCall) &&
                                                 init->typeKey == node->typeKey && !init->referenceResult;
                    // CL1: a local without an initializer has no construction to bind its cleanup to; as in
                    //     item 10.1, it is constructed explicitly or initialized from a value.
                    // CL1: un local sin inicializador no tiene una construccion a la cual ligar su limpieza; como en
                    //     el item 10.1, se construye explicitamente o se inicializa con un valor.
                    // SL2: a static local too: its first use constructs it.
                    if (init == nullptr || init->kind == ProjectOopHirNodeKind::DefaultValue)
                    {
                        const std::string typeName = importedValue->identity.fullyQualifiedName();
                        loadError = located(node, "C++ type '" + typeName +
                                                      "' has a non-trivial copy or "
                                                      "destruction; initialize the local with 'new " +
                                                      typeName + "()' or with a value");
                        return false;
                    }
                    // EN: SL2. A static local is constructed in place in its module storage the first time its
                    //     declaration is reached, under the static-local initialization guard, and destroyed at
                    //     normal termination through the exit handler registered once its construction completes
                    //     (SL1). It has no lexical cleanup region; an automatic local needs one.
                    const bool directConstruction =
                        init != nullptr &&
                        (constructedCall || ((init->kind == ProjectOopHirNodeKind::ValueConstruction ||
                                              init->kind == ProjectOopHirNodeKind::BlockExpression) &&
                                             init->targetTypeOrdinal == valueOrdinal));
                    const bool staticConstruction =
                        node->staticLocal && node->localOrdinal && node->automaticDestruction && directConstruction;
                    const bool automaticConstruction = !node->staticLocal && node->localOrdinal &&
                                                       ((node->cleanupRegionOrdinal && node->automaticDestruction) ||
                                                        node->stringValue == "$cpp_braced_init") &&
                                                       directConstruction;
                    if (node->staticLocal && !staticConstruction)
                    {
                        loadError = located(node, "a static C++ local requires direct construction: initialize it "
                                                  "with 'new " +
                                                      importedValue->identity.fullyQualifiedName() +
                                                      "(...)' or with a call that "
                                                      "constructs it");
                        return false;
                    }
                    if (!node->staticLocal && !automaticConstruction)
                    {
                        loadError =
                            located(node, "experimental C++ local requires direct automatic construction and cleanup");
                        return false;
                    }
                }
                else if (experimentalCppLocalLifetimeAnalysisForTests_ && guardedCppValue &&
                         node->kind != ProjectOopHirNodeKind::ValueConstruction &&
                         node->kind != ProjectOopHirNodeKind::BlockExpression &&
                         !(node->kind == ProjectOopHirNodeKind::LocalValue &&
                           node->stringValue == "$cpp_braced_init") &&
                         node->kind != ProjectOopHirNodeKind::LocalAddress &&
                         // X2-06: the address of a C++ field. / La direccion de un campo C++.
                         node->kind != ProjectOopHirNodeKind::FieldAddress &&
                         // EN: T9. The address of an element (`p[i]` of a `T*`, an element of a C array field or of a
                         //     NativeSharp array), of a parameter, of a static field or of a namespace state identifies
                         //     the object in place, as a local's or a field's address does: reading a member through it
                         //     (`p[i].m`) neither copies nor transfers the object. A read of the whole object is the
                         //     PointerLoad (or value node) above the address, typed as the record, and stays rejected.
                         node->kind != ProjectOopHirNodeKind::RawElementAddress &&
                         node->kind != ProjectOopHirNodeKind::ArrayElementAddress &&
                         node->kind != ProjectOopHirNodeKind::RangeArrayElementAddress &&
                         node->kind != ProjectOopHirNodeKind::ParameterAddress &&
                         node->kind != ProjectOopHirNodeKind::StaticFieldAddress &&
                         node->kind != ProjectOopHirNodeKind::NamespaceStateAddress &&
                         // X2-05: a FullExpressionCleanup wrapping an in-place C++ construction (e.g. when a
                         // subexpression
                         //     materializes a C++ temporary destroyed after constructing the local/return/field).
                         !(node->kind == ProjectOopHirNodeKind::FullExpressionCleanup &&
                           [&]()
                           {
                               const HirNode* inner = unwrapFullExpressionCleanup(node);
                               if (inner == nullptr || inner == node || parent == nullptr)
                               {
                                   return false;
                               }
                               const bool isConstructed = inner->kind == ProjectOopHirNodeKind::ValueConstruction ||
                                                          inner->kind == ProjectOopHirNodeKind::BlockExpression ||
                                                          ((inner->kind == ProjectOopHirNodeKind::StaticCall ||
                                                            inner->kind == ProjectOopHirNodeKind::InstanceCall) &&
                                                           !inner->referenceResult);
                               if (!isConstructed)
                               {
                                   return false;
                               }
                               if (parent->kind == ProjectOopHirNodeKind::LocalDeclaration && !parent->referenceLocal)
                               {
                                   return true;
                               }
                               if (parent->kind == ProjectOopHirNodeKind::Return)
                               {
                                   return true;
                               }
                               return parent->kind == ProjectOopHirNodeKind::Assignment &&
                                      parent->children.size() == 2 && parent->children[0] &&
                                      (parent->children[0]->kind == ProjectOopHirNodeKind::FieldAddress ||
                                       parent->children[0]->kind == ProjectOopHirNodeKind::NamespaceStateAddress) &&
                                      parent->children[1].get() == node;
                           }()) &&
                         // X2-05: the hidden owner of a receiver temporary, built in place. / El dueno oculto de un
                         //     temporal receptor, construido en su lugar.
                         // X2-05: a NativeSharp function's constructed result, into a local or returned again. / El
                         //     resultado construido de una funcion NativeSharp, en un local o devuelto de nuevo.
                         !((node->kind == ProjectOopHirNodeKind::StaticCall ||
                            node->kind == ProjectOopHirNodeKind::InstanceCall) &&
                           parent &&
                           ((parent->kind == ProjectOopHirNodeKind::LocalDeclaration && !parent->referenceLocal) ||
                            parent->kind == ProjectOopHirNodeKind::Return ||
                            (parent->kind == ProjectOopHirNodeKind::Assignment && parent->children.size() == 2 &&
                             parent->children[0] &&
                             (parent->children[0]->kind == ProjectOopHirNodeKind::FieldAddress ||
                              parent->children[0]->kind == ProjectOopHirNodeKind::NamespaceStateAddress)) ||
                            (parent->kind == ProjectOopHirNodeKind::OwnedTemporaryBorrow && parent->referenceResult &&
                             parent->automaticDestruction))) &&
                         // X2-06: the assignment of a field initializer that builds a C++ field. / La asignacion de un
                         //     inicializador que construye un campo C++.
                         // T18: the dynamic initializer of a namespace state constructs the C++ value in the state's
                         //     storage, as a field initializer constructs a C++ field.
                         !(node->kind == ProjectOopHirNodeKind::Assignment && node->children.size() == 2 &&
                           node->children[0] &&
                           (node->children[0]->kind == ProjectOopHirNodeKind::FieldAddress ||
                            node->children[0]->kind == ProjectOopHirNodeKind::NamespaceStateAddress) &&
                           [&]()
                           {
                               const HirNode* rhs = unwrapFullExpressionCleanup(node->children[1].get());
                               return rhs != nullptr && (rhs->kind == ProjectOopHirNodeKind::ValueConstruction ||
                                                         rhs->kind == ProjectOopHirNodeKind::BlockExpression ||
                                                         ((rhs->kind == ProjectOopHirNodeKind::StaticCall ||
                                                           rhs->kind == ProjectOopHirNodeKind::InstanceCall) &&
                                                          !rhs->referenceResult));
                           }()) &&
                         !(node->kind == ProjectOopHirNodeKind::OwnedTemporaryBorrow && node->referenceResult &&
                           (node->automaticDestruction || node->cppCalleeDestroyed) && node->localOrdinal &&
                           node->cleanupRegionOrdinal && node->children.size() == 1 && node->children[0] &&
                           (node->children[0]->kind == ProjectOopHirNodeKind::ValueConstruction ||
                            node->children[0]->kind == ProjectOopHirNodeKind::BlockExpression ||
                            node->children[0]->kind == ProjectOopHirNodeKind::StaticCall ||
                            node->children[0]->kind == ProjectOopHirNodeKind::InstanceCall)) &&
                         // X2-08: a call whose result is an address (`T& operator+=`, `T& operator++`) does not copy
                         //     the object; using it as a value adds a PointerLoad, which is checked. / Una llamada
                         //     cuyo resultado es una direccion no copia el objeto; usarla como valor agrega
                         //     PointerLoad.
                         node->kind != ProjectOopHirNodeKind::OwnedParameterCleanup && !node->referenceResult &&
                         !(node->kind == ProjectOopHirNodeKind::LocalDeclaration && node->referenceLocal))
                {
                    if ((node->kind == ProjectOopHirNodeKind::MoveValue ||
                         node->kind == ProjectOopHirNodeKind::MoveArrayElement ||
                         node->kind == ProjectOopHirNodeKind::MoveOwnedField) &&
                        importedValue->cppValueOperations && importedValue->cppValueOperations->constructFromRvalue)
                    {
                        const auto& selection = *importedValue->cppValueOperations->constructFromRvalue;
                        if (selection.isDeleted == true ||
                            (selection.access && *selection.access != interop::CppAccess::Public))
                        {
                            loadError = located(
                                node, "C++ move selects " +
                                          std::string(selection.isDeleted == true ? "a deleted" : "an inaccessible") +
                                          " constructor for '" + importedValue->identity.fullyQualifiedName() + "'");
                            return false;
                        }
                    }
                    loadError =
                        located(node, std::string("experimental C++ local cannot copy or transfer a C++ value (") +
                                          projectOopHirNodeKindName(node->kind) + " of '" + node->typeKey + "' under " +
                                          (parent ? projectOopHirNodeKindName(parent->kind) : "the body") + ")");
                    return false;
                }
                const bool construction = node->kind == ProjectOopHirNodeKind::ValueConstruction ||
                                          node->kind == ProjectOopHirNodeKind::ObjectConstruction ||
                                          node->kind == ProjectOopHirNodeKind::PlacementConstruction;
                if (!construction || !node->targetTypeOrdinal ||
                    !nameLookup_->cppImportedType(*node->targetTypeOrdinal))
                {
                    continue;
                }
                // CO1: only the construction of a C++ record has a constructor and a destructor to bind.
                if (!cppLifetimeOrigin(nameLookup_->cppImportedType(*node->targetTypeOrdinal)->origin))
                {
                    continue;
                }
                // X1-05: a trivial C++ record materialized as a temporary needs no destructor; its bytes are its value.
                //     / Un record C++ trivial materializado como temporal no necesita destructor.
                // EN: The same holds for any other position (a call argument, `: this(new glm.vec3(...))`): a trivial
                //     record is passed, copied and stored as bytes (Item 10.1), so the temporary needs no lifetime.
                // ES: Igual en cualquier otra posicion (argumento de llamada, `: this(new glm.vec3(...))`): un record
                //     trivial se pasa, copia y guarda como bytes (Item 10.1), asi que el temporal no necesita vida.
                if (nameLookup_->cppTrivialValueEligible(*node->targetTypeOrdinal))
                {
                    continue;
                }
                const bool discarded = experimentalCppDiscardedLifetimeLoweringForTests_ && parent &&
                                       parent->kind == ProjectOopHirNodeKind::ExpressionStatement &&
                                       parent->children.size() == 1;
                // X2-05: `return construction;` builds the result in the caller's storage. / Construye el resultado en
                //     el almacenamiento del llamador.
                const bool returned = experimentalCppLocalLifetimeAnalysisForTests_ && parent &&
                                      parent->kind == ProjectOopHirNodeKind::Return && parent->children.size() == 1 &&
                                      unwrapFullExpressionCleanup(parent->children[0].get()) == node;
                // X2-06: a field initializer builds a C++ field in place. / Un inicializador de campo construye un
                //     campo C++ en su lugar.
                const bool fieldInitializer = parent && parent->kind == ProjectOopHirNodeKind::Assignment &&
                                              parent->children.size() == 2 && parent->children[0] &&
                                              parent->children[0]->kind == ProjectOopHirNodeKind::FieldAddress &&
                                              unwrapFullExpressionCleanup(parent->children[1].get()) == node;
                // T18: the dynamic initializer of a namespace state builds its C++ value in the state's storage, as a
                //     field initializer builds a C++ field (its destruction at process exit is not implemented yet).
                const bool stateInitializer =
                    parent && parent->kind == ProjectOopHirNodeKind::Assignment && parent->children.size() == 2 &&
                    parent->children[0] && parent->children[0]->kind == ProjectOopHirNodeKind::NamespaceStateAddress &&
                    unwrapFullExpressionCleanup(parent->children[1].get()) == node;
                if (fieldInitializer || stateInitializer)
                {
                    continue;
                }
                const bool local =
                    returned ||
                    (experimentalCppLocalLifetimeAnalysisForTests_ && parent &&
                     ((parent->kind == ProjectOopHirNodeKind::LocalDeclaration && !parent->referenceLocal &&
                       !parent->staticLocal) ||
                      (parent->kind == ProjectOopHirNodeKind::OwnedTemporaryBorrow && parent->referenceResult)) &&
                     parent->children.size() == 1 && unwrapFullExpressionCleanup(parent->children[0].get()) == node &&
                     parent->typeKey == node->typeKey && parent->localOrdinal &&
                     ((parent->cleanupRegionOrdinal && (parent->automaticDestruction || parent->cppCalleeDestroyed)) ||
                      (parent->kind == ProjectOopHirNodeKind::LocalDeclaration &&
                       parent->stringValue == "$cpp_braced_init")));
                if (node->kind != ProjectOopHirNodeKind::ValueConstruction || (!discarded && !local) ||
                    !node->memberOrdinal || *node->memberOrdinal >= memberModel_->members().size())
                {
                    loadError = located(
                        node,
                        std::string("experimental C++ lifetime requires direct local or discarded construction (") +
                            "under " + (parent ? projectOopHirNodeKindName(parent->kind) : "the body") + ")");
                    return false;
                }
                const auto& constructor = memberModel_->members()[*node->memberOrdinal];
                const auto destructors = memberModel_->findMembers(*node->targetTypeOrdinal, ".dtor");
                // EN: T11-006. The member model admitted only scalars, pointers, enums and trivial records by
                //     value and ref/in references; a by-value C++ argument here must still be trivial.
                // ES: T11-006. El modelo de miembros solo admitio escalares, punteros, enums y records triviales
                //     por valor y referencias ref/in; un argumento C++ por valor aqui debe seguir siendo trivial.
                const bool scalarArguments =
                    constructor.parameters.size() == node->argumentCount &&
                    std::all_of(constructor.parameters.begin(), constructor.parameters.end(),
                                [&](const auto& parameter)
                                {
                                    if (parameter.passKind == ParameterPassKind::Ref ||
                                        parameter.passKind == ParameterPassKind::In)
                                    {
                                        return parameter.typeKey.ends_with('*');
                                    }
                                    if (parameter.passKind != ParameterPassKind::Value)
                                    {
                                        return false;
                                    }
                                    std::string_view type = parameter.typeKey;
                                    if (type.ends_with('*') || type.starts_with("builtin:"))
                                    {
                                        return type != "builtin:void";
                                    }
                                    // L-034, L-053: a C function pointer is a scalar. / Un puntero a funcion C es un
                                    // escalar.
                                    if (type.starts_with("fn:ptr:"))
                                    {
                                        return true;
                                    }
                                    const auto ordinal = type.starts_with("type:")
                                                             ? nameLookup_->typeOrdinalForIdentity(type.substr(5))
                                                             : std::nullopt;
                                    const auto* value = ordinal ? nameLookup_->cppImportedType(*ordinal) : nullptr;
                                    // X4-05: a NativeSharp struct mirrored for a C++ class template is bytes too. / Un
                                    // struct
                                    //     NativeSharp reflejado para una plantilla de clase C++ tambien son bytes.
                                    if (!value && type.starts_with("type:") &&
                                        nameLookup_->isCppNativeMirrorType(type.substr(5)))
                                    {
                                        return true;
                                    }
                                    return value && (value->origin == CppImportedTypeOrigin::CppEnum ||
                                                     value->origin == CppImportedTypeOrigin::CEnum ||
                                                     nameLookup_->cppTrivialValueEligible(*ordinal));
                                });
                if (!constructor.isCppExternal || constructor.kind != ClassMemberKind::Constructor ||
                    !scalarArguments || destructors.size() != 1 || destructors[0] >= memberModel_->members().size() ||
                    !memberModel_->members()[destructors[0]].isCppExternal ||
                    memberModel_->members()[destructors[0]].kind != ClassMemberKind::Destructor)
                {
                    loadError = "experimental C++ lifetime requires a supported constructor and unique destructor";
                    return false;
                }
                // T11-007: a local is destroyed where it ends, so its destructor must be accessible there.
                if (local && memberModel_->members()[destructors[0]].accessibility != ClassMemberAccessibility::Public)
                {
                    loadError = "C++ local requires an accessible destructor";
                    return false;
                }
                // EN: T18-011. A constructor may throw: the local is built in place and its drop flag is set only
                //     after the constructor returns, so an exception leaves it unconstructed and its cleanup skips
                //     the destructor, as in C++. Its destructor must not throw.
                // ES: T18-011. Un constructor puede lanzar: el local se construye en su lugar y su indicador de
                //     destruccion se activa solo cuando el constructor vuelve, asi que una excepcion lo deja sin
                //     construir y su limpieza omite el destructor, como en C++. Su destructor no debe lanzar.
                if (local && cppNoexceptLocalLifetimeOnly_ &&
                    !memberModel_->members()[destructors[0]].cppLifetimeNonThrowing)
                {
                    loadError = "C++ local lifetime currently requires a non-throwing destructor";
                    return false;
                }
            }
        }
        if (!parentProducts)
        {
            products.publish(reportSink_);
        }
        return true;
    }

    // EL SITIO DONDE FALLO, delante del mensaje. Es la otra mitad del envoltorio de
    // `lowerExpression` (doc 112 §A.4): aquel apunta el rango del nodo MAS INTERNO que no se pudo
    // bajar, y hasta hoy NADIE LO CONSUMIA -- se guardaba y se tiraba.
    //
    // POR QUE AQUI Y NO EN EL MODELO. `ProjectOopHirModel` no tiene `SourceManager` y no le hace
    // falta para recordar un rango: recordar es barato, traducir necesita los ficheros. Esta
    // clase ya tiene los dos. Enhebrar el `SourceManager` hasta el modelo habria sido pasarlo por
    // seis constructores para hacer aqui mismo lo que ya se puede hacer.
    //
    // El formato es `fichero:linea:columna: mensaje`, el de siempre en compiladores de C, para que
    // un editor pueda saltar al sitio.
    const SourceRange range = oopHirModel_->lastErrorRange();
    if (range.isValid() && !loadError.empty())
    {
        const source::SourcePosition position = sourceManager_.getPosition(range.begin());
        const std::string_view path = sourceManager_.getPath(range.begin());
        if (!path.empty())
        {
            loadError = std::string(path) + ':' + std::to_string(position.line) + ':' +
                        std::to_string(position.column) + ": " + loadError;
        }
    }
    return false;
}

bool ProjectCompilation::compileProjectOopMir(const std::filesystem::path& projectFile, std::string& loadError)
{
    internal::FunctionProducts products(*this);
    internal::FunctionProducts::Binding binding(&products);
    if (!compileProjectOopHir(projectFile, loadError))
    {
        return false;
    }
    if (cancellationRequested(loadError, "oop-mir"))
    {
        return false;
    }

    const ProjectPhaseTimer timing(phaseTimingSink_, progressSink_, startedPhase_, "oop-mir");
    oopMirModel_ = std::make_unique<ProjectOopMirModel>(lifetime_->indexes());
    // EN: The old global MIR cache stays disconnected. Its compilation identity embeds the
    //     complete textual HIR dump plus six semantic-model dumps, so every edit invalidates every
    //     slot, while each build still pays those dumps, one SHA-256 per callable, one lookup per
    //     callable and, on a miss, two write-through file publications per callable. Unchanged
    //     inputs are already served by the compilation bundle cache before the frontend runs.
    // ES: La caché MIR global anterior sigue desconectada. Su identidad de compilación incluye
    //     el volcado textual completo del HIR y seis volcados de modelos semánticos, de modo que
    //     cualquier edición invalida todas las entradas, mientras cada compilación paga esos
    //     volcados, un SHA-256 por callable, una consulta por callable y, en un miss, dos
    //     publicaciones de archivo write-through por callable. Las entradas sin cambios ya las
    //     atiende la caché de bundles de compilación antes de ejecutar el frontend.
    if (projectGraph_.has_value() && projectGraph_->rootProject() != nullptr)
    {
        oopMirModel_->setPanicProfile(projectGraph_->rootProject()->panicProfile());
        oopMirModel_->setPanicHandler(std::string(projectGraph_->rootProject()->panicHandler()));
    }
    if (!oopMirModel_->build(*nameLookup_, *memberModel_, *objectLayoutModel_, *virtualDispatchModel_, *interfaceModel_,
                             *destructionModel_, *oopHirModel_, *namespaceFunctionModel_, loadError, compilationJobs_,
                             &lifetime_->workerPool()))
    {
        return false;
    }
    if (!enterStage(CompilationStage::Mir, loadError))
    {
        return false;
    }
    if (!enterStage(CompilationStage::Monomorphization, loadError))
    {
        return false;
    }
    products.publish(reportSink_);
    return true;
}

bool ProjectCompilation::isSyntaxCompilationFresh(std::string& loadError) const
{
    if (units_.empty() && genericModel_ == nullptr && nameLookup_ == nullptr && memberModel_ == nullptr &&
        inheritanceModel_ == nullptr && interfaceModel_ == nullptr && methodBodyModel_ == nullptr &&
        virtualDispatchModel_ == nullptr && destructionModel_ == nullptr && constructionModel_ == nullptr &&
        objectLayoutModel_ == nullptr && metaprogrammingModel_ == nullptr && oopHirModel_ == nullptr &&
        oopMirModel_ == nullptr)
    {
        return true;
    }
    loadError = "ProjectCompilation instances are single-use";
    return false;
}

bool ProjectCompilation::ensureProjectGraph(const std::filesystem::path& projectFile, std::string& loadError)
{
    if (projectGraph_.has_value())
    {
        return true;
    }
    compilation::ProjectGraphLoader loader(compilationJobs_, {}, projectLoadOptions_);
    std::optional<compilation::ProjectGraph> graph;
    {
        const ProjectPhaseTimer timing(phaseTimingSink_, progressSink_, startedPhase_, "project-graph");
        graph = loader.load(projectFile, loadError);
    }
    if (!graph.has_value())
    {
        return false;
    }
    projectGraph_ = std::move(*graph);
    return true;
}

bool ProjectCompilation::addPrecompiledProjects(std::string& loadError)
{
    std::vector<compilation::PrecompiledProjectDescriptor> descriptors;
    descriptors.reserve(precompiledModules_.size());
    const auto pathKey = [](const std::filesystem::path& path)
    {
        auto key = utf8Path(std::filesystem::absolute(path).lexically_normal());
        std::transform(key.begin(), key.end(), key.begin(),
                       [](unsigned char value)
                       {
                           return static_cast<char>(std::tolower(value));
                       });
        return key;
    };
    for (const PrecompiledSyntaxModule& module : precompiledModules_)
    {
        // EN: The modules named by the external type keys ("type:<module>::..."). When the graph provides one as a
        //     source project (for example NativeSharp.Core referenced by source), the synthetic project of this
        //     metadata sees it, so a published template that imports one of its namespaces still binds. The owner
        //     project is left out: it already sees this metadata.
        // ES: Los modulos que nombran las claves de tipo externas ("type:<modulo>::..."). Si el grafo aporta uno
        //     como proyecto fuente (por ejemplo NativeSharp.Core referenciado por fuente), el proyecto sintetico de
        //     estos metadatos lo ve, de modo que una plantilla publicada que importa uno de sus namespaces sigue
        //     enlazando. Se excluye el proyecto propietario: ya ve estos metadatos.
        std::set<std::string, std::less<>> namedModules;
        for (const std::string& typeKey : module.externalTypeKeys)
        {
            for (std::size_t start = typeKey.find("type:"); start != std::string::npos;
                 start = typeKey.find("type:", start + 5U))
            {
                const std::size_t separator = typeKey.find("::", start + 5U);
                if (separator == std::string::npos)
                {
                    break;
                }
                const std::string_view name(typeKey.data() + start + 5U, separator - start - 5U);
                if (!name.empty() && name.find_first_of("<>,() :") == std::string_view::npos)
                {
                    namedModules.emplace(name);
                }
            }
        }
        std::vector<std::filesystem::path> sourceDependencies;
        for (const compilation::Project& project : projectGraph_->projects())
        {
            if (project.moduleName() == module.moduleName || !namedModules.contains(project.moduleName()) ||
                pathKey(project.projectFile()) == pathKey(module.ownerProjectFile))
            {
                continue;
            }
            sourceDependencies.push_back(project.projectFile());
        }
        descriptors.push_back(
            {module.ownerProjectFile, module.metadataPath, module.moduleName, std::move(sourceDependencies)});
    }
    return projectGraph_->addPrecompiledProjects(descriptors, loadError);
}

std::vector<ProjectSyntaxSourceRead> ProjectCompilation::collectSyntaxSourceReads() const
{
    std::vector<ProjectSyntaxSourceRead> sourceReads;
    for (std::size_t projectOrdinal = 0; projectOrdinal < projectGraph_->projects().size(); ++projectOrdinal)
    {
        const compilation::Project& project = projectGraph_->projects()[projectOrdinal];
        for (const compilation::ProjectSource& source : project.sourceSet().sources())
        {
            sourceReads.push_back({projectOrdinal,
                                   source.ordinal,
                                   project.moduleName(),
                                   source.absolutePath,
                                   std::nullopt,
                                   std::nullopt,
                                   {}});
        }
    }
    return sourceReads;
}

bool ProjectCompilation::readSyntaxSources(std::vector<ProjectSyntaxSourceRead>& sourceReads,
                                           driver::CompilationWorkerPool& syntaxWorkers, std::string& loadError)
{
    const ProjectPhaseTimer timing(phaseTimingSink_, progressSink_, startedPhase_, "syntax-read");
    std::atomic_size_t completed = 0;
    for (std::size_t index = 0; index < sourceReads.size(); ++index)
    {
        syntaxWorkers.submit(
            [&, index](std::size_t)
            {
                if (sourceBufferProvider_)
                {
                    sourceReads[index].buffer = sourceBufferProvider_(sourceReads[index].path);
                }
                if (!sourceReads[index].buffer.has_value())
                {
                    sourceReads[index].buffer =
                        source::SourceManager::readFileBuffer(sourceReads[index].path, sourceReads[index].error);
                }
                if (sourceReads[index].buffer.has_value())
                {
                    sourceReads[index].requiresComptime = sourceMayRequireComptime(*sourceReads[index].buffer);
                }
                reportSourceProgress(progressSink_, "syntax-read", sourceReads[index].path,
                                     completed.fetch_add(1, std::memory_order_relaxed) + 1U, sourceReads.size());
            });
    }
    if (!waitForSyntaxWorkers(syntaxWorkers, "source reading", loadError))
    {
        return false;
    }
    for (const ProjectSyntaxSourceRead& read : sourceReads)
    {
        if (!read.buffer.has_value())
        {
            loadError = read.error;
            return false;
        }
    }
    return true;
}

void ProjectCompilation::appendComptimeRecord(const ProjectSyntaxSourceRead& read,
                                              const std::filesystem::path& relativePath)
{
    comptimeRecords_.push_back({read.projectOrdinal, read.sourceOrdinal, read.moduleName, utf8Path(relativePath),
                                read.comptime->evaluations.size(), read.comptime->executedSteps,
                                read.comptime->cacheHits, read.comptime->cacheMisses,
                                read.comptime->reproducibilityDigest, read.comptime->dependencies,
                                read.comptime->attributes, read.comptime->macroExpansions,
                                read.comptime->authoredDiagnostics, read.comptime->declaredCapabilities});
}

void ProjectCompilation::reportComptimeDiagnostics(const ProjectSyntaxSourceRead& read, FileId fileId)
{
    for (const ComptimeAuthoredDiagnostic& diagnostic : read.comptime->authoredDiagnostics)
    {
        const auto severity =
            diagnostic.severity == ComptimeDiagnosticSeverity::Error     ? diagnostics::DiagnosticSeverity::Error
            : diagnostic.severity == ComptimeDiagnosticSeverity::Warning ? diagnostics::DiagnosticSeverity::Warning
                                                                         : diagnostics::DiagnosticSeverity::Note;
        diagnostics_.reportStructured(
            diagnostics::DiagnosticId::ExpectedDeclaration, severity,
            SourceRange(SourceLocation(fileId, static_cast<std::uint32_t>(diagnostic.offset)),
                        SourceLocation(fileId, static_cast<std::uint32_t>(diagnostic.offset + diagnostic.length))),
            "[" + diagnostic.code + "] " + diagnostic.message, {}, diagnostic.notes);
    }
}

bool ProjectCompilation::materializeComptimeSource(ProjectSyntaxSourceRead& read, std::string& loadError)
{
    if (!read.comptime.has_value() || !read.comptime->success)
    {
        loadError = utf8Path(read.path) + ": " +
                    (read.comptime.has_value() ? read.comptime->error : "comptime produced no result");
        return false;
    }
    const compilation::Project& owner = projectGraph_->projects()[read.projectOrdinal];
    std::error_code relativeError;
    std::filesystem::path relativePath =
        std::filesystem::relative(read.path, owner.projectFile().parent_path(), relativeError);
    if (relativeError)
    {
        relativePath = read.path.filename();
    }
    appendComptimeRecord(read, relativePath);
    std::string source = read.requiresComptime ? std::move(read.comptime->source) : std::move(*read.buffer);
    const FileId fileId = sourceManager_.addBuffer(read.path, std::move(source));
    reportComptimeDiagnostics(read, fileId);
    units_.push_back(std::make_unique<ProjectSyntaxUnit>(
        read.projectOrdinal, read.sourceOrdinal, std::move(read.moduleName), fileId, false, SyntaxUnitOrigin::Source));
    return true;
}

bool ProjectCompilation::executeSyntaxComptime(std::vector<ProjectSyntaxSourceRead>& sourceReads,
                                               driver::CompilationWorkerPool& syntaxWorkers, std::string& loadError)
{
    const ProjectPhaseTimer timing(phaseTimingSink_, progressSink_, startedPhase_, "syntax-comptime");
    std::shared_ptr<ComptimeCache> comptimeCache;
    for (const ProjectSyntaxSourceRead& read : sourceReads)
    {
        if (!read.requiresComptime)
        {
            continue;
        }
        comptimeCache = std::make_shared<ComptimeCache>();
        break;
    }
    std::atomic_size_t completed = 0;
    for (std::size_t index = 0; index < sourceReads.size(); ++index)
    {
        syntaxWorkers.submit(
            [&, index](std::size_t)
            {
                if (sourceReads[index].requiresComptime)
                {
                    sourceReads[index].comptime =
                        ComptimeEngine({}, comptimeCache,
                                       ComptimeExecutionContext{sourceReads[index].path.parent_path(), true, {}})
                            .execute(*sourceReads[index].buffer);
                }
                else
                {
                    sourceReads[index].comptime = makePassthroughComptimeResult(*sourceReads[index].buffer);
                }
                reportSourceProgress(progressSink_, "syntax-comptime", sourceReads[index].path,
                                     completed.fetch_add(1, std::memory_order_relaxed) + 1U, sourceReads.size());
            });
    }
    if (!waitForSyntaxWorkers(syntaxWorkers, "comptime", loadError))
    {
        return false;
    }
    for (ProjectSyntaxSourceRead& read : sourceReads)
    {
        if (!materializeComptimeSource(read, loadError))
        {
            return false;
        }
    }
    return true;
}

std::optional<std::size_t>
ProjectCompilation::precompiledProjectOrdinal(const std::filesystem::path& canonicalMetadataPath) const
{
    const auto found = precompiledProjectOrdinals_.find(canonicalMetadataPath);
    if constexpr (internal::kIndexShadowCheckEnabled)
    {
        std::optional<std::size_t> scanned;
        for (std::size_t ordinal = 0; !scanned && ordinal < projectGraph_->projects().size(); ++ordinal)
        {
            std::error_code projectError;
            const std::filesystem::path canonicalProject =
                std::filesystem::weakly_canonical(projectGraph_->projects()[ordinal].projectFile(), projectError);
            if (!projectError && canonicalProject == canonicalMetadataPath)
            {
                scanned = ordinal;
            }
        }
        const std::optional<std::size_t> indexed = found == precompiledProjectOrdinals_.end()
                                                       ? std::optional<std::size_t>()
                                                       : std::optional<std::size_t>(found->second);
        if (scanned != indexed)
        {
            internal::reportIndexShadowMismatch("ProjectCompilation::precompiledProjectOrdinal",
                                                utf8Path(canonicalMetadataPath));
        }
    }
    if (found == precompiledProjectOrdinals_.end())
    {
        return std::nullopt;
    }
    return found->second;
}

bool ProjectCompilation::materializePrecompiledTemplateUnit(const PrecompiledSyntaxModule& module,
                                                            std::size_t projectOrdinal, std::string& loadError)
{
    if (module.templateSourceText.empty())
    {
        return true;
    }
    if (isPrecompiledTemplateFrame(module.templateSourceText))
    {
        std::vector<std::string> sources;
        if (!decodePrecompiledTemplateSources(module.templateSourceText, sources, loadError))
        {
            return false;
        }
        for (std::size_t index = 0; index < sources.size(); ++index)
        {
            const std::string suffix = ".public-template-" + std::to_string(index) + ".ns";
            if (!materializePrecompiledUnit(module, projectOrdinal, index + 1U, suffix, sources[index], {}, false,
                                            "templates", loadError))
            {
                return false;
            }
        }
        return true;
    }
    return materializePrecompiledUnit(module, projectOrdinal, 1U, ".public-templates.ns", module.templateSourceText,
                                      module.publicTemplateSyntaxProduct, false, "templates", loadError);
}

bool ProjectCompilation::materializePrecompiledUnit(const PrecompiledSyntaxModule& module, std::size_t projectOrdinal,
                                                    std::size_t sourceOrdinal, std::string_view displaySuffix,
                                                    const std::string& sourceText,
                                                    std::string_view publishedSyntaxProduct, bool isPrecompiled,
                                                    std::string_view productName, std::string& loadError)
{
    std::filesystem::path displayPath = module.metadataPath;
    displayPath += displaySuffix;
    const FileId fileId = sourceManager_.addBuffer(displayPath, sourceText);
    const source::SourceFile* sourceFile = sourceManager_.getFile(fileId);
    if (sourceFile == nullptr)
    {
        loadError = "internal error: generated precompiled " + std::string(productName) + " have no SourceFile slot";
        return false;
    }
    units_.push_back(std::make_unique<ProjectSyntaxUnit>(projectOrdinal, sourceOrdinal, module.moduleName, fileId,
                                                         isPrecompiled, SyntaxUnitOrigin::PrecompiledMetadata));
    precompiledSyntaxCacheKeysByUnit_.resize(units_.size());
    precompiledSyntaxCacheHitsByUnit_.resize(units_.size());
    std::string& syntaxCacheKey = precompiledSyntaxCacheKeysByUnit_.back();
    // T10-05: pure NativeSharp precompiled modules (e.g. NativeSharp.Core) have no C/C++ catalog of
    // their own and always emit C++ range candidates, so their published syntax & syntax cache remain
    // safe to restore even when live C/C++ providers are active on consuming projects.
    const bool pureNativeModule = module.cppCTypeCatalog.empty() && experimentalCppImportedTypes_.empty();
    if (pureNativeModule || (!experimentalCppLifetimeMethodProvider_ && !experimentalCppInstanceMethodProvider_ &&
                             !experimentalCppInstanceFieldProvider_ && !experimentalCppStaticMethodProvider_ &&
                             !experimentalCppStaticFieldProvider_))
    {
        syntaxCacheKey =
            precompiledSyntaxCacheKey(module.productCacheKey, sourceOrdinal, experimentalCppImportedTypes_);
    }
    const bool hasPublishedSyntax =
        pureNativeModule && !module.productSidecarPath.empty() && !publishedSyntaxProduct.empty();
    if (hasPublishedSyntax &&
        !restorePublishedPrecompiledSyntaxUnit(*units_.back(), publishedSyntaxProduct, productName, loadError))
    {
        return false;
    }
    precompiledSyntaxCacheHitsByUnit_.back() =
        hasPublishedSyntax || restorePrecompiledSyntaxUnit(*units_.back(), syntaxCacheKey);
    return true;
}

// Installs a producer-owned syntax product only after all ranges bind to this compilation's file.
bool ProjectCompilation::restorePublishedPrecompiledSyntaxUnit(ProjectSyntaxUnit& unit, std::string_view payload,
                                                               std::string_view productName, std::string& loadError)
{
    const source::SourceFile* sourceFile = sourceManager_.getFile(unit.fileId());
    std::vector<lexer::Token> tokens;
    std::unique_ptr<ast::AstArena> arena;
    ast::AstNode* tree = nullptr;
    if (sourceFile == nullptr ||
        !internal::deserializeRelocatableSyntaxProductUnit(*sourceFile, payload, tokens, arena, tree))
    {
        loadError = "cannot restore precompiled " + std::string(productName) + " syntax product for module '" +
                    std::string(unit.moduleName()) + "'";
        return false;
    }
    unit.tokens_ = std::move(tokens);
    unit.arena_ = std::move(arena);
    unit.syntaxTree_ = tree;
    unit.lexicallyValid_ = true;
    unit.syntaxValid_ = true;
    return true;
}

bool ProjectCompilation::restorePrecompiledSyntaxUnit(ProjectSyntaxUnit& unit, std::string_view cacheKey)
{
    if (precompiledProductCacheRoot_.empty() || cacheKey.empty())
    {
        return false;
    }
    TemplateParseCache& cache = lifetime_->precompiledSyntaxCache();
    cache.setRoot(precompiledProductCacheRoot_ / "syntax");
    std::string payload;
    bool hit = false;
    std::string ignoredError;
    if (!cache.restore(cacheKey, payload, hit, ignoredError) || !hit)
    {
        return false;
    }
    const source::SourceFile* sourceFile = sourceManager_.getFile(unit.fileId());
    std::vector<lexer::Token> tokens;
    std::unique_ptr<ast::AstArena> arena;
    ast::AstNode* tree = nullptr;
    if (sourceFile == nullptr || !internal::deserializeSyntaxProductUnit(*sourceFile, payload, tokens, arena, tree))
    {
        cache.quarantine(cacheKey);
        return false;
    }
    unit.tokens_ = std::move(tokens);
    unit.arena_ = std::move(arena);
    unit.syntaxTree_ = tree;
    unit.lexicallyValid_ = true;
    unit.syntaxValid_ = true;
    return true;
}

bool ProjectCompilation::materializePrecompiledModule(const PrecompiledSyntaxModule& module,
                                                      std::set<std::string>& materializedMetadata,
                                                      std::string& loadError)
{
    std::error_code metadataKeyError;
    const std::filesystem::path canonicalMetadata =
        std::filesystem::weakly_canonical(module.metadataPath, metadataKeyError);
    std::string metadataKey = utf8Path(canonicalMetadata);
    if (metadataKeyError)
    {
        metadataKey = utf8Path(std::filesystem::absolute(module.metadataPath).lexically_normal());
    }
    if (!materializedMetadata.insert(metadataKey).second)
    {
        return true;
    }
    // The canonical path of the key above is reused; a path that could not be canonicalized
    // has no project-graph node, as before.
    const std::optional<std::size_t> projectOrdinal =
        metadataKeyError ? std::optional<std::size_t>() : precompiledProjectOrdinal(canonicalMetadata);
    if (!projectOrdinal.has_value())
    {
        loadError = "internal error: precompiled module '" + module.moduleName + "' has no project-graph node";
        return false;
    }
    if (!materializePrecompiledUnit(module, *projectOrdinal, 0U, ".public-api.ns", module.sourceText,
                                    module.publicApiSyntaxProduct, true, "API", loadError))
    {
        return false;
    }
    // Deliberately NOT precompiled: these public bodies are input to the consumer's ordinary
    // generic pass, which specializes only what that consumer requests.
    return materializePrecompiledTemplateUnit(module, *projectOrdinal, loadError);
}

bool ProjectCompilation::materializePrecompiledSyntax(std::string& loadError)
{
    const ProjectPhaseTimer timing(phaseTimingSink_, progressSink_, startedPhase_, "precompiled-syntax");
    std::set<std::string> materializedMetadata;
    // Each project file is canonicalized once here instead of once per precompiled module. The
    // map compares paths like path::operator== and keeps the first ordinal of equal paths, which
    // is the ordinal the former linear search returned; a failed canonicalization never matched.
    precompiledProjectOrdinals_.clear();
    if (!precompiledModules_.empty())
    {
        for (std::size_t ordinal = 0; ordinal < projectGraph_->projects().size(); ++ordinal)
        {
            std::error_code projectError;
            const std::filesystem::path canonicalProject =
                std::filesystem::weakly_canonical(projectGraph_->projects()[ordinal].projectFile(), projectError);
            if (!projectError)
            {
                precompiledProjectOrdinals_.try_emplace(canonicalProject, ordinal);
            }
        }
    }
    // EN: The public API unit is the first unit a module adds; a module whose metadata was already
    //     materialized adds none.
    // ES: La unidad de API pública es la primera unidad que agrega un módulo; un módulo cuya
    //     metadata ya se materializó no agrega ninguna.
    precompiledApiUnits_.assign(precompiledModules_.size(), std::nullopt);
    for (std::size_t moduleIndex = 0; moduleIndex < precompiledModules_.size(); ++moduleIndex)
    {
        const std::size_t firstUnit = units_.size();
        if (!materializePrecompiledModule(precompiledModules_[moduleIndex], materializedMetadata, loadError))
        {
            return false;
        }
        if (units_.size() > firstUnit)
        {
            precompiledApiUnits_[moduleIndex] = firstUnit;
        }
    }
    if (!experimentalCppLifetimeMethodProvider_ && !experimentalCppInstanceMethodProvider_ &&
        !experimentalCppInstanceFieldProvider_ && !experimentalCppStaticMethodProvider_ &&
        !experimentalCppStaticFieldProvider_ && experimentalCppImportedTypes_.empty())
    {
        loadPrecompiledSnapshots();
    }
    return true;
}

// Computes the whole syntax-corpus identity while every final source buffer is resident but before
// lexer or parser work starts. The identity deliberately excludes physical paths so equivalent IDE
// temporary directories can share a hit; unit order, logical ownership, source bytes and compiler
// build identity still make restored FileIds and parser-wide known-type inputs deterministic.
bool ProjectCompilation::calculateTemplateParseCacheKey(std::string& loadError)
{
    templateParseCacheKey_.clear();
    // T13-006: C++ template uses rewrite the tokens with session state. / Los usos de plantillas C++ dependen de la
    // sesion.
    if (!cppProjectSessions_.empty())
    {
        return true;
    }
    if (experimentalCppLifetimeMethodProvider_ || experimentalCppInstanceMethodProvider_ ||
        experimentalCppInstanceFieldProvider_ || experimentalCppStaticMethodProvider_ ||
        experimentalCppStaticFieldProvider_ || !experimentalCppImportedTypes_.empty())
    {
        return true;
    }
    if (!kTemplateParseCorpusCacheEnabled || templateCacheRoot_.empty())
    {
        return true;
    }

    std::string material;
    // EN: v2 retires every v1 corpus: v1 published trees already rewritten by the generic pass.
    // ES: v2 retira todo corpus v1: v1 publicaba árboles ya reescritos por el pase genérico.
    appendTemplateParseCacheKeyField(material, "nsc-template-parse-input-v2");
    appendTemplateParseCacheKeyField(material, kCompilerBuildId);
    appendTemplateParseCacheKeyField(material, std::to_string(units_.size()));
    for (std::size_t index = 0; index < units_.size(); ++index)
    {
        const ProjectSyntaxUnit& unit = *units_[index];
        const source::SourceFile* sourceFile = sourceManager_.getFile(unit.fileId());
        if (sourceFile == nullptr)
        {
            loadError = "internal error: syntax cache key unit has no SourceFile slot";
            return false;
        }
        appendTemplateParseCacheKeyField(material, std::to_string(index));
        appendTemplateParseCacheKeyField(material, std::to_string(unit.projectOrdinal()));
        appendTemplateParseCacheKeyField(material, std::to_string(unit.sourceOrdinal()));
        appendTemplateParseCacheKeyField(material, unit.moduleName());
        appendTemplateParseCacheKeyField(material, unit.isPrecompiled() ? "1" : "0");
        appendTemplateParseCacheKeyField(material, templateParseSourceDigest(sourceFile->buffer()));
    }
    const std::span<const std::uint8_t> bytes{reinterpret_cast<const std::uint8_t*>(material.data()), material.size()};
    templateParseCacheKey_ = basic::sha256Hex(basic::sha256(bytes));
    return true;
}

// Restores a complete parsed corpus only after validating every unit and decoding all products into
// detached arenas. A committed hit supplies the token stream used by the template-record cache, so
// the generic pass can restore records instead of reconstructing them from each declaration.
bool ProjectCompilation::restoreTemplateParseProduct(std::string& loadError)
{
    templateParseCacheHit_ = false;
    if (templateCacheRoot_.empty() || templateParseCacheKey_.empty())
    {
        return true;
    }
    TemplateParseCache& cache = lifetime_->templateParseCache();
    cache.setRoot(templateCacheRoot_);
    std::string payload;
    bool hit = false;
    TemplateParseCacheLookupReason lookupReason = TemplateParseCacheLookupReason::Cold;
    if (!cache.restore(templateParseCacheKey_, payload, hit, lookupReason, loadError) ||
        lookupReason != TemplateParseCacheLookupReason::Hit)
    {
        return true;
    }
    internal::CachePayloadReader reader(payload);
    std::string schema;
    std::uint64_t unitCount = 0;
    if (!reader.string(schema) || schema != templateParseProductSchema || !reader.u64(unitCount) ||
        unitCount != units_.size())
    {
        cache.quarantine(templateParseCacheKey_);
        return true;
    }
    std::vector<std::string> unitPayloads;
    unitPayloads.reserve(units_.size());
    for (const std::unique_ptr<ProjectSyntaxUnit>& unit : units_)
    {
        std::string unitPayload;
        if (!readTemplateParseUnitIdentity(reader, *unit) || !reader.string(unitPayload))
        {
            cache.quarantine(templateParseCacheKey_);
            return true;
        }
        unitPayloads.push_back(std::move(unitPayload));
    }
    if (!reader.remaining().empty())
    {
        cache.quarantine(templateParseCacheKey_);
        return true;
    }
    std::vector<std::vector<lexer::Token>> tokens(units_.size());
    std::vector<std::unique_ptr<ast::AstArena>> arenas(units_.size());
    std::vector<ast::AstNode*> trees(units_.size(), nullptr);
    for (std::size_t index = 0; index < units_.size(); ++index)
    {
        const source::SourceFile* sourceFile = sourceManager_.getFile(units_[index]->fileId());
        if (sourceFile == nullptr || !internal::deserializeSyntaxProductUnit(
                                         *sourceFile, unitPayloads[index], tokens[index], arenas[index], trees[index]))
        {
            cache.quarantine(templateParseCacheKey_);
            return true;
        }
    }
    for (std::size_t index = 0; index < units_.size(); ++index)
    {
        units_[index]->tokens_ = std::move(tokens[index]);
        units_[index]->arena_ = std::move(arenas[index]);
        units_[index]->syntaxTree_ = trees[index];
        units_[index]->lexicallyValid_ = true;
        units_[index]->syntaxValid_ = true;
    }
    templateParseCacheHit_ = true;
    return true;
}

// Publishes the syntax corpus only after the generic pass has completed successfully. At that point
// every unit is valid and the per-template records consumed by a warm hit have also been stored.
// Cache I/O is opportunistic and never changes compiler success or diagnostics.
// EN: The published unit payloads are the pristine snapshots taken right after parsing; the live trees
//     were already rewritten by the generic pass and must never be published.
// ES: Los payloads publicados son las fotografías prístinas tomadas justo después del parser; los árboles
//     vivos ya fueron reescritos por el pase genérico y nunca deben publicarse.
void ProjectCompilation::publishTemplateParseProduct()
{
    if (templateParseCacheHit_ || templateCacheRoot_.empty() || templateParseCacheKey_.empty())
    {
        return;
    }
    for (std::size_t index = 0; index < units_.size(); ++index)
    {
        const std::unique_ptr<ProjectSyntaxUnit>& unit = units_[index];
        if (unit == nullptr || !unit->isLexicallyValid() || !unit->isSyntaxValid() || unit->syntaxTree() == nullptr ||
            pristineSyntaxProduct(index).empty())
        {
            return;
        }
    }
    std::string payload;
    internal::CachePayloadWriter::string(payload, templateParseProductSchema);
    internal::CachePayloadWriter::u64(payload, units_.size());
    for (std::size_t index = 0; index < units_.size(); ++index)
    {
        const std::unique_ptr<ProjectSyntaxUnit>& unit = units_[index];
        internal::CachePayloadWriter::u64(payload, unit->projectOrdinal());
        internal::CachePayloadWriter::u64(payload, unit->sourceOrdinal());
        internal::CachePayloadWriter::string(payload, unit->moduleName());
        internal::CachePayloadWriter::u32(payload, unit->fileId().value());
        internal::CachePayloadWriter::byte(payload, unit->isPrecompiled() ? 1U : 0U);
        internal::CachePayloadWriter::string(payload, pristineSyntaxProduct(index));
    }
    TemplateParseCache& cache = lifetime_->templateParseCache();
    cache.setRoot(templateCacheRoot_);
    std::string ignoredError;
    (void)cache.store(templateParseCacheKey_, payload, ignoredError);
}

// EN: Publishes the pristine parse product of every precompiled unit that missed the local syntax cache.
//     The payload is the snapshot taken before the generic pass; a missing snapshot skips publication.
// ES: Publica el producto prístino del parser de cada unidad precompilada que falló la caché sintáctica
//     local. El payload es la fotografía tomada antes del pase genérico; sin fotografía no se publica.
void ProjectCompilation::publishPrecompiledSyntaxProducts()
{
    if (precompiledProductCacheRoot_.empty())
    {
        return;
    }
    TemplateParseCache& cache = lifetime_->precompiledSyntaxCache();
    cache.setRoot(precompiledProductCacheRoot_ / "syntax");
    const std::size_t count = std::min(units_.size(), precompiledSyntaxCacheKeysByUnit_.size());
    for (std::size_t index = 0; index < count; ++index)
    {
        const std::string& key = precompiledSyntaxCacheKeysByUnit_[index];
        if (key.empty() ||
            (index < precompiledSyntaxCacheHitsByUnit_.size() && precompiledSyntaxCacheHitsByUnit_[index]))
        {
            continue;
        }
        const ProjectSyntaxUnit& unit = *units_[index];
        if (!unit.isLexicallyValid() || !unit.isSyntaxValid() || unit.syntaxTree() == nullptr)
        {
            continue;
        }
        const std::string_view payload = pristineSyntaxProduct(index);
        if (payload.empty())
        {
            continue;
        }
        std::string ignoredError;
        (void)cache.store(key, payload, ignoredError);
    }
}

// EN: Tells whether the precompiled unit at `index` missed the local syntax cache and therefore will
//     be published after a successful generic pass.
// ES: Indica si la unidad precompilada en `index` falló la caché sintáctica local y por tanto se
//     publicará después de un pase genérico exitoso.
bool ProjectCompilation::precompiledSyntaxProductPending(std::size_t index) const noexcept
{
    if (precompiledProductCacheRoot_.empty() || index >= precompiledSyntaxCacheKeysByUnit_.size() ||
        precompiledSyntaxCacheKeysByUnit_[index].empty())
    {
        return false;
    }
    return index >= precompiledSyntaxCacheHitsByUnit_.size() || !precompiledSyntaxCacheHitsByUnit_[index];
}

// EN: Serializes, before the generic pass rewrites closed generic references and appends specialized
//     clones, every syntax product that a later cache publication needs. Publishing a post-generics
//     tree makes a later hit skip specialization discovery, which drops the closed-type aliases that
//     bind precompiled callables to their NSMETA physical identities.
// ES: Serializa, antes de que el pase genérico reescriba referencias genéricas cerradas y agregue clones
//     especializados, cada producto sintáctico que una publicación posterior necesita. Publicar un árbol
//     posterior a genéricos hace que un hit posterior omita el descubrimiento de especializaciones, lo
//     que pierde los alias de tipos cerrados que enlazan callables precompilados con su identidad
//     física en NSMETA.
// EN: The units are serialized on the syntax workers. Each task reads one unit, which no other task
//     touches, and writes only its own slot of pristineSyntaxProductsByUnit_, which was sized before
//     the first submission; the slots are read only after wait(). The snapshots are byte-identical to
//     the sequential ones. wait() rethrows a task failure, as the sequential loop let it propagate.
// ES: Las unidades se serializan en los workers sintácticos. Cada tarea lee una unidad que ninguna otra
//     toca y escribe solo su propia ranura de pristineSyntaxProductsByUnit_, dimensionada antes de la
//     primera tarea; las ranuras se leen solo después de wait(). Las fotografías son idénticas byte a
//     byte a las secuenciales. wait() relanza el fallo de una tarea, como lo propagaba el bucle.
void ProjectCompilation::capturePristineSyntaxProducts(driver::CompilationWorkerPool& syntaxWorkers)
{
    pristineSyntaxProductsByUnit_.clear();
    const bool publishesCorpus =
        !templateParseCacheHit_ && !templateCacheRoot_.empty() && !templateParseCacheKey_.empty();
    if (!publishesCorpus && precompiledProductCacheRoot_.empty())
    {
        return;
    }
    pristineSyntaxProductsByUnit_.resize(units_.size());
    for (std::size_t index = 0; index < units_.size(); ++index)
    {
        const ProjectSyntaxUnit* unit = units_[index].get();
        if (unit == nullptr || !unit->isLexicallyValid() || !unit->isSyntaxValid() || unit->syntaxTree() == nullptr)
        {
            continue;
        }
        if (publishesCorpus || precompiledSyntaxProductPending(index))
        {
            syntaxWorkers.submit(
                [this, unit, index](std::size_t)
                {
                    pristineSyntaxProductsByUnit_[index] = internal::serializeSyntaxProductUnit(*unit);
                });
        }
    }
    syntaxWorkers.wait();
}

// EN: Returns the pristine snapshot of the unit at `index`, or an empty view when none was taken.
// ES: Devuelve la fotografía prístina de la unidad en `index`, o una vista vacía si no se tomó.
std::string_view ProjectCompilation::pristineSyntaxProduct(std::size_t index) const noexcept
{
    return index < pristineSyntaxProductsByUnit_.size() ? std::string_view(pristineSyntaxProductsByUnit_[index])
                                                        : std::string_view{};
}

// EN: Releases the pristine snapshots once both cache publications have consumed them.
// ES: Libera las fotografías prístinas una vez que ambas publicaciones de caché las consumieron.
void ProjectCompilation::releasePristineSyntaxProducts() noexcept
{
    std::vector<std::string>().swap(pristineSyntaxProductsByUnit_);
}

// EN: Produces the parsed corpus from the template-parse cache or from the lexer and parser, and then
//     snapshots the pristine syntax products before any later phase mutates the trees.
// ES: Obtiene el corpus analizado desde la caché de parseo o desde lexer y parser, y después fotografía
//     los productos sintácticos prístinos antes de que una fase posterior mute los árboles.
// EN: T13-006. The imported C/C++ types and aliases as the sessions declare them now; run again after a
//     specialization written in NativeSharp is instantiated.
// ES: T13-006. Los tipos y alias C/C++ importados como los declaran ahora las sesiones; se repite despues de
//     instanciar una especializacion escrita en NativeSharp.
bool ProjectCompilation::refreshCppImportedTypes(std::string& loadError)
{
    if (experimentalCppTypeProvider_)
    {
        std::vector<CppImportedTypeDeclaration> types;
        if (!experimentalCppTypeProvider_(*projectGraph_, cppProjectSessions_, types, loadError))
        {
            return false;
        }
        for (const auto& type : types)
        {
            if (type.projectOrdinal >= projectGraph_->projects().size() ||
                projectGraph_->projects()[type.projectOrdinal].moduleName() != type.identity.moduleName())
            {
                loadError = "experimental C/C++ type provider returned an invalid project owner";
                return false;
            }
        }
        ProjectNameLookup validation;
        if (!validation.setCppImportedTypes(types))
        {
            loadError = "experimental C/C++ type provider returned invalid declarations";
            return false;
        }
        experimentalCppImportedTypes_ = std::move(types);
    }
    if (cppTypeAliasProvider_)
    {
        std::vector<CppImportedTypeAlias> aliases;
        if (!cppTypeAliasProvider_(*projectGraph_, cppProjectSessions_, aliases, loadError))
        {
            return false;
        }
        for (const auto& alias : aliases)
        {
            if (alias.projectOrdinal >= projectGraph_->projects().size())
            {
                loadError = "C/C++ type alias provider returned an invalid project owner";
                return false;
            }
            std::error_code ec;
            if (!std::filesystem::equivalent(alias.projectFile,
                                             projectGraph_->projects()[alias.projectOrdinal].projectFile(), ec) ||
                ec)
            {
                loadError = "C/C++ type alias provider returned inconsistent project provenance";
                return false;
            }
        }
        cppImportedTypeAliases_ = std::move(aliases);
    }
    return true;
}

namespace
{
// EN: T13-006. A C++ template specialization written in NativeSharp, `A.Box<int>` or `A.twice<int>`, found in
//     the tokens before parsing: a qualified name of a template declared by a C/C++ library of the project,
//     followed by an argument list of builtin types, imported C++ types, nested specializations, pointers and
//     integral or bool constants. Sema of the session instantiates it and the tokens from the template name to
//     the closing `>` become one identifier naming the specialization, as the importer names it.
// ES: T13-006. Una especializacion de plantilla C++ escrita en NativeSharp, `A.Box<int>` o `A.twice<int>`,
//     encontrada en los tokens antes de analizar: un nombre calificado de una plantilla que declara una
//     biblioteca C/C++ del proyecto, seguido de una lista de argumentos con tipos basicos, tipos C++
//     importados, especializaciones anidadas, punteros y constantes enteras o bool. Sema de la sesion la
//     instancia, y los tokens desde el nombre de la plantilla hasta el `>` de cierre pasan a ser un
//     identificador que nombra la especializacion, como la nombra el importador.
// EN: T13-007, T13-008, T13-009. The NativeSharp structs and classes a unit declares, read from its tokens
//     before parsing: a struct whose instance fields are all builtin types, pointers or other such structs,
//     with no destructor and no property, is trivial and can be a C++ template argument; a struct with a
//     destructor, a string or another owning field, or a property is not; a class is a reference type.
// ES: T13-007, T13-008, T13-009. Los structs y clases NativeSharp que declara una unidad, leidos de sus tokens
//     antes de analizar: un struct cuyos campos de instancia son tipos basicos, punteros u otros structs asi,
//     sin destructor ni propiedades, es trivial y puede ser argumento de plantilla C++; un struct con
//     destructor, una cadena u otro campo con propiedad, o una propiedad no lo es; una clase es de referencia.
struct NativeTypeShape
{
    std::vector<std::string> namespaceSegments;
    std::vector<std::string> containingTypes; // NT1: the types it is nested in, outermost first.
    std::vector<std::string> importedNamespaces;
    std::string name;
    bool isClass = false;
    // L-101: an enum, with its underlying C++ type. / Un enum, con su tipo C++ subyacente.
    bool isEnum = false;
    std::string enumUnderlying;
    std::uint64_t alignment = 0; // NA1: `align(N) struct`
    std::string unsupported;
    // L-106: the single base type written after `:` (`struct Vec3 : btVector3`). / El tipo base escrito tras `:`.
    std::string base;
    // L-105: it declares `~Name()`. / Declara `~Nombre()`.
    bool hasDestructor = false;

    struct Field
    {
        std::string name;
        std::string builtin;
        std::string structure;
        unsigned pointerDepth = 0;
        std::vector<std::uint64_t> arrayExtents; // NA1
        bool pointeeConst = false;               // MM2
        // L-109: the template arguments of a field of a C++ class template specialization (`std.vector<uint>`),
        //     each as its token text. / Los argumentos de plantilla de un campo de una especializacion C++.
        std::vector<std::string> templateArguments;
    };

    std::vector<Field> fields;

    // MM1: a public instance method its C++ mirror declares. / Un metodo de instancia publico que declara su espejo.
    struct Parameter
    {
        std::string builtin;
        std::string structure;
        unsigned pointerDepth = 0;
        bool reference = false;
        bool constReference = false;
        bool pointeeConst = false; // MM2
        // L-146: the template arguments of a C++ class template specialization (`in std.pair<int, float> p`).
        //     / Los argumentos de plantilla de una especializacion C++.
        std::vector<std::string> templateArguments;
    };

    struct Method
    {
        std::uint32_t sourceFileId = 0;
        std::uint32_t sourceOffset = 0;
        std::string name;
        std::string returnBuiltin;
        std::vector<Parameter> parameters;
        bool isConst = false;
        // MM2: a result that is not a builtin scalar. / Un resultado que no es un escalar builtin.
        std::optional<Parameter> result;
    };

    std::vector<Method> methods;
};

std::string_view nativeBuiltinCppName(lexer::TokenKind kind)
{
    switch (kind)
    {
    case lexer::TokenKind::KwBool:
        return "bool";
    case lexer::TokenKind::KwSByte:
        return "signed char";
    case lexer::TokenKind::KwByte:
        return "unsigned char";
    case lexer::TokenKind::KwShort:
        return "short";
    case lexer::TokenKind::KwUShort:
        return "unsigned short";
    case lexer::TokenKind::KwChar:
        return "wchar_t"; // NS char is UTF-16: Windows wchar_t
    case lexer::TokenKind::KwInt:
        return "int";
    case lexer::TokenKind::KwUInt:
        return "unsigned int";
    case lexer::TokenKind::KwLong:
    case lexer::TokenKind::KwNInt:
        return "long long";
    case lexer::TokenKind::KwULong:
    case lexer::TokenKind::KwNUInt:
        return "unsigned long long";
    case lexer::TokenKind::KwFloat:
        return "float";
    case lexer::TokenKind::KwDouble:
        return "double";
    case lexer::TokenKind::KwVoid:
        return "void";
    default:
        return {};
    }
}

void scanNativeTypes(std::span<const lexer::Token> tokens, std::map<std::string, NativeTypeShape>& shapes)
{
    using K = lexer::TokenKind;
    const auto kindAt = [&](std::size_t index)
    {
        return index < tokens.size() ? tokens[index].kind() : K::EndOfFile;
    };
    const auto skipBalanced = [&](std::size_t index, K open, K close)
    {
        int depth = 0;
        for (; index < tokens.size(); ++index)
        {
            if (tokens[index].kind() == open)
            {
                ++depth;
            }
            else if (tokens[index].kind() == close && --depth == 0)
            {
                return index + 1;
            }
        }
        return index;
    };
    std::vector<std::string> fileNamespace;
    std::vector<std::pair<int, std::size_t>> blocks;       // brace depth at open, segments pushed
    std::vector<std::pair<int, std::string>> activeUsings; // brace depth, imported dotted namespace
    std::vector<std::string> current;
    // NT1: the type bodies being scanned (brace depth at open), for the types nested in them.
    std::vector<int> typeBlocks;
    std::vector<std::string> currentTypes;
    int depth = 0;
    for (std::size_t index = 0; index < tokens.size(); ++index)
    {
        const auto kind = tokens[index].kind();
        if (kind == K::LeftBrace)
        {
            ++depth;
            continue;
        }
        if (kind == K::RightBrace)
        {
            --depth;
            while (!activeUsings.empty() && activeUsings.back().first > depth)
            {
                activeUsings.pop_back();
            }
            if (!typeBlocks.empty() && typeBlocks.back() == depth)
            {
                typeBlocks.pop_back();
                currentTypes.pop_back();
            }
            else if (!blocks.empty() && blocks.back().first == depth)
            {
                current.resize(current.size() - blocks.back().second);
                blocks.pop_back();
            }
            continue;
        }
        // N-1: record enclosing `using A.B;` directives so C++ mirror struct fields can resolve imported C++ types.
        if (kind == K::KwUsing)
        {
            std::string ns;
            std::size_t next = index + 1;
            while (kindAt(next) == K::Identifier)
            {
                if (!ns.empty())
                {
                    ns += ".";
                }
                ns += tokens[next].lexeme();
                if (kindAt(next + 1) != K::Dot)
                {
                    ++next;
                    break;
                }
                next += 2;
            }
            if (!ns.empty() && kindAt(next) == K::Semicolon)
            {
                activeUsings.emplace_back(depth, std::move(ns));
                index = next;
            }
            continue;
        }
        if (kind == K::KwNamespace)
        {
            std::vector<std::string> segments;
            std::size_t next = index + 1;
            while (kindAt(next) == K::Identifier)
            {
                segments.emplace_back(tokens[next].lexeme());
                if (kindAt(next + 1) != K::Dot)
                {
                    ++next;
                    break;
                }
                next += 2;
            }
            if (kindAt(next) == K::LeftBrace)
            {
                blocks.emplace_back(depth, segments.size());
                current.insert(current.end(), segments.begin(), segments.end());
                ++depth;
                index = next;
            }
            else if (kindAt(next) == K::Semicolon)
            {
                current.insert(current.end(), segments.begin(), segments.end());
                index = next;
            }
            continue;
        }
        // EN: L-101. `enum Name [: builtin] { ... }`: its shape is the name and the underlying type (int when none is
        //     written); the enumerators are skipped.
        // ES: L-101. Un enum: su forma es el nombre y el tipo subyacente (int si no se escribe); se saltan los
        //     enumeradores.
        if (kind == K::KwEnum && kindAt(index + 1) == K::Identifier)
        {
            NativeTypeShape shape;
            shape.namespaceSegments = current;
            shape.containingTypes = currentTypes;
            shape.name = std::string(tokens[index + 1].lexeme());
            shape.isEnum = true;
            shape.enumUnderlying = "int";
            std::size_t position = index + 2;
            if (kindAt(position) == K::Colon)
            {
                const auto builtin = nativeBuiltinCppName(kindAt(position + 1));
                if (builtin.empty())
                {
                    shape.unsupported = "its underlying type has no C++ spelling";
                }
                else
                {
                    shape.enumUnderlying = std::string(builtin);
                }
                position += 2;
            }
            if (kindAt(position) != K::LeftBrace)
            {
                continue;
            }
            std::string key;
            for (const auto& segment : shape.namespaceSegments)
            {
                key += segment + ".";
            }
            for (const auto& segment : shape.containingTypes)
            {
                key += segment + ".";
            }
            key += shape.name;
            shapes.emplace(std::move(key), std::move(shape));
            index = skipBalanced(position, K::LeftBrace, K::RightBrace) - 1;
            continue;
        }
        if ((kind != K::KwStruct && kind != K::KwClass) || kindAt(index + 1) != K::Identifier)
        {
            continue;
        }
        NativeTypeShape shape;
        shape.namespaceSegments = current;
        shape.containingTypes = currentTypes; // NT1
        for (const auto& [uDepth, ns] : activeUsings)
        {
            if (std::find(shape.importedNamespaces.begin(), shape.importedNamespaces.end(), ns) ==
                shape.importedNamespaces.end())
            {
                shape.importedNamespaces.push_back(ns);
            }
        }
        shape.name = std::string(tokens[index + 1].lexeme());
        shape.isClass = kind == K::KwClass;
        // NA1: `align(N) struct Name`. / `align(N) struct Nombre`.
        if (index >= 4 && kindAt(index - 1) == K::RightParen && kindAt(index - 2) == K::IntegerLiteral &&
            kindAt(index - 3) == K::LeftParen && kindAt(index - 4) == K::Identifier &&
            tokens[index - 4].lexeme() == "align")
        {
            if (const auto* value = std::get_if<std::uint64_t>(&tokens[index - 2].value()))
            {
                shape.alignment = *value;
            }
        }
        std::size_t position = index + 2;
        if (kindAt(position) == K::Less)
        {
            shape.unsupported = "it is generic";
        }
        // EN: L-106. `struct Name : Base { ... }`: the base is recorded; resolveCppNativeStruct mirrors a C++ record
        //     base. More than one base, or a base that is not a plain (qualified) name, has no mirror.
        // ES: L-106. Se registra la base; resolveCppNativeStruct espeja una base record C++. Mas de una base, o una
        // base
        //     que no es un nombre simple (calificado), no tiene espejo.
        if (kind == K::KwStruct && kindAt(position) == K::Colon && kindAt(position + 1) == K::Identifier)
        {
            std::size_t at = position + 1;
            std::string base(tokens[at].lexeme());
            ++at;
            while (kindAt(at) == K::Dot && kindAt(at + 1) == K::Identifier)
            {
                base += "." + std::string(tokens[at + 1].lexeme());
                at += 2;
            }
            if (kindAt(at) == K::LeftBrace)
            {
                shape.base = std::move(base);
            }
            else if (shape.unsupported.empty())
            {
                shape.unsupported =
                    kindAt(at) == K::Comma ? "it has more than one base type" : "its base type is not a plain name";
            }
        }
        while (position < tokens.size() && kindAt(position) != K::LeftBrace && kindAt(position) != K::Semicolon)
        {
            ++position;
        }
        if (kindAt(position) != K::LeftBrace)
        {
            continue;
        }
        const std::size_t end = skipBalanced(position, K::LeftBrace, K::RightBrace);
        // EN: L-109 / L-146. The template argument list `<...>` at `at` of a C++ class template specialization
        //     (`std.vector<uint>`, `std.pair<int, float>`), each argument as its token text (`>>` closes two lists).
        //     On success `at` is past the list.
        // ES: L-109 / L-146. La lista de argumentos de plantilla de una especializacion C++, cada argumento como su
        //     texto. Si tiene exito `at` queda tras la lista.
        const auto readTemplateArguments = [&](std::size_t& start, std::vector<std::string>& out)
        {
            int angle = 0;
            bool closed = false;
            bool wordBefore = false;
            std::string current;
            std::size_t at = start;
            for (; at < end && !closed; ++at)
            {
                const auto kind = kindAt(at);
                if (kind == K::Less)
                {
                    if (angle++ > 0)
                    {
                        current += '<';
                    }
                    wordBefore = false;
                    continue;
                }
                if (kind == K::Greater || kind == K::GreaterGreater)
                {
                    for (int closes = kind == K::GreaterGreater ? 2 : 1; closes > 0; --closes)
                    {
                        if (closed)
                        {
                            return false;
                        }
                        if (--angle == 0)
                        {
                            closed = true;
                        }
                        else
                        {
                            current += '>';
                        }
                    }
                    wordBefore = false;
                    continue;
                }
                if (kind == K::Comma && angle == 1)
                {
                    out.push_back(std::move(current));
                    current.clear();
                    wordBefore = false;
                    continue;
                }
                if (kind == K::Semicolon || kind == K::LeftBrace || kind == K::RightBrace || kind == K::LeftParen ||
                    kind == K::RightParen)
                {
                    break;
                }
                const std::string_view text = tokens[at].lexeme();
                const bool word =
                    !text.empty() && (std::isalnum(static_cast<unsigned char>(text.front())) || text.front() == '_');
                if (word && wordBefore)
                {
                    current += ' ';
                }
                current += text;
                wordBefore = word;
            }
            if (!closed)
            {
                return false;
            }
            out.push_back(std::move(current));
            start = at;
            return true;
        };
        // Members at depth 1 of the body. / Miembros en el nivel 1 del cuerpo.
        for (std::size_t member = position + 1; !shape.isClass && member + 1 < end;)
        {
            bool isStatic = false;
            bool isPublic = false;   // MM1
            bool isReadonly = false; // MM1
            // NSMeta X4-06: a precompiled surface writes each struct field with its layout (`at(0) align(4)`). / Una
            //     superficie precompilada escribe cada campo de un struct con su disposicion.
            const auto layoutPrefix = [&](std::size_t at)
            {
                return kindAt(at) == K::Identifier && kindAt(at + 1) == K::LeftParen &&
                       (tokens[at].lexeme() == "at" || tokens[at].lexeme() == "align");
            };
            while (kindAt(member) == K::KwPublic || kindAt(member) == K::KwPrivate || kindAt(member) == K::KwInternal ||
                   kindAt(member) == K::KwProtected || kindAt(member) == K::KwReadonly ||
                   kindAt(member) == K::KwStatic || kindAt(member) == K::KwConst || kindAt(member) == K::KwInline ||
                   layoutPrefix(member))
            {
                isStatic = isStatic || kindAt(member) == K::KwStatic || kindAt(member) == K::KwConst;
                isPublic = isPublic || kindAt(member) == K::KwPublic;
                isReadonly = isReadonly || kindAt(member) == K::KwReadonly;
                member = layoutPrefix(member) ? skipBalanced(member + 1, K::LeftParen, K::RightParen) : member + 1;
            }
            if (member + 1 >= end)
            {
                break;
            }
            if (kindAt(member) == K::Tilde)
            {
                // L-105: `~Name()` is mirrored as the C++ destructor. / Se espeja como el destructor C++.
                if (kindAt(member + 1) == K::Identifier && tokens[member + 1].lexeme() == shape.name &&
                    kindAt(member + 2) == K::LeftParen && kindAt(member + 3) == K::RightParen)
                {
                    shape.hasDestructor = true;
                }
                else if (shape.unsupported.empty())
                {
                    shape.unsupported = "it has a destructor NSC cannot read";
                }
                while (member < end && kindAt(member) != K::LeftBrace && kindAt(member) != K::Semicolon)
                {
                    ++member;
                }
                member =
                    kindAt(member) == K::LeftBrace ? skipBalanced(member, K::LeftBrace, K::RightBrace) : member + 1;
                continue;
            }
            // EN: L-104. A nested type declaration has no storage in the struct: it does not change the layout. A
            //     nested struct or enum is scanned on its own (NT1) and mirrored when a field or argument needs it. A
            //     delegate declaration ends with `;`.
            // ES: L-104. Un tipo anidado no tiene almacenamiento en el struct: no cambia el layout. Un struct o enum
            //     anidado se recorre por separado (NT1) y se espeja si un campo o argumento lo necesita.
            if (kindAt(member) == K::KwDelegate)
            {
                while (member < end && kindAt(member) != K::Semicolon)
                {
                    ++member;
                }
                ++member;
                continue;
            }
            if (kindAt(member) == K::KwStruct || kindAt(member) == K::KwClass || kindAt(member) == K::KwEnum ||
                kindAt(member) == K::KwInterface)
            {
                while (member < end && kindAt(member) != K::LeftBrace)
                {
                    ++member;
                }
                member = skipBalanced(member, K::LeftBrace, K::RightBrace);
                continue;
            }
            // EN: MM2. `ref T` / `ref readonly T` before a method's result type: it returns `T&` / `const T&`.
            // ES: MM2. `ref T` / `ref readonly T` antes del tipo de resultado de un metodo: devuelve `T&` / `const T&`.
            bool returnReference = false;
            bool returnConstReference = false;
            if (kindAt(member) == K::Identifier && tokens[member].lexeme() == "ref" &&
                (kindAt(member + 1) == K::KwReadonly || kindAt(member + 1) == K::Identifier ||
                 !nativeBuiltinCppName(kindAt(member + 1)).empty()))
            {
                returnReference = true;
                ++member;
                if (kindAt(member) == K::KwReadonly)
                {
                    returnConstReference = true;
                    ++member;
                }
            }
            // Type. / Tipo.
            NativeTypeShape::Field field;
            bool knownType = true;
            if (const auto builtin = nativeBuiltinCppName(kindAt(member)); !builtin.empty())
            {
                field.builtin = std::string(builtin);
                ++member;
            }
            else if (kindAt(member) == K::Identifier)
            {
                const auto isQualifiedSegment = [&](std::size_t at)
                {
                    if (at >= tokens.size())
                    {
                        return false;
                    }
                    if (tokens[at].kind() == K::Identifier)
                    {
                        return true;
                    }
                    const auto text = tokens[at].lexeme();
                    return !text.empty() &&
                           (std::isalpha(static_cast<unsigned char>(text.front())) || text.front() == '_') &&
                           std::all_of(text.begin(), text.end(),
                                       [](char c)
                                       {
                                           return std::isalnum(static_cast<unsigned char>(c)) || c == '_';
                                       });
                };
                field.structure = std::string(tokens[member].lexeme());
                ++member;
                while (kindAt(member) == K::Dot && isQualifiedSegment(member + 1))
                {
                    field.structure += "." + std::string(tokens[member + 1].lexeme());
                    member += 2;
                }
                // EN: L-109. `std.vector<uint> m_version;`: a C++ class template specialization. Its arguments are
                //     kept as token text (`>>` closes two lists); resolveCppNativeStruct instantiates it.
                // ES: L-109. Una especializacion de plantilla de clase C++. Sus argumentos se guardan como texto;
                //     resolveCppNativeStruct la instancia.
                if (kindAt(member) == K::Less && !readTemplateArguments(member, field.templateArguments))
                {
                    knownType = false;
                }
            }
            else
            {
                knownType = false;
            }
            // MM2: `T const* f`. / Un apuntado const.
            if (knownType && kindAt(member) == K::KwConst && kindAt(member + 1) == K::Star)
            {
                field.pointeeConst = true;
                ++member;
            }
            while (kindAt(member) == K::Star)
            {
                ++field.pointerDepth;
                ++member;
            }
            // EN: NA1. A fixed array field (`float[4] xyzw;`, `int[2][3] m;`) with integer literal extents: Clang lays
            //     out the C++ array `float xyzw[4]`, as NativeSharp lays out the fixed array inline.
            // ES: NA1. Un campo arreglo fijo con extensiones literales enteras: Clang dispone el arreglo C++
            //     `float xyzw[4]`, como NativeSharp dispone el arreglo fijo en linea.
            while (knownType && kindAt(member) == K::LeftBracket && kindAt(member + 1) == K::IntegerLiteral &&
                   kindAt(member + 2) == K::RightBracket)
            {
                std::string literal(tokens[member + 1].lexeme());
                std::erase(literal, '_');
                while (!literal.empty() && (literal.back() == 'u' || literal.back() == 'U' || literal.back() == 'l' ||
                                            literal.back() == 'L'))
                {
                    literal.pop_back();
                }
                std::uint64_t extent = 0;
                try
                {
                    extent = std::stoull(literal, nullptr, 0);
                }
                catch (...)
                {
                    extent = 0;
                }
                if (extent == 0)
                {
                    knownType = false;
                    break;
                }
                field.arrayExtents.push_back(extent);
                member += 3;
            }
            if (knownType && kindAt(member) == K::LeftParen)
            {
                // A constructor. / Un constructor.
                member = skipBalanced(member, K::LeftParen, K::RightParen);
                if (kindAt(member) == K::Colon)
                {
                    while (member < end && kindAt(member) != K::LeftBrace)
                    {
                        ++member;
                    }
                }
                member =
                    kindAt(member) == K::LeftBrace ? skipBalanced(member, K::LeftBrace, K::RightBrace) : member + 1;
                continue;
            }
            // EN: MM1. The signature of a public instance method (the call operator `operator()` is op_Call): its
            //     C++ mirror declares it when every part has a C++ spelling (a builtin or void result; builtin,
            //     pointer, struct or C++ record parameters, `in` as `const T&` and `ref` as `T&`).
            // ES: MM1. La firma de un metodo de instancia publico (el operador de llamada es op_Call): su espejo C++
            //     la declara cuando cada parte tiene escritura C++.
            const auto captureMethod = [&](std::string name, std::size_t open)
            {
                if (isStatic || !isPublic || !field.arrayExtents.empty())
                {
                    return;
                }
                if (!field.templateArguments.empty())
                {
                    return; // L-109: a specialization result is not mirrored.
                }
                NativeTypeShape::Method method;
                method.sourceFileId = tokens[open].range().begin().fileId().value();
                method.sourceOffset = tokens[open].range().begin().offset();
                method.name = std::move(name);
                // MM2: a result that is not a builtin scalar is spelled as a parameter. / Se escribe como un parametro.
                if (field.pointerDepth != 0 || !field.structure.empty() || returnReference)
                {
                    NativeTypeShape::Parameter result;
                    result.builtin = field.builtin;
                    result.structure = field.structure;
                    result.pointerDepth = field.pointerDepth;
                    result.pointeeConst = field.pointeeConst;
                    result.reference = returnReference;
                    result.constReference = returnConstReference;
                    method.result = std::move(result);
                }
                else
                {
                    method.returnBuiltin = field.builtin == "void" ? std::string() : field.builtin;
                }
                method.isConst = isReadonly;
                const std::size_t close = skipBalanced(open, K::LeftParen, K::RightParen) - 1;
                std::size_t at = open + 1;
                while (at < close)
                {
                    NativeTypeShape::Parameter parameter;
                    if (kindAt(at) == K::KwIn)
                    {
                        parameter.reference = parameter.constReference = true;
                        ++at;
                    }
                    else if (kindAt(at) == K::Identifier && tokens[at].lexeme() == "ref" &&
                             kindAt(at + 1) != K::Comma && kindAt(at + 1) != K::RightParen)
                    {
                        parameter.reference = true;
                        ++at;
                    }
                    if (const auto builtin = nativeBuiltinCppName(kindAt(at)); !builtin.empty() && builtin != "void")
                    {
                        parameter.builtin = std::string(builtin);
                        ++at;
                    }
                    else if (kindAt(at) == K::Identifier)
                    {
                        const auto isQualifiedSegment = [&](std::size_t pos)
                        {
                            if (pos >= tokens.size())
                            {
                                return false;
                            }
                            if (tokens[pos].kind() == K::Identifier)
                            {
                                return true;
                            }
                            const auto text = tokens[pos].lexeme();
                            return !text.empty() &&
                                   (std::isalpha(static_cast<unsigned char>(text.front())) || text.front() == '_') &&
                                   std::all_of(text.begin(), text.end(),
                                               [](char c)
                                               {
                                                   return std::isalnum(static_cast<unsigned char>(c)) || c == '_';
                                               });
                        };
                        parameter.structure = std::string(tokens[at].lexeme());
                        ++at;
                        while (kindAt(at) == K::Dot && isQualifiedSegment(at + 1))
                        {
                            parameter.structure += "." + std::string(tokens[at + 1].lexeme());
                            at += 2;
                        }
                        // L-146: `in std.pair<int, float> p`. / Una especializacion de plantilla C++.
                        if (kindAt(at) == K::Less && !readTemplateArguments(at, parameter.templateArguments))
                        {
                            return;
                        }
                    }
                    else
                    {
                        return;
                    }
                    // MM2: `T const* p`. / Un apuntado const.
                    if (kindAt(at) == K::KwConst && kindAt(at + 1) == K::Star)
                    {
                        parameter.pointeeConst = true;
                        ++at;
                    }
                    while (kindAt(at) == K::Star)
                    {
                        ++parameter.pointerDepth;
                        ++at;
                    }
                    if (kindAt(at) != K::Identifier)
                    {
                        return;
                    }
                    ++at;
                    method.parameters.push_back(std::move(parameter));
                    if (kindAt(at) == K::Comma)
                    {
                        ++at;
                    }
                    else if (at != close)
                    {
                        return;
                    }
                }
                shape.methods.push_back(std::move(method));
            };
            if (knownType && kindAt(member) == K::KwOperator)
            {
                // CO1: `T operator()(...)` is the call operator; another operator is a static method. / Otro
                //     operador es un metodo estatico.
                if (kindAt(member + 1) == K::LeftParen && kindAt(member + 2) == K::RightParen &&
                    kindAt(member + 3) == K::LeftParen)
                {
                    captureMethod("op_Call", member + 3);
                }
                while (member < end && kindAt(member) != K::LeftBrace && kindAt(member) != K::Semicolon &&
                       kindAt(member) != K::FatArrow)
                {
                    ++member;
                }
                if (kindAt(member) == K::FatArrow)
                {
                    while (member < end && kindAt(member) != K::Semicolon)
                    {
                        ++member;
                    }
                }
                member =
                    kindAt(member) == K::LeftBrace ? skipBalanced(member, K::LeftBrace, K::RightBrace) : member + 1;
                continue;
            }
            // EN: L-106. An indexer (`ref float this[int n] { ... }`, `T this[int i] => ...;`) has no storage: it does
            //     not change the layout and the mirror does not declare it.
            // ES: L-106. Un indexador no tiene almacenamiento: no cambia el layout y el espejo no lo declara.
            if (knownType && kindAt(member) == K::KwThis && kindAt(member + 1) == K::LeftBracket)
            {
                member = skipBalanced(member + 1, K::LeftBracket, K::RightBracket);
                if (kindAt(member) == K::FatArrow)
                {
                    while (member < end && kindAt(member) != K::Semicolon)
                    {
                        ++member;
                    }
                }
                member =
                    kindAt(member) == K::LeftBrace ? skipBalanced(member, K::LeftBrace, K::RightBrace) : member + 1;
                continue;
            }
            // EN: L-110. A method named by a contextual keyword (`set`, `get`, `add`, `remove`, `value`...) is a method
            //     name: SuperTuxKart UserPointer::set(PhysicalObject*).
            // ES: L-110. Un metodo nombrado con una palabra clave contextual es un nombre de metodo.
            const bool contextualMethodName = kindAt(member) != K::Identifier && member < tokens.size() &&
                                              (kindAt(member + 1) == K::LeftParen || kindAt(member + 1) == K::Less) &&
                                              [&]
            {
                const auto text = tokens[member].lexeme();
                return !text.empty() &&
                       (std::isalpha(static_cast<unsigned char>(text.front())) || text.front() == '_') &&
                       std::all_of(text.begin(), text.end(),
                                   [](char c)
                                   {
                                       return std::isalnum(static_cast<unsigned char>(c)) || c == '_';
                                   });
            }();
            if (!knownType || (kindAt(member) != K::Identifier && !contextualMethodName) ||
                (returnReference && kindAt(member + 1) != K::LeftParen)) // MM2: no `ref` field. / Sin campo ref.
            {
                if (shape.unsupported.empty())
                {
                    shape.unsupported = kindAt(member - 1) == K::KwString || kindAt(member) == K::KwString
                                            ? "it has a string field, which owns its storage"
                                            : "it has a member NSC cannot read";
                }
                while (member < end && kindAt(member) != K::Semicolon && kindAt(member) != K::LeftBrace)
                {
                    ++member;
                }
                member =
                    kindAt(member) == K::LeftBrace ? skipBalanced(member, K::LeftBrace, K::RightBrace) : member + 1;
                continue;
            }
            field.name = std::string(tokens[member].lexeme());
            ++member;
            if (kindAt(member) == K::LeftParen || kindAt(member) == K::Less)
            {
                // A method: its body does not change the layout. / Un metodo: su cuerpo no cambia el layout.
                if (kindAt(member) == K::LeftParen)
                {
                    captureMethod(field.name, member); // MM1
                }
                member = kindAt(member) == K::Less ? skipBalanced(member, K::Less, K::Greater) : member;
                member = skipBalanced(member, K::LeftParen, K::RightParen);
                while (member < end && kindAt(member) != K::LeftBrace && kindAt(member) != K::Semicolon &&
                       kindAt(member) != K::FatArrow)
                {
                    ++member;
                }
                if (kindAt(member) == K::FatArrow)
                {
                    while (member < end && kindAt(member) != K::Semicolon)
                    {
                        ++member;
                    }
                }
                member =
                    kindAt(member) == K::LeftBrace ? skipBalanced(member, K::LeftBrace, K::RightBrace) : member + 1;
                continue;
            }
            if (kindAt(member) == K::LeftBrace || kindAt(member) == K::FatArrow)
            {
                if (shape.unsupported.empty())
                {
                    shape.unsupported = "it has a property";
                }
                if (kindAt(member) == K::FatArrow)
                {
                    while (member < end && kindAt(member) != K::Semicolon)
                    {
                        ++member;
                    }
                }
                member =
                    kindAt(member) == K::LeftBrace ? skipBalanced(member, K::LeftBrace, K::RightBrace) : member + 1;
                continue;
            }
            // A field, possibly with an initializer. / Un campo, quiza con inicializador.
            while (member < end && kindAt(member) != K::Semicolon)
            {
                ++member;
            }
            ++member;
            if (!isStatic)
            {
                shape.fields.push_back(std::move(field));
            }
        }
        std::string key;
        for (const auto& segment : shape.namespaceSegments)
        {
            key += segment + ".";
        }
        for (const auto& segment : shape.containingTypes)
        {
            key += segment + "."; // NT1
        }
        key += shape.name;
        // NT1: the body is scanned next for the types nested in it (`private struct SaveValue` inside a class);
        //     its closing brace leaves the type scope. / El cuerpo se recorre despues para sus tipos anidados.
        typeBlocks.push_back(depth);
        currentTypes.push_back(shape.name);
        shapes.emplace(std::move(key), std::move(shape));
        ++depth;
        index = position;
    }
}

class CppTemplateUseRewriter final
{
public:
    struct Position
    {
        std::size_t index = 0;
        // The token at index is `>>` and its first `>` closed an inner list. / Su primer `>` cerro una lista interna.
        bool half = false;
    };

    struct Use
    {
        std::size_t nameIndex = 0;
        std::size_t closeIndex = 0;
        Position next;
        std::string name;
        std::optional<std::string> usr;
        bool failed = false;
        // T19-005: the type an alias template names. / El tipo que nombra una plantilla alias.
        std::optional<interop::CppTemplateAliasTarget> alias;
        // L-096: `std.make_shared<NsClass>(args...)` rewritten to `__nsc_rt.<helper>(new NsClass(args...))`.
        std::string makeSharedClassHelper;
        std::size_t makeSharedTypeStart = 0;
        std::size_t makeSharedTypeEnd = 0;
        std::size_t makeSharedOpenParen = 0;
    };

    struct Specialization
    {
        std::string name;
        std::optional<std::string> usr;
        std::optional<interop::CppTemplateAliasTarget> alias;
    };

    using Instantiate = std::function<std::optional<Specialization>(
        const std::string& qualifiedName, bool function, const std::vector<interop::CppTemplateArgument>& arguments,
        SourceRange range)>;
    using TypeUsr = std::function<std::optional<std::string>(const std::string& dottedName)>;
    // T13-007: a NativeSharp struct by name, or why it cannot be an argument. / Un struct NativeSharp, o por que no.
    // NA2: `pointer` when the argument is a pointer to the struct. / Cuando el argumento es un puntero al struct.
    using NativeStruct =
        std::function<std::optional<std::variant<std::shared_ptr<const interop::CppNativeStruct>, std::string>>(
            const std::string& dottedName, bool pointer)>;
    using Reject = std::function<void(SourceRange, std::string)>;

    CppTemplateUseRewriter(std::span<const lexer::Token> tokens, const std::map<std::string, bool>& templates,
                           Instantiate instantiate, TypeUsr typeUsr, NativeStruct nativeStruct = {}, Reject reject = {})
        : tokens_(tokens), templates_(templates), instantiate_(std::move(instantiate)), typeUsr_(std::move(typeUsr)),
          nativeStruct_(std::move(nativeStruct)), reject_(std::move(reject))
    {
    }

    using DeferUnboundPack = std::function<bool(const std::string& qualifiedName, std::size_t explicitCount)>;

    CppTemplateUseRewriter& deferUnboundPack(DeferUnboundPack value)
    {
        deferUnboundPack_ = std::move(value);
        return *this;
    }

    using DeduceClass = std::function<std::optional<Specialization>(
        const std::string& qualifiedName, const std::vector<interop::CppTemplateArgument>& arguments)>;

    CppTemplateUseRewriter& deduceClass(DeduceClass value)
    {
        deduceClass_ = std::move(value);
        return *this;
    }

    using PreDeduce = std::function<void(const std::string& qualifiedName,
                                         const std::vector<interop::CppTemplateArgument>& explicitArguments,
                                         const std::vector<interop::CppTemplateArgument>& callArguments)>;

    CppTemplateUseRewriter& preDeduce(PreDeduce value)
    {
        preDeduce_ = std::move(value);
        return *this;
    }

    // NSMeta X4-06: the builtin type of a field of a struct the unit does not declare (a precompiled producer's, from
    //     its published surface), or empty. / El tipo builtin de un campo de un struct que la unidad no declara.
    using FieldType = std::function<std::string(std::string_view typeName, std::string_view member)>;

    CppTemplateUseRewriter& fieldType(FieldType value)
    {
        fieldType_ = std::move(value);
        return *this;
    }

    // NA5: the builtin scalar an imported C/C++ alias names (`GLfloat` of a C library of the project), or empty.
    //     / El escalar builtin que nombra un alias C/C++ importado, o vacio.
    using BuiltinAlias = std::function<std::string(const std::string& dottedName)>;

    CppTemplateUseRewriter& builtinAlias(BuiltinAlias value)
    {
        builtinAlias_ = std::move(value);
        return *this;
    }

    // L08: file-local NativeSharp `using Alias = Target;` directives in the current unit.
    using LocalAliasMap = std::unordered_map<std::string, std::string>;

    CppTemplateUseRewriter& localAliases(const LocalAliasMap* value)
    {
        localAliases_ = value;
        return *this;
    }

    // B-T01-01: resolve an `extern C delegate` type name to a FunctionPointer CppTemplateArgument.
    using ExternCDelegateArg =
        std::function<std::optional<interop::CppTemplateArgument>(const std::string& dottedName)>;

    CppTemplateUseRewriter& externCDelegateArg(ExternCDelegateArg value)
    {
        externCDelegateArg_ = std::move(value);
        return *this;
    }

    // L-096: instantiate `std::shared_ptr<ClassMirror>` and return `__make_shared_class__t<hash>`.
    using MakeSharedClass = std::function<std::optional<std::string>(const interop::CppNativeStruct&, SourceRange)>;

    CppTemplateUseRewriter& makeSharedClass(MakeSharedClass value)
    {
        makeSharedClass_ = std::move(value);
        return *this;
    }

    static std::string_view builtinNameFromSpelling(std::string_view spelling)
    {
        if (spelling == "bool")
        {
            return "bool";
        }
        if (spelling == "sbyte")
        {
            return "signed char";
        }
        if (spelling == "byte")
        {
            return "unsigned char";
        }
        if (spelling == "short")
        {
            return "short";
        }
        if (spelling == "ushort")
        {
            return "unsigned short";
        }
        if (spelling == "char")
        {
            return "wchar_t"; // NS char is UTF-16: Windows wchar_t
        }
        if (spelling == "int")
        {
            return "int";
        }
        if (spelling == "uint")
        {
            return "unsigned int";
        }
        if (spelling == "long" || spelling == "nint")
        {
            return "long long";
        }
        if (spelling == "ulong" || spelling == "nuint")
        {
            return "unsigned long long";
        }
        if (spelling == "float")
        {
            return "float";
        }
        if (spelling == "double")
        {
            return "double";
        }
        if (spelling == "void")
        {
            return "void";
        }
        return {};
    }

    // A specialization use whose qualified name starts at index, or nullopt when the tokens are not one.
    std::optional<Use> match(std::size_t index, unsigned depth = 0) const
    {
        if (depth > 32 || index >= tokens_.size() || tokens_[index].kind() != lexer::TokenKind::Identifier)
        {
            return std::nullopt;
        }
        std::string path(tokens_[index].lexeme());
        std::size_t last = index;
        std::size_t position = index + 1;
        // X2: `std.set`, `std.string` (a keyword after a dot names a namespace member). / Una palabra clave tras un
        //     punto nombra un miembro de namespace.
        while (position + 1 < tokens_.size() && tokens_[position].kind() == lexer::TokenKind::Dot &&
               (tokens_[position + 1].kind() == lexer::TokenKind::Identifier ||
                tokens_[position + 1].kind() == lexer::TokenKind::KwSet ||
                tokens_[position + 1].kind() == lexer::TokenKind::KwGet ||
                tokens_[position + 1].kind() == lexer::TokenKind::KwString))
        {
            path += '.';
            path += tokens_[position + 1].lexeme();
            last = position + 1;
            position += 2;
        }
        // EN: STL (CTAD). `new ns.Template(literals...)` without template arguments: Clang deduces the class
        //     template's arguments from the literals' types with its deduction guides (`new std.pair(40, 2)` is a
        //     `pair<int, int>`), and the name is replaced by that specialization. Other arguments keep the tokens.
        // ES: STL (CTAD). Clang deduce los argumentos de la plantilla de clase de los tipos de los literales.
        if (position < tokens_.size() && tokens_[position].kind() == lexer::TokenKind::LeftParen && deduceClass_ &&
            index > 0 && tokens_[index - 1].kind() == lexer::TokenKind::KwNew)
        {
            if (const auto found = templates_.find(path); found != templates_.end() && !found->second)
            {
                std::vector<interop::CppTemplateArgument> arguments;
                const bool literals = callArgumentTypes(index, position, arguments);
                std::string qualified;
                for (std::size_t start = 0; start <= path.size();)
                {
                    const auto end = path.find('.', start);
                    if (!qualified.empty())
                    {
                        qualified += "::";
                    }
                    qualified += path.substr(start, end == std::string::npos ? std::string::npos : end - start);
                    if (end == std::string::npos)
                    {
                        break;
                    }
                    start = end + 1;
                }
                if (literals)
                {
                    if (const auto specialization = deduceClass_(qualified, arguments))
                    {
                        Use use;
                        use.nameIndex = last;
                        use.closeIndex = last;
                        use.next = Position{last + 1, false};
                        use.name = specialization->name;
                        use.usr = specialization->usr;
                        return use;
                    }
                }
            }
        }
        if (position >= tokens_.size() || tokens_[position].kind() != lexer::TokenKind::Less)
        {
            return std::nullopt;
        }
        const auto found = templates_.find(path);
        if (found == templates_.end())
        {
            return std::nullopt;
        }
        std::string qualified;
        for (std::size_t start = 0; start <= path.size();)
        {
            const auto end = path.find('.', start);
            if (!qualified.empty())
            {
                qualified += "::";
            }
            qualified += path.substr(start, end == std::string::npos ? std::string::npos : end - start);
            if (end == std::string::npos)
            {
                break;
            }
            start = end + 1;
        }
        // L-096: `std::shared_ptr<NsClass>`, `std::weak_ptr<NsClass>`, and `std::make_shared<NsClass>(...)` allow an
        //     opaque NativeSharp class mirror as their element type argument.
        // EN: L-096. `std::unique_ptr<NsClass>` too: the mirror source specializes `std::default_delete` for the
        //     class mirror with the runtime `__nsc_destroy_class_object`.
        // ES: L-096. Tambien `std::unique_ptr<NsClass>`: la fuente de espejos especializa `std::default_delete` para el
        //     espejo de la clase con `__nsc_destroy_class_object`.
        const bool isSharedOrWeakPtr =
            !found->second &&
            (qualified == "std::shared_ptr" || qualified == "std::weak_ptr" || qualified == "std::unique_ptr");
        const bool isMakeShared = found->second && qualified == "std::make_shared";
        std::vector<interop::CppTemplateArgument> arguments;
        Position cursor{position + 1, false};
        std::optional<Position> closed;
        std::size_t closeIndex = 0;
        if (cursor.index < tokens_.size() && tokens_[cursor.index].kind() == lexer::TokenKind::Greater)
        {
            closeIndex = cursor.index;
            closed = Position{cursor.index + 1, false};
        }
        while (!closed)
        {
            const bool allowOpaqueClass = (isSharedOrWeakPtr || isMakeShared) && arguments.empty();
            auto argument = parseArgument(cursor, depth, allowOpaqueClass);
            if (!argument)
            {
                return std::nullopt;
            }
            if (argument->failed)
            {
                Use use;
                use.failed = true;
                return use;
            }
            arguments.push_back(std::move(argument->value));
            cursor = argument->next;
            if (cursor.index >= tokens_.size())
            {
                return std::nullopt;
            }
            const auto kind = tokens_[cursor.index].kind();
            if (cursor.half)
            {
                closeIndex = cursor.index;
                closed = Position{cursor.index + 1, false};
            }
            else if (kind == lexer::TokenKind::Greater)
            {
                closeIndex = cursor.index;
                closed = Position{cursor.index + 1, false};
            }
            else if (kind == lexer::TokenKind::GreaterGreater)
            {
                closeIndex = cursor.index;
                closed = Position{cursor.index, true};
            }
            else if (kind == lexer::TokenKind::Comma)
            {
                cursor = Position{cursor.index + 1, false};
            }
            else
            {
                return std::nullopt;
            }
        }
        Use use;
        use.nameIndex = last;
        use.closeIndex = closeIndex;
        use.next = *closed;
        // L-096: `std.make_shared<NsClass>(args...)` allocates and constructs the NativeSharp class via `new NsClass`
        //     and wraps it in `std::shared_ptr<ClassMirror>` with the runtime `__nsc_destroy_class_object` deleter.
        if (isMakeShared && makeSharedClass_ && arguments.size() == 1 &&
            arguments[0].kind == interop::CppTemplateArgument::Kind::NativeStruct && arguments[0].nativeStruct &&
            arguments[0].nativeStruct->isClass && arguments[0].pointerDepth == 0 && closed->index < tokens_.size() &&
            !closed->half && tokens_[closed->index].kind() == lexer::TokenKind::LeftParen)
        {
            const SourceRange range(tokens_[last].range().begin(), tokens_[closeIndex].range().end());
            const auto helper = makeSharedClass_(*arguments[0].nativeStruct, range);
            if (!helper)
            {
                use.failed = true;
                return use;
            }
            use.makeSharedClassHelper = *helper;
            use.makeSharedTypeStart = position + 1;
            use.makeSharedTypeEnd = closeIndex;
            use.makeSharedOpenParen = closed->index;
            return use;
        }
        // STL: a call to a function template whose pack the explicit arguments do not bind (`make_unique<T>(a)`)
        //     is not instantiated here: the call deduces the rest from its arguments (T13-005, with the explicit
        //     ones). / Una llamada cuyo paquete no fijan los explicitos deduce el resto de sus argumentos.
        if (found->second && deferUnboundPack_ && closed->index < tokens_.size() && !closed->half &&
            tokens_[closed->index].kind() == lexer::TokenKind::LeftParen &&
            deferUnboundPack_(qualified, arguments.size()))
        {
            // STL: with literal or typed-local arguments the call is deduced now, so its specialization exists when
            //     the members are imported (`make_unique<T>(42)` constructs its result in place); the call itself
            //     still binds in the deduction round. / Con argumentos literales o locales tipados la llamada se
            //     deduce ahora, para que su especializacion exista al importar los miembros.
            std::vector<interop::CppTemplateArgument> callArguments;
            if (preDeduce_ && callArgumentTypes(index, closed->index, callArguments))
            {
                // A local written without `ref`/`in` is passed as a value, as the deduction round passes it.
                //     Un local escrito sin `ref`/`in` se pasa como valor, como en la ronda de deduccion.
                for (auto& argument : callArguments)
                {
                    argument.lvalue = argument.integralUnsigned;
                    argument.integralUnsigned = false;
                }
                preDeduce_(qualified, arguments, callArguments);
            }
            return std::nullopt;
        }
        const SourceRange range(tokens_[last].range().begin(), tokens_[closeIndex].range().end());
        const auto specialization = instantiate_(qualified, found->second, arguments, range);
        if (!specialization)
        {
            use.failed = true;
        }
        else
        {
            use.name = specialization->name;
            use.usr = specialization->usr;
            use.alias = specialization->alias;
        }
        return use;
    }

    // STL: the types of a call's arguments when each is a literal or a local declared before with an explicit builtin
    //     type (an lvalue); false otherwise. `open` is the index of the call's `(`, `start` the use's first token.
    //     Los tipos de los argumentos de una llamada cuando cada uno es un literal o un local tipado.
    bool callArgumentTypes(std::size_t start, std::size_t open,
                           std::vector<interop::CppTemplateArgument>& arguments) const
    {
        const std::size_t index = start;
        std::size_t cursor = open + 1;
        bool literals = true;
        while (literals && cursor < tokens_.size() && tokens_[cursor].kind() != lexer::TokenKind::RightParen)
        {
            interop::CppTemplateArgument argument;
            // `ref x` / `in x`: the local as a place (an lvalue). / El local como lugar.
            bool place = false;
            if ((tokens_[cursor].kind() == lexer::TokenKind::KwIn ||
                 (tokens_[cursor].kind() == lexer::TokenKind::Identifier && tokens_[cursor].lexeme() == "ref")) &&
                cursor + 1 < tokens_.size() && tokens_[cursor + 1].kind() == lexer::TokenKind::Identifier)
            {
                place = true;
                argument.constQualified = tokens_[cursor].kind() == lexer::TokenKind::KwIn; // `in`: readonly
                ++cursor;
            }
            // EN: An arithmetic expression over literals and typed locals (`a + 1`, `2.0 * b`) is a prvalue of the
            //     type C++'s usual arithmetic conversions give it.
            // ES: Una expresion aritmetica sobre literales y locales tipados es un prvalue del tipo que le dan las
            //     conversiones aritmeticas usuales de C++.
            if (!place)
            {
                std::size_t end = cursor;
                for (std::size_t depth = 0; end < tokens_.size(); ++end)
                {
                    const auto kind = tokens_[end].kind();
                    if (kind == lexer::TokenKind::LeftParen)
                    {
                        ++depth;
                    }
                    else if (kind == lexer::TokenKind::RightParen)
                    {
                        if (depth == 0)
                        {
                            break;
                        }
                        --depth;
                    }
                    else if (kind == lexer::TokenKind::Comma && depth == 0)
                    {
                        break;
                    }
                }
                if (end > cursor + 1)
                {
                    const std::string builtin = arithmeticType(index, cursor, end);
                    if (builtin.empty())
                    {
                        literals = false;
                        break;
                    }
                    argument.builtin = builtin;
                    arguments.push_back(std::move(argument));
                    cursor = end;
                    if (cursor < tokens_.size() && tokens_[cursor].kind() == lexer::TokenKind::Comma)
                    {
                        ++cursor;
                    }
                    else if (cursor >= tokens_.size() || tokens_[cursor].kind() != lexer::TokenKind::RightParen)
                    {
                        literals = false;
                    }
                    continue;
                }
            }
            const auto& token = tokens_[cursor];
            const auto text = token.lexeme();
            switch (token.kind())
            {
            case lexer::TokenKind::IntegerLiteral:
                argument.builtin = "int";
                break;
            case lexer::TokenKind::FloatingLiteral:
                argument.builtin = !text.empty() && (text.back() == 'f' || text.back() == 'F') ? "float" : "double";
                break;
            case lexer::TokenKind::KwTrue:
            case lexer::TokenKind::KwFalse:
                argument.builtin = "bool";
                break;
            case lexer::TokenKind::StringLiteral:
                argument.builtin = "const char";
                argument.pointerDepth = 1;
                break;
            case lexer::TokenKind::Identifier:
            {
                // STL (CTAD): a local declared before with an explicit builtin type (`int a = 40;`), the
                //     nearest such declaration of that name in the unit; an lvalue, as C++ passes it.
                //     Un local declarado antes con un tipo builtin explicito, la declaracion mas cercana.
                const std::string builtin = typedLocal(index, text);
                literals = !builtin.empty();
                argument.builtin = builtin;
                argument.lvalue = true;
                break;
            }
            default:
                literals = false;
                break;
            }
            if (!literals)
            {
                break;
            }
            argument.integralUnsigned = place; // marks a written place for preDeduce / marca un lugar escrito
            arguments.push_back(std::move(argument));
            ++cursor;
            if (cursor < tokens_.size() && tokens_[cursor].kind() == lexer::TokenKind::Comma)
            {
                ++cursor;
            }
            else if (cursor >= tokens_.size() || tokens_[cursor].kind() != lexer::TokenKind::RightParen)
            {
                literals = false;
            }
        }
        return literals && !arguments.empty() && cursor < tokens_.size() &&
               tokens_[cursor].kind() == lexer::TokenKind::RightParen;
    }

private:
    static std::string_view builtinOf(lexer::TokenKind kind)
    {
        switch (kind)
        {
        case lexer::TokenKind::KwBool:
            return "bool";
        case lexer::TokenKind::KwSByte:
            return "signed char";
        case lexer::TokenKind::KwByte:
            return "unsigned char";
        case lexer::TokenKind::KwShort:
            return "short";
        case lexer::TokenKind::KwUShort:
            return "unsigned short";
        case lexer::TokenKind::KwChar:
            return "wchar_t"; // NS char is UTF-16: Windows wchar_t
        case lexer::TokenKind::KwInt:
            return "int";
        case lexer::TokenKind::KwUInt:
            return "unsigned int";
        case lexer::TokenKind::KwLong:
            return "long long";
        case lexer::TokenKind::KwULong:
            return "unsigned long long";
        case lexer::TokenKind::KwFloat:
            return "float";
        case lexer::TokenKind::KwDouble:
            return "double";
        default:
            return {};
        }
    }

    // The C++ builtin type of the nearest earlier local `<builtin> name = ...;` or `<builtin> name;` of the unit,
    //     or empty. / El tipo builtin C++ del local anterior mas cercano con ese nombre, o vacio.
    std::string typedLocal(std::size_t index, std::string_view text) const
    {
        for (std::size_t back = index; back-- > 1;)
        {
            if (tokens_[back].kind() != lexer::TokenKind::Identifier || tokens_[back].lexeme() != text ||
                back + 1 >= tokens_.size())
            {
                continue;
            }
            const auto after = tokens_[back + 1].kind();
            // X4/STL: a parameter `<builtin> name` (`,` or `)` after it). / Un parametro `<builtin> name`.
            if ((after == lexer::TokenKind::Comma || after == lexer::TokenKind::RightParen) &&
                !builtinOf(tokens_[back - 1].kind()).empty())
            {
                return std::string(builtinOf(tokens_[back - 1].kind()));
            }
            if (after != lexer::TokenKind::Equal && after != lexer::TokenKind::Semicolon)
            {
                continue;
            }
            // X4/STL: `var name = <expression>;` has the type of an arithmetic expression over literals and typed
            //     names (`var k = 40;` is int). / `var name = expr;` tiene el tipo de su expresion aritmetica.
            if (tokens_[back - 1].kind() == lexer::TokenKind::KwVar && after == lexer::TokenKind::Equal)
            {
                std::size_t end = back + 2;
                while (end < tokens_.size() && tokens_[end].kind() != lexer::TokenKind::Semicolon)
                {
                    ++end;
                }
                return end < tokens_.size() && end > back + 2 ? arithmeticType(back, back + 2, end) : std::string{};
            }
            return std::string(builtinOf(tokens_[back - 1].kind()));
        }
        return {};
    }

    // The builtin result of the only function of the unit declared `<builtin> name(`, or empty (none, several, or a
    //     non-builtin result). / El resultado builtin de la unica funcion de la unidad declarada asi, o vacio.
    std::string functionResult(std::string_view text) const
    {
        std::string found;
        for (std::size_t at = 1; at + 1 < tokens_.size(); ++at)
        {
            if (tokens_[at].kind() != lexer::TokenKind::Identifier || tokens_[at].lexeme() != text ||
                tokens_[at + 1].kind() != lexer::TokenKind::LeftParen)
            {
                continue;
            }
            const std::string_view builtin = builtinOf(tokens_[at - 1].kind());
            if (builtin.empty())
            {
                continue;
            }
            if (!found.empty() && found != builtin)
            {
                return {};
            }
            found = std::string(builtin);
        }
        return found;
    }

    // EN: STL. The builtin type of `owner.member`: owner is a local declared before with a type of the unit
    //     (`S s;`) or that type's name itself (`K.n`, a static or const field); the field is declared in that class
    //     or struct of the unit as `<builtin> member` (`;` or `=` after it). Empty otherwise.
    // ES: STL. El tipo builtin de `owner.member`: owner es un local declarado antes con un tipo de la unidad o el
    //     nombre de ese tipo; el campo se declara en esa clase o struct de la unidad como `<builtin> member`.
    std::string memberType(std::size_t index, std::string_view owner, std::string_view member) const
    {
        std::string_view typeName = owner;
        for (std::size_t back = index; back-- > 1;)
        {
            if (tokens_[back].kind() != lexer::TokenKind::Identifier || tokens_[back].lexeme() != owner ||
                back + 1 >= tokens_.size())
            {
                continue;
            }
            const auto after = tokens_[back + 1].kind();
            if (after != lexer::TokenKind::Equal && after != lexer::TokenKind::Semicolon)
            {
                continue;
            }
            if (tokens_[back - 1].kind() == lexer::TokenKind::Identifier)
            {
                typeName = tokens_[back - 1].lexeme();
            }
            break;
        }
        std::string found;
        bool declared = false;
        for (std::size_t at = 0; at + 1 < tokens_.size(); ++at)
        {
            if ((tokens_[at].kind() != lexer::TokenKind::KwClass && tokens_[at].kind() != lexer::TokenKind::KwStruct) ||
                tokens_[at + 1].kind() != lexer::TokenKind::Identifier || tokens_[at + 1].lexeme() != typeName)
            {
                continue;
            }
            declared = true;
            std::size_t open = at + 2;
            while (open < tokens_.size() && tokens_[open].kind() != lexer::TokenKind::LeftBrace &&
                   tokens_[open].kind() != lexer::TokenKind::Semicolon)
            {
                ++open;
            }
            if (open >= tokens_.size() || tokens_[open].kind() != lexer::TokenKind::LeftBrace)
            {
                continue;
            }
            std::size_t depth = 0;
            for (std::size_t body = open; body < tokens_.size(); ++body)
            {
                const auto kind = tokens_[body].kind();
                if (kind == lexer::TokenKind::LeftBrace)
                {
                    ++depth;
                }
                else if (kind == lexer::TokenKind::RightBrace)
                {
                    if (--depth == 0)
                    {
                        break;
                    }
                }
                else if (depth == 1 && kind == lexer::TokenKind::Identifier && tokens_[body].lexeme() == member &&
                         body + 1 < tokens_.size() &&
                         (tokens_[body + 1].kind() == lexer::TokenKind::Semicolon ||
                          tokens_[body + 1].kind() == lexer::TokenKind::Equal))
                {
                    const std::string_view builtin = builtinOf(tokens_[body - 1].kind());
                    if (builtin.empty() || (!found.empty() && found != builtin))
                    {
                        return {};
                    }
                    found = std::string(builtin);
                }
            }
        }
        // NSMeta X4-06: a type the unit does not declare (a published template of a precompiled library reads a
        //     struct of its producer): its field from the producer's published surface. / Un tipo que la unidad no
        //     declara: su campo desde la superficie publicada del productor.
        if (!declared && found.empty() && fieldType_)
        {
            return fieldType_(typeName, member);
        }
        return found;
    }

    // EN: The type of an arithmetic expression [begin, end) over literals and typed locals, by C++'s usual
    //     arithmetic conversions (a comparison or logical operator outside parentheses gives bool); empty when the
    //     expression has anything else (a call, a member, a string).
    // ES: El tipo de una expresion aritmetica sobre literales y locales tipados, por las conversiones aritmeticas
    //     usuales de C++; vacio si la expresion tiene otra cosa.
    std::string arithmeticType(std::size_t index, std::size_t begin, std::size_t end) const
    {
        static constexpr std::string_view ranks[] = {"int", "unsigned int", "long long", "unsigned long long"};
        std::size_t rank = 0;
        bool isFloat = false;
        bool isDouble = false;
        bool isBool = false;
        bool operand = false;
        std::size_t depth = 0;
        const auto take = [&](std::string_view type)
        {
            operand = true;
            if (type == "double")
            {
                isDouble = true;
            }
            else if (type == "float")
            {
                isFloat = true;
            }
            else
            {
                for (std::size_t at = 0; at < std::size(ranks); ++at)
                {
                    if (ranks[at] == type && at > rank)
                    {
                        rank = at;
                    }
                }
            }
        };
        for (std::size_t at = begin; at < end; ++at)
        {
            const auto& token = tokens_[at];
            switch (token.kind())
            {
            case lexer::TokenKind::IntegerLiteral:
                take("int");
                break;
            case lexer::TokenKind::FloatingLiteral:
            {
                const auto text = token.lexeme();
                take(!text.empty() && (text.back() == 'f' || text.back() == 'F') ? "float" : "double");
                break;
            }
            case lexer::TokenKind::KwTrue:
            case lexer::TokenKind::KwFalse:
                take("int");
                break;
            case lexer::TokenKind::Identifier:
            {
                // EN: STL. A call of a function of the unit declared with a builtin result (`int next()`) has that
                //     type; its arguments are not inspected. A member or qualified name is not read here.
                // ES: STL. La llamada a una funcion de la unidad declarada con resultado builtin tiene ese tipo; sus
                //     argumentos no se inspeccionan. Un miembro o nombre calificado no se lee aqui.
                if (at + 1 < end && tokens_[at + 1].kind() == lexer::TokenKind::LeftParen &&
                    (at == 0 || tokens_[at - 1].kind() != lexer::TokenKind::Dot))
                {
                    const std::string type = functionResult(token.lexeme());
                    if (type.empty())
                    {
                        return {};
                    }
                    take(type);
                    std::size_t close = at + 1;
                    for (std::size_t nested = 0; close < end; ++close)
                    {
                        if (tokens_[close].kind() == lexer::TokenKind::LeftParen)
                        {
                            ++nested;
                        }
                        else if (tokens_[close].kind() == lexer::TokenKind::RightParen && --nested == 0)
                        {
                            break;
                        }
                    }
                    if (close >= end)
                    {
                        return {};
                    }
                    at = close;
                    break;
                }
                if (at + 1 < end && tokens_[at + 1].kind() == lexer::TokenKind::Dot)
                {
                    // STL: `s.v` / `K.n`, a builtin field of a type of the unit (not a call nor a longer path).
                    //     / Un campo builtin de un tipo de la unidad (no una llamada ni una ruta mas larga).
                    if (at + 2 >= end || tokens_[at + 2].kind() != lexer::TokenKind::Identifier ||
                        (at + 3 < end && (tokens_[at + 3].kind() == lexer::TokenKind::Dot ||
                                          tokens_[at + 3].kind() == lexer::TokenKind::LeftParen)))
                    {
                        return {};
                    }
                    const std::string type = memberType(index, token.lexeme(), tokens_[at + 2].lexeme());
                    if (type.empty())
                    {
                        return {};
                    }
                    take(type);
                    at += 2;
                    break;
                }
                const std::string type = typedLocal(index, token.lexeme());
                if (type.empty())
                {
                    return {};
                }
                take(type);
                break;
            }
            case lexer::TokenKind::LeftParen:
                ++depth;
                break;
            case lexer::TokenKind::RightParen:
                if (depth == 0)
                {
                    return {};
                }
                --depth;
                break;
            case lexer::TokenKind::Plus:
            case lexer::TokenKind::Minus:
            case lexer::TokenKind::Star:
            case lexer::TokenKind::Slash:
            case lexer::TokenKind::Percent:
            case lexer::TokenKind::Amp:
            case lexer::TokenKind::Pipe:
            case lexer::TokenKind::Caret:
            case lexer::TokenKind::Tilde:
            case lexer::TokenKind::LessLess:
            case lexer::TokenKind::GreaterGreater:
                break;
            case lexer::TokenKind::EqualEqual:
            case lexer::TokenKind::BangEqual:
            case lexer::TokenKind::Less:
            case lexer::TokenKind::LessEqual:
            case lexer::TokenKind::Greater:
            case lexer::TokenKind::GreaterEqual:
            case lexer::TokenKind::AmpAmp:
            case lexer::TokenKind::PipePipe:
            case lexer::TokenKind::Bang:
                if (depth != 0)
                {
                    return {};
                }
                isBool = true;
                break;
            default:
                return {};
            }
        }
        if (!operand || depth != 0)
        {
            return {};
        }
        if (isBool)
        {
            return "bool";
        }
        if (isDouble)
        {
            return "double";
        }
        if (isFloat)
        {
            return "float";
        }
        return std::string(ranks[rank]);
    }

    struct Argument
    {
        interop::CppTemplateArgument value;
        Position next;
        bool failed = false;
    };

    std::optional<Argument> parseArgument(Position cursor, unsigned depth, bool allowOpaqueClass = false) const
    {
        if (cursor.half || cursor.index >= tokens_.size())
        {
            return std::nullopt;
        }
        Argument result;
        auto& value = result.value;
        std::size_t index = cursor.index;
        const auto kind = tokens_[index].kind();
        // EN: L-102. `fn(params) -> result` in a template argument list is a C++ function type (the argument of
        //     `std::function<void(irr::video::IImage*)>`): each parameter and the result are template arguments.
        // ES: L-102. `fn(params) -> result` en una lista de argumentos de plantilla es un tipo funcion C++: cada
        //     parametro y el resultado son argumentos de plantilla.
        if (kind == lexer::TokenKind::Identifier && tokens_[index].lexeme() == "fn" && index + 1 < tokens_.size() &&
            tokens_[index + 1].kind() == lexer::TokenKind::LeftParen)
        {
            std::vector<interop::CppTemplateArgument> parameters;
            Position at{index + 2, false};
            if (at.index < tokens_.size() && tokens_[at.index].kind() != lexer::TokenKind::RightParen)
            {
                while (true)
                {
                    const auto parameter = parseArgument(at, depth + 1, true);
                    if (!parameter || parameter->next.half)
                    {
                        return std::nullopt;
                    }
                    if (parameter->failed)
                    {
                        result.failed = true;
                        return result;
                    }
                    if (parameter->value.kind != interop::CppTemplateArgument::Kind::Type &&
                        parameter->value.kind != interop::CppTemplateArgument::Kind::NativeStruct)
                    {
                        return std::nullopt;
                    }
                    parameters.push_back(parameter->value);
                    at = parameter->next;
                    if (at.index < tokens_.size() && tokens_[at.index].kind() == lexer::TokenKind::Comma)
                    {
                        ++at.index;
                        continue;
                    }
                    break;
                }
            }
            if (at.index + 1 >= tokens_.size() || tokens_[at.index].kind() != lexer::TokenKind::RightParen ||
                tokens_[at.index + 1].kind() != lexer::TokenKind::Arrow)
            {
                return std::nullopt;
            }
            at.index += 2;
            const auto resultType = parseArgument(at, depth + 1, true);
            if (!resultType)
            {
                return std::nullopt;
            }
            if (resultType->failed)
            {
                result.failed = true;
                return result;
            }
            if (resultType->value.kind != interop::CppTemplateArgument::Kind::Type &&
                resultType->value.kind != interop::CppTemplateArgument::Kind::NativeStruct)
            {
                return std::nullopt;
            }
            value.kind = interop::CppTemplateArgument::Kind::FunctionPointer;
            value.functionTypeOnly = true;
            value.functionParts.push_back(resultType->value);
            for (auto& parameter : parameters)
            {
                value.functionParts.push_back(std::move(parameter));
            }
            result.next = resultType->next;
            return result;
        }
        const auto builtin = builtinName(kind);
        if (!builtin.empty())
        {
            value.kind = interop::CppTemplateArgument::Kind::Type;
            value.builtin = std::string(builtin);
            ++index;
        }
        else if (kind == lexer::TokenKind::KwTrue || kind == lexer::TokenKind::KwFalse)
        {
            value.kind = interop::CppTemplateArgument::Kind::Boolean;
            value.boolean = kind == lexer::TokenKind::KwTrue;
            result.next = Position{index + 1, false};
            return result;
        }
        else if (kind == lexer::TokenKind::IntegerLiteral ||
                 (kind == lexer::TokenKind::Minus && index + 1 < tokens_.size() &&
                  tokens_[index + 1].kind() == lexer::TokenKind::IntegerLiteral))
        {
            const bool negative = kind == lexer::TokenKind::Minus;
            const auto* number = std::get_if<std::uint64_t>(&tokens_[index + (negative ? 1 : 0)].value());
            // Item 13.6: a positive literal above INT64_MAX is an unsigned argument (`big<18446744073709551615ul>`).
            //     / Un literal positivo mayor que INT64_MAX es un argumento sin signo.
            if (!number || (negative && *number > (std::uint64_t(1) << 63)))
            {
                return std::nullopt;
            }
            value.kind = interop::CppTemplateArgument::Kind::Integral;
            value.integralUnsigned = !negative && *number > std::uint64_t(INT64_MAX);
            value.integral =
                negative ? static_cast<std::int64_t>(std::uint64_t(0) - *number) : static_cast<std::int64_t>(*number);
            result.next = Position{index + (negative ? 2 : 1), false};
            return result;
        }
        else if (kind == lexer::TokenKind::Identifier)
        {
            value.kind = interop::CppTemplateArgument::Kind::Type;
            if (const auto nested = match(index, depth + 1))
            {
                // A function template is not a type argument. / Una plantilla de funcion no es un tipo.
                // T19-005: an alias template that names a builtin scalar. / Una alias que nombra un escalar.
                if (!nested->failed && nested->alias && !nested->alias->builtin.empty() &&
                    !templates_.at(nestedPath(index, nested->nameIndex)))
                {
                    value.builtin = nested->alias->builtin;
                    value.pointerDepth = nested->alias->pointerDepth;
                }
                else if (nested->failed || !nested->usr || templates_.at(nestedPath(index, nested->nameIndex)))
                {
                    result.failed = true;
                    return result;
                }
                else
                {
                    value.recordUsr = nested->usr;
                }
                if (nested->alias)
                {
                    value.pointerDepth = nested->alias->pointerDepth;
                }
                if (nested->next.half)
                {
                    result.next = nested->next;
                    return result;
                }
                index = nested->next.index;
                // B-T01-01: support nested member types after a template specialization (e.g.
                // `std.vector<T>.iterator`).
                while (index + 1 < tokens_.size() && tokens_[index].kind() == lexer::TokenKind::Dot &&
                       tokens_[index + 1].kind() == lexer::TokenKind::Identifier)
                {
                    value.nestedMembers.emplace_back(tokens_[index + 1].lexeme());
                    index += 2;
                }
            }
            else
            {
                const std::size_t start = index;
                std::string path(tokens_[index].lexeme());
                ++index;
                // TA1: as in the template name (X2), a keyword after a dot names a namespace member, so
                //     `std.string` is one argument. / Como en el nombre de plantilla (X2), una palabra clave tras un
                //     punto nombra un miembro de namespace, asi `std.string` es un solo argumento.
                while (index + 1 < tokens_.size() && tokens_[index].kind() == lexer::TokenKind::Dot &&
                       (tokens_[index + 1].kind() == lexer::TokenKind::Identifier ||
                        tokens_[index + 1].kind() == lexer::TokenKind::KwSet ||
                        tokens_[index + 1].kind() == lexer::TokenKind::KwGet ||
                        tokens_[index + 1].kind() == lexer::TokenKind::KwString))
                {
                    path += '.';
                    path += tokens_[index + 1].lexeme();
                    index += 2;
                }
                // L08: expand file-local `using Alias = Target;` chains before resolving the template argument.
                if (localAliases_ != nullptr && !localAliases_->empty())
                {
                    for (unsigned hops = 0; hops < 16; ++hops)
                    {
                        const auto aliasIt = localAliases_->find(path);
                        if (aliasIt == localAliases_->end() || aliasIt->second == path)
                        {
                            break;
                        }
                        path = aliasIt->second;
                    }
                    if (const auto builtinFromAlias = builtinNameFromSpelling(path); !builtinFromAlias.empty())
                    {
                        value.builtin = std::string(builtinFromAlias);
                        if (index + 1 < tokens_.size() && tokens_[index].kind() == lexer::TokenKind::KwConst &&
                            tokens_[index + 1].kind() == lexer::TokenKind::Star)
                        {
                            value.pointeeConst = true;
                            ++index;
                        }
                        while (index < tokens_.size() && tokens_[index].kind() == lexer::TokenKind::Star)
                        {
                            ++value.pointerDepth;
                            ++index;
                        }
                        result.next = Position{index, false};
                        return result;
                    }
                }
                // T13-013: a class template named without arguments. / Una plantilla de clase sin argumentos.
                if (const auto named = templates_.find(path);
                    named != templates_.end() && !named->second &&
                    (index >= tokens_.size() || tokens_[index].kind() != lexer::TokenKind::Less))
                {
                    value.kind = interop::CppTemplateArgument::Kind::Template;
                    for (const char c : path)
                    {
                        value.templateName += c == '.' ? std::string("::") : std::string(1, c);
                    }
                    result.next = Position{index, false};
                    return result;
                }
                const auto usr = typeUsr_(path);
                if (usr)
                {
                    value.recordUsr = *usr;
                    // NA3: its qualified C++ name. / Su nombre C++ calificado.
                    for (const char c : path)
                    {
                        value.recordQualifiedName += c == '.' ? std::string("::") : std::string(1, c);
                    }
                }
                else
                {
                    // T13-007: a NativeSharp struct. / Un struct NativeSharp.
                    const bool pointer = index < tokens_.size() && tokens_[index].kind() == lexer::TokenKind::Star;
                    // EN: L-112. A NativeSharp class written by value is its object: the C++ argument is the pointer to
                    //     its mirror (`std.vector<ItemState>` is `std::vector<ItemState*>`). `NsClass*` there is an
                    //     error with the replacement. Smart pointers keep the class mirror (L-096).
                    // ES: L-112. Una clase NativeSharp escrita por valor es su objeto: el argumento C++ es el puntero
                    //     a su espejo. `NsClass*` ahi es un error con el reemplazo. Los punteros inteligentes
                    //     conservan el espejo de la clase (L-096).
                    std::optional<std::variant<std::shared_ptr<const interop::CppNativeStruct>, std::string>>
                        classObject;
                    if (!allowOpaqueClass && nativeStruct_)
                    {
                        if (auto probe = nativeStruct_(path, true))
                        {
                            if (const auto* found =
                                    std::get_if<std::shared_ptr<const interop::CppNativeStruct>>(&*probe);
                                found && *found && (*found)->isClass)
                            {
                                classObject = std::move(*probe);
                            }
                        }
                    }
                    if (classObject && pointer)
                    {
                        if (reject_)
                        {
                            reject_(SourceRange(tokens_[start].range().begin(), tokens_[index].range().end()),
                                    "a NativeSharp class as a C++ template argument is its object reference (a C++ '" +
                                        path + "*'); write '" + path + "' instead of '" + path + "*'");
                        }
                        result.failed = true;
                        return result;
                    }
                    const auto native = classObject     ? classObject
                                        : nativeStruct_ ? nativeStruct_(path, pointer || allowOpaqueClass)
                                                        : std::nullopt;
                    // EN: NA5. An alias of a builtin scalar that the template's session may not declare (`GLfloat`
                    //     of the GL C library for Bullet3's b3AlignedObjectArray) is that scalar.
                    // ES: NA5. Un alias de un escalar builtin que la sesion de la plantilla quiza no declara es ese
                    //     escalar.
                    const std::string aliased = !native && builtinAlias_ ? builtinAlias_(path) : std::string();
                    if (!native && aliased.empty())
                    {
                        // B-T01-01: explicit `extern C delegate` type argument (e.g. `GameEntityLess`).
                        if (externCDelegateArg_)
                        {
                            if (auto fnArg = externCDelegateArg_(path))
                            {
                                value = std::move(*fnArg);
                                result.next = Position{index, false};
                                return result;
                            }
                        }
                        return std::nullopt;
                    }
                    if (!native)
                    {
                        value.builtin = aliased;
                    }
                    else if (const auto* reason = std::get_if<std::string>(&*native))
                    {
                        if (reject_)
                        {
                            reject_(SourceRange(tokens_[start].range().begin(), tokens_[index - 1].range().end()),
                                    *reason);
                        }
                        result.failed = true;
                        return result;
                    }
                    else
                    {
                        value.kind = interop::CppTemplateArgument::Kind::NativeStruct;
                        value.nativeStruct = std::get<std::shared_ptr<const interop::CppNativeStruct>>(*native);
                        if (classObject)
                        {
                            value.pointerDepth = 1; // L-112
                        }
                    }
                }
            }
        }
        else
        {
            return std::nullopt;
        }
        // EN: TC1. `T const*` (the original's `const unsigned char*`): `const` before the first `*` qualifies the
        //     pointee. / ES: TC1. `const` antes del primer `*` califica al apuntado.
        if (index + 1 < tokens_.size() && tokens_[index].kind() == lexer::TokenKind::KwConst &&
            tokens_[index + 1].kind() == lexer::TokenKind::Star &&
            value.kind == interop::CppTemplateArgument::Kind::Type)
        {
            value.pointeeConst = true;
            ++index;
        }
        while (index < tokens_.size() && tokens_[index].kind() == lexer::TokenKind::Star)
        {
            ++value.pointerDepth;
            ++index;
        }
        result.next = Position{index, false};
        return result;
    }

    // The dotted template name of a use from start to its name token. / El nombre de plantilla de un uso.
    std::string nestedPath(std::size_t start, std::size_t nameIndex) const
    {
        std::string path;
        for (std::size_t index = start; index <= nameIndex; ++index)
        {
            path += tokens_[index].lexeme();
        }
        return path;
    }

    static std::string_view builtinName(lexer::TokenKind kind)
    {
        switch (kind)
        {
        case lexer::TokenKind::KwBool:
            return "bool";
        case lexer::TokenKind::KwSByte:
            return "signed char";
        case lexer::TokenKind::KwByte:
            return "unsigned char";
        case lexer::TokenKind::KwShort:
            return "short";
        case lexer::TokenKind::KwUShort:
            return "unsigned short";
        case lexer::TokenKind::KwChar:
            return "wchar_t"; // NS char is UTF-16: Windows wchar_t
        case lexer::TokenKind::KwInt:
            return "int";
        case lexer::TokenKind::KwUInt:
            return "unsigned int";
        case lexer::TokenKind::KwLong:
        case lexer::TokenKind::KwNInt:
            return "long long";
        case lexer::TokenKind::KwULong:
        case lexer::TokenKind::KwNUInt:
            return "unsigned long long";
        case lexer::TokenKind::KwFloat:
            return "float";
        case lexer::TokenKind::KwDouble:
            return "double";
        case lexer::TokenKind::KwVoid:
            return "void";
        default:
            return {};
        }
    }

    std::span<const lexer::Token> tokens_;
    const std::map<std::string, bool>& templates_;
    Instantiate instantiate_;
    TypeUsr typeUsr_;
    NativeStruct nativeStruct_;
    Reject reject_;
    DeferUnboundPack deferUnboundPack_;
    DeduceClass deduceClass_;
    PreDeduce preDeduce_;
    FieldType fieldType_;
    BuiltinAlias builtinAlias_;                   // NA5
    const LocalAliasMap* localAliases_ = nullptr; // L08
    ExternCDelegateArg externCDelegateArg_;       // B-T01-01
    MakeSharedClass makeSharedClass_;             // L-096
};
} // namespace

// EN: T13-006. Before parsing, each C++ template specialization that a NativeSharp unit writes is instantiated
//     by the sessions of its project that declare the template, and the use is rewritten to the name of the
//     specialization. A new class specialization is imported like those the header names.
// ES: T13-006. Antes de analizar, cada especializacion de plantilla C++ que escribe una unidad NativeSharp la
//     instancian las sesiones de su proyecto que declaran la plantilla, y el uso se reescribe con el nombre de
//     la especializacion. Una especializacion de clase nueva se importa como las que nombra el encabezado.
namespace
{
void collectDeclaredNames(const ast::AstNode& node, std::set<std::string, std::less<>>& names)
{
    switch (node.kind())
    {
    case ast::AstNodeKind::ParameterDeclaration:
    case ast::AstNodeKind::FieldDeclaration:
    case ast::AstNodeKind::MethodDeclaration:
    case ast::AstNodeKind::PropertyDeclaration:
    case ast::AstNodeKind::FunctionDeclaration:
    case ast::AstNodeKind::GlobalVariableDeclaration:
    case ast::AstNodeKind::VariableDeclarationStatement:
        names.insert(std::string(node.text()));
        break;
    default:
        break;
    }
    for (const ast::AstNode* child : {node.first(), node.second(), node.third()})
    {
        if (child)
        {
            collectDeclaredNames(*child, names);
        }
    }
    for (const ast::AstNode* child : node.children())
    {
        if (child)
        {
            collectDeclaredNames(*child, names);
        }
    }
}

struct MisplacedArgumentList
{
    SourceRange range;
    std::string name;
    std::size_t count = 0;
};

void expandArgumentListCalls(ast::AstNode& node, ast::AstArena& arena,
                             const std::map<std::string, std::size_t, std::less<>>& macros,
                             std::set<const ast::AstNode*>& visited, std::vector<MisplacedArgumentList>& misplaced)
{
    if (!visited.insert(&node).second)
    {
        return;
    }
    if (node.kind() == ast::AstNodeKind::IdentifierExpression)
    {
        if (const auto macro = macros.find(node.text()); macro != macros.end())
        {
            misplaced.push_back({node.range(), macro->first, macro->second});
        }
    }
    if (node.kind() == ast::AstNodeKind::CallExpression)
    {
        for (std::size_t index = 0; index < node.children().size(); ++index)
        {
            ast::AstNode* argument = node.children()[index];
            if (!argument || argument->kind() != ast::AstNodeKind::IdentifierExpression)
            {
                continue;
            }
            const auto macro = macros.find(argument->text());
            if (macro == macros.end())
            {
                continue;
            }
            for (std::size_t element = 0; element < macro->second; ++element)
            {
                auto* replacement = arena.make<ast::AstNode>(ast::AstNodeKind::IdentifierExpression, argument->range());
                replacement->setText(macro->first + "__nsc_arg" + std::to_string(element));
                if (element == 0)
                {
                    node.replaceChild(index, replacement);
                }
                else
                {
                    node.insertChild(index + element, replacement);
                }
            }
            index += macro->second - 1U;
        }
    }
    for (ast::AstNode* child : {node.first(), node.second(), node.third()})
    {
        if (child)
        {
            expandArgumentListCalls(*child, arena, macros, visited, misplaced);
        }
    }
    for (ast::AstNode* child : std::vector<ast::AstNode*>(node.children()))
    {
        if (child)
        {
            expandArgumentListCalls(*child, arena, macros, visited, misplaced);
        }
    }
}

// EN: C2-03. `T v = M;` with M a brace-initializer macro takes the value Clang built for T; any other use of M is
//     reported with the types it fits.
// ES: C2-03. `T v = M;` con M una macro de llaves toma el valor que Clang construyo para T; cualquier otro uso de M
//     se informa con los tipos a los que se ajusta.
void applyBraceInitializerMacros(ast::AstNode& node, ast::AstArena& arena,
                                 const std::map<std::string, std::vector<std::string>, std::less<>>& macros,
                                 std::set<const ast::AstNode*>& visited, std::vector<MisplacedArgumentList>& misplaced,
                                 std::vector<std::string>& reasons)
{
    if (!visited.insert(&node).second)
    {
        return;
    }
    if (node.kind() == ast::AstNodeKind::VariableDeclarationStatement && node.first() &&
        node.first()->kind() == ast::AstNodeKind::IdentifierExpression)
    {
        if (const auto macro = macros.find(node.first()->text()); macro != macros.end())
        {
            const ast::TypeSyntax* type = node.typeSyntax();
            const bool plain = type && type->modifiers().empty() && type->typeArguments().empty();
            const std::string spelled = plain ? std::string(type->baseName()) : std::string{};
            if (plain && std::find(macro->second.begin(), macro->second.end(), spelled) != macro->second.end())
            {
                auto* value = arena.make<ast::AstNode>(ast::AstNodeKind::IdentifierExpression, node.first()->range());
                value->setText(macro->first + "__nsc_init_" + spelled);
                node.setFirst(value);
                visited.insert(value);
            }
        }
    }
    if (node.kind() == ast::AstNodeKind::IdentifierExpression)
    {
        if (const auto macro = macros.find(node.text()); macro != macros.end())
        {
            std::string types;
            for (const auto& type : macro->second)
            {
                types += (types.empty() ? "'" : ", '") + type + "'";
            }
            misplaced.push_back({node.range(), macro->first, 0});
            reasons.push_back(
                "unknown identifier '" + macro->first +
                "': the C macro is a brace initializer list, "
                "which C gives a value only as the initializer of a declaration of a record type Clang accepts it "
                "for: " +
                types);
        }
    }
    for (ast::AstNode* child : {node.first(), node.second(), node.third()})
    {
        if (child)
        {
            applyBraceInitializerMacros(*child, arena, macros, visited, misplaced, reasons);
        }
    }
    for (ast::AstNode* child : std::vector<ast::AstNode*>(node.children()))
    {
        if (child)
        {
            applyBraceInitializerMacros(*child, arena, macros, visited, misplaced, reasons);
        }
    }
}

// EN: C2-04. The C spelling of a constant macro argument written in NativeSharp: integer literals, names (macros,
//     enumerators) and nested calls to function-like macros. Null for anything else.
// ES: C2-04. La escritura C de un argumento constante de macro escrito en NativeSharp: literales enteros, nombres
//     (macros, enumeradores) y llamadas anidadas a macros de funcion. Nulo para lo demas.
std::optional<std::string> cMacroConstantSpelling(const ast::AstNode* node,
                                                  const std::set<std::string, std::less<>>& functionMacros)
{
    if (!node)
    {
        return std::nullopt;
    }
    if (node->kind() == ast::AstNodeKind::IntegerLiteralExpression ||
        node->kind() == ast::AstNodeKind::IdentifierExpression)
    {
        return std::string(node->text());
    }
    if (node->kind() != ast::AstNodeKind::CallExpression || !node->first() ||
        node->first()->kind() != ast::AstNodeKind::IdentifierExpression ||
        !functionMacros.contains(node->first()->text()))
    {
        return std::nullopt;
    }
    std::string text = std::string(node->first()->text()) + "(";
    for (std::size_t index = 0; index < node->children().size(); ++index)
    {
        const auto argument = cMacroConstantSpelling(node->children()[index], functionMacros);
        if (!argument)
        {
            return std::nullopt;
        }
        text += (index ? ", " : "") + *argument;
    }
    return text + ")";
}

// MC1: the integer constants Clang gave each session for a spelling, so a dimension written many times is evaluated
//     once.
using MacroDimensionCache =
    std::map<std::pair<const interop::CppInteropSession*, std::string>, std::optional<std::pair<std::uint64_t, bool>>>;

// EN: C2-04. An array dimension that calls a function-like macro (`byte[LZ4_COMPRESSBOUND(64)]`) needs a constant,
//     not the runtime wrapper of the macro: Clang evaluates the expansion as an integer constant expression of the
//     header's language and the dimension takes that value. A dimension Clang does not accept stays as written.
// ES: C2-04. Una dimension de arreglo que llama a una macro de funcion necesita una constante, no el envoltorio de
//     ejecucion de la macro: Clang evalua la expansion como expresion constante entera del lenguaje del encabezado y
//     la dimension toma ese valor. Una dimension que Clang no acepta queda como esta escrita.
// MC1: an array dimension that names a C/C++ constant (an object-like macro such as `T[MAX_ITEMS]`, an enumerator
//     or a C++ constant) that the program does not declare itself takes the value Clang gives it, as a dimension that
//     calls a function-like macro does. `declaredNames` keeps NativeSharp's own names out.
void evaluateMacroArrayDimensions(ast::TypeSyntax* type, ast::AstArena& arena,
                                  const std::set<std::string, std::less<>>& functionMacros,
                                  const std::set<std::string, std::less<>>& declaredNames,
                                  const std::vector<std::shared_ptr<interop::CppInteropSession>>& sessions,
                                  MacroDimensionCache& cache)
{
    if (!type)
    {
        return;
    }
    for (std::size_t index = 0; index < type->modifiers().size(); ++index)
    {
        const ast::AstNode* count = type->modifiers()[index].arrayCount;
        if (!count)
        {
            continue;
        }
        const bool namedConstant =
            count->kind() == ast::AstNodeKind::IdentifierExpression && !declaredNames.contains(count->text());
        if (count->kind() != ast::AstNodeKind::CallExpression && !namedConstant)
        {
            continue;
        }
        const auto spelling = cMacroConstantSpelling(count, functionMacros);
        if (!spelling)
        {
            continue;
        }
        for (const auto& session : sessions)
        {
            if (!session)
            {
                continue;
            }
            auto cached = cache.find({session.get(), *spelling});
            if (cached == cache.end())
            {
                cached = cache
                             .emplace(std::make_pair(session.get(), *spelling),
                                      session->evaluateIntegerConstantExpression(*spelling))
                             .first;
            }
            if (const auto& value = cached->second)
            {
                auto* literal = arena.make<ast::AstNode>(ast::AstNodeKind::IntegerLiteralExpression, count->range());
                literal->setTokenKind(lexer::TokenKind::IntegerLiteral);
                literal->setText(value->second ? std::to_string(static_cast<std::int64_t>(value->first))
                                               : std::to_string(value->first));
                literal->setIntegerValue(value->first);
                type->setArrayCount(index, literal);
                break;
            }
        }
    }
    for (ast::TypeSyntax* argument : type->typeArguments())
    {
        evaluateMacroArrayDimensions(argument, arena, functionMacros, declaredNames, sessions, cache);
    }
    evaluateMacroArrayDimensions(type->functionReturnType(), arena, functionMacros, declaredNames, sessions, cache);
}

// EN: X4-04. A C++ variable template specialization written as a value is spelled in C++ (`lib.sz<long>` is
//     `lib::sz<long long>`) and Clang evaluates it as a constant expression of the header: a bool becomes a bool
//     literal and an integral value an integer literal. Anything else stays and is rejected with its reason.
// ES: X4-04. Una especializacion de plantilla de variable C++ escrita como valor se escribe en C++ y Clang la evalua
//     como expresion constante del encabezado: un bool se vuelve literal bool y un valor entero, literal entero. Lo
//     demas queda y se rechaza con su motivo.
std::optional<std::string> variableTemplateSpelling(const ProjectSyntaxUnit& unit, const ast::AstNode& node)
{
    const auto range = node.range();
    std::string text;
    for (const auto& token : unit.tokens())
    {
        if (token.range().begin().offset() < range.begin().offset())
        {
            continue;
        }
        if (token.range().end().offset() > range.end().offset())
        {
            break;
        }
        using lexer::TokenKind;
        std::string spelling;
        switch (token.kind())
        {
        case TokenKind::Identifier:
        case TokenKind::IntegerLiteral:
            spelling = std::string(token.lexeme());
            break;
        case TokenKind::Dot:
            spelling = "::";
            break;
        case TokenKind::Less:
            spelling = "<";
            break;
        case TokenKind::Greater:
            spelling = ">";
            break;
        case TokenKind::GreaterGreater:
            spelling = "> >";
            break;
        case TokenKind::Comma:
            spelling = ", ";
            break;
        case TokenKind::Star:
            spelling = "*";
            break;
        case TokenKind::Minus:
            spelling = "-";
            break;
        case TokenKind::KwTrue:
            spelling = "true";
            break;
        case TokenKind::KwFalse:
            spelling = "false";
            break;
        case TokenKind::KwBool:
            spelling = "bool";
            break;
        case TokenKind::KwSByte:
            spelling = "signed char";
            break;
        case TokenKind::KwByte:
            spelling = "unsigned char";
            break;
        case TokenKind::KwShort:
            spelling = "short";
            break;
        case TokenKind::KwUShort:
            spelling = "unsigned short";
            break;
        case TokenKind::KwChar:
            spelling = "wchar_t";
            break; // NS char is UTF-16: Windows wchar_t
        case TokenKind::KwInt:
            spelling = "int";
            break;
        case TokenKind::KwUInt:
            spelling = "unsigned int";
            break;
        case TokenKind::KwLong:
        case TokenKind::KwNInt:
            spelling = "long long";
            break;
        case TokenKind::KwULong:
        case TokenKind::KwNUInt:
            spelling = "unsigned long long";
            break;
        case TokenKind::KwFloat:
            spelling = "float";
            break;
        case TokenKind::KwDouble:
            spelling = "double";
            break;
        case TokenKind::KwVoid:
            spelling = "void";
            break;
        default:
            return std::nullopt;
        }
        if (!text.empty() && !spelling.empty() && std::isalnum(static_cast<unsigned char>(text.back())) &&
            std::isalnum(static_cast<unsigned char>(spelling.front())))
        {
            text += ' ';
        }
        text += spelling;
    }
    return text.empty() ? std::nullopt : std::optional<std::string>("(" + text + ")");
}

void evaluateVariableTemplatesInTree(ast::AstNode& node, ast::AstArena& arena, const ProjectSyntaxUnit& unit,
                                     const std::vector<std::shared_ptr<interop::CppInteropSession>>& sessions,
                                     std::set<const ast::AstNode*>& visited)
{
    if (!visited.insert(&node).second)
    {
        return;
    }
    const auto evaluated = [&](ast::AstNode* child) -> ast::AstNode*
    {
        if (!child || child->kind() != ast::AstNodeKind::VariableTemplateExpression)
        {
            return child;
        }
        const auto spelling = variableTemplateSpelling(unit, *child);
        if (!spelling)
        {
            return child;
        }
        for (const auto& session : sessions)
        {
            if (!session)
            {
                continue;
            }
            // EN: X4-04. A `float` or `double` constant is read through its bits (`__builtin_bit_cast` is an integer
            //     constant expression) and written as the decimal literal that converts back to the same value.
            // ES: X4-04. Una constante `float` o `double` se lee por sus bits y se escribe como el literal decimal
            //     que vuelve al mismo valor.
            for (const bool single : {false, true})
            {
                const std::string type = single ? "float" : "double";
                const auto isFloating = session->evaluateIntegerConstantExpression(
                    "__is_same(__remove_cvref(decltype(" + *spelling + ")), " + type + ") ? 1 : 0");
                if (!isFloating || !isFloating->first)
                {
                    continue;
                }
                const auto bits = session->evaluateIntegerConstantExpression(
                    "__builtin_bit_cast(" + std::string(single ? "unsigned int" : "unsigned long long") + ", (" + type +
                    ")(" + *spelling + "))");
                if (!bits)
                {
                    break;
                }
                double value = 0.0;
                if (single)
                {
                    const auto raw = static_cast<std::uint32_t>(bits->first);
                    float narrow = 0.0F;
                    std::memcpy(&narrow, &raw, sizeof narrow);
                    value = narrow;
                }
                else
                {
                    const std::uint64_t raw = bits->first;
                    std::memcpy(&value, &raw, sizeof value);
                }
                if (!std::isfinite(value))
                {
                    break;
                }
                char text[64];
                std::snprintf(text, sizeof text, single ? "%.9g" : "%.17g", value);
                std::string literalText(text);
                if (literalText.find_first_of(".eE") == std::string::npos)
                {
                    literalText += ".0";
                }
                if (single)
                {
                    literalText += "f";
                }
                auto* literal = arena.make<ast::AstNode>(ast::AstNodeKind::FloatingLiteralExpression, child->range());
                literal->setTokenKind(lexer::TokenKind::FloatingLiteral);
                literal->setText(literalText);
                literal->setFloatingValue(single ? static_cast<double>(static_cast<float>(value)) : value);
                return literal;
            }
            // The probe accepts integer types; a bool is read through `? 1 : 0`. / La sonda acepta enteros; un bool
            //     se lee con `? 1 : 0`.
            const auto isBool = session->evaluateIntegerConstantExpression("__is_same(__remove_cvref(decltype(" +
                                                                           *spelling + ")), bool) ? 1 : 0");
            if (!isBool)
            {
                continue;
            }
            const auto value =
                session->evaluateIntegerConstantExpression(isBool->first ? *spelling + " ? 1 : 0" : *spelling);
            if (!value)
            {
                // EN: X4-04. A specialization that is not a constant (`inline T zero`) is its storage: a global the
                //     session reports through an accessor to its address, read and written like any C++ global.
                // ES: X4-04. Una especializacion que no es constante es su almacenamiento: una global que la sesion
                //     informa por una accesora a su direccion, leida y escrita como cualquier global C++.
                if (const auto global = session->declareVariableTemplateAccessor(*spelling))
                {
                    auto* identifier = arena.make<ast::AstNode>(ast::AstNodeKind::IdentifierExpression, child->range());
                    identifier->setText(*global);
                    return identifier;
                }
                continue;
            }
            if (isBool->first)
            {
                auto* literal = arena.make<ast::AstNode>(ast::AstNodeKind::BooleanLiteralExpression, child->range());
                literal->setTokenKind(value->first ? lexer::TokenKind::KwTrue : lexer::TokenKind::KwFalse);
                literal->setIntegerValue(value->first ? 1U : 0U);
                literal->setText(value->first ? "true" : "false");
                return literal;
            }
            auto* literal = arena.make<ast::AstNode>(ast::AstNodeKind::IntegerLiteralExpression, child->range());
            literal->setTokenKind(lexer::TokenKind::IntegerLiteral);
            literal->setText(value->second ? std::to_string(static_cast<std::int64_t>(value->first))
                                           : std::to_string(value->first));
            literal->setIntegerValue(value->first);
            return literal;
        }
        return child;
    };
    if (auto* replaced = evaluated(node.first()); replaced != node.first())
    {
        node.setFirst(replaced);
    }
    if (auto* replaced = evaluated(node.second()); replaced != node.second())
    {
        node.setSecond(replaced);
    }
    if (auto* replaced = evaluated(node.third()); replaced != node.third())
    {
        node.setThird(replaced);
    }
    for (std::size_t index = 0; index < node.children().size(); ++index)
    {
        if (auto* replaced = evaluated(node.children()[index]); replaced != node.children()[index])
        {
            node.replaceChild(index, replaced);
        }
    }
    for (ast::AstNode* child : {node.first(), node.second(), node.third()})
    {
        if (child)
        {
            evaluateVariableTemplatesInTree(*child, arena, unit, sessions, visited);
        }
    }
    for (ast::AstNode* child : node.children())
    {
        if (child)
        {
            evaluateVariableTemplatesInTree(*child, arena, unit, sessions, visited);
        }
    }
}

// EN: L-021. The simple names of the constants declared in the project's sources: `const` namespace states and fields,
//     and enum members. A default naming one of them stays a direct default (resolved to its literal by
//     ProjectMemberModel::resolveNamedDefaultValue); any other name (a C macro such as `GL_TRUE`, a mutable field)
//     is an expression evaluated by a forwarding overload.
// ES: L-021. Los nombres simples de las constantes declaradas en las fuentes: estados y campos `const` y miembros de
//     enum. Un default que nombra una de ellas sigue siendo directo; cualquier otro nombre (una macro C como
//     `GL_TRUE`, un campo mutable) es una expresion que evalua una sobrecarga de reenvio.
void collectDefaultConstantNames(const ast::AstNode& node, std::set<std::string, std::less<>>& names)
{
    const bool constant =
        (node.kind() == ast::AstNodeKind::GlobalVariableDeclaration && node.flag()) ||
        (node.kind() == ast::AstNodeKind::FieldDeclaration && node.hasModifier(lexer::TokenKind::KwConst)) ||
        node.kind() == ast::AstNodeKind::EnumMemberDeclaration;
    if (constant)
    {
        names.insert(node.text());
    }
    for (const ast::AstNode* child : node.children())
    {
        if (child)
        {
            collectDefaultConstantNames(*child, names);
        }
    }
}

// EN: L-021. True for a default argument the member model takes as written: a literal, a signed numeric literal, or a
//     name of a constant of `constants`.
// ES: L-021. Verdadero para un argumento por defecto que el modelo de miembros toma tal cual: un literal, un literal
//     numerico con signo, o el nombre de una constante de `constants`.
bool isDirectDefaultArgument(const ast::AstNode& value, const std::set<std::string, std::less<>>& constants)
{
    switch (value.kind())
    {
    case ast::AstNodeKind::IntegerLiteralExpression:
    case ast::AstNodeKind::FloatingLiteralExpression:
    case ast::AstNodeKind::CharacterLiteralExpression:
    case ast::AstNodeKind::StringLiteralExpression:
    case ast::AstNodeKind::BooleanLiteralExpression:
    case ast::AstNodeKind::NullLiteralExpression:
        return true;
    case ast::AstNodeKind::IdentifierExpression:
        return constants.contains(value.text());
    case ast::AstNodeKind::UnaryExpression:
        return (value.tokenKind() == lexer::TokenKind::Plus || value.tokenKind() == lexer::TokenKind::Minus) &&
               value.first() != nullptr &&
               (value.first()->kind() == ast::AstNodeKind::IntegerLiteralExpression ||
                value.first()->kind() == ast::AstNodeKind::FloatingLiteralExpression);
    case ast::AstNodeKind::MemberExpression:
    {
        // A qualified constant (`Defaults.YAW`, `Mode.A`): a chain of names that ends in a constant's name.
        const ast::AstNode* qualifier = value.first();
        while (qualifier != nullptr && qualifier->kind() == ast::AstNodeKind::MemberExpression)
        {
            qualifier = qualifier->first();
        }
        return qualifier != nullptr && qualifier->kind() == ast::AstNodeKind::IdentifierExpression &&
               constants.contains(value.text());
    }
    default:
        return false;
    }
}

// EN: L-021. C++ evaluates a default argument in the callee's context at every call that omits it, so it may be any
//     expression (`glm::vec3 position = glm::vec3(0.0f, 0.0f, 0.0f)`). A callable whose defaults include one that is
//     not direct (isDirectDefaultArgument) is rewritten as C++ would generate the calls: the parameters from the first
//     defaulted one up to the last non-direct one lose their defaults, and for each shorter arity a forwarding
//     overload is added that passes the next default and calls the overload with one more argument (the last one calls
//     the original), so every default expression is written exactly once and is analyzed where the callable is
//     declared. A constructor forwards with `: this(...)`. Defaults after the last non-direct one stay on the original.
//     Not rewritten (the member model keeps reporting the default): a callable without a body, with its own generic
//     parameters, with a ref return, or with ref/out/in/params or other qualified parameters. Named arguments that
//     skip a rewritten parameter are not supported. Complexity: O(parameters) per callable.
// ES: L-021. C++ evalua un argumento por defecto en el contexto del llamado en cada llamada que lo omite, asi que puede
//     ser cualquier expresion. Un invocable cuyos defaults incluyen uno no directo se reescribe como C++ generaria las
//     llamadas: los parametros desde el primero con default hasta el ultimo no directo pierden su default, y por cada
//     aridad menor se agrega una sobrecarga que pasa el siguiente default y llama a la sobrecarga con un argumento mas
//     (la ultima llama al original); cada expresion se escribe una sola vez y se analiza donde se declara el
//     invocable. Un constructor reenvia con `: this(...)`. No se reescribe un invocable sin cuerpo, con parametros
//     genericos propios, con retorno ref o con parametros ref/out/in/params u otros calificados.
void synthesizeDefaultArgumentOverloads(ast::AstNode& container, ast::AstArena& arena,
                                        const std::set<std::string, std::less<>>& constants)
{
    for (std::size_t index = 0; index < container.children().size(); ++index)
    {
        ast::AstNode* callable = container.children()[index];
        if (callable == nullptr)
        {
            continue;
        }
        const ast::AstNodeKind kind = callable->kind();
        if (kind == ast::AstNodeKind::NamespaceDeclaration || kind == ast::AstNodeKind::ClassDeclaration ||
            kind == ast::AstNodeKind::StructDeclaration)
        {
            synthesizeDefaultArgumentOverloads(*callable, arena, constants);
            continue;
        }
        if (kind != ast::AstNodeKind::MethodDeclaration && kind != ast::AstNodeKind::ConstructorDeclaration &&
            kind != ast::AstNodeKind::FunctionDeclaration)
        {
            continue;
        }
        std::vector<ast::AstNode*> parameters;
        for (ast::AstNode* child : callable->children())
        {
            if (child != nullptr && child->kind() == ast::AstNodeKind::ParameterDeclaration)
            {
                parameters.push_back(child);
            }
        }
        std::optional<std::size_t> firstDefault;
        std::optional<std::size_t> lastIndirect;
        for (std::size_t parameter = 0; parameter < parameters.size(); ++parameter)
        {
            const ast::AstNode* value = parameters[parameter]->first();
            if (value == nullptr)
            {
                continue;
            }
            if (!firstDefault)
            {
                firstDefault = parameter;
            }
            if (!isDirectDefaultArgument(*value, constants))
            {
                lastIndirect = parameter;
            }
        }
        if (!lastIndirect)
        {
            continue;
        }
        const bool rewritable = callable->first() != nullptr &&
                                callable->first()->kind() == ast::AstNodeKind::BlockStatement &&
                                callable->genericParameters().empty() && !callable->isReference() &&
                                std::all_of(parameters.begin(), parameters.end(),
                                            [](const ast::AstNode* parameter)
                                            {
                                                return parameter->auxiliaryText().empty();
                                            }) &&
                                std::all_of(parameters.begin() + static_cast<std::ptrdiff_t>(*firstDefault),
                                            parameters.begin() + static_cast<std::ptrdiff_t>(*lastIndirect) + 1,
                                            [](const ast::AstNode* parameter)
                                            {
                                                return parameter->first() != nullptr;
                                            });
        if (!rewritable)
        {
            continue;
        }
        const bool isVoid = kind != ast::AstNodeKind::ConstructorDeclaration && callable->typeSyntax() != nullptr &&
                            callable->typeSyntax()->baseName() == "void" && callable->typeSyntax()->modifiers().empty();
        std::vector<ast::AstNode*> defaults(parameters.size(), nullptr);
        for (std::size_t parameter = *firstDefault; parameter <= *lastIndirect; ++parameter)
        {
            defaults[parameter] = parameters[parameter]->first();
            parameters[parameter]->setFirst(nullptr);
        }
        // The overload with `arity` explicit arguments, for arity = lastIndirect .. firstDefault.
        std::size_t insertAt = index + 1;
        for (std::size_t arity = *firstDefault; arity <= *lastIndirect; ++arity)
        {
            const SourceRange range = defaults[arity]->range();
            // Same header; parameters 0..arity-1 without defaults; no virtual dispatch of its own.
            std::vector<ast::AstNode*> keptChildren;
            std::size_t parameterOrdinal = 0;
            for (ast::AstNode* child : callable->children())
            {
                if (child == nullptr || child->kind() != ast::AstNodeKind::ParameterDeclaration)
                {
                    keptChildren.push_back(child);
                    continue;
                }
                if (parameterOrdinal++ >= arity)
                {
                    continue;
                }
                ast::AstNode* copy = arena.make<ast::AstNode>(*child);
                copy->setFirst(nullptr);
                keptChildren.push_back(copy);
            }
            ast::AstNode* overload = arena.make<ast::AstNode>(callable->kind(), callable->range());
            overload->setText(callable->text());
            overload->setTokenKind(callable->tokenKind());
            for (const lexer::TokenKind modifier : callable->modifiers())
            {
                if (modifier != lexer::TokenKind::KwVirtual && modifier != lexer::TokenKind::KwOverride &&
                    modifier != lexer::TokenKind::KwAbstract && modifier != lexer::TokenKind::KwSealed)
                {
                    overload->addModifier(modifier);
                }
            }
            overload->setTypeSyntax(callable->typeSyntax());
            overload->setThrowsTypeSyntax(callable->throwsTypeSyntax());
            for (ast::TypeSyntax* type : callable->typeSyntaxes())
            {
                overload->addTypeSyntax(type);
            }
            overload->setAuxiliaryText(callable->auxiliaryText());
            overload->setFlag(callable->flag());
            overload->setUnsafe(callable->isUnsafe());
            for (ast::AstNode* child : keptChildren)
            {
                if (child != nullptr && child->kind() == ast::AstNodeKind::ParameterDeclaration)
                {
                    overload->addChild(child);
                }
            }
            // The forwarded arguments: the explicit parameters, then the default of parameter `arity`.
            std::vector<ast::AstNode*> arguments;
            for (std::size_t parameter = 0; parameter < arity; ++parameter)
            {
                ast::AstNode* name = arena.make<ast::AstNode>(ast::AstNodeKind::IdentifierExpression, range);
                name->setText(parameters[parameter]->text());
                name->setTokenKind(lexer::TokenKind::Identifier);
                // EN: Forward by value once. The body model knows which resolved types require a move.
                // ES: Reenvía por valor una vez. El modelo del cuerpo conoce los tipos que requieren move.
                const ast::TypeSyntax* type = parameters[parameter]->typeSyntax();
                if (type != nullptr && type->ownershipQualifier() != ast::OwnershipQualifierSyntaxKind::Borrowed)
                {
                    ast::AstNode* forward = arena.make<ast::AstNode>(ast::AstNodeKind::MoveExpression, range);
                    forward->setFirst(name);
                    forward->setAuxiliaryText("default-argument-forward");
                    arguments.push_back(forward);
                }
                else
                {
                    arguments.push_back(name);
                }
            }
            arguments.push_back(defaults[arity]);
            ast::AstNode* body = arena.make<ast::AstNode>(ast::AstNodeKind::BlockStatement, range);
            if (kind == ast::AstNodeKind::ConstructorDeclaration)
            {
                ast::AstNode* initializer =
                    arena.make<ast::AstNode>(ast::AstNodeKind::ThisConstructorInitializer, range);
                for (ast::AstNode* argument : arguments)
                {
                    initializer->addChild(argument);
                }
                overload->setSecond(initializer);
            }
            else
            {
                ast::AstNode* target = arena.make<ast::AstNode>(ast::AstNodeKind::IdentifierExpression, range);
                target->setText(callable->text());
                target->setTokenKind(lexer::TokenKind::Identifier);
                ast::AstNode* call = arena.make<ast::AstNode>(ast::AstNodeKind::CallExpression, range);
                call->setFirst(target);
                for (ast::AstNode* argument : arguments)
                {
                    call->addChild(argument);
                }
                ast::AstNode* statement = arena.make<ast::AstNode>(
                    isVoid ? ast::AstNodeKind::ExpressionStatement : ast::AstNodeKind::ReturnStatement, range);
                statement->setFirst(call);
                body->addChild(statement);
            }
            overload->setFirst(body);
            container.insertChild(insertAt++, overload);
        }
        index = insertAt - 1;
    }
}

void evaluateMacroArrayDimensionsInTree(ast::AstNode& node, ast::AstArena& arena,
                                        const std::set<std::string, std::less<>>& functionMacros,
                                        const std::set<std::string, std::less<>>& declaredNames,
                                        const std::vector<std::shared_ptr<interop::CppInteropSession>>& sessions,
                                        MacroDimensionCache& cache, std::set<const ast::AstNode*>& visited)
{
    if (!visited.insert(&node).second)
    {
        return;
    }
    evaluateMacroArrayDimensions(const_cast<ast::TypeSyntax*>(node.typeSyntax()), arena, functionMacros, declaredNames,
                                 sessions, cache);
    for (ast::AstNode* child : {node.first(), node.second(), node.third()})
    {
        if (child)
        {
            evaluateMacroArrayDimensionsInTree(*child, arena, functionMacros, declaredNames, sessions, cache, visited);
        }
    }
    for (ast::AstNode* child : node.children())
    {
        if (child)
        {
            evaluateMacroArrayDimensionsInTree(*child, arena, functionMacros, declaredNames, sessions, cache, visited);
        }
    }
}

std::vector<MisplacedArgumentList>
expandCppArgumentListMacros(ast::AstNode& root, ast::AstArena& arena,
                            const std::map<std::string, std::size_t, std::less<>>& macros)
{
    std::set<std::string, std::less<>> declared;
    collectDeclaredNames(root, declared);
    std::map<std::string, std::size_t, std::less<>> visible;
    for (const auto& [name, count] : macros)
    {
        if (!declared.contains(name))
        {
            visible.emplace(name, count);
        }
    }
    if (visible.empty())
    {
        return {};
    }
    std::set<const ast::AstNode*> visited;
    std::vector<MisplacedArgumentList> misplaced;
    expandArgumentListCalls(root, arena, visible, visited, misplaced);
    return misplaced;
}
} // namespace

// MM1: the token shapes and mirrors of NativeSharp structs, kept for template uses and deductions. / Las formas
//     de tokens y los espejos de structs NativeSharp, para usos de plantillas y deducciones.
struct ProjectCompilation::CppNativeMirrorState
{
    std::map<std::size_t, std::map<std::string, NativeTypeShape>> types;
    std::set<std::size_t> scanned;
    std::map<std::pair<std::size_t, std::string>, std::shared_ptr<const interop::CppNativeStruct>> structures;
    // L-109: the Clang USR of each field specialization, or why it has none, by project and spelling. / El USR de
    //     cada especializacion de campo, o por que no lo tiene, por proyecto y escritura.
    std::map<std::pair<std::size_t, std::string>, std::variant<std::string, std::pair<std::string, std::string>>>
        specializations;
};

// EN: L-146. The type identity of a mirror layout. A layout read back from the incremental template cache carries no
//     containing types (the cache records module, namespace and name only), so a mirror of a nested struct
//     (`ArenaGraph.Shortest`) would be checked against no NativeSharp type and reported as a layout mismatch. Its
//     containing types are those of the single struct of that module, namespace and name mirrored in this
//     compilation; with none, or more than one, the layout keeps its own identity.
// ES: L-146. La identidad de tipo de un layout de espejo. Un layout leido de la cache incremental de plantillas no
//     trae tipos contenedores, asi que el espejo de un struct anidado no se compararia con ningun tipo NativeSharp.
//     Sus contenedores son los del unico struct espejado con ese modulo, namespace y nombre.
std::string ProjectCompilation::cppNativeMirrorLayoutKey(const interop::CppNativeStructLayout& layout) const
{
    const std::string own = compilation::TypeIdentity(layout.moduleName, layout.namespaceSegments,
                                                      mirrorContainingTypes(layout.containingTypes), layout.name)
                                .key();
    if (!layout.containingTypes.empty() || cppNativeMirrorTypes_.contains(own) || !cppNativeMirrorState_)
    {
        return own;
    }
    const interop::CppNativeStruct* nested = nullptr;
    for (const auto& [where, structure] : cppNativeMirrorState_->structures)
    {
        if (!structure || structure->containingTypes.empty() || structure->moduleName != layout.moduleName ||
            structure->namespaceSegments != layout.namespaceSegments || structure->name != layout.name)
        {
            continue;
        }
        if (nested && nested->containingTypes != structure->containingTypes)
        {
            return own;
        }
        nested = structure.get();
    }
    return nested ? compilation::TypeIdentity(nested->moduleName, nested->namespaceSegments,
                                              mirrorContainingTypes(nested->containingTypes), nested->name)
                        .key()
                  : own;
}

// EN: NA1. The C++ type a field of a mirrored NativeSharp struct names when it is no NativeSharp struct: an alias of
//     a builtin scalar (`btScalar`, `GLfloat`) gives {builtin, ""}; an imported C++ record or an alias of one gives
//     {"", usr}. The lookup is the one typeUsr uses for a template argument.
// ES: NA1. El tipo C++ que nombra un campo de un struct NativeSharp espejado cuando no es un struct NativeSharp: un
//     alias de un escalar builtin da {builtin, ""}; un record C++ importado o un alias de uno da {"", usr}.
std::optional<std::pair<std::string, std::string>> ProjectCompilation::cppMirrorFieldType(std::size_t project,
                                                                                          const std::string& dottedName)
{
    static constexpr std::string_view scalars[] = {"bool",  "signed char",    "unsigned char", "char",
                                                   "short", "unsigned short", "int",           "unsigned int",
                                                   "long",  "unsigned long",  "long long",     "unsigned long long",
                                                   "float", "double"};
    for (const auto& alias : cppImportedTypeAliases_)
    {
        if (alias.projectOrdinal != project)
        {
            continue;
        }
        std::string dotted = alias.declaration.qualifiedName;
        for (std::size_t at = 0; (at = dotted.find("::", at)) != std::string::npos;)
        {
            dotted.replace(at, 2, ".");
        }
        if (dotted != dottedName)
        {
            continue;
        }
        const auto& target = alias.declaration.underlyingType;
        if (target.kind == interop::CppTypeKind::Record && target.recordIdentity && target.recordIdentity->clangUsr)
        {
            return std::pair{std::string(), *target.recordIdentity->clangUsr};
        }
        if (target.kind == interop::CppTypeKind::Enumeration && target.enumIdentity && target.enumIdentity->clangUsr)
        {
            return std::pair{std::string(), *target.enumIdentity->clangUsr};
        }
        if ((target.kind == interop::CppTypeKind::Boolean || target.kind == interop::CppTypeKind::SignedInteger ||
             target.kind == interop::CppTypeKind::UnsignedInteger || target.kind == interop::CppTypeKind::Floating) &&
            std::find(std::begin(scalars), std::end(scalars), target.unqualifiedCanonicalSpelling) != std::end(scalars))
        {
            return std::pair{target.unqualifiedCanonicalSpelling, std::string()};
        }
        return std::nullopt;
    }
    for (const auto& type : experimentalCppImportedTypes_)
    {
        if (type.projectOrdinal == project && type.clangUsr && type.origin == CppImportedTypeOrigin::CppRecord &&
            type.identity.fullyQualifiedName() == dottedName)
        {
            return std::pair{std::string(), *type.clangUsr};
        }
    }
    for (const auto& group : cppProjectSessions_)
    {
        std::error_code ec;
        if (!projectGraph_ || project >= projectGraph_->projects().size() ||
            !std::filesystem::equivalent(group.projectFile, projectGraph_->projects()[project].projectFile(), ec) || ec)
        {
            continue;
        }
        for (const auto& session : group.sessions)
        {
            if (const auto records = session ? session->recordsSnapshotShared() : nullptr)
            {
                for (const auto& record : *records)
                {
                    if (!record.clangUsr)
                    {
                        continue;
                    }
                    std::string dotted = record.qualifiedName;
                    for (std::size_t at = 0; (at = dotted.find("::", at)) != std::string::npos;)
                    {
                        dotted.replace(at, 2, ".");
                    }
                    if (dotted == dottedName)
                    {
                        return std::pair{std::string(), *record.clangUsr};
                    }
                }
            }
        }
        for (const auto& session : group.sessions)
        {
            if (const auto enums = session ? session->enumsSnapshotShared() : nullptr)
            {
                for (const auto& item : *enums)
                {
                    if (!item.clangUsr || !item.complete)
                    {
                        continue;
                    }
                    std::string dotted = item.qualifiedName;
                    for (std::size_t at = 0; (at = dotted.find("::", at)) != std::string::npos;)
                    {
                        dotted.replace(at, 2, ".");
                    }
                    if (dotted == dottedName)
                    {
                        return std::pair{std::string(), *item.clangUsr};
                    }
                }
            }
        }
    }
    return std::nullopt;
}

// EN: T13-007 / MM1. The C++ mirror of a NativeSharp struct named in a C++ template use or deduced as a C++ template
//     argument: the struct's fields, its align(N) and the methods its mirror declares, from the token shapes of the
//     project (scanned once per project).
// ES: T13-007 / MM1. El espejo C++ de un struct NativeSharp nombrado en un uso de plantilla C++ o deducido como
//     argumento de plantilla C++, desde las formas de tokens del proyecto (leidas una vez por proyecto).
ProjectCompilation::CppNativeResult ProjectCompilation::resolveCppNativeStruct(std::size_t project,
                                                                               const std::string& path,
                                                                               const std::vector<std::string>& scope,
                                                                               unsigned depth, bool pointer)
{
    if (!cppNativeMirrorState_)
    {
        cppNativeMirrorState_ = std::make_shared<CppNativeMirrorState>();
    }
    auto& nativeTypes = cppNativeMirrorState_->types;
    auto& nativeStructs = cppNativeMirrorState_->structures;
    if (cppNativeMirrorState_->scanned.insert(project).second)
    {
        for (const auto& unit : units_)
        {
            if (unit && unit->isLexicallyValid() && unit->projectOrdinal() == project)
            {
                scanNativeTypes(unit->tokens_, nativeTypes[project]);
            }
        }
    }
    using NativeResult = CppNativeResult;
    const auto types = nativeTypes.find(project);
    if (types == nativeTypes.end() || depth > 16)
    {
        return std::nullopt;
    }
    const NativeTypeShape* shape = nullptr;
    std::string key;
    for (std::size_t length = scope.size() + 1; length-- > 0 && !shape;)
    {
        std::string candidate;
        for (std::size_t segment = 0; segment < length; ++segment)
        {
            candidate += scope[segment] + ".";
        }
        candidate += path;
        if (const auto found = types->second.find(candidate); found != types->second.end())
        {
            shape = &found->second;
            key = candidate;
        }
    }
    if (!shape)
    {
        for (const auto& [name, candidate] : types->second)
        {
            if (name.ends_with("." + path))
            {
                if (shape)
                {
                    return std::nullopt;
                }
                shape = &candidate;
                key = name;
            }
        }
    }
    if (!shape)
    {
        return std::nullopt;
    }
    // L-101: an enum mirrors as a scoped C++ enum of its underlying type. / Un enum se espeja como enum C++ con ambito.
    if (shape->isEnum)
    {
        if (!shape->unsupported.empty())
        {
            return NativeResult(
                std::string("NativeSharp enum '" + key + "' cannot be a C++ template argument: " + shape->unsupported));
        }
        if (const auto cached = nativeStructs.find({project, key}); cached != nativeStructs.end())
        {
            cppNativeMirrorTypes_.insert(
                compilation::TypeIdentity(cached->second->moduleName, cached->second->namespaceSegments,
                                          mirrorContainingTypes(cached->second->containingTypes), cached->second->name)
                    .key());
            return NativeResult(cached->second);
        }
        auto enumeration = std::make_shared<interop::CppNativeStruct>();
        enumeration->moduleName = projectGraph_->projects()[project].moduleName();
        enumeration->namespaceSegments = shape->namespaceSegments;
        enumeration->containingTypes = shape->containingTypes;
        enumeration->name = shape->name;
        enumeration->isEnum = true;
        enumeration->enumUnderlying = shape->enumUnderlying;
        std::shared_ptr<const interop::CppNativeStruct> result = std::move(enumeration);
        nativeStructs.emplace(std::make_pair(project, key), result);
        cppNativeMirrorTypes_.insert(compilation::TypeIdentity(result->moduleName, result->namespaceSegments,
                                                               mirrorContainingTypes(result->containingTypes),
                                                               result->name)
                                         .key());
        return NativeResult(result);
    }
    if (shape->isClass && !pointer)
    {
        return NativeResult(std::string("NativeSharp class '" + key +
                                        "' is a reference type; a C++ template argument needs a NativeSharp struct"));
    }
    // EN: NA2. A pointer to a struct whose layout is not mirrored is a pointer to its declared C++ struct.
    //     B-T01-02: a pointer to a NativeSharp class (`std::map<MessageQueueSystem*, ...>`) is likewise mirrored as
    //     an opaque C++ pointer (a class by value stays rejected above).
    // ES: NA2. Un puntero a un struct cuyo layout no se espeja es un puntero a su struct C++ declarado.
    // NA2: also a struct with no instance field (the port of a C++ forward declaration). / Tambien un struct sin
    //     campos de instancia (el port de una declaracion adelantada C++).
    if ((shape->isClass || !shape->unsupported.empty() || shape->fields.empty()) && pointer)
    {
        if (const auto cached = nativeStructs.find({project, key + "#opaque"}); cached != nativeStructs.end())
        {
            return NativeResult(cached->second);
        }
        auto opaque = std::make_shared<interop::CppNativeStruct>();
        opaque->moduleName = projectGraph_->projects()[project].moduleName();
        opaque->namespaceSegments = shape->namespaceSegments;
        opaque->containingTypes = shape->containingTypes; // NT1
        opaque->name = shape->name;
        opaque->opaque = true;
        opaque->isClass = shape->isClass;
        std::shared_ptr<const interop::CppNativeStruct> result = std::move(opaque);
        nativeStructs.emplace(std::make_pair(project, key + "#opaque"), result);
        cppNativeMirrorTypes_.insert(compilation::TypeIdentity(result->moduleName, result->namespaceSegments,
                                                               mirrorContainingTypes(result->containingTypes),
                                                               result->name)
                                         .key());
        return NativeResult(result);
    }
    if (!shape->unsupported.empty())
    {
        return NativeResult(
            std::string("NativeSharp struct '" + key + "' cannot be a C++ template argument: " + shape->unsupported));
    }
    if (const auto cached = nativeStructs.find({project, key}); cached != nativeStructs.end())
    {
        cppNativeMirrorTypes_.insert(compilation::TypeIdentity(cached->second->moduleName,
                                                               cached->second->namespaceSegments,
                                                               mirrorContainingTypes(cached->second->containingTypes),
                                                               cached->second->name)
                                         .key()); // MM1
        return NativeResult(cached->second);
    }
    auto structure = std::make_shared<interop::CppNativeStruct>();
    structure->moduleName = projectGraph_->projects()[project].moduleName();
    structure->namespaceSegments = shape->namespaceSegments;
    structure->containingTypes = shape->containingTypes; // NT1
    structure->name = shape->name;
    structure->alignmentBytes = shape->alignment;    // NA1
    structure->hasDestructor = shape->hasDestructor; // L-105
    // EN: L-104. A member type name is looked up from inside the struct first (`Properties` in SpeedWeightedObject is
    //     SpeedWeightedObject.Properties), then in its containing types and namespaces.
    // ES: L-104. El nombre de tipo de un miembro se busca primero dentro del struct, luego en sus contenedores y
    //     namespaces.
    std::vector<std::string> memberScope = shape->namespaceSegments;
    memberScope.insert(memberScope.end(), shape->containingTypes.begin(), shape->containingTypes.end());
    memberScope.push_back(shape->name);
    const auto lookupMirrorCppType =
        [&](const std::string& rawName) -> std::optional<std::pair<std::string, std::string>>
    {
        if (auto direct = cppMirrorFieldType(project, rawName))
        {
            return direct;
        }
        for (const std::string& ns : shape->importedNamespaces)
        {
            if (auto imported = cppMirrorFieldType(project, ns + "." + rawName))
            {
                return imported;
            }
        }
        return std::nullopt;
    };
    // EN: L-107. Whether a member type name names a NativeSharp class (looked up as resolveCppNativeStruct does): a
    //     field of a class type holds a reference, which is a pointer to the object.
    // ES: L-107. Si un nombre de tipo de miembro nombra una clase NativeSharp: un campo de tipo clase guarda una
    //     referencia, que es un puntero al objeto.
    const auto namesNativeClass = [&](const std::string& path)
    {
        for (std::size_t length = memberScope.size() + 1; length-- > 0;)
        {
            std::string candidate;
            for (std::size_t segment = 0; segment < length; ++segment)
            {
                candidate += memberScope[segment] + ".";
            }
            candidate += path;
            if (const auto found = types->second.find(candidate); found != types->second.end())
            {
                return found->second.isClass;
            }
        }
        const NativeTypeShape* unique = nullptr;
        for (const auto& [name, candidate] : types->second)
        {
            if (name.ends_with("." + path))
            {
                if (unique)
                {
                    return false;
                }
                unique = &candidate;
            }
        }
        return unique != nullptr && unique->isClass;
    };
    // EN: L-109. A field of a C++ class template specialization (`std.vector<uint>`, `std.vector<irr.core.stringw>`)
    //     is a record field: Sema instantiates the specialization with the arguments the field names (a builtin, a
    //     C++ record or alias, a NativeSharp struct or another specialization) and the mirror names it by its USR, as
    //     NA1 does for an imported record. The result is memoized per project and spelling: the fast-compilation
    //     caches see only that USR, as for any other record field.
    // ES: L-109. Un campo de una especializacion de plantilla de clase C++ es un campo record: Sema instancia la
    //     especializacion con los argumentos del campo y el espejo la nombra por su USR, como NA1 con un record
    //     importado. El resultado se memoriza por proyecto y escritura; las caches solo ven ese USR.
    std::function<std::optional<std::string>(const std::string&, const std::vector<std::string>&, std::string&)>
        specializeFieldType;
    specializeFieldType = [&](const std::string& templateName, const std::vector<std::string>& templateArguments,
                              std::string& usr) -> std::optional<std::string>
    {
        static const std::map<std::string, std::string, std::less<>> builtins{{"bool", "bool"},
                                                                              {"sbyte", "signed char"},
                                                                              {"byte", "unsigned char"},
                                                                              {"short", "short"},
                                                                              {"ushort", "unsigned short"},
                                                                              {"int", "int"},
                                                                              {"uint", "unsigned int"},
                                                                              {"long", "long long"},
                                                                              {"ulong", "unsigned long long"},
                                                                              {"nint", "long long"},
                                                                              {"nuint", "unsigned long long"},
                                                                              {"float", "float"},
                                                                              {"double", "double"},
                                                                              {"char", "wchar_t"}};
        std::string spelling = templateName + "<";
        for (std::size_t index = 0; index < templateArguments.size(); ++index)
        {
            spelling += (index ? "," : "") + templateArguments[index];
        }
        spelling += ">";
        auto& memo = cppNativeMirrorState_->specializations;
        if (const auto known = memo.find({project, spelling}); known != memo.end())
        {
            if (const auto* error = std::get_if<std::string>(&known->second))
            {
                return *error;
            }
            usr = std::get<std::pair<std::string, std::string>>(known->second).first;
            return std::nullopt;
        }
        const auto remember = [&](std::optional<std::string> error)
        {
            if (error)
            {
                memo.emplace(std::make_pair(project, spelling), *error);
            }
            else
            {
                memo.emplace(std::make_pair(project, spelling), std::pair{usr, spelling});
            }
            return error;
        };
        std::vector<interop::CppTemplateArgument> arguments;
        for (const std::string& raw : templateArguments)
        {
            interop::CppTemplateArgument argument;
            std::string text = raw;
            while (!text.empty() && text.back() == '*')
            {
                ++argument.pointerDepth;
                text.pop_back();
            }
            if (const auto open = text.find('<'); open != std::string::npos)
            {
                if (text.back() != '>')
                {
                    return remember("template argument '" + raw + "' is not a type");
                }
                std::vector<std::string> inner(1);
                int angle = 0;
                for (const char c : std::string_view(text).substr(open + 1, text.size() - open - 2))
                {
                    if (c == '<')
                    {
                        ++angle;
                    }
                    else if (c == '>')
                    {
                        --angle;
                    }
                    if (c == ',' && angle == 0)
                    {
                        inner.emplace_back();
                        continue;
                    }
                    inner.back() += c;
                }
                std::string nestedUsr;
                if (auto error = specializeFieldType(text.substr(0, open), inner, nestedUsr))
                {
                    return remember(error);
                }
                argument.recordUsr = nestedUsr;
            }
            else if (const auto builtin = builtins.find(text); builtin != builtins.end())
            {
                argument.builtin = builtin->second;
            }
            else if (text.empty() || text.find(' ') != std::string::npos)
            {
                return remember("template argument '" + raw + "' is not a plain type name");
            }
            else if (const auto native =
                         resolveCppNativeStruct(project, text, memberScope, depth + 1, argument.pointerDepth > 0))
            {
                if (const auto* error = std::get_if<std::string>(&*native))
                {
                    return remember(*error);
                }
                argument.kind = interop::CppTemplateArgument::Kind::NativeStruct;
                argument.nativeStruct = std::get<std::shared_ptr<const interop::CppNativeStruct>>(*native);
            }
            else if (const auto cpp = lookupMirrorCppType(text))
            {
                if (!cpp->first.empty())
                {
                    argument.builtin = cpp->first;
                }
                else
                {
                    argument.recordUsr = cpp->second;
                }
            }
            else
            {
                return remember("template argument '" + raw + "' names no type");
            }
            arguments.push_back(std::move(argument));
        }
        std::vector<std::string> candidates{templateName};
        for (const std::string& ns : shape->importedNamespaces)
        {
            candidates.push_back(ns + "." + templateName);
        }
        std::vector<std::string> notes;
        for (const auto& group : cppProjectSessions_)
        {
            std::error_code ec;
            if (!projectGraph_ || project >= projectGraph_->projects().size() ||
                !std::filesystem::equivalent(group.projectFile, projectGraph_->projects()[project].projectFile(), ec) ||
                ec)
            {
                continue;
            }
            for (std::string qualified : candidates)
            {
                for (std::size_t at = 0; (at = qualified.find('.', at)) != std::string::npos; at += 2)
                {
                    qualified.replace(at, 1, "::");
                }
                for (const auto& session : group.sessions)
                {
                    if (!session)
                    {
                        continue;
                    }
                    const auto result = session->instantiateTemplate(qualified, false, arguments);
                    if (!result)
                    {
                        continue;
                    }
                    if (result->instantiated && result->clangUsr)
                    {
                        usr = *result->clangUsr;
                        return remember(std::nullopt);
                    }
                    notes.insert(notes.end(), result->diagnostics.begin(), result->diagnostics.end());
                }
            }
        }
        return remember("Clang could not instantiate '" + spelling + "'" +
                        (notes.empty() ? std::string() : ": " + notes.front()));
    };
    for (const auto& field : shape->fields)
    {
        interop::CppNativeStructField mirrored;
        mirrored.name = field.name;
        mirrored.builtin = field.builtin;
        mirrored.pointerDepth = field.pointerDepth;
        if (!field.templateArguments.empty()) // L-109
        {
            std::string usr;
            if (const auto error = specializeFieldType(field.structure, field.templateArguments, usr))
            {
                return NativeResult(std::string("NativeSharp struct '" + key +
                                                "' cannot be a C++ template "
                                                "argument: field '" +
                                                field.name + "' has a type with no C++ equivalent (" + *error + ")"));
            }
            mirrored.recordUsr = usr;
            mirrored.pointeeConst = field.pointeeConst;
            mirrored.arrayExtents = field.arrayExtents;
            structure->fields.push_back(std::move(mirrored));
            continue;
        }
        // L-107: a class-typed field is mirrored as a pointer to the class's opaque mirror. / Como un puntero.
        const bool classReference = !field.structure.empty() && field.pointerDepth == 0 && field.arrayExtents.empty() &&
                                    namesNativeClass(field.structure);
        if (classReference)
        {
            mirrored.pointerDepth = 1;
        }
        mirrored.pointeeConst = field.pointeeConst; // MM2
        mirrored.arrayExtents = field.arrayExtents; // NA1
        if (!field.structure.empty())
        {
            const auto nested =
                resolveCppNativeStruct(project, field.structure, memberScope, depth + 1,
                                       (field.pointerDepth > 0 || classReference) && field.arrayExtents.empty());
            // EN: NA1 / N-1. A field of an imported C++ type: a record (`btVector3` or `SceneNode` via `using Ogre;`)
            //     by its Clang USR, an alias of a builtin scalar (`btScalar`, `GLfloat`) as that scalar.
            // ES: NA1 / N-1. Un campo de un tipo C++ importado: un record por su USR de Clang (tambien mediante
            //     `using`), o un alias de un escalar builtin como ese escalar.
            const auto cppField =
                nested ? std::optional<std::pair<std::string, std::string>>{} : lookupMirrorCppType(field.structure);
            if (cppField && !cppField->first.empty())
            {
                mirrored.builtin = cppField->first;
            }
            else if (cppField)
            {
                mirrored.recordUsr = cppField->second;
            }
            else if (!nested || std::holds_alternative<std::string>(*nested))
            {
                return NativeResult(
                    std::string("NativeSharp struct '" + key +
                                "' cannot be a C++ template "
                                "argument: field '" +
                                field.name + "' has a type with no C++ equivalent") +
                    // L-106: the reason the field type has no mirror. / El motivo por el que el tipo no tiene espejo.
                    (nested && std::holds_alternative<std::string>(*nested)
                         ? " (" + std::get<std::string>(*nested) + ")"
                         : std::string()));
            }
            else
            {
                mirrored.structure = std::get<std::shared_ptr<const interop::CppNativeStruct>>(*nested);
            }
        }
        structure->fields.push_back(std::move(mirrored));
    }
    // EN: L-106. A base that is an imported C++ record: the mirror derives from it. A base with no C++ record (a
    //     NativeSharp interface) does not take part in the layout and is not mirrored.
    // ES: L-106. Una base record C++ importado: el espejo deriva de ella. Una base sin record C++ (una interfaz
    //     NativeSharp) no forma parte del layout y no se espeja.
    if (!shape->base.empty())
    {
        if (const auto cppBase = lookupMirrorCppType(shape->base))
        {
            if (!cppBase->first.empty())
            {
                return NativeResult(std::string("NativeSharp struct '" + key +
                                                "' cannot be a C++ template argument: "
                                                "its base type '" +
                                                shape->base + "' is not a C++ record"));
            }
            structure->baseRecordUsr = cppBase->second;
        }
    }
    // MM1: a struct with no fields but methods (a functor) mirrors as an empty C++ struct. / Un struct sin campos pero
    //     con metodos (un functor) se espeja como un struct C++ vacio.
    if (structure->fields.empty() && shape->methods.empty() && !structure->baseRecordUsr)
    {
        return NativeResult(std::string("NativeSharp struct '" + key +
                                        "' cannot be a C++ template argument: "
                                        "it has no instance fields"));
    }
    // EN: MM1. The methods its mirror declares. A parameter of the struct's own type names the mirror being built
    //     (by name); another struct is resolved as a field is; a method with a parameter that has no C++
    //     equivalent is left out of the mirror.
    // ES: MM1. Los metodos que declara su espejo. Un parametro del propio tipo del struct nombra el espejo en
    //     construccion; otro struct se resuelve como un campo; un metodo con un parametro sin equivalente C++ se
    //     deja fuera del espejo.
    for (const auto& method : shape->methods)
    {
        interop::CppNativeStructMethod mirrored;
        mirrored.sourceFileId = method.sourceFileId;
        mirrored.sourceOffset = method.sourceOffset;
        mirrored.name = method.name;
        mirrored.returnBuiltin = method.returnBuiltin;
        mirrored.isConst = method.isConst;
        bool spellable = true;
        // MM2: the result is resolved as a parameter. / El resultado se resuelve como un parametro.
        std::vector<NativeTypeShape::Parameter> parts = method.parameters;
        if (method.result)
        {
            parts.push_back(*method.result);
        }
        for (std::size_t part = 0; part < parts.size(); ++part)
        {
            const auto& parameter = parts[part];
            interop::CppNativeStructParameter mirroredParameter;
            mirroredParameter.builtin = parameter.builtin;
            mirroredParameter.pointerDepth = parameter.pointerDepth;
            mirroredParameter.reference = parameter.reference;
            mirroredParameter.constReference = parameter.constReference;
            mirroredParameter.pointeeConst = parameter.pointeeConst; // MM2
            if (!parameter.templateArguments.empty())                // L-146
            {
                std::string usr;
                if (specializeFieldType(parameter.structure, parameter.templateArguments, usr))
                {
                    spellable = false;
                    break;
                }
                mirroredParameter.recordUsr = usr;
            }
            else if (!parameter.structure.empty())
            {
                if (parameter.structure == shape->name || parameter.structure == key)
                {
                    auto self = std::make_shared<interop::CppNativeStruct>();
                    self->moduleName = structure->moduleName;
                    self->namespaceSegments = structure->namespaceSegments;
                    self->containingTypes = structure->containingTypes; // NT1
                    self->name = structure->name;
                    mirroredParameter.structure = std::move(self);
                }
                else if (const auto nested =
                             resolveCppNativeStruct(project, parameter.structure, memberScope, depth + 1,
                                                    parameter.reference || parameter.pointerDepth > 0);
                         nested && std::holds_alternative<std::shared_ptr<const interop::CppNativeStruct>>(*nested))
                {
                    mirroredParameter.structure = std::get<std::shared_ptr<const interop::CppNativeStruct>>(*nested);
                }
                else if (const auto cppType = lookupMirrorCppType(parameter.structure))
                {
                    if (!cppType->first.empty())
                    {
                        mirroredParameter.builtin = cppType->first;
                    }
                    else
                    {
                        mirroredParameter.recordUsr = cppType->second;
                    }
                }
                else
                {
                    spellable = false;
                    break;
                }
            }
            if (method.result && part + 1 == parts.size())
            {
                mirrored.result = std::move(mirroredParameter); // MM2
            }
            else
            {
                mirrored.parameters.push_back(std::move(mirroredParameter));
            }
        }
        if (spellable)
        {
            structure->methods.push_back(std::move(mirrored));
        }
    }
    std::shared_ptr<const interop::CppNativeStruct> result = std::move(structure);
    nativeStructs.emplace(std::make_pair(project, key), result);
    cppNativeMirrorTypes_.insert(compilation::TypeIdentity(result->moduleName, result->namespaceSegments,
                                                           mirrorContainingTypes(result->containingTypes), result->name)
                                     .key());
    return NativeResult(result);
}

bool ProjectCompilation::applyCppTemplateUses(std::string& loadError)
{
    cppFunctionTemplates_.clear();
    cppClassTemplates_.clear();
    cppNativeMirrorTypes_.clear();
    cppNativeMirrorLayouts_.clear();
    cppNativeMirrorState_.reset(); // MM1: the token shapes are read again. / Las formas de tokens se leen otra vez.
    cppUnimportedMacros_.clear();
    cppFunctionMacros_.clear();
    cppFunctionMacroTokens_.clear();
    cppArgumentListMacros_.clear();
    cppBraceInitializerMacros_.clear();
    if (cppProjectSessions_.empty() || !projectGraph_)
    {
        return true;
    }
    // EN: T14-001, T14-003. The macros of each project that are not imported as constants, so a call to one says
    //     why: NativeSharp does not run the C preprocessor over its own code.
    // ES: T14-001, T14-003. Las macros de cada proyecto que no se importan como constantes, para que una llamada
    //     a una diga por que: NativeSharp no aplica el preprocesador C a su propio codigo.
    for (std::size_t ordinal = 0; ordinal < projectGraph_->projects().size(); ++ordinal)
    {
        for (const auto& group : cppProjectSessions_)
        {
            std::error_code ec;
            if (!std::filesystem::equivalent(group.projectFile, projectGraph_->projects()[ordinal].projectFile(), ec) ||
                ec)
            {
                continue;
            }
            for (const auto& session : group.sessions)
            {
                if (session)
                {
                    for (const auto& macro : session->macrosSnapshot())
                    {
                        // EN: T19-003. A function-like macro is expanded at each call by a Clang wrapper.
                        // ES: T19-003. Una macro de funcion se expande en cada llamada con un envoltorio de Clang.
                        // C2-02: an argument-list macro whose elements were all imported. / Una macro lista cuyos
                        //     elementos se importaron todos.
                        // C2-03: a brace-initializer macro with at least one accepted record type. / Una macro
                        //     de llaves con al menos un tipo record aceptado.
                        if (!macro.braceInitializerTypes.empty())
                        {
                            cppBraceInitializerMacros_[ordinal][macro.name] = macro.braceInitializerTypes;
                            continue;
                        }
                        if (macro.argumentListCount != 0 && macro.constant)
                        {
                            cppArgumentListMacros_[ordinal][macro.name] = macro.argumentListCount;
                            cppUnimportedMacros_[ordinal].emplace(
                                macro.name,
                                "expands to a list of " + std::to_string(macro.argumentListCount) +
                                    " arguments; write it as call arguments, where it stands for all of them");
                            continue;
                        }
                        if (macro.functionLike)
                        {
                            cppFunctionMacros_[ordinal].insert(macro.name);
                            if (!macro.tokenParameters.empty())
                            {
                                cppFunctionMacroTokens_[ordinal][macro.name] = macro.tokenParameters;
                            }
                        }
                        else if (!macro.constant)
                        {
                            cppUnimportedMacros_[ordinal].emplace(
                                macro.name,
                                macro.functionLike
                                    ? "is a function-like macro: NativeSharp does not expand C/C++ macros; declare an "
                                      "inline function in the header instead"
                                : macro.argumentListCount != 0
                                    ? "expands to a list of arguments and only fits a call argument; one of its "
                                      "elements "
                                      "is not a value NativeSharp can import"
                                    : "does not expand to a scalar constant that NativeSharp can import");
                        }
                    }
                }
            }
            break;
        }
    }

    struct ProjectTemplates
    {
        std::vector<interop::CppInteropSession*> sessions;
        std::map<std::string, bool> names;
    };

    std::map<std::size_t, ProjectTemplates> byProject;
    for (std::size_t ordinal = 0; ordinal < projectGraph_->projects().size(); ++ordinal)
    {
        const auto& project = projectGraph_->projects()[ordinal];
        // NSMeta X4-06: a precompiled project's source session has no declared reference. / La sesion de fuente de
        //     un proyecto precompilado no tiene referencia declarada.
        for (const auto& group : cppProjectSessions_)
        {
            std::error_code ec;
            if (!std::filesystem::equivalent(group.projectFile, project.projectFile(), ec) || ec)
            {
                continue;
            }
            ProjectTemplates templates;
            for (const auto& session : group.sessions)
            {
                if (!session)
                {
                    continue;
                }
                const auto names = session->templatesSnapshot();
                for (const auto& name : names)
                {
                    std::string dotted;
                    for (std::size_t start = 0; start <= name.qualifiedName.size();)
                    {
                        const auto end = name.qualifiedName.find("::", start);
                        if (!dotted.empty())
                        {
                            dotted += '.';
                        }
                        dotted += name.qualifiedName.substr(start,
                                                            end == std::string::npos ? std::string::npos : end - start);
                        if (end == std::string::npos)
                        {
                            break;
                        }
                        start = end + 2;
                    }
                    if (name.function)
                    {
                        cppFunctionTemplates_[ordinal].insert(name.qualifiedName);
                    }
                    else
                    {
                        cppClassTemplates_[ordinal].insert(dotted);
                    }
                    templates.names.emplace(std::move(dotted), name.function);
                }
                if (!names.empty())
                {
                    templates.sessions.push_back(session.get());
                }
            }
            if (!templates.names.empty())
            {
                byProject.emplace(ordinal, std::move(templates));
            }
            break;
        }
    }
    if (byProject.empty())
    {
        return true;
    }

    // T13-007 / MM1: the NativeSharp structs mirrored for C++ templates (ProjectCompilation::resolveCppNativeStruct).
    for (const auto& [ordinal, templates] : byProject)
    {
        resolveCppNativeStruct(ordinal, std::string(), {}, 17, false);
    }
    auto& nativeTypes = cppNativeMirrorState_->types;
    const auto cppMirrorFieldType = [&](std::size_t project, const std::string& dottedName)
    {
        return this->cppMirrorFieldType(project, dottedName);
    };
    const auto resolveNative = [&](std::size_t project, const std::string& path, const std::vector<std::string>& scope,
                                   unsigned depth, bool pointer)
    {
        return resolveCppNativeStruct(project, path, scope, depth, pointer);
    };

    bool classInstantiated = false;
    bool failed = false;
    // EN: AR1. Map unimported C++ record aliases (dotted and simple names) to their C++ qualified alias names so
    //     naming an alias like `std.ofstream` instantiates its underlying class template specialization on demand.
    // ES: AR1. Mapea alias de records C++ no importados (como `std.ofstream`) para instanciar su especializacion bajo
    //     demanda al verlos en el codigo fuente.
    std::map<std::size_t, std::map<std::string, std::vector<std::string>>> unimportedRecordAliases;
    {
        std::map<std::size_t, std::set<std::string>> importedUsrs;
        for (const auto& type : experimentalCppImportedTypes_)
        {
            if (type.clangUsr && !type.isIncomplete)
            {
                importedUsrs[type.projectOrdinal].insert(*type.clangUsr);
            }
        }
        for (const auto& alias : cppImportedTypeAliases_)
        {
            const interop::CppType* target = &alias.declaration.underlyingType;
            while (target && target->kind == interop::CppTypeKind::Pointer && target->element)
            {
                target = target->element.get();
            }
            if (!target || target->kind != interop::CppTypeKind::Record || !target->recordIdentity ||
                !target->recordIdentity->clangUsr)
            {
                continue;
            }
            const auto& present = importedUsrs[alias.projectOrdinal];
            if (present.contains(*target->recordIdentity->clangUsr))
            {
                continue;
            }
            std::string dotted = alias.declaration.qualifiedName;
            for (std::size_t at = 0; (at = dotted.find("::", at)) != std::string::npos;)
            {
                dotted.replace(at, 2, ".");
            }
            auto& projectMap = unimportedRecordAliases[alias.projectOrdinal];
            auto addEntry = [&](const std::string& key)
            {
                auto& list = projectMap[key];
                if (std::find(list.begin(), list.end(), alias.declaration.qualifiedName) == list.end())
                {
                    list.push_back(alias.declaration.qualifiedName);
                }
            };
            addEntry(dotted);
            if (!alias.declaration.name.empty())
            {
                addEntry(alias.declaration.name);
            }
        }
    }
    std::set<std::pair<std::size_t, std::string>> attemptedRecordAliases;
    std::map<std::string, std::optional<CppTemplateUseRewriter::Specialization>> instantiated;
    for (auto& unit : units_)
    {
        if (!unit || unit->isPrecompiled() || !unit->isLexicallyValid() || unit->isSyntaxValid())
        {
            continue;
        }
        const auto project = byProject.find(unit->projectOrdinal());
        if (project == byProject.end())
        {
            continue;
        }
        const auto projectOrdinal = unit->projectOrdinal();
        using Specialization = CppTemplateUseRewriter::Specialization;
        const auto instantiate = [&](const std::string& qualifiedName, bool function,
                                     const std::vector<interop::CppTemplateArgument>& arguments,
                                     SourceRange range) -> std::optional<Specialization>
        {
            std::string key = std::to_string(projectOrdinal) + (function ? "|f|" : "|c|") + qualifiedName;
            for (const auto& argument : arguments)
            {
                key += "|" + std::to_string(static_cast<int>(argument.kind)) + ":" + argument.builtin + ":" +
                       argument.recordUsr.value_or("") + ":" + std::to_string(argument.pointerDepth) + ":" +
                       std::to_string(argument.integral) + ":" + (argument.boolean ? "1" : "0") + ":" +
                       argument.templateName + ":" +
                       (argument.nativeStruct
                            ? argument.nativeStruct->moduleName + "::" + argument.nativeStruct->name + "@" +
                                  std::to_string(reinterpret_cast<std::uintptr_t>(argument.nativeStruct.get()))
                            : std::string());
                for (const auto& nested : argument.nestedMembers)
                {
                    key += "::" + nested;
                }
                if (!argument.functionParts.empty())
                {
                    key += ":fn(";
                    for (const auto& fp : argument.functionParts)
                    {
                        key += fp.builtin + ":" + fp.recordUsr.value_or("") + ":" + std::to_string(fp.pointerDepth) +
                               ":" + (fp.nativeStruct ? fp.nativeStruct->name : std::string()) + ",";
                    }
                    key += ")";
                }
            }
            if (const auto cached = instantiated.find(key); cached != instantiated.end())
            {
                return cached->second;
            }
            std::optional<Specialization> name;
            std::vector<std::string> notes;
            bool rejected = false;
            for (auto* session : project->second.sessions)
            {
                const auto result = session->instantiateTemplate(qualifiedName, function, arguments);
                if (!result)
                {
                    continue;
                }
                if (!result->instantiated)
                {
                    rejected = true;
                    notes.insert(notes.end(), result->diagnostics.begin(), result->diagnostics.end());
                    continue;
                }
                if (name && name->name != result->name)
                {
                    rejected = true;
                }
                name = Specialization{result->name, result->clangUsr, result->aliasTarget};
                // NSMeta X4-06: the session of a class template a source uses. / La sesion de una plantilla usada.
                if (!function)
                {
                    cppClassTemplateSessions_.emplace(projectOrdinal, session);
                }
                for (const auto& layout : result->nativeLayouts)
                {
                    cppNativeMirrorLayouts_.emplace(cppNativeMirrorLayoutKey(layout), layout);
                }
            }
            if (!name || rejected)
            {
                diagnostics_.reportStructured(
                    diagnostics::DiagnosticId::UnknownTypeName, diagnostics::DiagnosticSeverity::Error, range,
                    "Clang cannot instantiate the C++ template '" + qualifiedName + "' with these arguments", {},
                    std::move(notes));
                failed = true;
                name.reset();
            }
            else if (!function)
            {
                classInstantiated = true;
            }
            instantiated.emplace(key, name);
            return name;
        };
        std::function<std::optional<std::string>(const std::string&, bool)> typeUsrLookup;
        const auto typeUsr = [&](const std::string& dottedName) -> std::optional<std::string>
        {
            return typeUsrLookup(dottedName, true);
        };
        typeUsrLookup = [&](const std::string& dottedName, bool expandMacro) -> std::optional<std::string>
        {
            // EN: NM1. A first segment that is an object-like macro naming one identifier
            //     (`#define btInverseDynamics btInverseDynamicsBullet3`) is expanded, as the C++ preprocessor does for
            //     `btInverseDynamics::MultiBodyTree`, when the name as written finds nothing.
            // ES: NM1. Un primer segmento que es una macro de objeto que nombra un identificador se expande, como hace
            //     el preprocesador C++, cuando el nombre tal como se escribio no encuentra nada.
            const auto retryExpanded = [&]() -> std::optional<std::string>
            {
                const auto dot = dottedName.find('.');
                if (!expandMacro || dot == std::string::npos)
                {
                    return std::nullopt;
                }
                for (auto* session : project->second.sessions)
                {
                    if (const auto expanded = session->identifierMacroExpansion(dottedName.substr(0, dot)))
                    {
                        if (*expanded != dottedName.substr(0, dot))
                        {
                            return typeUsrLookup(*expanded + dottedName.substr(dot), false);
                        }
                    }
                }
                return std::nullopt;
            };
            for (const auto& type : experimentalCppImportedTypes_)
            {
                if (type.projectOrdinal == projectOrdinal && type.clangUsr &&
                    (type.origin == CppImportedTypeOrigin::CppRecord ||
                     type.origin == CppImportedTypeOrigin::CppEnum) &&
                    type.identity.fullyQualifiedName() == dottedName)
                {
                    return type.clangUsr;
                }
            }
            // A C++ alias of a record. / Un alias C++ de un record.
            for (const auto& alias : cppImportedTypeAliases_)
            {
                if (alias.projectOrdinal != projectOrdinal)
                {
                    continue;
                }
                const auto& target = alias.declaration.underlyingType;
                if (target.kind != interop::CppTypeKind::Record || !target.recordIdentity ||
                    !target.recordIdentity->clangUsr)
                {
                    continue;
                }
                std::string dotted = alias.declaration.qualifiedName;
                for (std::size_t at = 0; (at = dotted.find("::", at)) != std::string::npos;)
                {
                    dotted.replace(at, 2, ".");
                }
                if (dotted == dottedName)
                {
                    return target.recordIdentity->clangUsr;
                }
            }
            // NSMeta X4-06: before parsing, a precompiled project's source session names its records too (the
            //     imported types do not exist yet). / Antes del analisis, la sesion de fuente nombra sus records.
            for (auto* session : project->second.sessions)
            {
                if (const auto records = session->recordsSnapshotShared())
                {
                    for (const auto& record : *records)
                    {
                        if (!record.clangUsr)
                        {
                            continue;
                        }
                        std::string dotted = record.qualifiedName;
                        for (std::size_t at = 0; (at = dotted.find("::", at)) != std::string::npos;)
                        {
                            dotted.replace(at, 2, ".");
                        }
                        if (dotted == dottedName)
                        {
                            return record.clangUsr;
                        }
                    }
                }
            }
            return retryExpanded();
        };
        auto& tokens = unit->tokens_;
        // L08: collect file-local `using Alias = Target;` directives (builtin keywords or qualified type names)
        // so C++ template arguments such as `std.numeric_limits<Float>` resolve before generic parsing.
        CppTemplateUseRewriter::LocalAliasMap unitLocalAliases;
        for (std::size_t ti = 0; ti + 4 < tokens.size(); ++ti)
        {
            if (tokens[ti].kind() != lexer::TokenKind::KwUsing ||
                tokens[ti + 1].kind() != lexer::TokenKind::Identifier ||
                tokens[ti + 2].kind() != lexer::TokenKind::Equal)
            {
                continue;
            }
            const std::string aliasName(tokens[ti + 1].lexeme());
            std::size_t cursor = ti + 3;
            std::string targetSpelling;
            if (!CppTemplateUseRewriter::builtinNameFromSpelling(tokens[cursor].lexeme()).empty())
            {
                targetSpelling = std::string(tokens[cursor].lexeme());
                ++cursor;
            }
            else if (tokens[cursor].kind() == lexer::TokenKind::Identifier)
            {
                targetSpelling = std::string(tokens[cursor].lexeme());
                ++cursor;
                while (cursor + 1 < tokens.size() && tokens[cursor].kind() == lexer::TokenKind::Dot &&
                       (tokens[cursor + 1].kind() == lexer::TokenKind::Identifier ||
                        tokens[cursor + 1].kind() == lexer::TokenKind::KwSet ||
                        tokens[cursor + 1].kind() == lexer::TokenKind::KwGet ||
                        tokens[cursor + 1].kind() == lexer::TokenKind::KwString))
                {
                    targetSpelling.push_back('.');
                    targetSpelling.append(tokens[cursor + 1].lexeme());
                    cursor += 2;
                }
            }
            if (!targetSpelling.empty() && cursor < tokens.size() &&
                tokens[cursor].kind() == lexer::TokenKind::Semicolon)
            {
                unitLocalAliases[aliasName] = std::move(targetSpelling);
            }
        }
        // B-T01-01: scan file-local `extern C delegate R Name(P1 a, P2 b);` declarations so explicit C++ template
        // arguments like `std.lower_bound<std.vector<GameEntity*>.iterator, int, GameEntityLess>` can resolve them.
        std::unordered_map<std::string, interop::CppTemplateArgument> unitExternCDelegates;
        {
            const auto parseSimpleDelegateType = [&](std::size_t& cur, interop::CppTemplateArgument& part) -> bool
            {
                if (cur >= tokens.size())
                {
                    return false;
                }
                std::string spelling;
                if (const auto b = CppTemplateUseRewriter::builtinNameFromSpelling(tokens[cur].lexeme()); !b.empty())
                {
                    part.kind = interop::CppTemplateArgument::Kind::Type;
                    part.builtin = std::string(b);
                    ++cur;
                }
                else if (tokens[cur].kind() == lexer::TokenKind::Identifier)
                {
                    spelling = std::string(tokens[cur].lexeme());
                    ++cur;
                    while (cur + 1 < tokens.size() && tokens[cur].kind() == lexer::TokenKind::Dot &&
                           tokens[cur + 1].kind() == lexer::TokenKind::Identifier)
                    {
                        spelling.push_back('.');
                        spelling.append(tokens[cur + 1].lexeme());
                        cur += 2;
                    }
                    if (!unitLocalAliases.empty())
                    {
                        for (unsigned hops = 0; hops < 16; ++hops)
                        {
                            const auto it = unitLocalAliases.find(spelling);
                            if (it == unitLocalAliases.end() || it->second == spelling)
                            {
                                break;
                            }
                            spelling = it->second;
                        }
                    }
                    if (const auto b = CppTemplateUseRewriter::builtinNameFromSpelling(spelling); !b.empty())
                    {
                        part.kind = interop::CppTemplateArgument::Kind::Type;
                        part.builtin = std::string(b);
                    }
                    else
                    {
                        part.kind = interop::CppTemplateArgument::Kind::Type;
                        if (const auto u = typeUsr(spelling))
                        {
                            part.recordUsr = *u;
                        }
                        else
                        {
                            const bool isPtr =
                                cur < tokens.size() &&
                                (tokens[cur].kind() == lexer::TokenKind::Star ||
                                 (cur + 1 < tokens.size() && tokens[cur].kind() == lexer::TokenKind::KwConst &&
                                  tokens[cur + 1].kind() == lexer::TokenKind::Star));
                            const auto nat = resolveNative(projectOrdinal, spelling, {}, 0, isPtr);
                            if (!nat || !std::holds_alternative<std::shared_ptr<const interop::CppNativeStruct>>(*nat))
                            {
                                return false;
                            }
                            part.kind = interop::CppTemplateArgument::Kind::NativeStruct;
                            part.nativeStruct = std::get<std::shared_ptr<const interop::CppNativeStruct>>(*nat);
                        }
                    }
                }
                else
                {
                    return false;
                }
                if (cur + 1 < tokens.size() && tokens[cur].kind() == lexer::TokenKind::KwConst &&
                    tokens[cur + 1].kind() == lexer::TokenKind::Star)
                {
                    part.pointeeConst = true;
                    ++cur;
                }
                while (cur < tokens.size() && tokens[cur].kind() == lexer::TokenKind::Star)
                {
                    ++part.pointerDepth;
                    ++cur;
                }
                return true;
            };
            for (std::size_t ti = 0; ti + 5 < tokens.size(); ++ti)
            {
                if (tokens[ti].kind() != lexer::TokenKind::KwExtern || tokens[ti + 1].lexeme() != "C" ||
                    tokens[ti + 2].kind() != lexer::TokenKind::KwDelegate)
                {
                    continue;
                }
                std::size_t cur = ti + 3;
                interop::CppTemplateArgument fnArg;
                fnArg.kind = interop::CppTemplateArgument::Kind::FunctionPointer;
                fnArg.functionParts.emplace_back();
                if (!parseSimpleDelegateType(cur, fnArg.functionParts.back()))
                {
                    continue;
                }
                if (cur + 2 >= tokens.size() || tokens[cur].kind() != lexer::TokenKind::Identifier ||
                    tokens[cur + 1].kind() != lexer::TokenKind::LeftParen)
                {
                    continue;
                }
                const std::string dlgName(tokens[cur].lexeme());
                cur += 2;
                bool ok = true;
                if (cur < tokens.size() && tokens[cur].kind() != lexer::TokenKind::RightParen)
                {
                    while (cur < tokens.size())
                    {
                        fnArg.functionParts.emplace_back();
                        if (!parseSimpleDelegateType(cur, fnArg.functionParts.back()))
                        {
                            ok = false;
                            break;
                        }
                        if (cur < tokens.size() && tokens[cur].kind() == lexer::TokenKind::Identifier)
                        {
                            ++cur;
                        }
                        if (cur < tokens.size() && tokens[cur].kind() == lexer::TokenKind::Comma)
                        {
                            ++cur;
                            continue;
                        }
                        if (cur < tokens.size() && tokens[cur].kind() == lexer::TokenKind::RightParen)
                        {
                            break;
                        }
                        ok = false;
                        break;
                    }
                }
                if (ok && cur < tokens.size() && tokens[cur].kind() == lexer::TokenKind::RightParen)
                {
                    unitExternCDelegates[dlgName] = std::move(fnArg);
                }
            }
        }
        std::vector<lexer::Token> rewritten;
        std::unordered_map<std::size_t, std::size_t> extraCloseParens;
        bool changed = false;
        for (std::size_t index = 0; index < tokens.size();)
        {
            const bool qualifiedStart = index == 0 || (tokens[index - 1].kind() != lexer::TokenKind::Dot &&
                                                       tokens[index - 1].kind() != lexer::TokenKind::QuestionDot &&
                                                       tokens[index - 1].kind() != lexer::TokenKind::Arrow);
            std::optional<CppTemplateUseRewriter::Use> use;
            if (qualifiedStart && tokens[index].kind() == lexer::TokenKind::Identifier)
            {
                // AR1: check if this identifier chain names an unimported C++ record alias (e.g. `std.ofstream`).
                if (const auto aliasMapIt = unimportedRecordAliases.find(projectOrdinal);
                    aliasMapIt != unimportedRecordAliases.end() && !aliasMapIt->second.empty())
                {
                    std::string dotted(tokens[index].lexeme());
                    std::size_t endIdx = index;
                    while (endIdx + 2 < tokens.size() && tokens[endIdx + 1].kind() == lexer::TokenKind::Dot &&
                           tokens[endIdx + 2].kind() == lexer::TokenKind::Identifier)
                    {
                        dotted.push_back('.');
                        dotted.append(tokens[endIdx + 2].lexeme());
                        endIdx += 2;
                    }
                    if (const auto found = aliasMapIt->second.find(dotted); found != aliasMapIt->second.end())
                    {
                        for (const auto& cppAliasName : found->second)
                        {
                            if (!attemptedRecordAliases.emplace(projectOrdinal, cppAliasName).second)
                            {
                                continue;
                            }
                            for (auto* session : project->second.sessions)
                            {
                                if (session->instantiateRecordAliasTarget(cppAliasName))
                                {
                                    classInstantiated = true;
                                    cppClassTemplateSessions_.emplace(projectOrdinal, session);
                                }
                            }
                        }
                    }
                }
                use = CppTemplateUseRewriter(
                          tokens, project->second.names, instantiate, typeUsr,
                          [&](const std::string& path, bool pointer)
                          {
                              return resolveNative(projectOrdinal, path, {}, 0, pointer);
                          },
                          [&](SourceRange range, std::string message)
                          {
                              diagnostics_.report(diagnostics::DiagnosticId::UnknownTypeName,
                                                  diagnostics::DiagnosticSeverity::Error, range, std::move(message));
                              failed = true;
                          })
                          .deduceClass(
                              [&](const std::string& qualifiedName,
                                  const std::vector<interop::CppTemplateArgument>& arguments)
                                  -> std::optional<CppTemplateUseRewriter::Specialization>
                              {
                                  for (auto* session : project->second.sessions)
                                  {
                                      if (const auto result = session->deduceClassTemplate(qualifiedName, arguments);
                                          result && result->instantiated)
                                      {
                                          classInstantiated = true;
                                          for (const auto& layout : result->nativeLayouts)
                                          {
                                              cppNativeMirrorLayouts_.emplace(cppNativeMirrorLayoutKey(layout), layout);
                                          }
                                          return CppTemplateUseRewriter::Specialization{result->name, result->clangUsr,
                                                                                        result->aliasTarget};
                                      }
                                  }
                                  return std::nullopt;
                              })
                          .builtinAlias(
                              [&](const std::string& dottedName) -> std::string
                              { // NA5
                                  const auto aliased = cppMirrorFieldType(projectOrdinal, dottedName);
                                  return aliased && !aliased->first.empty() ? aliased->first : std::string();
                              })
                          .localAliases(&unitLocalAliases)
                          .externCDelegateArg(
                              [&](const std::string& dottedName) -> std::optional<interop::CppTemplateArgument>
                              {
                                  if (const auto it = unitExternCDelegates.find(dottedName);
                                      it != unitExternCDelegates.end())
                                  {
                                      return it->second;
                                  }
                                  const auto dot = dottedName.rfind('.');
                                  if (dot != std::string::npos)
                                  {
                                      if (const auto it = unitExternCDelegates.find(dottedName.substr(dot + 1));
                                          it != unitExternCDelegates.end())
                                      {
                                          return it->second;
                                      }
                                  }
                                  return std::nullopt;
                              })
                          .fieldType(
                              [&](std::string_view typeName, std::string_view member) -> std::string
                              {
                                  // A struct of the project by its simple name; one builtin, non-pointer instance
                                  // field. / Un
                                  //     struct del proyecto por su nombre simple; un campo builtin de instancia.
                                  const auto types = nativeTypes.find(projectOrdinal);
                                  if (types == nativeTypes.end())
                                  {
                                      return {};
                                  }
                                  std::string found;
                                  for (const auto& [key, shape] : types->second)
                                  {
                                      if (shape.isClass || shape.name != typeName)
                                      {
                                          continue;
                                      }
                                      for (const auto& field : shape.fields)
                                      {
                                          if (field.name != member)
                                          {
                                              continue;
                                          }
                                          if (field.builtin.empty() || field.pointerDepth != 0 ||
                                              !field.arrayExtents.empty() || (!found.empty() && found != field.builtin))
                                          {
                                              return {};
                                          }
                                          found = field.builtin;
                                      }
                                  }
                                  return found;
                              })
                          .preDeduce(
                              [&](const std::string& qualifiedName,
                                  const std::vector<interop::CppTemplateArgument>& explicitArguments,
                                  const std::vector<interop::CppTemplateArgument>& callArguments)
                              {
                                  for (auto* session : project->second.sessions)
                                  {
                                      if (const auto result = session->deduceFunctionTemplateCallWithExplicit(
                                              qualifiedName, callArguments, explicitArguments);
                                          result && result->instantiated)
                                      {
                                          break;
                                      }
                                  }
                              })
                          .deferUnboundPack(
                              [&](const std::string& qualifiedName, std::size_t explicitCount)
                              {
                                  return std::any_of(project->second.sessions.begin(), project->second.sessions.end(),
                                                     [&](const auto* session)
                                                     {
                                                         return session->functionTemplateHasUnboundPack(qualifiedName,
                                                                                                        explicitCount);
                                                     });
                              })
                          .makeSharedClass(
                              [&](const interop::CppNativeStruct& structure,
                                  SourceRange range) -> std::optional<std::string>
                              {
                                  std::vector<std::string> notes;
                                  for (auto* session : project->second.sessions)
                                  {
                                      const auto result = session->instantiateMakeSharedClass(structure);
                                      if (!result)
                                      {
                                          continue;
                                      }
                                      if (result->instantiated)
                                      {
                                          classInstantiated = true;
                                          cppClassTemplateSessions_.emplace(projectOrdinal, session);
                                          return result->name;
                                      }
                                      for (const auto& diag : result->diagnostics)
                                      {
                                          notes.push_back(diag);
                                      }
                                  }
                                  diagnostics_.reportStructured(
                                      diagnostics::DiagnosticId::UnknownTypeName,
                                      diagnostics::DiagnosticSeverity::Error, range,
                                      "Clang cannot instantiate 'std::make_shared' for NativeSharp class '" +
                                          structure.name + "'",
                                      {}, std::move(notes));
                                  failed = true;
                                  return std::nullopt;
                              })
                          .match(index);
            }
            if (!use || use->failed)
            {
                if (changed)
                {
                    rewritten.push_back(tokens[index]);
                }
                if (const auto extra = extraCloseParens.find(index); extra != extraCloseParens.end())
                {
                    for (std::size_t count = 0; count < extra->second; ++count)
                    {
                        rewritten.emplace_back(lexer::TokenKind::RightParen, tokens[index].range(), ")");
                    }
                }
                ++index;
                continue;
            }
            if (!changed)
            {
                rewritten.assign(tokens.begin(), tokens.begin() + index);
                changed = true;
            }
            if (!use->makeSharedClassHelper.empty())
            {
                std::size_t depth = 0;
                std::size_t matchingClose = tokens.size();
                for (std::size_t scan = use->makeSharedOpenParen; scan < tokens.size(); ++scan)
                {
                    if (tokens[scan].kind() == lexer::TokenKind::LeftParen)
                    {
                        ++depth;
                    }
                    else if (tokens[scan].kind() == lexer::TokenKind::RightParen)
                    {
                        if (--depth == 0)
                        {
                            matchingClose = scan;
                            break;
                        }
                    }
                }
                if (matchingClose < tokens.size())
                {
                    const SourceRange callSpan(tokens[index].range().begin(), tokens[use->closeIndex].range().end());
                    const auto& nsLexeme = cppTemplateLexemes_.emplace_back("__nsc_rt");
                    const auto& helperLexeme = cppTemplateLexemes_.emplace_back(use->makeSharedClassHelper);
                    rewritten.emplace_back(lexer::TokenKind::Identifier, callSpan, nsLexeme);
                    rewritten.emplace_back(lexer::TokenKind::Dot, callSpan, ".");
                    rewritten.emplace_back(lexer::TokenKind::Identifier, callSpan, helperLexeme);
                    rewritten.emplace_back(lexer::TokenKind::LeftParen, tokens[use->makeSharedOpenParen].range(), "(");
                    rewritten.emplace_back(lexer::TokenKind::KwNew, callSpan, "new");
                    for (std::size_t t = use->makeSharedTypeStart; t < use->makeSharedTypeEnd; ++t)
                    {
                        rewritten.push_back(tokens[t]);
                    }
                    rewritten.push_back(tokens[use->makeSharedOpenParen]);
                    ++extraCloseParens[matchingClose];
                    index = use->makeSharedOpenParen + 1;
                    continue;
                }
            }
            // EN: T19-005. A use of an alias template is replaced by the type it names, written in full: a keyword
            //     for a builtin scalar, or the namespaces, records and name of a record or enum; then its pointers.
            // ES: T19-005. Un uso de una plantilla alias se reemplaza por el tipo que nombra, escrito completo: una
            //     palabra clave para un escalar, o los namespaces, records y nombre de un record o enum; luego sus
            //     punteros.
            if (use->alias)
            {
                const SourceRange whole(tokens[index].range().begin(), tokens[use->closeIndex].range().end());
                const auto& target = *use->alias;
                if (!target.builtin.empty())
                {
                    using lexer::TokenKind;
                    static const std::map<std::string, std::pair<TokenKind, const char*>> keywords{
                        {"bool", {TokenKind::KwBool, "bool"}},
                        {"signed char", {TokenKind::KwSByte, "sbyte"}},
                        {"unsigned char", {TokenKind::KwByte, "byte"}},
                        {"short", {TokenKind::KwShort, "short"}},
                        {"unsigned short", {TokenKind::KwUShort, "ushort"}},
                        {"int", {TokenKind::KwInt, "int"}},
                        {"unsigned int", {TokenKind::KwUInt, "uint"}},
                        {"long long", {TokenKind::KwLong, "long"}},
                        {"unsigned long long", {TokenKind::KwULong, "ulong"}},
                        {"float", {TokenKind::KwFloat, "float"}},
                        {"double", {TokenKind::KwDouble, "double"}},
                        {"void", {TokenKind::KwVoid, "void"}},
                        {"wchar_t", {TokenKind::KwChar, "char"}}};
                    const auto keyword = keywords.find(target.builtin);
                    if (keyword == keywords.end())
                    {
                        diagnostics_.report(
                            diagnostics::DiagnosticId::UnknownTypeName, diagnostics::DiagnosticSeverity::Error, whole,
                            "the C++ alias template names '" + target.builtin + "', which has no NativeSharp keyword");
                        failed = true;
                        rewritten.push_back(tokens[index]);
                        ++index;
                        continue;
                    }
                    rewritten.emplace_back(keyword->second.first, whole, keyword->second.second);
                }
                else
                {
                    for (std::size_t segment = 0; segment < target.path.size(); ++segment)
                    {
                        if (segment)
                        {
                            rewritten.emplace_back(lexer::TokenKind::Dot, whole, ".");
                        }
                        const auto& lexeme = cppTemplateLexemes_.emplace_back(target.path[segment]);
                        rewritten.emplace_back(lexer::TokenKind::Identifier, whole, lexeme);
                    }
                }
                for (unsigned depth = 0; depth < target.pointerDepth; ++depth)
                {
                    rewritten.emplace_back(lexer::TokenKind::Star, whole, "*");
                }
                if (use->next.half)
                {
                    // The first half of >> closed this template; retain the outer >.
                    rewritten.emplace_back(lexer::TokenKind::Greater, tokens[use->closeIndex].range(), ">");
                    index = use->next.index + 1;
                }
                else
                {
                    index = use->next.index;
                }
                continue;
            }
            for (auto prefix = index; prefix < use->nameIndex; ++prefix)
            {
                rewritten.push_back(tokens[prefix]);
            }
            const auto& lexeme = cppTemplateLexemes_.emplace_back(use->name);
            rewritten.emplace_back(
                lexer::TokenKind::Identifier,
                SourceRange(tokens[use->nameIndex].range().begin(), tokens[use->closeIndex].range().end()), lexeme);
            if (use->next.half)
            {
                // The first half of >> closed this template; retain the outer >.
                rewritten.emplace_back(lexer::TokenKind::Greater, tokens[use->closeIndex].range(), ">");
                index = use->next.index + 1;
            }
            else
            {
                index = use->next.index;
            }
        }
        if (changed)
        {
            tokens = std::move(rewritten);
        }
    }
    // The diagnostics carry the rejection, as a parse error does. / Los diagnosticos llevan el rechazo.
    if (failed)
    {
        return false;
    }
    return !classInstantiated || refreshCppImportedTypes(loadError);
}

bool ProjectCompilation::instantiateCppTemplatesAfterGenerics(std::string& loadError)
{
    if (cppProjectSessions_.empty() || cppClassTemplates_.empty() || !projectGraph_)
    {
        return true;
    }

    std::map<std::size_t, std::vector<interop::CppInteropSession*>> sessionsByProject;
    for (std::size_t ordinal = 0; ordinal < projectGraph_->projects().size(); ++ordinal)
    {
        const auto& project = projectGraph_->projects()[ordinal];
        for (const auto& group : cppProjectSessions_)
        {
            std::error_code ec;
            if (!std::filesystem::equivalent(group.projectFile, project.projectFile(), ec) || ec)
            {
                continue;
            }
            auto& list = sessionsByProject[ordinal];
            for (const auto& session : group.sessions)
            {
                if (session)
                {
                    list.push_back(session.get());
                }
            }
            break;
        }
    }
    if (sessionsByProject.empty())
    {
        return true;
    }

    struct InstantiationResult
    {
        std::string name;
        std::optional<std::string> clangUsr;
        std::optional<interop::CppTemplateAliasTarget> alias;
    };

    std::map<std::string, std::optional<InstantiationResult>> instantiated;
    bool classInstantiated = false;
    bool failed = false;

    const auto typeUsrForDotted = [&](std::size_t projectOrdinal,
                                      const std::string& dottedName) -> std::optional<std::string>
    {
        for (const auto& type : experimentalCppImportedTypes_)
        {
            if (type.projectOrdinal == projectOrdinal && type.clangUsr &&
                (type.origin == CppImportedTypeOrigin::CppRecord || type.origin == CppImportedTypeOrigin::CppEnum) &&
                type.identity.fullyQualifiedName() == dottedName)
            {
                return type.clangUsr;
            }
        }
        for (const auto& alias : cppImportedTypeAliases_)
        {
            if (alias.projectOrdinal != projectOrdinal)
            {
                continue;
            }
            const auto& target = alias.declaration.underlyingType;
            if (target.kind != interop::CppTypeKind::Record || !target.recordIdentity ||
                !target.recordIdentity->clangUsr)
            {
                continue;
            }
            std::string dotted = alias.declaration.qualifiedName;
            for (std::size_t at = 0; (at = dotted.find("::", at)) != std::string::npos;)
            {
                dotted.replace(at, 2, ".");
            }
            if (dotted == dottedName)
            {
                return target.recordIdentity->clangUsr;
            }
        }
        if (const auto sit = sessionsByProject.find(projectOrdinal); sit != sessionsByProject.end())
        {
            for (auto* session : sit->second)
            {
                if (const auto records = session->recordsSnapshotShared())
                {
                    for (const auto& record : *records)
                    {
                        if (!record.clangUsr)
                        {
                            continue;
                        }
                        std::string dotted = record.qualifiedName;
                        for (std::size_t at = 0; (at = dotted.find("::", at)) != std::string::npos;)
                        {
                            dotted.replace(at, 2, ".");
                        }
                        if (dotted == dottedName)
                        {
                            return record.clangUsr;
                        }
                    }
                }
            }
        }
        return std::nullopt;
    };

    const auto resolveTemplateDotted =
        [&](std::size_t projectOrdinal, const std::string& baseName, const std::vector<std::string>& importedNamespaces,
            const std::map<std::string, std::string>& aliases) -> std::optional<std::string>
    {
        const auto tit = cppClassTemplates_.find(projectOrdinal);
        if (tit == cppClassTemplates_.end())
        {
            return std::nullopt;
        }
        const auto& known = tit->second;
        if (known.contains(baseName))
        {
            return baseName;
        }
        for (const std::string& ns : importedNamespaces)
        {
            if (ns.empty())
            {
                continue;
            }
            std::string candidate = ns + "." + baseName;
            if (known.contains(candidate))
            {
                return candidate;
            }
        }
        const std::size_t dot = baseName.find('.');
        const std::string first = dot == std::string::npos ? baseName : baseName.substr(0, dot);
        if (const auto ait = aliases.find(first); ait != aliases.end())
        {
            std::string expanded = dot == std::string::npos ? ait->second : ait->second + baseName.substr(dot);
            if (known.contains(expanded))
            {
                return expanded;
            }
        }
        return std::nullopt;
    };

    const auto buildTemplateArg =
        [&](std::size_t projectOrdinal, const ast::TypeSyntax* arg, const std::vector<std::string>& importedNamespaces,
            const std::map<std::string, std::string>& aliases, interop::CppTemplateArgument& out) -> bool
    {
        if (arg == nullptr)
        {
            return false;
        }
        std::string constantType;
        std::string constantValue;
        if (language::parseConstGenericArgumentMarker(arg->baseName(), constantType, constantValue))
        {
            if (constantType == "builtin:bool")
            {
                if (constantValue != "true" && constantValue != "false")
                {
                    return false;
                }
                out.kind = interop::CppTemplateArgument::Kind::Boolean;
                out.boolean = constantValue == "true";
                return true;
            }
            if (!constantType.starts_with("builtin:"))
            {
                return false;
            }
            try
            {
                std::size_t consumed = 0;
                const auto bits = std::stoull(constantValue, &consumed, 10);
                if (consumed != constantValue.size())
                {
                    return false;
                }
                out.kind = interop::CppTemplateArgument::Kind::Integral;
                out.integral = static_cast<std::int64_t>(bits);
                out.integralUnsigned = bits > static_cast<std::uint64_t>(INT64_MAX) &&
                                       (constantType == "builtin:byte" || constantType == "builtin:ushort" ||
                                        constantType == "builtin:uint" || constantType == "builtin:ulong" ||
                                        constantType == "builtin:nuint" || constantType == "builtin:char");
                return true;
            }
            catch (...)
            {
                return false;
            }
        }
        if (arg->constExpression() != nullptr)
        {
            const ast::AstNode* expr = arg->constExpression();
            bool negative = false;
            if (expr->kind() == ast::AstNodeKind::UnaryExpression && expr->tokenKind() == lexer::TokenKind::Minus &&
                expr->first() != nullptr)
            {
                negative = true;
                expr = expr->first();
            }
            if (expr->kind() == ast::AstNodeKind::IntegerLiteralExpression)
            {
                std::string text = expr->text();
                std::erase(text, '_');
                while (!text.empty() &&
                       (text.back() == 'u' || text.back() == 'U' || text.back() == 'l' || text.back() == 'L'))
                {
                    text.pop_back();
                }
                try
                {
                    const long long parsed = std::stoll(text, nullptr, 0);
                    out.kind = interop::CppTemplateArgument::Kind::Integral;
                    out.integral = negative ? -parsed : parsed;
                    return true;
                }
                catch (...)
                {
                    return false;
                }
            }
            if (expr->kind() == ast::AstNodeKind::BooleanLiteralExpression)
            {
                out.kind = interop::CppTemplateArgument::Kind::Boolean;
                out.boolean = expr->text() == "true";
                return true;
            }
            return false;
        }

        out.kind = interop::CppTemplateArgument::Kind::Type;
        out.pointeeConst = arg->isPointeeConst();
        for (const auto& mod : arg->modifiers())
        {
            if (mod.kind == ast::TypeModifierSyntaxKind::Pointer)
            {
                ++out.pointerDepth;
            }
        }

        std::string name = arg->baseName();
        if (!arg->nestedTypeSuffix().empty())
        {
            name += arg->nestedTypeSuffix();
        }
        if (const auto ait = aliases.find(name); ait != aliases.end())
        {
            name = ait->second;
        }
        else if (const std::size_t dot = name.find('.'); dot != std::string::npos)
        {
            if (const auto firstIt = aliases.find(name.substr(0, dot)); firstIt != aliases.end())
            {
                name = firstIt->second + name.substr(dot);
            }
        }

        if (const auto builtin = CppTemplateUseRewriter::builtinNameFromSpelling(name); !builtin.empty())
        {
            out.builtin = std::string(builtin);
            return true;
        }
        if (name == "void")
        {
            out.builtin = "void";
            return true;
        }

        const auto resolveWithNested = [&](const std::string& candidate) -> bool
        {
            if (const auto usr = typeUsrForDotted(projectOrdinal, candidate))
            {
                out.recordUsr = *usr;
                return true;
            }
            std::vector<std::string> trailing;
            std::string prefix = candidate;
            while (true)
            {
                const std::size_t lastDot = prefix.rfind('.');
                if (lastDot == std::string::npos)
                {
                    break;
                }
                trailing.push_back(prefix.substr(lastDot + 1));
                prefix.resize(lastDot);
                if (const auto usr = typeUsrForDotted(projectOrdinal, prefix))
                {
                    out.recordUsr = *usr;
                    std::reverse(trailing.begin(), trailing.end());
                    out.nestedMembers = std::move(trailing);
                    return true;
                }
            }
            return false;
        };

        if (resolveWithNested(name))
        {
            return true;
        }
        for (const std::string& ns : importedNamespaces)
        {
            if (!ns.empty() && resolveWithNested(ns + "." + name))
            {
                return true;
            }
        }
        // A NativeSharp struct argument starts the mirror at depth 0; depth 17 is past the nesting limit of
        // resolveCppNativeStruct, which then never resolved a struct here.
        // L-112: a NativeSharp class by value is its object pointer; `NsClass*` is rejected by the token rewriter.
        //     / Una clase NativeSharp por valor es el puntero a su objeto.
        if (const auto probe = resolveCppNativeStruct(projectOrdinal, name, importedNamespaces, 0, true))
        {
            if (const auto* ptr = std::get_if<std::shared_ptr<const interop::CppNativeStruct>>(&*probe);
                ptr && *ptr && (*ptr)->isClass)
            {
                if (out.pointerDepth > 0)
                {
                    return false;
                }
                out.kind = interop::CppTemplateArgument::Kind::NativeStruct;
                out.nativeStruct = *ptr;
                out.pointerDepth = 1;
                return true;
            }
        }
        if (const auto native =
                resolveCppNativeStruct(projectOrdinal, name, importedNamespaces, 0, out.pointerDepth > 0))
        {
            if (const auto* ptr = std::get_if<std::shared_ptr<const interop::CppNativeStruct>>(&*native))
            {
                // The Clang session mirrors a NativeSharp struct only for a NativeStruct argument.
                out.kind = interop::CppTemplateArgument::Kind::NativeStruct;
                out.nativeStruct = *ptr;
                return true;
            }
        }
        return false;
    };

    std::function<void(std::size_t, ast::TypeSyntax*, const std::vector<std::string>&,
                       const std::map<std::string, std::string>&)>
        rewriteType;
    rewriteType = [&](std::size_t projectOrdinal, ast::TypeSyntax* type,
                      const std::vector<std::string>& importedNamespaces,
                      const std::map<std::string, std::string>& aliases)
    {
        if (type == nullptr)
        {
            return;
        }
        for (ast::TypeSyntax* argument : type->typeArguments())
        {
            rewriteType(projectOrdinal, argument, importedNamespaces, aliases);
        }
        rewriteType(projectOrdinal, type->functionReturnType(), importedNamespaces, aliases);
        rewriteType(projectOrdinal, type->functionErrorType(), importedNamespaces, aliases);

        if (type->typeArguments().empty())
        {
            if (!type->nestedTypeSuffix().empty())
            {
                type->setBaseName(type->baseName() + type->nestedTypeSuffix());
                type->setNestedTypeSuffix({});
            }
            return;
        }

        const auto resolvedDotted =
            resolveTemplateDotted(projectOrdinal, type->baseName(), importedNamespaces, aliases);
        if (!resolvedDotted)
        {
            return;
        }

        const auto sit = sessionsByProject.find(projectOrdinal);
        if (sit == sessionsByProject.end() || sit->second.empty())
        {
            return;
        }

        std::vector<interop::CppTemplateArgument> args;
        args.reserve(type->typeArguments().size());
        for (const ast::TypeSyntax* argSyntax : type->typeArguments())
        {
            interop::CppTemplateArgument arg;
            if (!buildTemplateArg(projectOrdinal, argSyntax, importedNamespaces, aliases, arg))
            {
                return;
            }
            args.push_back(std::move(arg));
        }

        std::string qualifiedName = *resolvedDotted;
        for (std::size_t at = 0; (at = qualifiedName.find('.', at)) != std::string::npos;)
        {
            qualifiedName.replace(at, 1, "::");
            at += 2;
        }

        std::string key = std::to_string(projectOrdinal) + "|c|" + qualifiedName;
        for (const auto& argument : args)
        {
            key += "|" + std::to_string(static_cast<int>(argument.kind)) + ":" + argument.builtin + ":" +
                   argument.recordUsr.value_or("") + ":" + std::to_string(argument.pointerDepth) + ":" +
                   std::to_string(argument.integral) + ":" + (argument.integralUnsigned ? "u" : "s") + ":" +
                   (argument.boolean ? "1" : "0") + ":" +
                   (argument.nativeStruct ? argument.nativeStruct->moduleName + "::" + argument.nativeStruct->name
                                          : std::string());
            for (const auto& nested : argument.nestedMembers)
            {
                key += "::" + nested;
            }
        }

        std::optional<InstantiationResult> spec;
        if (const auto cached = instantiated.find(key); cached != instantiated.end())
        {
            spec = cached->second;
        }
        else
        {
            std::vector<std::string> notes;
            bool rejected = false;
            for (auto* session : sit->second)
            {
                const auto result = session->instantiateTemplate(qualifiedName, false, args);
                if (!result)
                {
                    continue;
                }
                if (!result->instantiated)
                {
                    rejected = true;
                    notes.insert(notes.end(), result->diagnostics.begin(), result->diagnostics.end());
                    continue;
                }
                if (spec && spec->name != result->name)
                {
                    rejected = true;
                }
                spec = InstantiationResult{result->name, result->clangUsr, result->aliasTarget};
                cppClassTemplateSessions_.emplace(projectOrdinal, session);
                for (const auto& layout : result->nativeLayouts)
                {
                    cppNativeMirrorLayouts_.emplace(cppNativeMirrorLayoutKey(layout), layout);
                }
            }
            if (!spec || rejected)
            {
                diagnostics_.reportStructured(
                    diagnostics::DiagnosticId::UnknownTypeName, diagnostics::DiagnosticSeverity::Error, type->range(),
                    "Clang cannot instantiate the C++ template '" + qualifiedName + "' with these arguments", {},
                    std::move(notes));
                failed = true;
                spec.reset();
            }
            else
            {
                classInstantiated = true;
            }
            instantiated.emplace(key, spec);
        }
        if (!spec)
        {
            return;
        }

        const std::string suffix = type->nestedTypeSuffix();
        if (spec->alias)
        {
            const auto& target = *spec->alias;
            if (!target.builtin.empty())
            {
                static const std::map<std::string, std::pair<lexer::TokenKind, const char*>> keywords{
                    {"bool", {lexer::TokenKind::KwBool, "bool"}},
                    {"signed char", {lexer::TokenKind::KwSByte, "sbyte"}},
                    {"unsigned char", {lexer::TokenKind::KwByte, "byte"}},
                    {"short", {lexer::TokenKind::KwShort, "short"}},
                    {"unsigned short", {lexer::TokenKind::KwUShort, "ushort"}},
                    {"int", {lexer::TokenKind::KwInt, "int"}},
                    {"unsigned int", {lexer::TokenKind::KwUInt, "uint"}},
                    {"long long", {lexer::TokenKind::KwLong, "long"}},
                    {"unsigned long long", {lexer::TokenKind::KwULong, "ulong"}},
                    {"float", {lexer::TokenKind::KwFloat, "float"}},
                    {"double", {lexer::TokenKind::KwDouble, "double"}},
                    {"wchar_t", {lexer::TokenKind::KwChar, "char"}},
                    {"void", {lexer::TokenKind::KwVoid, "void"}}};
                if (const auto kw = keywords.find(target.builtin); kw != keywords.end())
                {
                    type->setBaseTokenKind(kw->second.first);
                    type->setBaseName(kw->second.second);
                }
            }
            else
            {
                std::string joined;
                for (const std::string& segment : target.path)
                {
                    if (!joined.empty())
                    {
                        joined.push_back('.');
                    }
                    joined += segment;
                }
                type->setBaseTokenKind(lexer::TokenKind::Identifier);
                type->setBaseName(joined + suffix);
            }
            if (target.pointerDepth > 0)
            {
                std::vector<ast::TypeModifierSyntax> ptrs;
                ptrs.reserve(target.pointerDepth);
                for (unsigned d = 0; d < target.pointerDepth; ++d)
                {
                    ast::TypeModifierSyntax mod;
                    mod.kind = ast::TypeModifierSyntaxKind::Pointer;
                    ptrs.push_back(mod);
                }
                type->prependModifiers(ptrs);
            }
        }
        else
        {
            std::string nsPrefix;
            if (const std::size_t lastDot = resolvedDotted->rfind('.'); lastDot != std::string::npos)
            {
                nsPrefix = resolvedDotted->substr(0, lastDot + 1);
            }
            type->setBaseTokenKind(lexer::TokenKind::Identifier);
            type->setBaseName(nsPrefix + spec->name + suffix);
        }
        type->setNestedTypeSuffix({});
        type->clearTypeArguments();
    };

    std::function<void(std::size_t, ast::AstNode*, std::vector<std::string>, std::map<std::string, std::string>)>
        walkNode;
    walkNode = [&](std::size_t projectOrdinal, ast::AstNode* node, std::vector<std::string> importedNamespaces,
                   std::map<std::string, std::string> aliases)
    {
        if (node == nullptr)
        {
            return;
        }
        // Skip open generic templates; only process concrete code and cloned specializations.
        if (!node->genericParameters().empty())
        {
            return;
        }

        if (node->kind() == ast::AstNodeKind::CompilationUnit || node->kind() == ast::AstNodeKind::NamespaceDeclaration)
        {
            for (const ast::AstNode* child : node->children())
            {
                if (child == nullptr)
                {
                    continue;
                }
                if (child->kind() == ast::AstNodeKind::UsingNamespaceDirective && !child->text().empty())
                {
                    importedNamespaces.push_back(child->text());
                }
                else if (child->kind() == ast::AstNodeKind::UsingAliasDirective && !child->text().empty() &&
                         !child->auxiliaryText().empty())
                {
                    aliases[child->text()] = child->auxiliaryText();
                }
            }
        }

        rewriteType(projectOrdinal, node->typeSyntax(), importedNamespaces, aliases);
        for (ast::TypeSyntax* syntax : node->typeSyntaxes())
        {
            rewriteType(projectOrdinal, syntax, importedNamespaces, aliases);
        }

        walkNode(projectOrdinal, node->first(), importedNamespaces, aliases);
        walkNode(projectOrdinal, node->second(), importedNamespaces, aliases);
        walkNode(projectOrdinal, node->third(), importedNamespaces, aliases);
        for (ast::AstNode* child : node->children())
        {
            walkNode(projectOrdinal, child, importedNamespaces, aliases);
        }
    };

    for (const auto& unit : units_)
    {
        if (unit == nullptr || unit->syntaxTree() == nullptr)
        {
            continue;
        }
        if (!sessionsByProject.contains(unit->projectOrdinal()))
        {
            continue;
        }
        walkNode(unit->projectOrdinal(), unit->syntaxTree(), {}, {});
    }

    if (failed)
    {
        return false;
    }
    return !classInstantiated || refreshCppImportedTypes(loadError);
}

bool ProjectCompilation::produceSyntaxCorpus(driver::CompilationWorkerPool& syntaxWorkers, std::string& loadError)
{
    if (!restoreTemplateParseProduct(loadError))
    {
        return false;
    }
    if (templateParseCacheHit_)
    {
        if (!enterStage(CompilationStage::Parse, loadError))
        {
            return false;
        }
        capturePristineSyntaxProducts(syntaxWorkers);
        return true;
    }

    bool lexicalOk = true;
    if (!lexSyntaxUnits(syntaxWorkers, lexicalOk, loadError))
    {
        return false;
    }
    if (!parseSyntaxUnits(syntaxWorkers, lexicalOk, loadError))
    {
        return false;
    }
    capturePristineSyntaxProducts(syntaxWorkers);
    return true;
}

bool ProjectCompilation::lexSyntaxUnits(driver::CompilationWorkerPool& syntaxWorkers, bool& lexicalOk,
                                        std::string& loadError)
{
    const ProjectPhaseTimer timing(phaseTimingSink_, progressSink_, startedPhase_, "syntax-lex");
    const std::size_t progressTotal = visibleSourceCount(units_, sourceManager_);
    std::atomic_size_t completed = 0;
    std::vector<diagnostics::DiagnosticEngine> localDiagnostics;
    localDiagnostics.reserve(units_.size());
    for (std::size_t index = 0; index < units_.size(); ++index)
    {
        localDiagnostics.emplace_back(diagnostics_.errorLimit());
        if (units_[index]->isLexicallyValid())
        {
            continue;
        }
        syntaxWorkers.submit(
            [&, index](std::size_t)
            {
                const source::SourceFile* sourceFile = sourceManager_.getFile(units_[index]->fileId());
                if (sourceFile == nullptr)
                {
                    throw std::logic_error("syntax unit has no SourceFile slot");
                }
                units_[index]->lex(*sourceFile, localDiagnostics[index]);
                if (!isMetadataBackedVirtualSource(sourceFile->path()))
                {
                    reportSourceProgress(progressSink_, "syntax-lex", sourceFile->path(),
                                         completed.fetch_add(1, std::memory_order_relaxed) + 1U, progressTotal);
                }
            });
    }
    if (!waitForSyntaxWorkers(syntaxWorkers, "lexing", loadError))
    {
        return false;
    }
    lexicalOk = true;
    for (std::size_t index = 0; index < units_.size(); ++index)
    {
        lexicalOk = units_[index]->isLexicallyValid() && lexicalOk;
    }
    diagnostics_.mergeDeterministically(localDiagnostics);
    return true;
}

bool ProjectCompilation::parseSyntaxUnits(driver::CompilationWorkerPool& syntaxWorkers, bool lexicalOk,
                                          std::string& loadError)
{
    const ProjectPhaseTimer timing(phaseTimingSink_, progressSink_, startedPhase_, "syntax-parse");
    if (!applyCppTemplateUses(loadError))
    {
        return false;
    }
    const auto knownTypesByProject = parserTypeIndexesByProject(*projectGraph_, units_, {});
    std::vector<std::pair<std::size_t, std::string>> cppNamespaces;
    if (!experimentalCppImportedTypes_.empty() && cppNamespaceProvider_ &&
        !cppNamespaceProvider_(*projectGraph_, cppProjectSessions_, cppNamespaces, loadError))
    {
        return false;
    }
    std::vector<CppImportedTypeDeclaration> parserTypes = experimentalCppImportedTypes_;
    if (cppPrecompiledParserTypeProvider_ && !cppPrecompiledParserTypeProvider_(*this, parserTypes, loadError))
    {
        return false;
    }
    std::vector<std::optional<parser::ScopedKnownTypeNames>> scopedNames;
    if (!prepareCppScopedParserNames(*projectGraph_, units_, parserTypes, cppNamespaces, cppImportedTypeAliases_,
                                     scopedNames, loadError))
    {
        return false;
    }
    // EN: X2. foreach builds its C++ range candidate only when this compilation may see C++ records (any C++
    //     session, imported type, namespace or configured C++ provider); otherwise it costs a candidate per loop.
    // ES: X2. foreach construye su candidato de rango C++ solo si esta compilacion puede ver records C++.
    const bool cppRangeCandidates = !parserTypes.empty() || !cppNamespaces.empty() || !cppProjectSessions_.empty() ||
                                    experimentalCppImportedTypesConfigured_ || cppImportedFunctionsConfigured_ ||
                                    experimentalCppLifetimeMethodProvider_ || experimentalCppInstanceMethodProvider_ ||
                                    experimentalCppInstanceFieldProvider_ || experimentalCppStaticMethodProvider_ ||
                                    experimentalCppStaticFieldProvider_ || cppPrecompiledParserTypeProvider_;
    const std::size_t progressTotal = visibleSourceCount(units_, sourceManager_);
    std::atomic_size_t completed = 0;
    internal::SourceSyntaxCache sourceCache;
    // C++ overlays and token rewriting depend on a live import session.
    // Leave those inputs on the normal path until that context is proven.
    if (lexicalOk && cppProjectSessions_.empty() && !cppInteropSession_ && parserTypes.empty() &&
        cppNamespaces.empty() && cppImportedTypeAliases_.empty() &&
        std::any_of(units_.begin(), units_.end(),
                    [](const auto& unit)
                    {
                        return !unit->isPrecompiled() && !unit->isSyntaxValid() &&
                               unit->tokens().size() >= internal::SourceSyntaxCache::minimumTokens;
                    }))
    {
        sourceCache.initialize(templateCacheRoot_, units_.size(), *projectGraph_, projectLoadOptions_,
                               knownTypesByProject, cppRangeCandidates);
    }
    bool syntaxOk = lexicalOk;
    std::vector<diagnostics::DiagnosticEngine> localDiagnostics;
    localDiagnostics.reserve(units_.size());
    for (std::size_t index = 0; index < units_.size(); ++index)
    {
        localDiagnostics.emplace_back(diagnostics_.errorLimit());
        if (!units_[index]->isLexicallyValid() || units_[index]->isSyntaxValid())
        {
            continue;
        }
        if (cppRangeCandidates)
        {
            units_[index]->enableCppRangeCandidates();
        }
        syntaxWorkers.submit(
            [&, index](std::size_t)
            {
                auto& unit = *units_[index];
                const auto* source = sourceManager_.getFile(unit.fileId());
                const bool eligible =
                    source != nullptr && !scopedNames[index] && sourceCache.identify(index, unit, *source);
                std::unique_ptr<ast::AstArena> arena;
                ast::AstNode* tree = nullptr;
                if (eligible && sourceCache.restore(index, unit, *source, arena, tree))
                {
                    unit.arena_ = std::move(arena);
                    unit.syntaxTree_ = tree;
                    unit.syntaxValid_ = true;
                }
                else
                {
                    unit.parse(localDiagnostics[index], *knownTypesByProject.at(unit.projectOrdinal()),
                               scopedNames[index] ? &*scopedNames[index] : nullptr);
                    if (eligible && unit.isSyntaxValid() && localDiagnostics[index].diagnostics().empty())
                    {
                        sourceCache.publish(index, unit);
                    }
                }
                const auto sourceName = sourceManager_.getPath(SourceLocation(units_[index]->fileId(), 0U));
                const std::filesystem::path sourcePath(std::u8string(sourceName.begin(), sourceName.end()));
                if (!isMetadataBackedVirtualSource(sourcePath))
                {
                    reportSourceProgress(progressSink_, "syntax-parse", sourcePath,
                                         completed.fetch_add(1, std::memory_order_relaxed) + 1U, progressTotal);
                }
            });
    }
    if (!waitForSyntaxWorkers(syntaxWorkers, "parsing", loadError))
    {
        return false;
    }
    scopedNames.clear();
    scopedNames.shrink_to_fit();
    for (std::size_t index = 0; index < units_.size(); ++index)
    {
        syntaxOk = units_[index]->isSyntaxValid() && syntaxOk;
    }
    diagnostics_.mergeDeterministically(localDiagnostics);
    if (!syntaxOk || diagnostics_.hasErrors())
    {
        return false;
    }
    sourceCache.finish(reportSink_);
    // EN: C2-02. A call argument that names an argument-list macro stands for its elements, in order, as the C
    //     preprocessor expands it: `aiGetMaterialColor(m, AI_MATKEY_COLOR, &c)` passes `"$clr.diffuse", 0, 0`. A unit
    //     that declares a variable, parameter, field or member with the macro's name keeps NativeSharp's lookup.
    // ES: C2-02. Un argumento de llamada que nombra una macro lista equivale a sus elementos, en orden, como los
    //     expande el preprocesador C. Una unidad que declara una variable, parametro, campo o miembro con el nombre de
    //     la macro conserva la busqueda de NativeSharp.
    std::set<std::string, std::less<>> defaultConstantNames;
    for (const auto& unit : units_)
    {
        if (unit && unit->syntaxTree())
        {
            collectDefaultConstantNames(*unit->syntaxTree(), defaultConstantNames);
        }
    }
    // MC1: the names the program declares itself are never read as C/C++ constants in an array dimension.
    std::set<std::string, std::less<>> declaredArrayNames;
    for (const auto& unit : units_)
    {
        if (unit && unit->syntaxTree())
        {
            collectDeclaredNames(*unit->syntaxTree(), declaredArrayNames);
        }
    }
    MacroDimensionCache macroDimensions;
    for (auto& unit : units_)
    {
        if (!unit || !unit->syntaxTree())
        {
            continue;
        }
        // L-021: defaults that are expressions become forwarding overloads. / Defaults expresion: sobrecargas.
        synthesizeDefaultArgumentOverloads(*unit->syntaxTree(), unit->arena(), defaultConstantNames);
        // X4-04: C++ variable templates written as values. / Plantillas de variable C++ escritas como valores.
        for (const auto& group : cppProjectSessions_)
        {
            std::error_code ec;
            if (!std::filesystem::equivalent(group.projectFile,
                                             projectGraph_->projects()[unit->projectOrdinal()].projectFile(), ec) ||
                ec)
            {
                continue;
            }
            std::set<const ast::AstNode*> visited;
            evaluateVariableTemplatesInTree(*unit->syntaxTree(), unit->arena(), *unit, group.sessions, visited);
            break;
        }
        // MC1: every unit of a project with C/C++ references, also when no function-like macro is imported.
        for (const auto& group : cppProjectSessions_)
        {
            std::error_code ec;
            if (!std::filesystem::equivalent(group.projectFile,
                                             projectGraph_->projects()[unit->projectOrdinal()].projectFile(), ec) ||
                ec)
            {
                continue;
            }
            static const std::set<std::string, std::less<>> noFunctionMacros;
            const auto macros = cppFunctionMacros_.find(unit->projectOrdinal());
            std::set<const ast::AstNode*> visited;
            evaluateMacroArrayDimensionsInTree(*unit->syntaxTree(), unit->arena(),
                                               macros != cppFunctionMacros_.end() ? macros->second : noFunctionMacros,
                                               declaredArrayNames, group.sessions, macroDimensions, visited);
            break;
        }
        if (const auto braces = cppBraceInitializerMacros_.find(unit->projectOrdinal());
            braces != cppBraceInitializerMacros_.end())
        {
            std::set<std::string, std::less<>> declared;
            collectDeclaredNames(*unit->syntaxTree(), declared);
            std::map<std::string, std::vector<std::string>, std::less<>> visible;
            for (const auto& [name, types] : braces->second)
            {
                if (!declared.contains(name))
                {
                    visible.emplace(name, types);
                }
            }
            std::set<const ast::AstNode*> visited;
            std::vector<MisplacedArgumentList> misplaced;
            std::vector<std::string> reasons;
            if (!visible.empty())
            {
                applyBraceInitializerMacros(*unit->syntaxTree(), unit->arena(), visible, visited, misplaced, reasons);
            }
            for (std::size_t index = 0; index < misplaced.size(); ++index)
            {
                diagnostics_.report(diagnostics::DiagnosticId::UnknownIdentifier,
                                    diagnostics::DiagnosticSeverity::Error, misplaced[index].range, reasons[index]);
            }
        }
        const auto lists = cppArgumentListMacros_.find(unit->projectOrdinal());
        if (lists == cppArgumentListMacros_.end())
        {
            continue;
        }
        for (const auto& use : expandCppArgumentListMacros(*unit->syntaxTree(), unit->arena(), lists->second))
        {
            diagnostics_.report(
                diagnostics::DiagnosticId::UnknownIdentifier, diagnostics::DiagnosticSeverity::Error, use.range,
                "unknown identifier '" + use.name + "': the C macro expands to a list of " + std::to_string(use.count) +
                    " arguments; write it as call arguments, where it stands for all "
                    "of them");
        }
    }
    return enterStage(CompilationStage::Parse, loadError);
}

bool ProjectCompilation::compileSyntaxCore(const std::filesystem::path& projectFile, std::string& loadError)
{
    compilationAttempted_ = true;
    loadError.clear();
    if (!isSyntaxCompilationFresh(loadError))
    {
        return false;
    }
    lifetime_->indexes().clear();
    if (!ensureProjectGraph(projectFile, loadError))
    {
        return false;
    }
    for (const auto& project : projectGraph_->projects())
    {
        if (!project.cppLibraryReferences().empty())
        {
            const interop::CppProjectSessions* group = nullptr;
            for (const auto& candidate : cppProjectSessions_)
            {
                std::error_code ec;
                if (std::filesystem::equivalent(candidate.projectFile, project.projectFile(), ec) && !ec)
                {
                    group = &candidate;
                    break;
                }
            }
            bool valid = cppNamespaceProvider_ && cppFunctionProvider_ && group != nullptr &&
                         group->sessions.size() == project.cppLibraryReferences().size();
            for (std::size_t i = 0; valid && i < project.cppLibraryReferences().size(); ++i)
            {
                const auto& reference = project.cppLibraryReferences()[i];
                const auto options = group->sessions[i]->optionsSnapshot();
                std::error_code ec;
                // H1: the session analyzes the reference's header or its group of headers. / La sesion analiza el
                //     encabezado de la referencia o su grupo de encabezados.
                valid = group->sessions[i]->state() == interop::CppSessionState::Ready &&
                        interop::isCppLibraryReferenceInput(options.input, reference) &&
                        options.language == reference.language &&
                        options.languageStandard == reference.languageStandard &&
                        options.volatileMode == reference.volatileMode &&
                        options.targetTriple == "x86_64-pc-windows-msvc" &&
                        options.macros.size() == reference.macros.size() &&
                        options.includePaths.size() >= reference.includePaths.size();
                for (std::size_t j = 0; valid && j < reference.macros.size(); ++j)
                {
                    valid = options.macros[j].action == reference.macros[j].action &&
                            options.macros[j].text == reference.macros[j].text;
                }
                for (std::size_t j = 0; valid && j < reference.includePaths.size(); ++j)
                {
                    ec.clear();
                    valid =
                        options.includePaths[j].kind == reference.includePaths[j].kind &&
                        std::filesystem::equivalent(options.includePaths[j].path, reference.includePaths[j].path, ec) &&
                        !ec;
                }
            }
            if (!valid)
            {
                loadError = "C/C++ project references are not yet connected to NativeSharp compilation";
                return false;
            }
        }
    }
    if (cancellationRequested(loadError, "syntax"))
    {
        return false;
    }
    std::vector<std::filesystem::path> cppTypeOwners;
    cppTypeOwners.reserve(experimentalCppImportedTypes_.size());
    for (const auto& type : experimentalCppImportedTypes_)
    {
        if (type.projectOrdinal >= projectGraph_->projects().size() ||
            projectGraph_->projects()[type.projectOrdinal].moduleName() != type.identity.moduleName())
        {
            loadError = "experimental C/C++ type has an invalid project owner before precompiled projects";
            return false;
        }
        cppTypeOwners.push_back(projectGraph_->projects()[type.projectOrdinal].projectFile());
    }
    if (!addPrecompiledProjects(loadError))
    {
        return false;
    }
    for (std::size_t i = 0; i < experimentalCppImportedTypes_.size(); ++i)
    {
        auto& type = experimentalCppImportedTypes_[i];
        std::optional<std::size_t> owner;
        for (std::size_t ordinal = 0; ordinal < projectGraph_->projects().size(); ++ordinal)
        {
            const auto& project = projectGraph_->projects()[ordinal];
            if (project.moduleName() != type.identity.moduleName())
            {
                continue;
            }
            std::error_code ec;
            if (!std::filesystem::equivalent(cppTypeOwners[i], project.projectFile(), ec) || ec)
            {
                continue;
            }
            if (owner)
            {
                loadError = "ambiguous C/C++ type project after precompiled projects";
                return false;
            }
            owner = ordinal;
        }
        if (!owner)
        {
            loadError = "C/C++ type project disappeared after precompiled projects";
            return false;
        }
        type.projectOrdinal = *owner;
    }
    if (!refreshCppImportedTypes(loadError))
    {
        return false;
    }
    comptimeRecords_.clear();
    driver::CompilationWorkerPool& syntaxWorkers = lifetime_->workerPool();
    std::vector<ProjectSyntaxSourceRead> sourceReads = collectSyntaxSourceReads();

    if (!readSyntaxSources(sourceReads, syntaxWorkers, loadError))
    {
        return false;
    }

    if (!executeSyntaxComptime(sourceReads, syntaxWorkers, loadError))
    {
        return false;
    }

    if (!materializePrecompiledSyntax(loadError))
    {
        return false;
    }

    if (!calculateTemplateParseCacheKey(loadError))
    {
        return false;
    }

    return produceSyntaxCorpus(syntaxWorkers, loadError);
}

bool ProjectCompilation::enterStage(CompilationStage stage, std::string& error)
{
    return stageTracker_.enter(stage, error);
}

bool ProjectCompilation::completeCodeGeneration(std::string& error)
{
    return enterStage(CompilationStage::Codegen, error);
}

std::span<const CompilationStage> ProjectCompilation::completedStages() const noexcept
{
    return stageTracker_.completed();
}

const compilation::ProjectGraph* ProjectCompilation::projectGraph() const noexcept
{
    return projectGraph_.has_value() ? &*projectGraph_ : nullptr;
}

compilation::LibraryMetadataRepository& ProjectCompilation::libraryMetadataRepository() noexcept
{
    return lifetime_->metadataRepository();
}

const compilation::LibraryMetadataRepository& ProjectCompilation::libraryMetadataRepository() const noexcept
{
    return lifetime_->metadataRepository();
}

ProjectCompilationLifetime& ProjectCompilation::lifetime() noexcept
{
    return *lifetime_;
}

const ProjectCompilationLifetime& ProjectCompilation::lifetime() const noexcept
{
    return *lifetime_;
}

ProjectCompilationIndexes& ProjectCompilation::indexes() noexcept
{
    return lifetime_->indexes();
}

const ProjectCompilationIndexes& ProjectCompilation::indexes() const noexcept
{
    return lifetime_->indexes();
}

const source::SourceManager& ProjectCompilation::sourceManager() const noexcept
{
    return sourceManager_;
}

bool ProjectCompilation::cloneSyntaxForObservation(std::vector<std::unique_ptr<ProjectSyntaxUnit>>& output,
                                                   diagnostics::DiagnosticEngine& diagnostics, std::string& error) const
{
    error.clear();
    if (!projectGraph_ || units_.empty())
    {
        error = "syntax observation requires a parsed project";
        return false;
    }
    static_cast<void>(diagnostics);
    std::vector<std::unique_ptr<ProjectSyntaxUnit>> copied;
    copied.reserve(units_.size());
    for (std::size_t unitIndex = 0; unitIndex < units_.size(); ++unitIndex)
    {
        const auto& unit = units_[unitIndex];
        if (!unit || !unit->isSyntaxValid())
        {
            error = "syntax observation requires valid source units";
            return false;
        }
        const auto* source = sourceManager_.getFile(unit->fileId());
        if (!source)
        {
            error = "syntax observation cannot find a captured source buffer";
            return false;
        }
        auto clone =
            std::make_unique<ProjectSyntaxUnit>(unit->projectOrdinal(), unit->sourceOrdinal(),
                                                std::string(unit->moduleName()), unit->fileId(), unit->isPrecompiled());
        if (unit->isPrecompiled())
        {
            const std::string payload = internal::serializeSyntaxProductUnit(*unit);
            if (!internal::deserializeSyntaxProductUnit(*source, payload, clone->tokens_, clone->arena_,
                                                        clone->syntaxTree_))
            {
                error = "syntax observation could not copy a precompiled syntax product";
                return false;
            }
            clone->lexicallyValid_ = true;
            clone->syntaxValid_ = true;
        }
        else
        {
            // T13-006: the tokens as parsed, with the C++ template uses already rewritten. / Los tokens como se
            // analizaron, con los usos de plantillas C++ ya reescritos.
            // EN: T19-025. The observation runs after the generic pass, which declared the specializations and
            //     renamed the generic uses inside these trees. Reparsing the tokens brought back the open uses
            //     (`Span<T>`, `Holder<int>`), which the name lookup never declares, so the tree is copied instead.
            // ES: T19-025. La observacion corre despues de la fase generica, que declaro las especializaciones y
            //     renombro los usos genericos dentro de estos arboles. Volver a analizar los tokens traia de vuelta
            //     los usos abiertos (`Span<T>`, `Holder<int>`), que la busqueda de nombres nunca declara, asi que se
            //     copia el arbol.
            clone->tokens_ = unit->tokens_;
            clone->lexicallyValid_ = unit->isLexicallyValid();
            if (!clone->lexicallyValid_ ||
                !internal::copySyntaxTree(unit->syntaxTree(), clone->arena_, clone->syntaxTree_))
            {
                error = "syntax observation could not copy a source syntax tree";
                return false;
            }
            clone->syntaxValid_ = true;
        }
        copied.push_back(std::move(clone));
    }
    output = std::move(copied);
    return true;
}

std::span<const CppImportedTypeAlias> ProjectCompilation::cppImportedTypeAliases() const noexcept
{
    return cppImportedTypeAliases_;
}

diagnostics::DiagnosticEngine& ProjectCompilation::diagnostics() noexcept
{
    return diagnostics_;
}

const diagnostics::DiagnosticEngine& ProjectCompilation::diagnostics() const noexcept
{
    return diagnostics_;
}

std::span<const std::unique_ptr<ProjectSyntaxUnit>> ProjectCompilation::units() const noexcept
{
    return units_;
}

std::span<const ProjectComptimeRecord> ProjectCompilation::comptimeRecords() const noexcept
{
    return comptimeRecords_;
}

const ProjectNameLookup* ProjectCompilation::nameLookup() const noexcept
{
    return nameLookup_.get();
}

const ProjectGenericModel* ProjectCompilation::genericModel() const noexcept
{
    return genericModel_.get();
}

const ProjectGenericConstraintModel* ProjectCompilation::genericConstraintModel() const noexcept
{
    return genericConstraintModel_.get();
}

const ProjectMemberModel* ProjectCompilation::memberModel() const noexcept
{
    return memberModel_.get();
}

const ProjectNamespaceFunctionModel* ProjectCompilation::namespaceFunctionModel() const noexcept
{
    return namespaceFunctionModel_.get();
}

const ProjectInheritanceModel* ProjectCompilation::inheritanceModel() const noexcept
{
    return inheritanceModel_.get();
}

const ProjectInterfaceModel* ProjectCompilation::interfaceModel() const noexcept
{
    return interfaceModel_.get();
}

const ProjectMethodBodyModel* ProjectCompilation::methodBodyModel() const noexcept
{
    return methodBodyModel_.get();
}

const ProjectVirtualDispatchModel* ProjectCompilation::virtualDispatchModel() const noexcept
{
    return virtualDispatchModel_.get();
}

const ProjectDestructionModel* ProjectCompilation::destructionModel() const noexcept
{
    return destructionModel_.get();
}

const ProjectConstructionModel* ProjectCompilation::constructionModel() const noexcept
{
    return constructionModel_.get();
}

const ProjectObjectLayoutModel* ProjectCompilation::objectLayoutModel() const noexcept
{
    return objectLayoutModel_.get();
}

const ProjectMetaprogrammingModel* ProjectCompilation::metaprogrammingModel() const noexcept
{
    return metaprogrammingModel_.get();
}

const ProjectOopHirModel* ProjectCompilation::oopHirModel() const noexcept
{
    return oopHirModel_.get();
}

void ProjectCompilation::releaseHirAfterMir() noexcept
{
    oopHirModel_.reset();
}

const ProjectOopMirModel* ProjectCompilation::oopMirModel() const noexcept
{
    return oopMirModel_.get();
}
} // namespace nativesharp::frontend
