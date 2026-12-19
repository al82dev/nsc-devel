#include "nativesharp/LLVM/ProjectOopObjectGenerator.h"
#include "nativesharp/LLVM/ProjectOopFunctionReachability.h"

#include "nativesharp/LLVM/FloatingPointMode.h"

#include "nativesharp/Basic/Sha256.h"
#include "nativesharp/LLVM/CodegenIdentity.h"

#include "nativesharp/Driver/CompilationWorkerPool.h"
#include "nativesharp/Frontend/ProjectMemberModel.h"
#include "nativesharp/Frontend/ProjectMemberModelDumper.h"
#include "nativesharp/Frontend/ProjectNameLookup.h"
#include "nativesharp/Frontend/ProjectNameLookupDumper.h"
#include "nativesharp/Frontend/ProjectOopMirModel.h"
#include "nativesharp/LLVM/CompilationArtifactCache.h"
#include "nativesharp/LLVM/CoffObjectVerifier.h"
#include "nativesharp/LLVM/LlvmModule.h"
#include "nativesharp/LLVM/LlvmOptimizationObservation.h"
#include "nativesharp/LLVM/LlvmOptimizer.h"
#include "nativesharp/LLVM/LlvmTargetMachine.h"
#include "nativesharp/LLVM/LlvmNativeSanitizer.h"
#include "nativesharp/LLVM/ProjectOopCodePartition.h"
#include "nativesharp/LLVM/ProjectOopLlvmLowerer.h"
#include "nativesharp/LLVM/ProjectOopMirCacheIdentity.h"
#include "nativesharp/Source/SourceAccessRecording.h"
#include "nativesharp/Source/SourceManager.h"

#include "Internal/ColdLlvmPreambleTelemetry.h"
#include "Internal/ColdLlvmTrace.h"
#include "Internal/ColdLlvmTraceScope.h"
#include "Internal/CodeUnitProgress.h"
#include "Internal/CodeViewProcedureRanges.h"
#include "Internal/ObjectCachePublication.h"
#include "Internal/PhaseClock.h"
#include "Internal/SourceDependencyIndex.h"
#include "Internal/ThinLtoBackend.h"
#include "../Basic/PhaseTraceLog.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <mutex>
#include <optional>
#include <ostream>
#include <streambuf>
#include <system_error>
#include <utility>

namespace nativesharp::llvm_backend
{
namespace
{
// EN: AB0 I3. The partitioned code-generation directory holds the C++ nsc emits for the external groups and the
//     objects it compiles from them. nsc removes it when the bundle dies, so a rejected link (T16-003) loses the
//     very input it names. NSC_KEEP_LINK_TEMPS=<directory>, the variable the link temporaries already use, places
//     this directory under that root and keeps it after the run. Unset: nothing changes.
// ES: AB0 I3. La carpeta de generacion de codigo particionada guarda el C++ que nsc emite para los grupos
//     externos y los objetos que compila de el. nsc la borra al morir el paquete, asi que un enlace rechazado
//     (T16-003) pierde la entrada misma que nombra. NSC_KEEP_LINK_TEMPS=<carpeta>, la variable que ya usan los
//     temporales del enlace, la coloca bajo esa raiz y la conserva despues de la corrida. Sin poner: nada cambia.
std::string keepCodeGenerationTemporariesRoot()
{
#ifdef _WIN32
    char* value = nullptr;
    std::size_t length = 0;
    if (_dupenv_s(&value, &length, "NSC_KEEP_LINK_TEMPS") != 0 || value == nullptr)
    {
        return std::string();
    }
    std::string result(value);
    std::free(value);
    return result;
#else
    const char* value = std::getenv("NSC_KEEP_LINK_TEMPS");
    if (value == nullptr)
    {
        return std::string();
    }
    return std::string(value);
#endif
}

std::optional<std::filesystem::path> createTemporaryDirectory(std::string& error)
{
    std::error_code filesystemError;
    const std::string keepRoot = keepCodeGenerationTemporariesRoot();
    std::filesystem::path root;
    if (!keepRoot.empty())
    {
        root = std::filesystem::path(keepRoot);
        std::filesystem::create_directories(root, filesystemError);
        if (filesystemError)
        {
            error = "could not create the NSC_KEEP_LINK_TEMPS directory '" + keepRoot +
                    "' for partitioned code "
                    "generation: " +
                    filesystemError.message();
            return std::nullopt;
        }
        filesystemError.clear();
    }
    else
    {
        root = std::filesystem::temp_directory_path(filesystemError);
        if (filesystemError)
        {
            error = "could not resolve the system temporary directory for partitioned code generation: " +
                    filesystemError.message();
            return std::nullopt;
        }
    }
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    for (std::uint32_t attempt = 0; attempt < 100; ++attempt)
    {
        const std::filesystem::path candidate =
            root / ("nativesharp-codegen-" + std::to_string(stamp) + "-" + std::to_string(attempt));
        filesystemError.clear();
        if (std::filesystem::create_directory(candidate, filesystemError))
        {
            return candidate;
        }
        if (filesystemError && filesystemError != std::errc::file_exists)
        {
            error = "could not create partitioned code-generation directory: " + filesystemError.message();
            return std::nullopt;
        }
    }
    error = "could not allocate a unique partitioned code-generation directory";
    return std::nullopt;
}

/// EN: The part of the source identity that every code unit shares with debug information: the
///     debug prefix maps that remap the recorded paths. The files themselves enter each unit's
///     object key through SourceDependencyIndex (optimization part 2, item 51); before that item
///     every unit hashed the ranges and files of the whole project, so any edit missed every unit.
/// ES: La parte de la identidad de fuentes que comparten todas las unidades con depuracion: los
///     prefix maps que reescriben las rutas grabadas. Los archivos mismos entran a la llave de
///     objeto de cada unidad por SourceDependencyIndex (parte 2, punto 51); antes de ese punto cada
///     unidad hacia hash de los rangos y archivos de todo el proyecto, asi que cualquier edicion
///     fallaba todas las unidades.
std::string debugPrefixMapIdentity(std::span<const DebugPrefixMap> debugPrefixMaps)
{
    std::string identity = "debug-prefix-maps " + std::to_string(debugPrefixMaps.size()) + "\n";
    for (const DebugPrefixMap& map : debugPrefixMaps)
    {
        identity += map.sourcePrefix.lexically_normal().generic_string() + "\n";
        identity += map.replacementPrefix.lexically_normal().generic_string() + "\n";
    }
    return identity;
}

std::string combineLineTableCacheIdentity(std::string mirIdentity, std::string_view sourceIdentity)
{
    std::string combined = "NativeSharp.ProjectOopLineTableObjectIdentity.v1\n";
    combined += "mir-size " + std::to_string(mirIdentity.size()) + "\n";
    combined += mirIdentity;
    combined += "source-size " + std::to_string(sourceIdentity.size()) + "\n";
    combined += sourceIdentity;
    return combined;
}

/// EN: Removes from the model dumps what a function body alone changes and debug metadata never
///     reads: the type-name bindings of the name lookup (one per type name written anywhere,
///     bodies included) and the inferred effects of each member (optimization part 2, item 51).
/// ES: Quita de los volcados de modelo lo que cambia un cuerpo por si solo y la metadata de
///     depuracion nunca lee: los bindings de nombres de tipo (uno por nombre de tipo escrito en
///     cualquier lugar, cuerpos incluidos) y los efectos inferidos de cada miembro (parte 2, punto 51).
class DebugModelBuffer final : public std::streambuf
{
public:
    enum class Model
    {
        Lookup,
        Members
    };

    DebugModelBuffer(basic::Sha256Accumulator& hash, Model model) : hash_(hash), model_(model)
    {
        setp(buffer_, buffer_ + sizeof(buffer_));
    }

    void finish()
    {
        drain();
        if (!line_.empty())
        {
            consume(line_);
        }
    }

private:
    int_type overflow(int_type ch) override
    {
        drain();
        if (!traits_type::eq_int_type(ch, traits_type::eof()))
        {
            sputc(traits_type::to_char_type(ch));
        }
        return traits_type::not_eof(ch);
    }

    void drain()
    {
        std::string_view text(pbase(), static_cast<std::size_t>(pptr() - pbase()));
        while (!text.empty() && !discard_)
        {
            const auto end = text.find('\n');
            if (end == std::string_view::npos)
            {
                line_.append(text);
                break;
            }
            const auto part = text.substr(0, end + 1);
            if (line_.empty())
            {
                consume(part);
            }
            else
            {
                line_.append(part);
                consume(line_);
                line_.clear();
            }
            text.remove_prefix(part.size());
        }
        setp(buffer_, buffer_ + sizeof(buffer_));
    }

    void append(std::string_view bytes)
    {
        if (!bytes.empty())
        {
            hash_.update({reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size()});
        }
    }

    void consume(std::string_view line)
    {
        if (model_ == Model::Lookup)
        {
            if (!firstLine_ && line == "bindings:\n")
            {
                discard_ = true;
                return;
            }
            firstLine_ = false;
            if (!removedCount_)
            {
                const auto count = line.find("type-bindings: ");
                if (count != std::string_view::npos)
                {
                    removedCount_ = true;
                    line = line.substr(0, count);
                }
            }
            append(line);
            return;
        }
        constexpr std::string_view marker = " effects=";
        for (;;)
        {
            const auto effects = line.find(marker);
            if (effects == std::string_view::npos)
            {
                break;
            }
            append(line.substr(0, effects));
            line.remove_prefix(effects + marker.size());
            while (!line.empty() && line.front() >= '0' && line.front() <= '9')
            {
                line.remove_prefix(1);
            }
        }
        append(line);
    }

    basic::Sha256Accumulator& hash_;
    Model model_;
    char buffer_[8192];
    std::string line_;
    bool firstLine_ = true;
    bool removedCount_ = false;
    bool discard_ = false;
};

/// Digest of the model data that full debug metadata reads besides the MIR and the source
/// files: the dumps of the name lookup (type identities, ranges, imported types) and of the
/// member model (members, signatures, parameters, ranges). It covers more than the metadata
/// uses on purpose: a cache key may hold more than needed, never less.
/// Since optimization part 2 item 51 it leaves out the body-derived data of
/// DebugModelBuffer; otherwise editing one body changed the key of every unit. The files
/// each unit reads are bound to its object key through SourceDependencyIndex.
/// Desde el punto 51 de la parte 2 deja fuera los datos derivados de cuerpos de
/// DebugModelBuffer; si no, editar un cuerpo cambiaba la llave de todas las unidades. Los
/// archivos que lee cada unidad se ligan a su llave de objeto por SourceDependencyIndex.
std::string fullDebugModelIdentity(const frontend::ProjectNameLookup& nameLookup,
                                   const frontend::ProjectMemberModel& memberModel)
{
    basic::Sha256Accumulator hash;
    {
        DebugModelBuffer buffer(hash, DebugModelBuffer::Model::Lookup);
        std::ostream output(&buffer);
        output.exceptions(std::ios::badbit | std::ios::failbit);
        frontend::ProjectNameLookupDumper{}.dump(nameLookup, output);
        buffer.finish();
    }
    {
        DebugModelBuffer buffer(hash, DebugModelBuffer::Model::Members);
        std::ostream output(&buffer);
        output.exceptions(std::ios::badbit | std::ios::failbit);
        frontend::ProjectMemberModelDumper{}.dump(memberModel, nameLookup, output);
        buffer.finish();
    }
    return basic::sha256Hex(hash.digest());
}

/// Pre-LLVM cache identity of one code unit with full debug information: the MIR identity of
/// the unit, the source identity used for line tables (every range, the path, size and
/// content digest of each file holding one, so also each DIFile checksum, and the debug prefix
/// maps that remap the paths) and the model digest of fullDebugModelIdentity.
/// Since optimization part 2 item 51 the source identity is debugPrefixMapIdentity; the files the
/// unit reads enter its object key through SourceDependencyIndex.
/// Desde el punto 51 de la parte 2 la identidad de fuentes es debugPrefixMapIdentity; los archivos
/// que lee la unidad entran a su llave de objeto por SourceDependencyIndex.
std::string combineFullDebugCacheIdentity(std::string mirIdentity, std::string_view sourceIdentity,
                                          std::string_view modelIdentity)
{
    std::string combined = "NativeSharp.ProjectOopFullDebugObjectIdentity.v1\n";
    combined += "mir-size " + std::to_string(mirIdentity.size()) + "\n";
    combined += mirIdentity;
    combined += "source-size " + std::to_string(sourceIdentity.size()) + "\n";
    combined += sourceIdentity;
    combined += "model-size " + std::to_string(modelIdentity.size()) + "\n";
    combined += modelIdentity;
    return combined;
}

std::vector<std::uint8_t> prepareCodeUnitTelemetry(std::size_t ordinal, bool usePartitions,
                                                   const frontend::ProjectOopMirModel& mirModel,
                                                   const ProjectOopCodePartition& partition,
                                                   std::span<const std::size_t> coordinatorFunctionDeclarations,
                                                   const ProjectOopFunctionReachabilityAnalysis& functionAnalysis,
                                                   CodeUnitTelemetry& telemetry, std::string& moduleName)
{
    moduleName = "NativeSharp.OOP";
    if (usePartitions)
    {
        moduleName =
            ordinal == 0 ? "NativeSharp.OOP.globals" : "NativeSharp.OOP." + partition.units()[ordinal - 1].stableKey;
    }
    telemetry.name = moduleName;
    if (!usePartitions)
    {
        telemetry.definitionCount = mirModel.functions().size();
        telemetry.declarationCount = mirModel.functions().size();
    }
    else if (ordinal == 0)
    {
        telemetry.declarationCount = coordinatorFunctionDeclarations.size();
    }
    else
    {
        const ProjectOopCodeUnit& unit = partition.units()[ordinal - 1];
        telemetry.definitionCount = unit.functionOrdinals.size();
        telemetry.declarationCount = unit.declarationOrdinals.size();
    }
    std::vector<std::size_t> combinedDefinitions;
    std::span<const std::size_t> definitions;
    if (usePartitions && ordinal > 0)
    {
        const ProjectOopCodeUnit& unit = partition.units()[ordinal - 1];
        if (unit.inlineHelperOrdinals.empty())
        {
            definitions = unit.functionOrdinals;
        }
        else
        {
            combinedDefinitions.reserve(unit.functionOrdinals.size() + unit.inlineHelperOrdinals.size());
            combinedDefinitions.insert(combinedDefinitions.end(), unit.functionOrdinals.begin(),
                                       unit.functionOrdinals.end());
            combinedDefinitions.insert(combinedDefinitions.end(), unit.inlineHelperOrdinals.begin(),
                                       unit.inlineHelperOrdinals.end());
            definitions = combinedDefinitions;
        }
    }
    const PhaseClock staticFieldMaskClock;
    std::vector<std::uint8_t> selectedStaticFields =
        functionAnalysis.staticFieldDeclarationMask(definitions, usePartitions, usePartitions && ordinal == 0);
    telemetry.staticFieldMaskMicros = staticFieldMaskClock.elapsedMicros();
    telemetry.staticFieldCount = static_cast<std::size_t>(
        std::count(selectedStaticFields.begin(), selectedStaticFields.end(), std::uint8_t{1U}));
    return selectedStaticFields;
}

/// EN: Restores the object of a code unit before lowering. `unitKey` is the unit's MIR identity
///     key; the manifest stored under it lists the source files the last lowering read, and the
///     object key adds their current path, size and digest (SourceDependencyIndex, optimization
///     part 2 item 51). No manifest, or a listed file that is no longer a source, is a miss.
/// ES: Restaura el objeto de una unidad de codigo antes del lowering. `unitKey` es la llave de
///     identidad MIR de la unidad; el manifiesto guardado con ella lista los archivos fuente que
///     leyo el ultimo lowering, y la llave del objeto agrega su ruta, tamano y digest actuales
///     (SourceDependencyIndex, parte 2 punto 51). Sin manifiesto, o con un archivo listado que ya no
///     es fuente, es un fallo.
bool restorePreLlvmObject(const CompilationArtifactCache* cache, bool usePreLlvmCache, const std::string& unitKey,
                          const SourceDependencyIndex* sourceDependencies, const std::filesystem::path& objectFile,
                          CodeUnitTelemetry& telemetry, std::uint8_t& cacheHit, std::uint8_t& cacheMiss,
                          std::string& moduleError,
                          const std::function<void(const basic::CompilationEvent&)>& progressSink,
                          const std::string& moduleName, bool& complete)
{
    complete = false;
    if (!usePreLlvmCache || sourceDependencies == nullptr)
    {
        return true;
    }
    bool hit = false;
    CacheMissReason reason = CacheMissReason::Cold;
    const PhaseClock lookup;
    std::string manifest;
    bool manifestHit = false;
    if (!cache->restoreCodePartitionPlan(SourceDependencyIndex::manifestKey(unitKey), manifest, manifestHit,
                                         moduleError))
    {
        return false;
    }
    std::vector<FileId> sourceFiles;
    if (manifestHit && sourceDependencies->manifestFiles(manifest, sourceFiles))
    {
        const std::string objectKey = sourceDependencies->objectKey(unitKey, sourceFiles);
        if (!cache->restoreObject(objectKey, objectFile, hit, moduleError, &reason))
        {
            return false;
        }
    }
    telemetry.lookupMicros += lookup.elapsedMicros();
    telemetry.missReason = reason;
    if (hit)
    {
        const PhaseClock verification;
        CoffObjectVerifier verifier;
        if (verifier.verify(objectFile))
        {
            telemetry.verificationMicros += verification.elapsedMicros();
            cacheHit = 1;
            if (progressSink)
            {
                progressSink({basic::CompilationEventKind::CacheHit, "LLVM", moduleName, 0, 0, {}});
            }
            complete = true;
            return true;
        }
        telemetry.verificationMicros += verification.elapsedMicros();
    }
    cacheMiss = 1;
    if (progressSink)
    {
        progressSink({basic::CompilationEventKind::CacheMiss, "LLVM", moduleName, 0, 0, {}});
    }
    return true;
}

/// Computes the SHA-256 hex checksum of every source file once, indexed by FileId value (index
/// 0, the invalid id, stays empty): the digest createDebugFile otherwise computes once per file
/// and per code unit. The code units only read the table, so it needs no synchronization.
std::vector<std::string> computeSourceChecksums(const source::SourceManager& sourceManager)
{
    std::vector<std::string> checksums(1);
    for (std::uint32_t value = 1;; ++value)
    {
        const source::SourceFile* file = sourceManager.getFile(FileId(value));
        if (file == nullptr)
        {
            break;
        }
        const std::string_view sourceBytes = file->buffer();
        const auto bytes = std::span(reinterpret_cast<const std::uint8_t*>(sourceBytes.data()), sourceBytes.size());
        checksums.push_back(basic::sha256Hex(basic::sha256(bytes)));
    }
    return checksums;
}

std::unique_ptr<LlvmModule>
lowerCodeUnit(std::size_t ordinal, bool usePartitions, const frontend::ProjectNameLookup& nameLookup,
              const frontend::ProjectMemberModel& memberModel, const frontend::ProjectOopMirModel& mirModel,
              const source::SourceManager& sourceManager, DebugInformationKind debugInformation,
              LlvmOptimizationLevel optimizationLevel, std::span<const DebugPrefixMap> debugPrefixMaps,
              std::span<const std::uint8_t> reachableDefinitions, std::span<const std::uint8_t> selectedStaticFields,
              std::span<const std::size_t> coordinatorFunctionDeclarations, const ProjectOopCodePartition& partition,
              std::span<const std::string> sourceChecksums, bool geneiEnabled, std::string_view geneiAppId,
              std::string& moduleError, CodeUnitTelemetry& telemetry)
{
    ProjectOopLlvmLowerer lowerer;
    const PhaseClock lowering;
    std::unique_ptr<LlvmModule> module;
    // The request keeps the module name as a view, so the unit name lives until lowering ends.
    std::string unitModuleName;
    ProjectOopLlvmLoweringRequest request;
    if (!usePartitions)
    {
        request = ProjectOopLlvmLoweringRequest::withDebug(nameLookup, memberModel, mirModel, sourceManager,
                                                           debugInformation, optimizationLevel, debugPrefixMaps,
                                                           reachableDefinitions, selectedStaticFields);
    }
    else if (ordinal == 0)
    {
        request = ProjectOopLlvmLoweringRequest::partition(
            nameLookup, memberModel, mirModel, sourceManager, debugInformation, optimizationLevel, {}, true,
            "NativeSharp.OOP.globals", debugPrefixMaps, coordinatorFunctionDeclarations, reachableDefinitions,
            selectedStaticFields);
    }
    else
    {
        const ProjectOopCodeUnit& unit = partition.units()[ordinal - 1];
        unitModuleName = "NativeSharp.OOP." + unit.stableKey;
        request = ProjectOopLlvmLoweringRequest::partition(
            nameLookup, memberModel, mirModel, sourceManager, debugInformation, optimizationLevel,
            unit.functionOrdinals, false, unitModuleName, debugPrefixMaps, unit.declarationOrdinals,
            reachableDefinitions, selectedStaticFields);
        if (!unit.inlineHelperOrdinals.empty())
        {
            request.setInlineHelperOrdinals(unit.inlineHelperOrdinals);
        }
    }
    request.setSourceChecksums(sourceChecksums);
    if (geneiEnabled)
    {
        request.setGenei(true, geneiAppId);
    }
    module = lowerer.lower(request);
    telemetry.loweringMicros += lowering.elapsedMicros();
    if (module == nullptr || !lowerer.error().empty())
    {
        moduleError = "lowering failed";
        if (!lowerer.error().empty())
        {
            moduleError += ": " + lowerer.error();
        }
        return nullptr;
    }
    return module;
}

} // namespace

/// EN: Runs the LLVM optimization pipeline on a lowered module already configured for its target.
///     Parameters: `module`, the code unit (mutated in place); `targetMachine`, the machine that
///     configured it; `optimizationLevel`, O0..O3; `requiresWholeModuleRequiredInlining`, the
///     mandatory-inlining obligation; `moduleError` receives the failure text; `telemetry`
///     accumulates `optimizationMicros`.
///     Returns true on success. Thread safety: one call per module; modules are not shared.
///     This is the former second half of `prepareCodeUnitTarget`, split out unchanged so the
///     pre-optimization IR can be fingerprinted between target configuration and optimization.
/// ES: Ejecuta el pipeline de optimizacion de LLVM sobre un modulo ya configurado para su target.
///     Parametros: `module`, la unidad (se modifica); `targetMachine`, la maquina que la configuro;
///     `optimizationLevel`, O0..O3; `requiresWholeModuleRequiredInlining`, la obligacion de inlining
///     obligatorio; `moduleError` recibe el texto de falla; `telemetry` acumula
///     `optimizationMicros`.
///     Retorno: true si tiene exito. Hilos: una llamada por modulo; los modulos no se comparten.
///     Es la antigua segunda mitad de `prepareCodeUnitTarget`, separada sin cambios para poder tomar
///     la huella del IR previo a la optimizacion entre la configuracion del target y la optimizacion.
bool optimizeConfiguredCodeUnit(LlvmModule& module, const LlvmTargetMachine& targetMachine,
                                LlvmOptimizationLevel optimizationLevel, bool requiresWholeModuleRequiredInlining,
                                std::string& moduleError, CodeUnitTelemetry& telemetry)
{
    LlvmOptimizer optimizer;
    const PhaseClock optimization;
    if (!optimizer.optimizePrepared(module, targetMachine, optimizationLevel, requiresWholeModuleRequiredInlining,
                                    nullptr, moduleError))
    {
        telemetry.optimizationMicros += optimization.elapsedMicros();
        moduleError = moduleError.empty() ? "optimization failed" : "optimization failed: " + moduleError;
        return false;
    }
    telemetry.optimizationMicros += optimization.elapsedMicros();
    return true;
}

namespace
{

/// EN: Creates the Windows x64 target machine for a code unit and configures the module for it.
///     Parameters: `module`, the lowered unit (triple and data layout are set in place);
///     `optimizationLevel`, the requested level; `moduleError`, the failure text; `telemetry`
///     accumulates `targetMicros`.
///     Returns the configured machine, or nullptr with `moduleError` set. This is the former first
///     half of `prepareCodeUnitTarget`, unchanged.
/// ES: Crea la maquina de target Windows x64 de una unidad y configura el modulo para ella.
///     Parametros: `module`, la unidad bajada (se fijan triple y data layout); `optimizationLevel`,
///     el nivel pedido; `moduleError`, el texto de falla; `telemetry` acumula `targetMicros`.
///     Retorno: la maquina configurada, o nullptr con `moduleError` fijado. Es la antigua primera
///     mitad de `prepareCodeUnitTarget`, sin cambios.
std::unique_ptr<LlvmTargetMachine> configureCodeUnitTarget(LlvmModule& module, LlvmOptimizationLevel optimizationLevel,
                                                           std::string& moduleError, CodeUnitTelemetry& telemetry)
{
    const PhaseClock targetSetup;
    std::unique_ptr<LlvmTargetMachine> targetMachine =
        LlvmTargetMachine::createWindowsX64(optimizationLevel, moduleError);
    const bool configured = targetMachine != nullptr && targetMachine->configureModuleForTarget(module, moduleError);
    telemetry.targetMicros += targetSetup.elapsedMicros();
    if (!configured)
    {
        moduleError =
            moduleError.empty() ? "target configuration failed" : "target configuration failed: " + moduleError;
        return nullptr;
    }
    return targetMachine;
}

/// EN: Content key of the object produced from a pre-optimization LLVM module.
///     Parameters: `cache`, an enabled artifact cache; `module`, the lowered unit after target
///     configuration and before optimization; `targetMachine`, its machine; the remaining values
///     are every other input of optimization and emission.
///     Returns a SHA-256 key over: a domain tag (so it never collides with the post-optimization
///     keys of `restorePostLlvmObject`, whose text is optimized IR), the mandatory-inlining flag,
///     the CPU name and feature string, and the full textual IR; `objectKey` adds the compiler
///     codegen identity, LLVM version, triple, data layout, policy, level, pipeline and debug kind.
///     Soundness: optimization and emission are deterministic functions of exactly these inputs,
///     so two units with equal keys produce byte-identical objects (strict equivalence).
///     Complexity: O(size of the IR) to print and hash. No side effects; thread safe.
/// ES: Clave de contenido del objeto producido desde un modulo LLVM previo a la optimizacion.
///     Parametros: `cache`, un cache de artefactos habilitado; `module`, la unidad bajada despues
///     de configurar el target y antes de optimizar; `targetMachine`, su maquina; los demas valores
///     son el resto de entradas de la optimizacion y la emision.
///     Retorno: clave SHA-256 sobre: una etiqueta de dominio (para no chocar con las claves
///     posteriores a la optimizacion de `restorePostLlvmObject`, cuyo texto es IR optimizado), la
///     bandera de inlining obligatorio, el nombre de CPU y sus features, y el IR textual completo;
///     `objectKey` agrega la identidad de codegen del compilador, la version de LLVM, el triple, el
///     data layout, la politica, el nivel, el pipeline y el tipo de depuracion.
///     Solidez: optimizacion y emision son funciones deterministas de exactamente estas entradas,
///     asi que dos unidades con la misma clave producen objetos identicos byte a byte.
///     Complejidad: O(tamano del IR) para imprimir y hashear. Sin efectos laterales.
std::string preOptimizationObjectKey(const CompilationArtifactCache& cache, const LlvmModule& module,
                                     const LlvmTargetMachine& targetMachine, const std::string& codeGenerationPolicy,
                                     LlvmOptimizationLevel optimizationLevel, DebugInformationKind debugInformation,
                                     bool requiresWholeModuleRequiredInlining)
{
    std::string irSha256;
    std::uint64_t irByteCount = 0;
    module.streamTextSha256(irSha256, irByteCount);
    std::string material = "NativeSharp.PreOptimizationIrObject.v2\n";
    material += requiresWholeModuleRequiredInlining ? "required-inlining 1\n" : "required-inlining 0\n";
    material += "cpu " + targetMachine.cpuName() + "\n";
    material += "features " + targetMachine.featureString() + "\n";
    material += "ir-sha256 " + irSha256 + "\n";
    material += "ir-bytes " + std::to_string(irByteCount) + "\n";
    return cache.objectKey(material, targetMachine.triple(), targetMachine.dataLayout(), codeGenerationPolicy,
                           optimizationLevel, debugInformation);
}

/// EN: Second-level reuse: restores the object of a unit whose MIR identity missed but whose
///     pre-optimization IR equals one already compiled.
///     Parameters: `cache` may be null; `usePreOptimizationCache` gates the feature (off only for
///     ThinLTO until optimization part 2 item 7, always on with a cache since then; unlike the MIR
///     cache it stays on with full debug information, because every debug
///     record is part of the IR that forms the key); `irKey` receives the key so the caller
///     can also store the freshly emitted object under it; `complete` becomes true on a hit, in
///     which case `cacheHit` is 1, `cacheMiss` is 0 and optimization and emission are skipped.
///     Returns false only on a cache I/O error (`moduleError` set). Telemetry: the print and hash
///     time is added to `fingerprintMicros`, the restore to `lookupMicros`, the COFF check to
///     `verificationMicros`; `irReuse` records off/miss/hit.
///     Why: the MIR identity includes whole-model tables and global ordinals, so adding a member
///     anywhere misses every unit even when its LLVM IR is unchanged (HECHO, audit 2026-10-22).
/// ES: Reuso de segundo nivel: restaura el objeto de una unidad cuya identidad MIR fallo pero cuyo
///     IR previo a la optimizacion es igual a uno ya compilado.
///     Parametros: `cache` puede ser null; `usePreOptimizationCache` habilita la funcion (apagada
///     solo con ThinLTO hasta el punto 7 de la parte 2, siempre activa con cache desde entonces; a
///     diferencia del cache MIR sigue activa con depuracion completa, porque
///     toda la metadata de depuracion forma parte del IR de la clave); `irKey` recibe la clave
///     para que el llamador guarde tambien con ella el objeto recien emitido; `complete` queda
///     en true en un acierto, con `cacheHit` en 1, `cacheMiss` en 0 y sin optimizar ni emitir.
///     Retorno: false solo ante un error de E/S del cache (`moduleError` fijado). Telemetria: la
///     impresion y el hash se suman a `fingerprintMicros`, la restauracion a `lookupMicros`, la
///     verificacion COFF a `verificationMicros`; `irReuse` registra off/miss/hit.
///     Motivo: la identidad MIR incluye tablas de todo el modelo y ordinales globales, por lo que
///     agregar un miembro en cualquier lugar falla todas las unidades aunque su IR no cambie
///     (HECHO, auditoria 2026-10-22).
bool restorePreOptimizationObject(const CompilationArtifactCache* cache, bool usePreOptimizationCache,
                                  const LlvmModule& module, const LlvmTargetMachine& targetMachine,
                                  const std::string& codeGenerationPolicy, LlvmOptimizationLevel optimizationLevel,
                                  DebugInformationKind debugInformation, bool requiresWholeModuleRequiredInlining,
                                  const std::filesystem::path& objectFile, std::string& irKey,
                                  CodeUnitTelemetry& telemetry, std::uint8_t& cacheHit, std::uint8_t& cacheMiss,
                                  std::string& moduleError, bool& complete)
{
    complete = false;
    if (cache == nullptr || !cache->enabled() || !usePreOptimizationCache)
    {
        return true;
    }
    const PhaseClock fingerprint;
    irKey = preOptimizationObjectKey(*cache, module, targetMachine, codeGenerationPolicy, optimizationLevel,
                                     debugInformation, requiresWholeModuleRequiredInlining);
    telemetry.fingerprintMicros += fingerprint.elapsedMicros();
    telemetry.irReuse = CodeUnitIrReuse::Miss;
    bool hit = false;
    const PhaseClock lookup;
    if (!cache->restoreObject(irKey, objectFile, hit, moduleError))
    {
        return false;
    }
    telemetry.lookupMicros += lookup.elapsedMicros();
    if (!hit)
    {
        return true;
    }
    const PhaseClock verification;
    CoffObjectVerifier verifier;
    const bool verified = verifier.verify(objectFile);
    telemetry.verificationMicros += verification.elapsedMicros();
    if (!verified)
    {
        return true;
    }
    telemetry.irReuse = CodeUnitIrReuse::Hit;
    cacheHit = 1;
    cacheMiss = 0;
    complete = true;
    return true;
}

bool restorePostLlvmObject(const CompilationArtifactCache* cache, bool usePreLlvmCache,
                           const LlvmTargetMachine& targetMachine, const std::string& codeGenerationPolicy,
                           LlvmOptimizationLevel optimizationLevel, DebugInformationKind debugInformation,
                           const std::filesystem::path& objectFile, const std::string& moduleText,
                           std::string& cacheKey, CodeUnitTelemetry& telemetry, std::uint8_t& cacheHit,
                           std::uint8_t& cacheMiss, std::string& moduleError, bool& complete)
{
    complete = false;
    if (cache == nullptr || !cache->enabled() || usePreLlvmCache)
    {
        return true;
    }
    const PhaseClock fingerprint;
    cacheKey = cache->objectKey(moduleText, targetMachine.triple(), targetMachine.dataLayout(), codeGenerationPolicy,
                                optimizationLevel, debugInformation);
    telemetry.fingerprintMicros += fingerprint.elapsedMicros();
    bool hit = false;
    CacheMissReason reason = CacheMissReason::Cold;
    const PhaseClock lookup;
    if (!cache->restoreObject(cacheKey, objectFile, hit, moduleError, &reason))
    {
        return false;
    }
    telemetry.lookupMicros += lookup.elapsedMicros();
    telemetry.missReason = reason;
    if (hit)
    {
        const PhaseClock verification;
        CoffObjectVerifier verifier;
        if (verifier.verify(objectFile))
        {
            telemetry.verificationMicros += verification.elapsedMicros();
            cacheHit = 1;
            complete = true;
            return true;
        }
        telemetry.verificationMicros += verification.elapsedMicros();
    }
    cacheMiss = 1;
    return true;
}

} // namespace

void emitAndStoreCodeUnit(LlvmModule& module, LlvmTargetMachine& targetMachine, const CompilationArtifactCache* cache,
                          const std::string& cacheKey, const std::string& irKey,
                          const std::filesystem::path& objectFile, CodeUnitTelemetry& telemetry,
                          std::string& moduleError)
{
    const PhaseClock emission;
    if (!targetMachine.emitPrepared(module, objectFile, LlvmCodeGenFileType::Object, moduleError))
    {
        telemetry.emissionMicros += emission.elapsedMicros();
        return;
    }
    telemetry.emissionMicros += emission.elapsedMicros();
    CoffObjectVerifier verifier;
    const PhaseClock verification;
    if (!verifier.verify(objectFile))
    {
        moduleError = verifier.error();
    }
    telemetry.verificationMicros += verification.elapsedMicros();
    if (!moduleError.empty() || cache == nullptr || !cache->enabled())
    {
        return;
    }
    const PhaseClock store;
    // Share the digest across both lookups. An IR hit can avoid re-optimization even
    // when the source-bound key misses.
    storeGeneratedObject(*cache, cacheKey, irKey, objectFile, moduleError);
    telemetry.storeMicros += store.elapsedMicros();
}

namespace
{

/// EN: Publishes what the next build needs to restore this unit before lowering: the manifest of
///     the files its lowering read, under `unitKey`, and the object under `objectKey` (item 51).
///     `storeObject` is false when the object was already stored under that key. Failures are
///     reported in `moduleError`, as every other store.
/// ES: Publica lo que el siguiente build necesita para restaurar esta unidad antes del lowering: el
///     manifiesto de los archivos que leyo su lowering, con `unitKey`, y el objeto con `objectKey`
///     (punto 51). `storeObject` es false cuando el objeto ya se guardo con esa llave. Las fallas
///     se informan en `moduleError`, como cualquier otro guardado.
void storeSourceBoundObject(const CompilationArtifactCache* cache, const SourceDependencyIndex* sourceDependencies,
                            const std::string& unitKey, const std::string& objectKey,
                            std::span<const FileId> sourceFiles, bool storeObject,
                            const std::filesystem::path& objectFile, CodeUnitTelemetry& telemetry,
                            std::string& moduleError)
{
    if (cache == nullptr || !cache->enabled() || sourceDependencies == nullptr || !moduleError.empty())
    {
        return;
    }
    const PhaseClock store;
    if (storeObject && !cache->storeObject(objectKey, objectFile, moduleError))
    {
        return;
    }
    cache->storeCodePartitionPlan(SourceDependencyIndex::manifestKey(unitKey),
                                  sourceDependencies->manifestText(sourceFiles), moduleError);
    telemetry.storeMicros += store.elapsedMicros();
}

void processObjectCodeUnit(
    std::size_t ordinal, bool addressSanitizer, bool geneiEnabled, std::string_view geneiAppId, bool usePartitions,
    bool usePreLlvmCache, bool usePreOptimizationCache, bool preserveModuleText,
    bool requiresWholeModuleRequiredInlining, const frontend::ProjectNameLookup& nameLookup,
    const frontend::ProjectMemberModel& memberModel, const frontend::ProjectOopMirModel& mirModel,
    const source::SourceManager& sourceManager, DebugInformationKind debugInformation,
    LlvmOptimizationLevel optimizationLevel, std::span<const DebugPrefixMap> debugPrefixMaps,
    std::span<const std::uint8_t> reachableDefinitions, std::span<const std::size_t> coordinatorFunctionDeclarations,
    const ProjectOopCodePartition& partition, const ProjectOopFunctionReachabilityAnalysis& functionAnalysis,
    std::span<const std::string> sourceChecksums, const CompilationArtifactCache* cache,
    const SourceDependencyIndex* sourceDependencies, const std::string& codeGenerationPolicy, ThinLtoBackend* thinLto,
    const std::filesystem::path& objectFile, std::string& moduleText, std::string& moduleError, std::string cacheKey,
    std::uint8_t& cacheHit, std::uint8_t& cacheMiss, CodeUnitTelemetry& telemetry, ColdLlvmTrace& coldLlvmTrace,
    const std::function<void(const basic::CompilationEvent&)>& progressSink, std::atomic_size_t& completedModules,
    std::mutex& moduleProgressMutex, std::size_t moduleCount)
{
    std::string moduleName;
    const std::vector<std::uint8_t> selectedStaticFields =
        prepareCodeUnitTelemetry(ordinal, usePartitions, mirModel, partition, coordinatorFunctionDeclarations,
                                 functionAnalysis, telemetry, moduleName);
    const ColdLlvmTraceScope coldTraceScope(coldLlvmTrace, telemetry, cacheHit, cacheMiss, moduleError);
    if (cache == nullptr || !cache->enabled())
    {
        telemetry.missReason = CacheMissReason::Disabled;
    }
    const CodeUnitProgress progress(progressSink, completedModules, moduleProgressMutex, moduleCount, moduleName);
    bool complete = false;
    if (!restorePreLlvmObject(cache, usePreLlvmCache, cacheKey, sourceDependencies, objectFile, telemetry, cacheHit,
                              cacheMiss, moduleError, progressSink, moduleName, complete) ||
        complete)
    {
        return;
    }
    // The lowering runs inside a recording of the source files it reads; with the pre-LLVM cache
    // the object is stored under the unit key bound to those files (item 51).
    // El lowering corre dentro de una grabacion de los archivos fuente que lee; con el cache
    // pre-LLVM el objeto se guarda con la llave de unidad ligada a esos archivos (punto 51).
    const std::string unitKey = cacheKey;
    std::vector<FileId> sourceFiles;
    std::unique_ptr<LlvmModule> module;
    {
        const source::SourceAccessRecording recording;
        module = lowerCodeUnit(ordinal, usePartitions, nameLookup, memberModel, mirModel, sourceManager,
                               debugInformation, optimizationLevel, debugPrefixMaps, reachableDefinitions,
                               selectedStaticFields, coordinatorFunctionDeclarations, partition, sourceChecksums,
                               geneiEnabled, geneiAppId, moduleError, telemetry);
        sourceFiles = recording.files();
    }
    if (module == nullptr)
    {
        return;
    }
    const bool sourceBound = usePreLlvmCache && sourceDependencies != nullptr;
    if (sourceBound)
    {
        cacheKey = sourceDependencies->objectKey(unitKey, sourceFiles);
    }
    std::unique_ptr<LlvmTargetMachine> targetMachine =
        configureCodeUnitTarget(*module, optimizationLevel, moduleError, telemetry);
    if (targetMachine == nullptr)
    {
        return;
    }
    if (thinLto != nullptr)
    {
        // ThinLTO: the unit leaves here as summary bitcode; its object is written by the backend
        // after every unit is indexed (runThinLtoBackends).
        // ThinLTO: la unidad sale de aqui como bitcode con resumen; su objeto lo escribe el backend
        // cuando todas las unidades ya estan en el indice (runThinLtoBackends).
        const PhaseClock prelink;
        const bool added = thinLto->addModule(ordinal, *module, *targetMachine, optimizationLevel, moduleError);
        telemetry.optimizationMicros += prelink.elapsedMicros();
        if (added)
        {
            cacheMiss = 1;
        }
        return;
    }
    std::string irKey;
    if (!restorePreOptimizationObject(cache, usePreOptimizationCache, *module, *targetMachine, codeGenerationPolicy,
                                      optimizationLevel, debugInformation, requiresWholeModuleRequiredInlining,
                                      objectFile, irKey, telemetry, cacheHit, cacheMiss, moduleError, complete))
    {
        return;
    }
    if (complete)
    {
        // The same IR was compiled before: keep its object under this unit's source-bound key too,
        // so the next build skips the lowering as well.
        // El mismo IR ya se compilo: su objeto se guarda tambien con la llave ligada a fuentes de esta
        // unidad, para que el siguiente build se salte tambien el lowering.
        if (sourceBound)
        {
            storeSourceBoundObject(cache, sourceDependencies, unitKey, cacheKey, sourceFiles, true, objectFile,
                                   telemetry, moduleError);
        }
        return;
    }
    if (addressSanitizer)
    {
        LlvmNativeSanitizer sanitizer;
        if (!sanitizer.instrument(*module, *targetMachine, NativeSanitizerKind::Address, moduleError))
        {
            return;
        }
    }
    if (!optimizeConfiguredCodeUnit(*module, *targetMachine, optimizationLevel, requiresWholeModuleRequiredInlining,
                                    moduleError, telemetry))
    {
        return;
    }
    if (preserveModuleText)
    {
        moduleText = module->text();
    }
    if (!restorePostLlvmObject(cache, usePreLlvmCache, *targetMachine, codeGenerationPolicy, optimizationLevel,
                               debugInformation, objectFile, moduleText, cacheKey, telemetry, cacheHit, cacheMiss,
                               moduleError, complete) ||
        complete)
    {
        return;
    }
    emitAndStoreCodeUnit(*module, *targetMachine, cache, cacheKey, irKey, objectFile, telemetry, moduleError);
    if (sourceBound)
    {
        storeSourceBoundObject(cache, sourceDependencies, unitKey, cacheKey, sourceFiles, false, objectFile, telemetry,
                               moduleError);
    }
}

/// EN: Builds the code partition of one generation with the DeterministicIncremental policy, for
///     every cache and LTO mode. The partition is a pure function of the MIR and `partitionCount`:
///     no plan is restored from or stored in the artifact cache. A restored CacheAwareBalanced
///     plan made the objects of an incremental build depend on earlier builds and differ from a
///     clean build of the same sources (audit 2026-10-22, H3), and its key covered the whole
///     function set, so adding one function redistributed every unit (H7).
///     Preconditions: `mirModel` is built and `partition` is unused. Postconditions: on success
///     `partition` is built and `telemetry.partitionBuildMicros` is set. Returns false with
///     `error` when the partition cannot be built. Not thread safe for one `partition`.
/// ES: Construye la particion de codigo de una generacion con la politica
///     DeterministicIncremental, en todo modo de cache y de LTO. La particion es funcion pura del
///     MIR y de `partitionCount`: no se restaura ni se guarda ningun plan en la cache de
///     artefactos. Un plan CacheAwareBalanced restaurado hacia que los objetos de un build
///     incremental dependieran de builds anteriores y difirieran del build limpio de las mismas
///     fuentes (auditoria 2026-10-22, H3), y su clave cubria todo el conjunto de funciones, asi
///     que agregar una funcion redistribuia todas las unidades (H7).
///     Precondiciones: `mirModel` esta construido y `partition` no se ha usado. Postcondiciones:
///     si tiene exito, `partition` queda construida y `telemetry.partitionBuildMicros` asignado.
///     Devuelve false con `error` si la particion no se puede construir. No es seguro entre
///     hilos para una misma `partition`.
bool buildObjectPartition(const frontend::ProjectNameLookup& nameLookup, const frontend::ProjectOopMirModel& mirModel,
                          ProjectOopCodePartitionPolicy policy, std::size_t partitionCount,
                          std::span<const std::uint8_t> reachableDefinitions, ProjectOopCodePartition& partition,
                          ColdLlvmPreambleTelemetry& telemetry, std::string& error)
{
    const PhaseClock partitionBuildClock;
    const bool built =
        partition.build(mirModel, partitionCount, error, policy, std::string_view{}, reachableDefinitions, &nameLookup);
    telemetry.partitionBuildMicros = partitionBuildClock.elapsedMicros();
    return built;
}

enum class PartitionExperiment
{
    Off,
    Debug,
    Balanced
};

PartitionExperiment partitionExperiment()
{
#ifdef _WIN32
    char* value = nullptr;
    std::size_t length = 0;
    if (_dupenv_s(&value, &length, "NSC_EXPERIMENTAL_PARTITIONS") != 0)
    {
        return PartitionExperiment::Off;
    }
#else
    const char* value = std::getenv("NSC_EXPERIMENTAL_PARTITIONS");
#endif
    const std::string_view mode = value ? value : "";
    const auto result = mode == "debug"      ? PartitionExperiment::Debug
                        : mode == "balanced" ? PartitionExperiment::Balanced
                                             : PartitionExperiment::Off;
#ifdef _WIN32
    std::free(value);
#endif
    return result;
}

// The lowering request supplies source checksums and definition ordinals for
// imported helpers. A declaration alone cannot carry the callee's inline scope.
bool completeDebugImports(const ProjectOopCodePartition& partition, const frontend::ProjectOopMirModel& mir)
{
    if (partition.hasUntransportableRequiredInlining() || !mir.fieldInitializers().empty())
    {
        return false;
    }
    const auto functions = mir.functions();
    std::size_t imports = 0;
    for (const auto& unit : partition.units())
    {
        for (auto ordinal : unit.declarationOrdinals)
        {
            if (ordinal >= functions.size())
            {
                return false;
            }
            const auto& fn = functions[ordinal];
            if (!fn.isStatic || fn.isLambda || fn.isCppExternal || fn.isExportedC || fn.isImportedC ||
                fn.isImportedNative || fn.isVariadic || !fn.cleanupRegions.empty() ||
                fn.exceptionFlow.requiresPersonality)
            {
                return false;
            }
            if (partition.unitForFunction(ordinal) == unit.ordinal ||
                fn.inliningPolicy == frontend::InliningPolicy::Forbidden)
            {
                continue;
            }
            if (fn.inliningPolicy != frontend::InliningPolicy::Required ||
                !std::binary_search(unit.inlineHelperOrdinals.begin(), unit.inlineHelperOrdinals.end(), ordinal))
            {
                return false;
            }
            ++imports;
        }
    }
    if (imports && basic::PhaseTraceLog::enabled())
    {
        basic::PhaseTraceLog::record("llvm-debug-inline imports=" + std::to_string(imports));
    }
    return imports != 0;
}

bool requiresWholeModuleInlining(const frontend::ProjectOopMirModel& mirModel,
                                 std::span<const std::uint8_t> reachableDefinitions)
{
    for (std::size_t ordinal = 0; ordinal < mirModel.functions().size(); ++ordinal)
    {
        const frontend::ProjectOopMirFunction& function = mirModel.functions()[ordinal];
        if (function.inliningPolicy == frontend::InliningPolicy::Required && !function.isImportedC &&
            !function.isImportedNative && ordinal < reachableDefinitions.size() && reachableDefinitions[ordinal] != 0U)
        {
            return true;
        }
    }
    return false;
}

std::vector<std::size_t> collectCacheFunctionOrdinals(const frontend::ProjectOopMirModel& mirModel,
                                                      std::span<const std::uint8_t> reachableDefinitions)
{
    std::vector<std::size_t> ordinals;
    ordinals.reserve(mirModel.functions().size());
    for (std::size_t ordinal = 0; ordinal < mirModel.functions().size(); ++ordinal)
    {
        const frontend::ProjectOopMirFunction& function = mirModel.functions()[ordinal];
        if (!function.isImportedC && !function.isImportedNative &&
            (ordinal >= reachableDefinitions.size() || reachableDefinitions[ordinal] == 0U))
        {
            continue;
        }
        ordinals.push_back(ordinal);
    }
    return ordinals;
}

void composeModuleCacheKeys(const frontend::ProjectNameLookup& nameLookup,
                            const frontend::ProjectMemberModel& memberModel,
                            const frontend::ProjectOopMirModel& mirModel,
                            std::span<const DebugPrefixMap> debugPrefixMaps,
                            std::span<const std::uint8_t> reachableDefinitions,
                            std::span<const std::size_t> coordinatorFunctionDeclarations,
                            const ProjectOopCodePartition& partition, bool usePartitions,
                            DebugInformationKind debugInformation, LlvmOptimizationLevel optimizationLevel,
                            const CompilationArtifactCache& cache, const std::string& codeGenerationPolicy,
                            std::vector<std::string>& cacheKeys, std::vector<CodeUnitTelemetry>& codeUnitTelemetry,
                            ColdLlvmPreambleTelemetry& telemetry, driver::CompilationWorkerPool* workerPool)
{
    const PhaseClock identityIndexClock;
    // EN: The per-function digests run on the code-unit pool before any code unit is queued.
    // ES: Los digests por función corren en el pool de unidades antes de encolar unidades.
    const ProjectOopMirCacheIdentityIndex identityIndex(mirModel, workerPool);
    telemetry.identityIndexBuildMicros = identityIndexClock.elapsedMicros();
    // Line tables and full debug information both depend on the sources and their paths: the
    // prefix maps are shared here, and the files each unit reads join its object key after the
    // lookup (SourceDependencyIndex, optimization part 2 item 51).
    // Las tablas de lineas y la depuracion completa dependen de las fuentes y sus rutas: los prefix
    // maps se comparten aqui, y los archivos que lee cada unidad se suman a su llave de objeto
    // despues (SourceDependencyIndex, parte 2 punto 51).
    std::string lineTableSourceIdentity;
    if (debugInformation != DebugInformationKind::None)
    {
        const PhaseClock lineTableIdentityClock;
        lineTableSourceIdentity = debugPrefixMapIdentity(debugPrefixMaps);
        telemetry.lineTableIdentityMicros = lineTableIdentityClock.elapsedMicros();
    }
    std::string debugModelIdentity;
    if (debugInformation == DebugInformationKind::Full)
    {
        debugModelIdentity = fullDebugModelIdentity(nameLookup, memberModel);
    }
    const std::vector<std::size_t> allFunctions = collectCacheFunctionOrdinals(mirModel, reachableDefinitions);
    std::vector<std::string> lifecycleKeys;
    for (const auto& type : nameLookup.namedTypes())
    {
        if (type.isPrecompiled)
        {
            std::string key = "type:" + type.identity.key();
            if (memberModel.isNonEscapingLifecycleTypeKey(key))
            {
                lifecycleKeys.push_back(std::move(key));
            }
        }
    }
    std::ranges::sort(lifecycleKeys);
    std::string lifecycleEvidence;
    for (const auto& key : lifecycleKeys)
    {
        lifecycleEvidence += std::to_string(key.size()) + ":" + key;
    }
    const auto lifecycleBytes =
        std::span(reinterpret_cast<const std::uint8_t*>(lifecycleEvidence.data()), lifecycleEvidence.size());
    const std::string lifecycleDigest = basic::sha256Hex(basic::sha256(lifecycleBytes));
    std::string sharedLifecycleMirDigest;
    const PhaseClock moduleKeyComposeClock;
    for (std::size_t ordinal = 0; ordinal < cacheKeys.size(); ++ordinal)
    {
        std::vector<std::size_t> combinedDefinitions;
        std::span<const std::size_t> definitions;
        std::span<const std::size_t> declarations;
        if (!usePartitions)
        {
            definitions = allFunctions;
            declarations = allFunctions;
        }
        else if (ordinal == 0)
        {
            declarations = coordinatorFunctionDeclarations;
        }
        else
        {
            const ProjectOopCodeUnit& unit = partition.units()[ordinal - 1];
            if (unit.inlineHelperOrdinals.empty())
            {
                definitions = unit.functionOrdinals;
            }
            else
            {
                combinedDefinitions.reserve(unit.functionOrdinals.size() + unit.inlineHelperOrdinals.size());
                combinedDefinitions.insert(combinedDefinitions.end(), unit.functionOrdinals.begin(),
                                           unit.functionOrdinals.end());
                combinedDefinitions.insert(combinedDefinitions.end(), unit.inlineHelperOrdinals.begin(),
                                           unit.inlineHelperOrdinals.end());
                definitions = combinedDefinitions;
            }
            declarations = unit.declarationOrdinals;
        }
        const PhaseClock fingerprint;
        std::string identity = identityIndex.identity(definitions, declarations);
        bool checksSharedLifecycle = false;
        for (const auto functionOrdinal : definitions)
        {
            const auto& function = mirModel.functions()[functionOrdinal];
            if (function.memberOrdinal >= memberModel.members().size() ||
                function.declaringTypeOrdinal >= nameLookup.namedTypes().size())
            {
                continue;
            }
            const auto& member = memberModel.members()[function.memberOrdinal];
            const auto& type = nameLookup.namedTypes()[function.declaringTypeOrdinal];
            if (type.identity.fullyQualifiedName() == "NativeSharp.Core.Internal.SharedControlStorage" &&
                (member.name.starts_with("Construct__g") || member.name.starts_with("ConstructValue__g") ||
                 member.name.starts_with("ConstructThrowing__g") ||
                 member.name.starts_with("ConstructValueThrowing__g")))
            {
                checksSharedLifecycle = true;
                break;
            }
        }
        if (checksSharedLifecycle)
        {
            if (sharedLifecycleMirDigest.empty())
            {
                std::vector<std::size_t> allMirFunctions;
                allMirFunctions.reserve(mirModel.functions().size());
                for (std::size_t index = 0; index < mirModel.functions().size(); ++index)
                {
                    allMirFunctions.push_back(index);
                }
                sharedLifecycleMirDigest = identityIndex.identity(allMirFunctions, allMirFunctions);
            }
            identity += lifecycleDigest + sharedLifecycleMirDigest;
        }
        if (debugInformation == DebugInformationKind::LineTablesOnly)
        {
            identity = combineLineTableCacheIdentity(std::move(identity), lineTableSourceIdentity);
        }
        else if (debugInformation == DebugInformationKind::Full)
        {
            identity = combineFullDebugCacheIdentity(std::move(identity), lineTableSourceIdentity, debugModelIdentity);
        }
        cacheKeys[ordinal] = cache.inputObjectKey(identity, "windows-x64-msvc", codeGenerationPolicy, optimizationLevel,
                                                  debugInformation);
        codeUnitTelemetry[ordinal].fingerprintMicros += fingerprint.elapsedMicros();
    }
    telemetry.moduleKeyComposeMicros = moduleKeyComposeClock.elapsedMicros();
}

bool executeCodeUnits(std::size_t workerCount, std::size_t moduleCount, bool usePartitions,
                      LlvmOptimizationLevel optimizationLevel, const FloatingPointState& floatingPointState,
                      const std::function<void(std::size_t)>& processModule,
                      const std::vector<std::string>& moduleErrors, std::string& error,
                      driver::CompilationWorkerPool* workerPool)
{
    if (!usePartitions)
    {
        processModule(0);
        return true;
    }
    // T12-08: bound simultaneous -O3 LLVM pipelines to min(workers, 6) to cap peak aggregate RAM.
    const std::size_t concurrencyCap = optimizationLevel == LlvmOptimizationLevel::O3
                                           ? std::min<std::size_t>(std::max<std::size_t>(1, workerCount), 6)
                                           : 0;
    std::mutex concurrencyMutex;
    std::condition_variable concurrencyCv;
    std::size_t activeO3Units = 0;
    std::atomic_bool moduleFailure = false;
    for (std::size_t ordinal = 0; ordinal < moduleCount; ++ordinal)
    {
        workerPool->submit(
            [&, ordinal](std::size_t)
            {
                if (moduleFailure.load(std::memory_order_acquire))
                {
                    return;
                }
                struct ConcurrencySlot final
                {
                    std::size_t cap;
                    std::mutex& mutex;
                    std::condition_variable& cv;
                    std::size_t& active;
                    ConcurrencySlot(std::size_t c, std::mutex& m, std::condition_variable& v, std::size_t& a)
                        : cap(c), mutex(m), cv(v), active(a)
                    {
                        if (cap == 0)
                        {
                            return;
                        }
                        std::unique_lock lock(mutex);
                        cv.wait(lock,
                                [&]
                                {
                                    return active < cap;
                                });
                        ++active;
                    }
                    ~ConcurrencySlot()
                    {
                        if (cap == 0)
                        {
                            return;
                        }
                        {
                            std::lock_guard lock(mutex);
                            --active;
                        }
                        cv.notify_one();
                    }
                } slot(concurrencyCap, concurrencyMutex, concurrencyCv, activeO3Units);
                if (moduleFailure.load(std::memory_order_acquire))
                {
                    return;
                }
                FloatingPointModeScope floatingPointScope;
                floatingPointScope.setState(floatingPointState);
                processModule(ordinal);
                if (!moduleErrors[ordinal].empty())
                {
                    moduleFailure.store(true, std::memory_order_release);
                    workerPool->requestCancellation();
                }
            });
    }
    try
    {
        workerPool->wait();
    }
    catch (const std::exception& exception)
    {
        error = "LLVM worker failed: " + std::string(exception.what());
        return false;
    }
    catch (...)
    {
        error = "LLVM worker failed with a non-standard exception";
        return false;
    }
    return true;
}

bool summarizeCodeUnits(const std::vector<std::string>& moduleErrors, const std::vector<std::uint8_t>& cacheHits,
                        const std::vector<std::uint8_t>& cacheMisses, std::size_t& cacheHitCount,
                        std::size_t& cacheMissCount, std::string& error)
{
    for (std::size_t ordinal = 0; ordinal < moduleErrors.size(); ++ordinal)
    {
        if (!moduleErrors[ordinal].empty())
        {
            error = "LLVM code unit #" + std::to_string(ordinal) + " failed: " + moduleErrors[ordinal];
            return false;
        }
        cacheHitCount += cacheHits[ordinal];
        cacheMissCount += cacheMisses[ordinal];
    }
    return true;
}

std::string combineModuleTexts(const std::vector<std::string>& moduleTexts)
{
    std::string combined;
    for (const std::string& moduleText : moduleTexts)
    {
        combined += moduleText;
        combined += '\n';
    }
    return combined;
}

/// EN: Digest of the partitioned build that `-flto=thin` reports: the SHA-256 of every emitted
///     object in ordinal order. Returns false with `error` when an object cannot be read.
///     Why: v1 hashed the optimized textual IR, which forced ThinLTO to print every module and to
///     skip the pre-LLVM and pre-optimization caches (a cache hit has no module to print). The
///     objects are byte-identical for identical input whatever the worker count or cache state,
///     so they give the same reproducibility without either cost (optimization part 2, item 7).
/// ES: Digest del build particionado que reporta `-flto=thin`: el SHA-256 de cada objeto emitido
///     en orden de ordinal. Devuelve false con `error` cuando no se puede leer un objeto.
///     Motivo: v1 hacia hash del IR textual optimizado, lo que obligaba a ThinLTO a imprimir cada
///     modulo y a saltarse los caches pre-LLVM y pre-optimizacion (un acierto no tiene modulo que
///     imprimir). Los objetos son identicos byte a byte para la misma entrada sin importar workers
///     ni estado del cache, asi que dan la misma reproducibilidad sin ningun costo (optimizacion
///     parte 2, punto 7).
bool thinLtoIndexDigest(const std::vector<std::filesystem::path>& objectFiles, std::string& digest, std::string& error)
{
    // The index is independent of temporary paths, scheduling and cache state. Each optimized
    // partition contributes in stable ordinal order, matching ThinLTO's summary-before-backend
    // contract while native object generation remains embarrassingly parallel.
    std::string index = "NativeSharp.ThinLTO.Index.v2\n";
    for (std::size_t ordinal = 0; ordinal < objectFiles.size(); ++ordinal)
    {
        basic::Sha256Digest objectDigest{};
        std::uintmax_t size = 0;
        if (!basic::sha256File(objectFiles[ordinal], objectDigest, size, error))
        {
            return false;
        }
        index += std::to_string(ordinal) + ":" + std::to_string(size) + ":" + basic::sha256Hex(objectDigest) + "\n";
    }
    const auto bytes = std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(index.data()), index.size());
    digest = basic::sha256Hex(basic::sha256(bytes));
    return true;
}

/// EN: Runs the ThinLTO backends of one generation and finishes their objects like an ordinary
///     emission: CodeView procedure ranges, then the COFF verifier. Returns false with `error`.
/// ES: Ejecuta los backends ThinLTO de una generacion y termina sus objetos como una emision
///     normal: rangos de procedimientos CodeView y luego el verificador COFF. Devuelve false con
///     `error`.
bool runThinLtoBackends(ThinLtoBackend& thinLto, std::span<const std::filesystem::path> objectFiles,
                        LlvmOptimizationLevel optimizationLevel, std::size_t workerCount,
                        const std::filesystem::path& cacheDirectory, std::string& error)
{
    std::unique_ptr<LlvmTargetMachine> targetMachine = LlvmTargetMachine::createWindowsX64(optimizationLevel, error);
    if (targetMachine == nullptr)
    {
        return false;
    }
    if (!thinLto.run(objectFiles, *targetMachine, optimizationLevel, workerCount, cacheDirectory, error))
    {
        return false;
    }
    for (const std::filesystem::path& objectFile : objectFiles)
    {
        std::string rangesError;
        if (!CodeViewProcedureRanges::apply(objectFile, rangesError))
        {
            error = "cannot write CodeView procedure ranges: " + rangesError;
            return false;
        }
        CoffObjectVerifier verifier;
        if (!verifier.verify(objectFile))
        {
            error = verifier.error();
            return false;
        }
    }
    return true;
}
} // namespace

void ProjectOopObjectGenerator::setProgressSink(std::function<void(const basic::CompilationEvent&)> sink)
{
    progressSink_ = std::move(sink);
}

void ProjectOopObjectGenerator::setThinLtoFinalModuleTextCapture(bool capture) noexcept
{
    captureThinLtoFinalModuleTexts_ = capture;
}

void ProjectOopObjectGenerator::setThinLtoUnitBitcodeCapture(bool capture) noexcept
{
    captureThinLtoUnitBitcode_ = capture;
}

void ProjectOopObjectGenerator::setAddressSanitizer(bool enabled) noexcept
{
    addressSanitizer_ = enabled;
}

void ProjectOopObjectGenerator::setGenei(bool enabled, std::string appId)
{
    genei_ = enabled;
    geneiAppId_ = enabled ? std::move(appId) : std::string{};
}

void ProjectOopObjectGenerator::setPruneFromEntryRoots(bool enabled, std::string entryPointMangledName)
{
    pruneFromEntryRoots_ = enabled;
    pruneEntryPointMangledName_ = std::move(entryPointMangledName);
}

void ProjectOopObjectGenerator::setThinLtoLibraryUnits(std::vector<ThinLtoLibraryUnits> libraries)
{
    thinLtoLibraries_ = std::move(libraries);
}

void ProjectOopObjectGenerator::setThinLtoPreservedSymbols(std::optional<std::vector<std::string>> symbols)
{
    thinLtoPreservedSymbols_ = std::move(symbols);
}

bool ProjectOopObjectGenerator::thinLtoCompatibility(LlvmOptimizationLevel level, DebugInformationKind debugInformation,
                                                     std::string& identity, std::string& error)
{
    std::unique_ptr<LlvmTargetMachine> targetMachine = LlvmTargetMachine::createWindowsX64(level, error);
    if (targetMachine == nullptr)
    {
        return false;
    }
    identity = ThinLtoBackend::compatibilityIdentity(*targetMachine, level) + "debug " +
               std::string(debugInformationKindName(debugInformation)) + "\n" + "codegen " +
               std::string(kCodegenCacheIdentity) + "\n" + "policy " +
               codeGenerationPolicyIdentity(LinkTimeOptimizationMode::Thin) + "\n";
    // The optimization pipeline and the floating-point contract also shape every unit (item 53).
    // El pipeline de optimizacion y el contrato de punto flotante tambien dan forma a cada unidad.
    identity += "pipeline " + std::string(llvmOptimizationPipelineName(level)) + " " +
                std::to_string(llvmOptimizationPipelineVersion(level)) + "\n";
    identity += "floating-point " + std::string(floatingPointModeName(activeFloatingPointMode())) + " " +
                std::string(fmaContractPolicyName(activeFmaContractPolicy())) + " " +
                std::string(floatingPointRoundingModeName(activeFloatingPointRoundingMode())) + " " +
                std::string(floatingPointDenormalModeName(activeFloatingPointDenormalMode())) + "\n";
    return true;
}

ProjectOopObjectBundle::ProjectOopObjectBundle(std::filesystem::path temporaryDirectory) noexcept
    : temporaryDirectory_(std::move(temporaryDirectory))
{
}

ProjectOopObjectBundle::~ProjectOopObjectBundle()
{
    if (temporaryDirectory_.empty())
    {
        return;
    }
    // AB0 I3: NSC_KEEP_LINK_TEMPS keeps the emitted C++ and its objects for inspection after the run.
    if (!keepCodeGenerationTemporariesRoot().empty())
    {
        return;
    }
    std::error_code error;
    std::filesystem::remove_all(temporaryDirectory_, error);
}

std::span<const std::filesystem::path> ProjectOopObjectBundle::objectFiles() const noexcept
{
    return objectFiles_;
}

bool ProjectOopObjectBundle::appendGeneratedObjects(
    std::size_t count, const std::function<bool(std::span<const std::filesystem::path>, std::string&)>& emit,
    std::string& error)
{
    if (!emit || temporaryDirectory_.empty() || !temporaryDirectory_.is_absolute())
    {
        error = "generated objects require an owned temporary directory and emitter";
        return false;
    }
    if (thinLtoInternalized_)
    {
        error = "generated native objects require ThinLTO without internalization";
        return false;
    }
    if (count == 0)
    {
        error.clear();
        return true;
    }
    std::filesystem::path group;
    std::error_code filesystemError;
    for (std::size_t attempt = 0; attempt < 100; ++attempt)
    {
        group = temporaryDirectory_ / ("external-group-" + std::to_string(generatedObjectGroup_++));
        if (std::filesystem::create_directory(group, filesystemError))
        {
            break;
        }
        if (filesystemError && filesystemError != std::errc::file_exists)
        {
            error = "could not create generated object directory: " + filesystemError.message();
            return false;
        }
        group.clear();
        filesystemError.clear();
    }
    if (group.empty())
    {
        error = "could not allocate generated object directory";
        return false;
    }
    std::vector<std::filesystem::path> paths;
    paths.reserve(count);
    for (std::size_t i = 0; i < count; ++i)
    {
        paths.push_back(group / ("member-" + std::to_string(i) + ".obj"));
    }
    if (!emit(paths, error))
    {
        return false;
    }
    for (const auto& path : paths)
    {
        filesystemError.clear();
        if (!std::filesystem::is_regular_file(path, filesystemError) || filesystemError)
        {
            error = "generated object is missing or not a regular file";
            return false;
        }
    }
    objectFiles_.insert(objectFiles_.end(), paths.begin(), paths.end());
    generatedNativeObjectFiles_.insert(generatedNativeObjectFiles_.end(), paths.begin(), paths.end());
    hasGeneratedNativeObjects_ = true;
    error.clear();
    return true;
}

bool ProjectOopObjectBundle::appendGeneratedObject(
    const std::function<bool(const std::filesystem::path&, std::string&)>& emit, std::string& error)
{
    if (!emit || temporaryDirectory_.empty() || !temporaryDirectory_.is_absolute())
    {
        error = "generated object requires an owned temporary directory and emitter";
        return false;
    }
    if (thinLtoInternalized_)
    {
        error = "generated native objects require ThinLTO without internalization";
        return false;
    }
    std::error_code filesystemError;
    if (streamingObjectDirectory_.empty())
    {
        for (std::size_t attempt = 0; attempt < 100; ++attempt)
        {
            std::filesystem::path group =
                temporaryDirectory_ / ("external-group-" + std::to_string(generatedObjectGroup_++));
            if (std::filesystem::create_directory(group, filesystemError))
            {
                streamingObjectDirectory_ = std::move(group);
                break;
            }
            if (filesystemError && filesystemError != std::errc::file_exists)
            {
                error = "could not create generated object directory: " + filesystemError.message();
                return false;
            }
            filesystemError.clear();
        }
        if (streamingObjectDirectory_.empty())
        {
            error = "could not allocate generated object directory";
            return false;
        }
    }
    const std::filesystem::path path =
        streamingObjectDirectory_ / ("member-" + std::to_string(streamingObjectCount_++) + ".obj");
    if (!emit(path, error))
    {
        return false;
    }
    filesystemError.clear();
    if (!std::filesystem::is_regular_file(path, filesystemError) || filesystemError)
    {
        error = "generated object is missing or not a regular file";
        return false;
    }
    objectFiles_.push_back(path);
    generatedNativeObjectFiles_.push_back(path);
    hasGeneratedNativeObjects_ = true;
    error.clear();
    return true;
}

bool ProjectOopObjectBundle::hasGeneratedNativeObjects() const noexcept
{
    return hasGeneratedNativeObjects_;
}

std::span<const std::filesystem::path> ProjectOopObjectBundle::generatedNativeObjectFiles() const noexcept
{
    return generatedNativeObjectFiles_;
}

const std::string& ProjectOopObjectBundle::combinedLlvmText() const noexcept
{
    return combinedLlvmText_;
}

std::size_t ProjectOopObjectBundle::codeUnitCount() const noexcept
{
    return codeUnitCount_;
}

bool ProjectOopObjectBundle::usedParallelOptimization() const noexcept
{
    return usedParallelOptimization_;
}

std::size_t ProjectOopObjectBundle::cacheHitCount() const noexcept
{
    return cacheHitCount_;
}

std::size_t ProjectOopObjectBundle::cacheMissCount() const noexcept
{
    return cacheMissCount_;
}

std::size_t ProjectOopObjectBundle::thinLtoSummaryCount() const noexcept
{
    return thinLtoSummaryCount_;
}

const std::string& ProjectOopObjectBundle::thinLtoIndexDigest() const noexcept
{
    return thinLtoIndexDigest_;
}

std::size_t ProjectOopObjectBundle::thinLtoImportCount() const noexcept
{
    return thinLtoImportCount_;
}

std::size_t ProjectOopObjectBundle::thinLtoCachedBackendCount() const noexcept
{
    return thinLtoCachedBackendCount_;
}

std::span<const std::string> ProjectOopObjectBundle::thinLtoFinalModuleTexts() const noexcept
{
    return thinLtoFinalModuleTexts_;
}

std::span<const std::string> ProjectOopObjectBundle::thinLtoUnitBitcode() const noexcept
{
    return thinLtoUnitBitcode_;
}

const std::string& ProjectOopObjectBundle::thinLtoCompatibility() const noexcept
{
    return thinLtoCompatibility_;
}

std::span<const ThinLtoLibraryObjects> ProjectOopObjectBundle::thinLtoLibraryObjects() const noexcept
{
    return thinLtoLibraryObjects_;
}

bool ProjectOopObjectBundle::thinLtoInternalized() const noexcept
{
    return thinLtoInternalized_;
}

std::span<const CodeUnitTelemetry> ProjectOopObjectBundle::codeUnitTelemetry() const noexcept
{
    return codeUnitTelemetry_;
}

bool ProjectOopObjectGenerator::finishCodeUnitBundle(
    ProjectOopObjectBundle& result, bool preserveModuleText, LinkTimeOptimizationMode linkTimeOptimization,
    std::vector<std::string>& moduleTexts, const std::vector<std::string>& moduleErrors,
    const std::vector<std::uint8_t>& cacheHits, const std::vector<std::uint8_t>& cacheMisses,
    std::vector<CodeUnitTelemetry>& codeUnitTelemetry, std::string& error) const
{
    if (!summarizeCodeUnits(moduleErrors, cacheHits, cacheMisses, result.cacheHitCount_, result.cacheMissCount_, error))
    {
        return false;
    }
    result.codeUnitTelemetry_ = std::move(codeUnitTelemetry);
    if (preserveModuleText)
    {
        result.combinedLlvmText_ = combineModuleTexts(moduleTexts);
    }
    if (linkTimeOptimization == LinkTimeOptimizationMode::Thin)
    {
        result.thinLtoSummaryCount_ = result.objectFiles_.size();
        if (!thinLtoIndexDigest(result.objectFiles_, result.thinLtoIndexDigest_, error))
        {
            error = "could not index the ThinLTO code units: " + error;
            return false;
        }
    }
    return true;
}

bool ProjectOopObjectGenerator::generateCodeUnits(
    const frontend::ProjectNameLookup& nameLookup, const frontend::ProjectMemberModel& memberModel,
    const frontend::ProjectOopMirModel& mirModel, const source::SourceManager& sourceManager,
    DebugInformationKind debugInformation, LlvmOptimizationLevel optimizationLevel, std::size_t workerCount,
    std::span<const DebugPrefixMap> debugPrefixMaps, LinkTimeOptimizationMode linkTimeOptimization,
    const CompilationArtifactCache* cache, const ProjectOopFunctionReachabilityAnalysis& functionAnalysis,
    std::span<const std::uint8_t> reachableDefinitions, std::span<const std::size_t> coordinatorFunctionDeclarations,
    ProjectOopCodePartition& partition, bool requiresWholeModuleRequiredInlining, bool usePartitions,
    ProjectOopObjectBundle& result, ColdLlvmPreambleTelemetry& preambleTelemetry, std::string& error) const
{
    driver::CompilationWorkerPool workerPool(workerCount);
    return generateCodeUnits(nameLookup, memberModel, mirModel, sourceManager, debugInformation, optimizationLevel,
                             workerCount, debugPrefixMaps, linkTimeOptimization, cache, functionAnalysis,
                             reachableDefinitions, coordinatorFunctionDeclarations, partition,
                             requiresWholeModuleRequiredInlining, usePartitions, result, preambleTelemetry, error,
                             &workerPool);
}

bool ProjectOopObjectGenerator::generateCodeUnits(
    const frontend::ProjectNameLookup& nameLookup, const frontend::ProjectMemberModel& memberModel,
    const frontend::ProjectOopMirModel& mirModel, const source::SourceManager& sourceManager,
    DebugInformationKind debugInformation, LlvmOptimizationLevel optimizationLevel, std::size_t workerCount,
    std::span<const DebugPrefixMap> debugPrefixMaps, LinkTimeOptimizationMode linkTimeOptimization,
    const CompilationArtifactCache* cache, const ProjectOopFunctionReachabilityAnalysis& functionAnalysis,
    std::span<const std::uint8_t> reachableDefinitions, std::span<const std::size_t> coordinatorFunctionDeclarations,
    ProjectOopCodePartition& partition, bool requiresWholeModuleRequiredInlining, bool usePartitions,
    ProjectOopObjectBundle& result, ColdLlvmPreambleTelemetry& preambleTelemetry, std::string& error,
    driver::CompilationWorkerPool* workerPool) const
{
    const std::size_t moduleCount = result.objectFiles_.size();
    std::vector<std::string> moduleTexts(moduleCount);
    std::vector<std::string> moduleErrors(moduleCount);
    std::vector<std::uint8_t> cacheHits(moduleCount, 0);
    std::vector<std::uint8_t> cacheMisses(moduleCount, 0);
    std::vector<CodeUnitTelemetry> codeUnitTelemetry(moduleCount);
    const FloatingPointState workerFloatingPointState = captureFloatingPointState();
    std::string codeGenerationPolicy = codeGenerationPolicyIdentity(linkTimeOptimization);
    if (pruneFromEntryRoots_)
    {
        codeGenerationPolicy += ";prune-entry-roots";
    }
    // Full debug information uses the pre-LLVM cache too, with the identity of
    // combineFullDebugCacheIdentity (sources, paths, prefix maps and model dumps).
    // -flto=thin keeps both caches: its index hashes the emitted objects, and the code-generation
    // policy in every key already separates its cache domain (optimization part 2, item 7).
    // -flto=thin conserva ambos caches: su indice hace hash de los objetos emitidos y la politica
    // de generacion de codigo de cada llave ya separa su dominio de cache (parte 2, punto 7).
    // Real ThinLTO (O1-O3, item 44) is the exception: a unit's object then depends on what it
    // imports from the others, so a per-unit key is not enough; its backend cache keys on the
    // module, the index and the import set instead (item 45). At O0 thin stays partitioned.
    // El ThinLTO real (O1-O3, punto 44) es la excepcion: el objeto de una unidad depende de lo que
    // importa de las demas, asi que una llave por unidad no basta; su cache de backends usa el
    // modulo, el indice y el conjunto de imports (punto 45). En O0 thin sigue particionado.
    const bool useThinLto = thinLtoRuns(linkTimeOptimization, optimizationLevel);
    const bool usePreLlvmCache = cache != nullptr && cache->enabled() && !useThinLto;
    // Reuse by pre-optimization IR does not depend on the MIR identity, so it also covers full
    // debug information: lowering is still paid, optimization and emission are skipped on a hit.
    const bool usePreOptimizationCache = cache != nullptr && cache->enabled() && !useThinLto;
    ColdLlvmTrace coldLlvmTrace(kCodegenCacheIdentity, functionAnalysis.projectFingerprint(), debugInformation,
                                optimizationLevel, moduleCount, usePartitions, usePreLlvmCache,
                                cache != nullptr ? cache->lastPruneTelemetry() : CachePruneTelemetry{},
                                preambleTelemetry);
    std::vector<std::string> cacheKeys(moduleCount);
    if (usePreLlvmCache)
    {
        composeModuleCacheKeys(nameLookup, memberModel, mirModel, debugPrefixMaps, reachableDefinitions,
                               coordinatorFunctionDeclarations, partition, usePartitions, debugInformation,
                               optimizationLevel, *cache, codeGenerationPolicy, cacheKeys, codeUnitTelemetry,
                               preambleTelemetry, workerPool);
    }
    // Textual IR used to be serialized for every code unit even though the Windows import
    // planner no longer consumes it.  Keep it only for the two features whose keys/summaries
    // are intentionally based on IR.  Ordinary EXE/DLL/LIB production already fingerprints
    // the emitted objects when incremental linking is enabled.
    // -flto=thin was the second of those features; its index hashes the emitted objects since
    // optimization part 2 item 7, so it no longer prints every module (item 8).
    // -flto=thin era la segunda de esas funciones; desde el punto 7 su indice hace hash de los
    // objetos emitidos, asi que ya no imprime cada modulo (punto 8).
    const bool preserveModuleText = cache != nullptr && cache->enabled() && !usePreLlvmCache && !useThinLto;
    std::optional<ThinLtoBackend> thinLto;
    if (useThinLto)
    {
        thinLto.emplace(moduleCount);
        thinLto->setCaptureFinalModuleTexts(captureThinLtoFinalModuleTexts_);
    }
    // Process one code unit end to end. The LLVM module and target machine are destroyed as soon
    // as its object is emitted instead of retaining every partition through three global waves.
    // Every code unit that lowers with debug information hashed each source file it touches.
    // With several units and no pre-LLVM cache (so every unit lowers), hash each file once
    // here and share the read-only table instead; otherwise each unit computes as before.
    std::vector<std::string> sourceChecksums;
    if (usePartitions && debugInformation != DebugInformationKind::None && !usePreLlvmCache)
    {
        sourceChecksums = computeSourceChecksums(sourceManager);
    }
    // With the pre-LLVM cache every unit's object key is bound to the files its lowering reads.
    // Con el cache pre-LLVM la llave de objeto de cada unidad se liga a los archivos que lee su lowering.
    std::optional<SourceDependencyIndex> sourceDependencies;
    if (usePreLlvmCache)
    {
        sourceDependencies.emplace(sourceManager);
    }
    std::atomic_size_t completedModules = 0;
    std::mutex moduleProgressMutex;
    const auto processModule = [&](std::size_t ordinal)
    {
        processObjectCodeUnit(ordinal, addressSanitizer_, genei_, geneiAppId_, usePartitions, usePreLlvmCache,
                              usePreOptimizationCache, preserveModuleText, requiresWholeModuleRequiredInlining,
                              nameLookup, memberModel, mirModel, sourceManager, debugInformation, optimizationLevel,
                              debugPrefixMaps, reachableDefinitions, coordinatorFunctionDeclarations, partition,
                              functionAnalysis, sourceChecksums, cache,
                              sourceDependencies.has_value() ? &*sourceDependencies : nullptr, codeGenerationPolicy,
                              thinLto.has_value() ? &*thinLto : nullptr, result.objectFiles_[ordinal],
                              moduleTexts[ordinal], moduleErrors[ordinal], cacheKeys[ordinal], cacheHits[ordinal],
                              cacheMisses[ordinal], codeUnitTelemetry[ordinal], coldLlvmTrace, progressSink_,
                              completedModules, moduleProgressMutex, moduleCount);
    };
    const PhaseClock workerWallClock;
    if (!executeCodeUnits(workerCount, moduleCount, usePartitions, optimizationLevel, workerFloatingPointState,
                          processModule, moduleErrors, error, workerPool))
    {
        return false;
    }
    if (thinLto.has_value())
    {
        bool unitsReady = true;
        for (const std::string& moduleError : moduleErrors)
        {
            unitsReady = unitsReady && moduleError.empty();
        }
        if (unitsReady)
        {
            // LLVM keys each backend on its module, the combined index, its import and export sets, the
            // resolutions, the target and options and the exact LLVM version (computeLTOCacheKey); the
            // directory adds the codegen identity of this compiler (optimization part 2, item 45).
            // LLVM identifica cada backend por su modulo, el indice combinado, sus imports y exports,
            // las resoluciones, el target, las opciones y la version exacta de LLVM; el directorio
            // agrega la identidad de codegen de este compilador (parte 2, punto 45).
            std::filesystem::path backendCache =
                cache != nullptr && cache->enabled()
                    ? cache->root() / "thinlto-backends" / std::string(kCodegenCacheIdentity)
                    : std::filesystem::path{};
            // A final link internalizes what native objects do not need and gives every function its
            // own section (item 50); those objects live in their own cache directory.
            // Un enlace final internaliza lo que no necesitan los objetos nativos y da a cada funcion
            // su propia seccion (punto 50); esos objetos viven en su propio directorio de cache.
            if (thinLtoPreservedSymbols_.has_value())
            {
                thinLto->setPreservedSymbols(*thinLtoPreservedSymbols_);
                result.thinLtoInternalized_ = true;
                if (!backendCache.empty())
                {
                    backendCache /= "internalized";
                }
            }
            // A static library keeps its units for its sidecar before any library unit joins them.
            // Una biblioteca estatica guarda sus unidades para su sidecar antes de que se sumen otras.
            if (captureThinLtoUnitBitcode_)
            {
                const std::span<const std::string> units = thinLto->unitBitcode();
                result.thinLtoUnitBitcode_.assign(units.begin(), units.end());
                if (!thinLtoCompatibility(optimizationLevel, debugInformation, result.thinLtoCompatibility_, error))
                {
                    return false;
                }
            }
            // The units of accepted library sidecars follow the project's own units; their objects are
            // written beside the project's and linked in place of each library (item 48).
            // Las unidades de los sidecars de biblioteca aceptados van despues de las del proyecto; sus
            // objetos se escriben junto a los del proyecto y se enlazan en lugar de cada biblioteca.
            std::vector<std::filesystem::path> backendObjects(result.objectFiles_.begin(), result.objectFiles_.end());
            result.thinLtoLibraryObjects_.clear();
            for (std::size_t library = 0; library < thinLtoLibraries_.size(); ++library)
            {
                ThinLtoLibraryObjects objects;
                objects.libraryPath = thinLtoLibraries_[library].libraryPath;
                for (std::size_t unit = 0; unit < thinLtoLibraries_[library].units.size(); ++unit)
                {
                    const std::string name =
                        "thinlto-library-" + std::to_string(library) + "-unit-" + std::to_string(unit);
                    thinLto->appendBitcodeUnit(thinLtoLibraries_[library].units[unit], "nativesharp-" + name);
                    objects.objectFiles.push_back(result.temporaryDirectory_ / (name + ".obj"));
                    backendObjects.push_back(objects.objectFiles.back());
                }
                for (std::size_t native = 0; native < thinLtoLibraries_[library].nativeObjects.size(); ++native)
                {
                    const auto path = result.temporaryDirectory_ / ("thinlto-library-" + std::to_string(library) +
                                                                    "-native-" + std::to_string(native) + ".obj");
                    const auto& bytes = thinLtoLibraries_[library].nativeObjects[native];
                    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
                    stream.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
                    stream.close();
                    if (!stream)
                    {
                        error = "cannot restore native object from ThinLTO sidecar";
                        return false;
                    }
                    objects.objectFiles.push_back(path);
                }
                result.thinLtoLibraryObjects_.push_back(std::move(objects));
            }
            if (!runThinLtoBackends(*thinLto, backendObjects, optimizationLevel, workerCount, backendCache, error))
            {
                return false;
            }
            result.thinLtoImportCount_ = thinLto->importedFunctionCount();
            result.thinLtoCachedBackendCount_ = thinLto->cachedBackendCount();
            const std::span<const std::string> finalTexts = thinLto->finalModuleTexts();
            if (captureThinLtoFinalModuleTexts_)
            {
                result.thinLtoFinalModuleTexts_.assign(finalTexts.begin(), finalTexts.end());
            }
        }
    }
    preambleTelemetry.workerWallMicros = workerWallClock.elapsedMicros();
    for (const CodeUnitTelemetry& telemetry : codeUnitTelemetry)
    {
        preambleTelemetry.staticFieldMaskMicros += telemetry.staticFieldMaskMicros;
    }
    return finishCodeUnitBundle(result, preserveModuleText, linkTimeOptimization, moduleTexts, moduleErrors, cacheHits,
                                cacheMisses, codeUnitTelemetry, error);
}

std::unique_ptr<ProjectOopObjectBundle> ProjectOopObjectGenerator::generate(
    const frontend::ProjectNameLookup& nameLookup, const frontend::ProjectMemberModel& memberModel,
    const frontend::ProjectOopMirModel& mirModel, const source::SourceManager& sourceManager,
    DebugInformationKind debugInformation, LlvmOptimizationLevel optimizationLevel, std::size_t workerCount,
    std::span<const DebugPrefixMap> debugPrefixMaps, std::string& error) const
{
    driver::CompilationWorkerPool workerPool(workerCount);
    return generate(nameLookup, memberModel, mirModel, sourceManager, debugInformation, optimizationLevel, workerCount,
                    debugPrefixMaps, error, &workerPool);
}

std::unique_ptr<ProjectOopObjectBundle> ProjectOopObjectGenerator::generate(
    const frontend::ProjectNameLookup& nameLookup, const frontend::ProjectMemberModel& memberModel,
    const frontend::ProjectOopMirModel& mirModel, const source::SourceManager& sourceManager,
    DebugInformationKind debugInformation, LlvmOptimizationLevel optimizationLevel, std::size_t workerCount,
    std::span<const DebugPrefixMap> debugPrefixMaps, std::string& error,
    driver::CompilationWorkerPool* workerPool) const
{
    return generate(nameLookup, memberModel, mirModel, sourceManager, debugInformation, optimizationLevel, workerCount,
                    debugPrefixMaps, LinkTimeOptimizationMode::None, error, workerPool);
}

std::unique_ptr<ProjectOopObjectBundle> ProjectOopObjectGenerator::generate(
    const frontend::ProjectNameLookup& nameLookup, const frontend::ProjectMemberModel& memberModel,
    const frontend::ProjectOopMirModel& mirModel, const source::SourceManager& sourceManager,
    DebugInformationKind debugInformation, LlvmOptimizationLevel optimizationLevel, std::size_t workerCount,
    std::span<const DebugPrefixMap> debugPrefixMaps, LinkTimeOptimizationMode linkTimeOptimization,
    std::string& error) const
{
    driver::CompilationWorkerPool workerPool(workerCount);
    return generate(nameLookup, memberModel, mirModel, sourceManager, debugInformation, optimizationLevel, workerCount,
                    debugPrefixMaps, linkTimeOptimization, error, &workerPool);
}

std::unique_ptr<ProjectOopObjectBundle> ProjectOopObjectGenerator::generate(
    const frontend::ProjectNameLookup& nameLookup, const frontend::ProjectMemberModel& memberModel,
    const frontend::ProjectOopMirModel& mirModel, const source::SourceManager& sourceManager,
    DebugInformationKind debugInformation, LlvmOptimizationLevel optimizationLevel, std::size_t workerCount,
    std::span<const DebugPrefixMap> debugPrefixMaps, LinkTimeOptimizationMode linkTimeOptimization, std::string& error,
    driver::CompilationWorkerPool* workerPool) const
{
    error.clear();
    if (addressSanitizer_ && linkTimeOptimization != LinkTimeOptimizationMode::None)
    {
        error = "AddressSanitizer does not yet support link-time optimization";
        return nullptr;
    }
    workerCount = std::max<std::size_t>(1, workerCount);
    // NSC305-L06D. At O0, using the requested worker count as the code-unit count
    // over-partitions cold builds: beyond eight units the duplicated LLVM setup,
    // emission, verification and cache publication exceed the scheduling gain.
    // Keep the requested worker pool, but cap only the number of O0 partitions.
    constexpr std::size_t maxColdO0CodeUnits = 8;
    // EN: The partition no longer depends on the worker count: O0 always asks for the eight units
    //     above and O1-O3 for sixteen, and the pool runs them with whatever workers it has. The
    //     same sources therefore produce the same objects, PDB and object-cache keys with any -j
    //     and on any machine; before, -j 4 and -j 16 split the program differently and missed
    //     each other's cache. ProjectOopCodePartition still caps the count at the candidates.
    // ES: La particion ya no depende del numero de workers: O0 siempre pide las ocho unidades de
    //     arriba y O1-O3 dieciseis, y el pool las ejecuta con los workers que tenga. Las mismas
    //     fuentes dan entonces los mismos objetos, el mismo PDB y las mismas llaves de cache con
    //     cualquier -j y en cualquier maquina; antes -j 4 y -j 16 partian distinto el programa y
    //     no aprovechaban la cache del otro. ProjectOopCodePartition sigue acotando por candidatas.
    constexpr std::size_t stableOptimizedCodeUnits = 16;
    const std::size_t partitionCount =
        optimizationLevel == LlvmOptimizationLevel::O0 ? maxColdO0CodeUnits : stableOptimizedCodeUnits;
    // Sanitized or Genei-instrumented objects must never be read from or stored in the ordinary object cache.
    const CompilationArtifactCache* const cache =
        (addressSanitizer_ || genei_) ? nullptr : activeCompilationArtifactCache();
    ColdLlvmPreambleTelemetry preambleTelemetry;
    const PhaseClock reachabilityClock;
    const ProjectOopFunctionReachabilityAnalysis functionAnalysis(mirModel, pruneFromEntryRoots_,
                                                                  pruneEntryPointMangledName_);
    preambleTelemetry.reachabilityMicros = reachabilityClock.elapsedMicros();
    const std::span<const std::uint8_t> reachableDefinitions = functionAnalysis.reachableDefinitions();

    ProjectOopCodePartition partition;
    // Keep the experiment out of both object and complete-build caches.
    const auto experiment =
        !addressSanitizer_ && (!cache || !cache->enabled()) && linkTimeOptimization == LinkTimeOptimizationMode::None
            ? partitionExperiment()
            : PartitionExperiment::Off;
    const auto policy = experiment == PartitionExperiment::Balanced
                            ? ProjectOopCodePartitionPolicy::Balanced
                            : ProjectOopCodePartitionPolicy::DeterministicIncremental;
    if (!buildObjectPartition(nameLookup, mirModel, policy, partitionCount, reachableDefinitions, partition,
                              preambleTelemetry, error))
    {
        return nullptr;
    }
    const PhaseClock coordinatorClosureClock;
    const std::vector<std::size_t> coordinatorFunctionDeclarations = functionAnalysis.coordinatorFunctionDeclarations();
    preambleTelemetry.coordinatorClosureMicros = coordinatorClosureClock.elapsedMicros();
    // LLVM can only inline a call while caller and callee coexist in the same module. Until
    // code-unit summary import is available, splitting a full-debug optimized build silently
    // removes its CodeView/PDB inline scopes. For InliningPolicy::Required (forceinline), T12-06
    // transports transportable bodies as available_externally into consumer partitions so builds
    // remain partitioned unless an untransportable Required body forces monolithic mode.
    const bool requiresWholeModuleDebugInlining =
        debugInformation == DebugInformationKind::Full && optimizationLevel != LlvmOptimizationLevel::O0 &&
        (experiment == PartitionExperiment::Off || !completeDebugImports(partition, mirModel));
    const bool anyRequiredInlining = requiresWholeModuleInlining(mirModel, reachableDefinitions);
    const bool requiresWholeModuleRequiredInlining = partition.hasUntransportableRequiredInlining();
    // Full LTO deliberately keeps the complete program in one LLVM module. This makes
    // inter-unit inlining, global DCE and constant propagation happen before native object
    // emission instead of asking the PE linker to recover information already discarded.
    // EN: A single worker runs the same partitions one after another instead of switching to a
    //     monolithic module, so -j 1 emits exactly the objects of any other -j.
    // ES: Un solo worker ejecuta las mismas particiones una tras otra en vez de pasar a un modulo
    //     monolitico, asi que -j 1 emite exactamente los objetos de cualquier otro -j.
    const bool usePartitions = linkTimeOptimization != LinkTimeOptimizationMode::Full && partition.units().size() > 1 &&
                               !requiresWholeModuleDebugInlining && !requiresWholeModuleRequiredInlining;
    const std::size_t moduleCount = usePartitions ? partition.units().size() + 1 : 1;
    const bool parallelOptimization = usePartitions && optimizationLevel != LlvmOptimizationLevel::O0;
    const std::optional<std::filesystem::path> temporaryDirectory = createTemporaryDirectory(error);
    if (!temporaryDirectory.has_value())
    {
        return nullptr;
    }
    auto result = std::unique_ptr<ProjectOopObjectBundle>(new ProjectOopObjectBundle(*temporaryDirectory));
    result->codeUnitCount_ = usePartitions ? partition.units().size() : 1;
    result->usedParallelOptimization_ = parallelOptimization;
    result->objectFiles_.reserve(moduleCount);
    for (std::size_t ordinal = 0; ordinal < moduleCount; ++ordinal)
    {
        result->objectFiles_.push_back(*temporaryDirectory / ("program-" + std::to_string(ordinal) + ".obj"));
    }

    // EN: Partitions always run on a pool; a caller without one gets a pool of its worker count.
    // ES: Las particiones siempre corren en un pool; quien no trae uno recibe uno de sus workers.
    std::optional<driver::CompilationWorkerPool> ownedWorkerPool;
    if (usePartitions && workerPool == nullptr)
    {
        ownedWorkerPool.emplace(workerCount);
        workerPool = &*ownedWorkerPool;
    }
    if (!generateCodeUnits(nameLookup, memberModel, mirModel, sourceManager, debugInformation, optimizationLevel,
                           workerCount, debugPrefixMaps, linkTimeOptimization, cache, functionAnalysis,
                           reachableDefinitions, coordinatorFunctionDeclarations, partition, anyRequiredInlining,
                           usePartitions, *result, preambleTelemetry, error, workerPool))
    {
        return nullptr;
    }
    return result;
}
} // namespace nativesharp::llvm_backend
