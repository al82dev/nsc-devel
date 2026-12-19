#include "Internal/DriverInternal.h"
#include "Internal/ProjectCommandSupport.h"
#include "ThinLtoLibraryLinking.h"
#include "../LLVM/Internal/CppTlsDllAlias.h"

#include "nativesharp/Linker/ExternalImportValidation.h"
#include "nativesharp/Linker/LldLinker.h"
#include "nativesharp/Interop/CppBinaryDependencies.h"
#include "nativesharp/Basic/ArtifactTransaction.h"
#include "nativesharp/Basic/Sha256.h"
#include "../Basic/PhaseCounters.h"
#include "nativesharp/Basic/DiagnosticTrace.h"
#include <map>
#include <cstdint>
#include <functional>
#include <mutex>
#include <span>
#include <unordered_map>
#include <unordered_set>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <iterator>
#include <set>
#ifdef NSC_ENABLE_CPP_INTEROP
#include "nativesharp/Basic/Version.h"
#include "nativesharp/Driver/CompilationWorkerPool.h"
#include "nativesharp/Frontend/ProjectConstructionModel.h"
#include "nativesharp/Frontend/ProjectNamespaceFunctionModel.h"
#include "nativesharp/Frontend/PrecompiledSyntaxModule.h"
#include "nativesharp/Interop/CppCachedSessionFactory.h"
#include "nativesharp/Interop/CppClangSessionFactory.h"
#include "nativesharp/Interop/CppHeaderCacheKey.h"
#include "nativesharp/Interop/CppInteropProjectCache.h"
#include "nativesharp/Interop/CppProjectSessions.h"
#include "nativesharp/Interop/CppSemanticInventory.h"
#include "nativesharp/Interop/CppSemanticFunction.h"
#include "nativesharp/Interop/CppMemberThunk.h"
#include "nativesharp/LLVM/CppLifetimeObjectEmitter.h"
#include "../Interop/Internal/CppCRecordMetadataCodec.h"
#endif
// EN: T08-D19 template dependencies are NativeSharp surface, needed with or without C/C++ interoperability.
// ES: Las dependencias de plantilla de T08-D19 son superficie NativeSharp, necesarias con o sin interop C/C++.
#include "../Interop/Internal/TemplateDependencyMembers.h"
#if defined(_WIN32)
#include "ProductContractLock.h"
#include "nativesharp/Frontend/ClassImplicitLifecycleProof.h"
#include "nativesharp/Frontend/ClassReceiverContractManifest.h"
#include <algorithm>
#include <fstream>
#endif

namespace nativesharp::driver
{
// Direct linked products have no project-command selection; inspect static inputs before caching.
static std::string selectDirectLinkedProductLinker(const compilation::CompilationInputManifest& manifest,
                                                   std::string_view requested,
                                                   const std::vector<std::filesystem::path>& extraLinkLibraries)
{
    if (!requested.empty())
    {
        return std::string(requested);
    }
    // EN: T15. NSLink does not link the MSVC C runtime (its COMDAT rules reject libucrt), so a product started
    //     through it is linked with lld-link unless a linker is requested on the command line.
    // ES: T15. NSLink no enlaza el runtime de C de MSVC (sus reglas COMDAT rechazan libucrt), asi que un producto
    //     que arranca por el se enlaza con lld-link salvo que la linea de ordenes pida un enlazador.
    // AB0 I2 (T129): unless the linker NSC_LINKER names declares `crt-startup` (`--nsc-capabilities`); then the
    //     configured linker links it, as any other product.
    if (activeExecutionScope != nullptr && activeExecutionScope->crtStartup &&
        !linker::LldLinker::configuredLinkerDeclares("crt-startup"))
    {
        return "LLD";
    }
    if (environmentValue("NSC_LINKER"))
    {
        return std::string(requested);
    }
    std::set<std::filesystem::path> inspected;
    const auto requiresLld = [&](const std::filesystem::path& path)
    {
        if (path.empty() || !inspected.insert(path).second)
        {
            return false;
        }
        bool required = false;
        std::string inspectionError;
        if (!llvm_backend::ProjectOopObjectGenerator::requiresLldForStaticInput(path, required, inspectionError))
        {
            return true;
        }
        return required;
    };
    for (const auto& project : manifest.projectGraph().projects())
    {
        for (const auto& reference : project.cppLibraryReferences())
        {
            if (reference.runtimePath.empty() && requiresLld(reference.libraryPath))
            {
                return "LLD";
            }
        }
        for (const auto& reference : project.libraryReferences())
        {
            if ((reference.runtimePath.empty() && requiresLld(reference.libraryPath)) ||
                precompiledReferenceRequiresLld(reference, manifest.loadOptions()))
            {
                return "LLD";
            }
        }
    }
    for (const auto& library : extraLinkLibraries)
    {
        if (requiresLld(library))
        {
            return "LLD";
        }
    }
    return {};
}

// One inventory per generated bundle. After generation the three emission
// phases can only append fresh paths in its private temporary directory.
struct BundleUndefinedSymbols
{
    std::size_t inspected = 0;
    std::unordered_set<std::string> names;
};

#ifdef NSC_ENABLE_CPP_INTEROP
static bool collectBundleUndefinedSymbols(const llvm_backend::ProjectOopObjectBundle& bundle,
                                          BundleUndefinedSymbols& inventory, std::string& error)
{
    std::vector<std::string> raw;
    std::string inspectionError;
    const auto files = bundle.objectFiles();
    for (const auto& object : files.subspan(inventory.inspected))
    {
        if (!llvm_backend::ProjectOopObjectGenerator::collectUndefinedSymbols(object, raw, inspectionError))
        {
            error = "failed to inspect undefined symbols in '" + object.string() + "'";
            if (!inspectionError.empty())
            {
                error += ": " + inspectionError;
            }
            return false;
        }
    }
    if (inventory.inspected == 0)
    {
        inventory.names.reserve(raw.size());
    }
    for (auto& symbol : raw)
    {
        inventory.names.insert(std::move(symbol));
    }
    inventory.inspected = files.size();
    return true;
}

static std::string_view cppDebugInfoCacheTag(interop::CppDebugInformation info) noexcept
{
    switch (info)
    {
    case interop::CppDebugInformation::None:
        return "none";
    case interop::CppDebugInformation::LineTables:
        return "line-tables";
    case interop::CppDebugInformation::Full:
        return "full";
    }
    return "none";
}

static void appendHashU64(std::vector<std::uint8_t>& out, std::uint64_t value)
{
    for (unsigned i = 0; i < 8; ++i)
    {
        out.push_back(static_cast<std::uint8_t>((value >> (i * 8)) & 0xFFU));
    }
}

static void appendHashStr(std::vector<std::uint8_t>& out, std::string_view value)
{
    appendHashU64(out, value.size());
    out.insert(out.end(), value.begin(), value.end());
}

static std::optional<interop::CppInteropLibraryIdentity> emissionIdentity(const interop::CppInteropSession& session,
                                                                          std::string& context)
{
    auto identity = session.cacheIdentity();
    if (!identity || identity->libraryKey.empty() || identity->optionsHash.empty() || identity->headersHash.empty() ||
        identity->abi.empty() || identity->compilerRelease.empty() || identity->clangVersion.empty())
    {
        return std::nullopt;
    }
    const auto preprocessing = session.preprocessingFingerprint();
    if (!preprocessing)
    {
        return std::nullopt;
    }
    context = "v2:" + basic::sha256Hex(*preprocessing) + ":" + session.activeSpecializationDigest() + ":";
    return identity;
}

static std::string hashStringListRequest(std::string_view tag, std::span<const std::string> items, bool flag = false)
{
    // Preserve the exact ordered request passed to Clang, including non-thunk
    // symbols that can affect selection of internal globals.
    std::vector<std::uint8_t> bytes;
    bytes.reserve(64 + items.size() * 24);
    appendHashStr(bytes, tag);
    appendHashU64(bytes, flag ? 1ULL : 0ULL);
    appendHashU64(bytes, items.size());
    for (const auto& item : items)
    {
        appendHashStr(bytes, item);
    }
    return basic::sha256Hex(basic::sha256(bytes));
}

static std::string hashCStaticInlineRequest(std::span<const interop::CppCInlineIRExport> exports,
                                            std::span<const interop::CppCInlineIRExport> globals)
{
    std::vector<std::pair<std::string_view, std::string_view>> sortedExports;
    sortedExports.reserve(exports.size());
    for (const auto& e : exports)
    {
        sortedExports.emplace_back(e.name, e.symbol);
    }
    std::sort(sortedExports.begin(), sortedExports.end());
    std::vector<std::pair<std::string_view, std::string_view>> sortedGlobals;
    sortedGlobals.reserve(globals.size());
    for (const auto& g : globals)
    {
        sortedGlobals.emplace_back(g.name, g.symbol);
    }
    std::sort(sortedGlobals.begin(), sortedGlobals.end());
    std::vector<std::uint8_t> bytes;
    bytes.reserve(64 + (sortedExports.size() + sortedGlobals.size()) * 32);
    appendHashStr(bytes, "c-static-inline");
    appendHashU64(bytes, sortedExports.size());
    for (const auto& [name, symbol] : sortedExports)
    {
        appendHashStr(bytes, name);
        appendHashStr(bytes, symbol);
    }
    appendHashU64(bytes, sortedGlobals.size());
    for (const auto& [name, symbol] : sortedGlobals)
    {
        appendHashStr(bytes, name);
        appendHashStr(bytes, symbol);
    }
    return basic::sha256Hex(basic::sha256(bytes));
}

static std::string
hashInterfaceAdapterBatchRequest(std::span<const interop::CppInteropSession::CppInterfaceAdapterRequest> batch)
{
    std::vector<std::uint8_t> bytes;
    bytes.reserve(128 + batch.size() * 96);
    appendHashStr(bytes, "cpp-interface-adapter");
    appendHashU64(bytes, batch.size());
    for (const auto& req : batch)
    {
        appendHashStr(bytes, req.interfaceUsr);
        appendHashStr(bytes, req.adapterName);
        appendHashU64(bytes, req.storageOffset);
        appendHashU64(bytes, req.methods.size());
        for (const auto& [mName, mSym] : req.methods)
        {
            appendHashStr(bytes, mName);
            appendHashStr(bytes, mSym);
        }
        appendHashU64(bytes, req.methodParameterSpellings.size());
        for (const auto& params : req.methodParameterSpellings)
        {
            appendHashU64(bytes, params.size());
            for (const auto& p : params)
            {
                appendHashStr(bytes, p);
            }
        }
    }
    return basic::sha256Hex(basic::sha256(bytes));
}

static std::string hashImplicitLifetimeRequest(std::span<const interop::CppImplicitLifetimeEmissionRequest> requests)
{
    std::vector<std::uint8_t> bytes;
    bytes.reserve(64 + requests.size() * 40);
    appendHashStr(bytes, "cpp-implicit-lifetime");
    appendHashU64(bytes, requests.size());
    for (const auto& req : requests)
    {
        appendHashStr(bytes, req.qualifiedType);
        appendHashStr(bytes, req.abiSymbol);
        appendHashU64(bytes, static_cast<std::uint64_t>(req.kind));
    }
    return basic::sha256Hex(basic::sha256(bytes));
}

static bool appendCachedObjectsToBundle(llvm_backend::ProjectOopObjectBundle& bundle,
                                        const std::vector<std::vector<std::uint8_t>>& objectBytes,
                                        std::size_t* streamedCount, std::string& error)
{
    for (const auto& bytes : objectBytes)
    {
        const bool ok = bundle.appendGeneratedObject(
            [&](const std::filesystem::path& path, std::string& emitError)
            {
                if (streamedCount)
                {
                    ++(*streamedCount);
                }
                return interop::CppInteropProjectCache::writeFileBytes(path, bytes, emitError);
            },
            error);
        if (!ok)
        {
            return false;
        }
    }
    return true;
}
#endif

// EN: Item 6.1. Each C reference with Implementation="MACRO" contributes the object of its whole translation unit,
//     compiled once with MACRO defined: the definitions of a single-file library.
// ES: Item 6.1. Cada referencia C con Implementation="MACRO" aporta el objeto de toda su unidad, compilada una vez
//     con MACRO definida: las definiciones de una biblioteca de un archivo.
static bool appendCImplementationObjects(frontend::ProjectCompilation& compilation,
                                         llvm_backend::ProjectOopObjectBundle& bundle,
                                         llvm_backend::LlvmOptimizationLevel level, std::string& error,
                                         BundleUndefinedSymbols& symbols, bool referencedOnly)
{
#ifdef NSC_ENABLE_CPP_INTEROP
    std::vector<const interop::CppInteropSession*> sessions;
    if (compilation.projectGraph())
    {
        for (const auto& project : compilation.projectGraph()->projects())
        {
            const auto& references = project.cppLibraryReferences();
            for (const auto& group : compilation.cppProjectSessions())
            {
                if (group.projectFile != project.projectFile())
                {
                    continue;
                }
                for (std::size_t index = 0; index < references.size() && index < group.sessions.size(); ++index)
                {
                    if (!references[index].implementationMacro.empty() && group.sessions[index])
                    {
                        sessions.push_back(group.sessions[index].get());
                    }
                }
            }
        }
    }
    if (sessions.empty())
    {
        error.clear();
        return true;
    }
    if (referencedOnly)
    {
        const auto& undefined = symbols.names;
        if (!collectBundleUndefinedSymbols(bundle, symbols, error))
        {
            return false;
        }
        std::erase_if(sessions,
                      [&](const interop::CppInteropSession* session)
                      {
                          const auto functions = session->freeFunctionsSnapshotShared();
                          const auto globals = session->globalsSnapshot();
                          if (!functions || !globals)
                          {
                              return false;
                          }
                          for (const auto& fn : *functions)
                          {
                              if (undefined.contains(fn.name) ||
                                  (fn.externalSymbol && undefined.contains(*fn.externalSymbol)))
                              {
                                  return false;
                              }
                          }
                          for (const auto& global : *globals)
                          {
                              if (undefined.contains(global.name) ||
                                  (global.externalSymbol && undefined.contains(*global.externalSymbol)))
                              {
                                  return false;
                              }
                          }
                          return true;
                      });
        if (sessions.empty())
        {
            error.clear();
            return true;
        }
    }
    const std::string_view optTag = llvm_backend::llvmOptimizationLevelName(level);
    return bundle.appendGeneratedObjects(
        sessions.size(),
        [&](std::span<const std::filesystem::path> paths, std::string& emitError)
        {
            for (std::size_t i = 0; i < sessions.size(); ++i)
            {
                const auto cacheId = sessions[i]->cacheIdentity();
                std::string specHash;
                if (cacheId)
                {
                    specHash = interop::CppInteropProjectCache::computeSpecializationHash(*sessions[i],
                                                                                          "c-implementation", "tu");
                    if (auto hit = interop::CppInteropProjectCache::lookupObjects(*cacheId, "c-implementation",
                                                                                  specHash, optTag, "none");
                        hit && hit->objectBytes.size() == 1U)
                    {
                        if (!interop::CppInteropProjectCache::writeFileBytes(paths[i], hit->objectBytes[0], emitError))
                        {
                            return false;
                        }
                        continue;
                    }
                }
                const auto ir = sessions[i]->emitCTranslationUnitIR();
                if (!ir)
                {
                    emitError = "cannot compile the C implementation unit of a single-file library through Clang";
                    return false;
                }
                if (!llvm_backend::emitCppInlineObject(*ir, level, paths[i], emitError))
                {
                    return false;
                }
                if (cacheId)
                {
                    std::vector<std::uint8_t> bytes;
                    std::string cacheErr;
                    if (interop::CppInteropProjectCache::readFileBytes(paths[i], bytes, cacheErr))
                    {
                        std::vector<std::vector<std::uint8_t>> objs;
                        objs.push_back(std::move(bytes));
                        (void)interop::CppInteropProjectCache::storeObjects(
                            *cacheId, "c-implementation", specHash, optTag, "none", {}, std::move(objs), cacheErr);
                    }
                }
            }
            return true;
        },
        error);
#else
    (void)compilation;
    (void)bundle;
    (void)level;
    (void)symbols;
    (void)referencedOnly;
    error.clear();
    return true;
#endif
}

static bool appendCStaticInlineObjects(frontend::ProjectCompilation& compilation,
                                       llvm_backend::ProjectOopObjectBundle& bundle,
                                       llvm_backend::LlvmOptimizationLevel level, std::string& error,
                                       BundleUndefinedSymbols& symbols, bool referencedOnly)
{
#ifdef NSC_ENABLE_CPP_INTEROP
    if (compilation.cppProjectSessions().empty())
    {
        error.clear();
        return true;
    }
    if (!compilation.projectGraph() || !compilation.namespaceFunctionModel())
    {
        error = "C inline emission requires completed project models";
        return false;
    }
    const auto& undefined = symbols.names;
    if (referencedOnly && !collectBundleUndefinedSymbols(bundle, symbols, error))
    {
        return false;
    }
    auto inventory =
        interop::collectCppSemanticFunctions(*compilation.projectGraph(), compilation.cppProjectSessions());
    if (const auto* failure = std::get_if<interop::CppSemanticInventoryFailure>(&inventory))
    {
        error = "C inline inventory failed: " + failure->message;
        return false;
    }

    struct Group
    {
        const interop::CppInteropSession* session;
        std::vector<interop::CppCInlineIRExport> exports;
        std::vector<interop::CppCInlineIRExport> globals;
    };

    std::vector<Group> groups;
    std::unordered_map<const interop::CppInteropSession*, std::size_t> groupIndexes;
    using Names = std::unordered_map<std::size_t, std::unordered_set<std::string_view>>;
    std::optional<Names> functionsByProject, globalsByProject, demandsByProject;
    const auto demanded = [&](std::size_t ordinal, std::string_view name)
    {
        if (!demandsByProject)
        {
            demandsByProject.emplace();
            for (const auto& request : compilation.cppTemplateDemands())
            {
                const auto& demand = request.demand;
                if (std::find(demand.lookupNamespaces.begin(), demand.lookupNamespaces.end(), "") ==
                    demand.lookupNamespaces.end())
                {
                    continue;
                }
                for (const auto project : demand.visibleProjects)
                {
                    (*demandsByProject)[project].insert(demand.lookupName);
                }
            }
        }
        const auto it = demandsByProject->find(ordinal);
        return it != demandsByProject->end() && it->second.contains(name);
    };
    using SessionKey = std::pair<std::filesystem::path, std::size_t>;
    std::map<SessionKey, const interop::CppInteropSession*> sessions;
    const auto groupFor = [&](const auto& entry) -> Group*
    {
        if (sessions.empty())
        {
            for (const auto& project : compilation.cppProjectSessions())
            {
                for (std::size_t i = 0; i < project.sessions.size(); ++i)
                {
                    sessions.try_emplace(SessionKey{project.projectFile, i}, project.sessions[i].get());
                }
            }
        }
        const auto session = sessions.find({entry.projectFile, entry.referenceIndex});
        if (session == sessions.end() || !session->second)
        {
            return nullptr;
        }
        const auto [it, added] = groupIndexes.try_emplace(session->second, groups.size());
        if (added)
        {
            groups.push_back({session->second, {}, {}});
        }
        return &groups[it->second];
    };
    // T19-039: the symbols of the C complex functions that MIR calls. / Los simbolos de las funciones C complejas
    //     que llama MIR.
    std::optional<std::set<std::string>> calledComplexSymbols;
    for (const auto& entry : std::get<std::vector<interop::CppSemanticInventoryEntry>>(inventory))
    {
        if (!entry.declaration.isCStaticInlineDefinition || !entry.declaration.externalSymbol)
        {
            continue;
        }
        if (referencedOnly && !undefined.contains(*entry.declaration.externalSymbol))
        {
            continue;
        }
        // EN: T19-039. A C operator or conversion of a `_Complex` carrier is imported whenever an expression could
        //     use it, so it is emitted only when the program calls it: the multiplication and division need
        //     compiler-rt, which a program without complex arithmetic does not link.
        // ES: T19-039. Un operador o conversion C de un portador `_Complex` se importa siempre que una expresion
        //     podria usarlo, asi que se emite solo si el programa lo llama: la multiplicacion y la division necesitan
        //     compiler-rt, que un programa sin aritmetica compleja no enlaza.
        if (entry.declaration.cMacroWrapper.starts_with("__nsc_complex_"))
        {
            if (!calledComplexSymbols)
            {
                calledComplexSymbols.emplace();
                const auto* mir = compilation.oopMirModel();
                const auto functions = compilation.namespaceFunctionModel()->functions();
                std::vector<const frontend::ProjectOopMirNode*> pending;
                if (mir)
                {
                    for (const auto& function : mir->functions())
                    {
                        if (function.body)
                        {
                            pending.push_back(function.body.get());
                        }
                    }
                }
                while (!pending.empty())
                {
                    const auto* node = pending.back();
                    pending.pop_back();
                    if (node->namespaceFunctionOrdinal && *node->namespaceFunctionOrdinal < functions.size())
                    {
                        calledComplexSymbols->insert(functions[*node->namespaceFunctionOrdinal].mangledName);
                    }
                    for (const auto& child : node->children)
                    {
                        if (child)
                        {
                            pending.push_back(child.get());
                        }
                    }
                }
            }
            if (!calledComplexSymbols->contains(*entry.declaration.externalSymbol))
            {
                continue;
            }
        }
        if (!functionsByProject)
        {
            functionsByProject.emplace();
            for (const auto& item : compilation.namespaceFunctionModel()->functions())
            {
                (*functionsByProject)[item.projectOrdinal].insert(item.mangledName);
            }
        }
        const auto match = functionsByProject->find(entry.projectOrdinal);
        if ((match == functionsByProject->end() || !match->second.contains(*entry.declaration.externalSymbol)) &&
            !demanded(entry.projectOrdinal, entry.declaration.name))
        {
            continue;
        }
        auto* found = groupFor(entry);
        if (!found)
        {
            error = "C inline function has no matching Clang session";
            return false;
        }
        // T19-003: a macro wrapper is found by its own C name. / Un envoltorio de macro se busca por su nombre C.
        found->exports.push_back(
            {entry.declaration.cMacroWrapper.empty() ? entry.declaration.name : entry.declaration.cMacroWrapper,
             *entry.declaration.externalSymbol});
    }
    auto globalInventory =
        interop::collectCppSemanticGlobals(*compilation.projectGraph(), compilation.cppProjectSessions());
    if (const auto* failure = std::get_if<interop::CppSemanticInventoryFailure>(&globalInventory))
    {
        error = "C internal global inventory failed: " + failure->message;
        return false;
    }
    for (const auto& entry : std::get<std::vector<interop::CppSemanticGlobalEntry>>(globalInventory))
    {
        if (!entry.cLanguage || entry.declaration.externalLinkage)
        {
            continue;
        }
        const auto symbol =
            interop::cppCInlineLinkSymbol(entry.projectFile, entry.referenceIndex, "global:" + entry.declaration.name);
        if (referencedOnly && !undefined.contains(symbol))
        {
            continue;
        }
        if (!globalsByProject)
        {
            globalsByProject.emplace();
            for (const auto& item : compilation.namespaceFunctionModel()->states())
            {
                if (item.isCppExternal)
                {
                    (*globalsByProject)[item.projectOrdinal].insert(item.storageName);
                }
            }
        }
        const auto match = globalsByProject->find(entry.projectOrdinal);
        if ((match == globalsByProject->end() || !match->second.contains(symbol)) &&
            !demanded(entry.projectOrdinal, entry.declaration.name))
        {
            continue;
        }
        // EN: Item 5.4. A constant macro (`#define ANSWER 42`) is a value with no storage: a precompiled template that
        //     names it asks for nothing to emit. Only value storage and accessors have a C definition.
        // ES: Item 5.4. Una macro constante es un valor sin almacenamiento: una plantilla precompilada que la nombra no
        //     pide nada que emitir. Solo el almacenamiento de valores y las accesoras tienen definicion C.
        if (entry.declaration.macro && entry.declaration.cMacroStorage.empty() &&
            entry.declaration.cMacroAccessor.empty())
        {
            continue;
        }
        auto* found = groupFor(entry);
        if (!found)
        {
            error = "C internal global has no matching Clang session";
            return false;
        }
        // EN: T19-041. A macro that is not a constant exports its accessor function under the global's symbol.
        // ES: T19-041. Una macro no constante exporta su funcion accesora con el simbolo de la global.
        if (!entry.declaration.cMacroAccessor.empty())
        {
            found->exports.push_back({entry.declaration.cMacroAccessor, symbol});
            continue;
        }
        // T19-003: a macro value is found by its own C name. / El valor de una macro se busca por su nombre C.
        found->globals.push_back(
            {entry.declaration.cMacroStorage.empty() ? entry.declaration.name : entry.declaration.cMacroStorage,
             symbol});
    }
    if (groups.empty())
    {
        error.clear();
        return true;
    }
    const std::string_view optTag = llvm_backend::llvmOptimizationLevelName(level);
    return bundle.appendGeneratedObjects(
        groups.size(),
        [&](std::span<const std::filesystem::path> paths, std::string& emitError)
        {
            for (std::size_t i = 0; i < groups.size(); ++i)
            {
                const auto cacheId = groups[i].session->cacheIdentity();
                std::string specHash;
                if (cacheId)
                {
                    const auto reqDigest = hashCStaticInlineRequest(groups[i].exports, groups[i].globals);
                    specHash = interop::CppInteropProjectCache::computeSpecializationHash(*groups[i].session,
                                                                                          "c-static-inline", reqDigest);
                    if (auto hit = interop::CppInteropProjectCache::lookupObjects(*cacheId, "c-static-inline", specHash,
                                                                                  optTag, "none");
                        hit && hit->objectBytes.size() == 1U)
                    {
                        if (!interop::CppInteropProjectCache::writeFileBytes(paths[i], hit->objectBytes[0], emitError))
                        {
                            return false;
                        }
                        continue;
                    }
                }
                if (!llvm_backend::emitCStaticInlineObject(*groups[i].session, groups[i].exports, groups[i].globals,
                                                           level, paths[i], emitError))
                {
                    return false;
                }
                if (cacheId)
                {
                    std::vector<std::uint8_t> bytes;
                    std::string cacheErr;
                    if (interop::CppInteropProjectCache::readFileBytes(paths[i], bytes, cacheErr))
                    {
                        std::vector<std::vector<std::uint8_t>> objs;
                        objs.push_back(std::move(bytes));
                        (void)interop::CppInteropProjectCache::storeObjects(
                            *cacheId, "c-static-inline", specHash, optTag, "none", {}, std::move(objs), cacheErr);
                    }
                }
            }
            return true;
        },
        error);
#else
    (void)compilation;
    (void)bundle;
    (void)level;
    (void)symbols;
    (void)referencedOnly;
    error.clear();
    return true;
#endif
}

// EN: T10-012. Every C++ symbol the program imports is offered to the Clang sessions of the project; a
//     session emits the ones it defines inline (functions and inline variables), which a library need
//     not export. A symbol is emitted once, by the first session that defines it.
// ES: T10-012. Cada simbolo C++ que importa el programa se ofrece a las sesiones Clang del proyecto; una
//     sesion emite los que define inline (funciones y variables inline), que una biblioteca no tiene
//     por que exportar. Cada simbolo se emite una vez, en la primera sesion que lo define.
#ifdef NSC_ENABLE_CPP_INTEROP
// EN: AB0 T202. Counts a session asked again, in this process, for exactly the symbols it was already asked for
//     (`kind` inline or thunk), which emits the same module a second time. Only counted: reusing the earlier
//     object would need the bundle that holds it and a session generation key that the CppInteropSession
//     interface does not expose (bounded option; the reuse is written down in AB0-results.md).
// ES: AB0 T202. Cuenta una sesion a la que se le piden otra vez exactamente los mismos simbolos.
static void noteRepeatedInlineRequest(const interop::CppInteropSession& session, std::string_view kind,
                                      const std::vector<std::string>& symbols)
{
    if (symbols.empty())
    {
        return;
    }
    std::string key = std::to_string(reinterpret_cast<std::uintptr_t>(&session));
    key += '|';
    key += kind;
    for (const auto& symbol : symbols)
    {
        key += '|';
        key += symbol;
    }
    static std::mutex mutex;
    static std::unordered_set<std::string> seen;
    const std::string digest = basic::sha256Hex(
        basic::sha256(std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(key.data()), key.size())));
    std::lock_guard lock(mutex);
    if (!seen.insert(digest).second)
    {
        basic::PhaseCounters::add("cpp.inline-objects.repeat-request");
    }
}
#endif

static bool appendCppInlineObjects(frontend::ProjectCompilation& compilation, const frontend::ProjectOopMirModel& mir,
                                   llvm_backend::ProjectOopObjectBundle& bundle,
                                   llvm_backend::LlvmOptimizationLevel level,
                                   llvm_backend::DebugInformationKind debugInformation,
                                   const std::unordered_set<std::string>& alreadyEmittedSymbols, std::string& error,
                                   BundleUndefinedSymbols& symbols, bool referencedOnly)
{
#ifdef NSC_ENABLE_CPP_INTEROP
    error.clear();
    if (compilation.cppProjectSessions().empty())
    {
        return true;
    }
    std::vector<std::string> remaining;
    std::set<std::string> called;
    // AB0 T198: the MIR walk and the list of requested definitions, until now outside every subphase.
    measureDriverPhase("codegen.cpp-inline-symbols",
                       [&]
                       {
                           // EN: X2-05. A by-value adapter is generated only when a call reaches it: a call whose
                           // by-value records are all
                           //     prvalues calls the original function instead, and an unused adapter of several
                           //     non-trivial records would still bring Clang's EH cleanup (`__CxxFrameHandler3`) into a
                           //     link without the CRT.
                           // ES: X2-05. Un adaptador por valor se genera solo si una llamada lo alcanza: una llamada
                           // cuyos records por valor
                           //     son todos prvalues llama a la funcion original, y un adaptador sin uso de varios
                           //     records no triviales traeria igual la limpieza EH de Clang a un enlace sin CRT.
                           {
                               std::vector<const frontend::ProjectOopMirNode*> pending;
                               for (const auto& function : mir.functions())
                               {
                                   pending.push_back(function.body.get());
                                   for (const auto& cleanup : function.cleanupRegions)
                                   {
                                       pending.push_back(cleanup.action);
                                   }
                                   for (const auto& exit : function.exceptionFlow.nonlocalExits)
                                   {
                                       pending.push_back(exit.node);
                                   }
                               }
                               for (const auto& initializer : mir.fieldInitializers())
                               {
                                   pending.push_back(initializer.value.get());
                               }
                               while (!pending.empty())
                               {
                                   const auto* node = pending.back();
                                   pending.pop_back();
                                   if (node == nullptr)
                                   {
                                       continue;
                                   }
                                   if (!node->calleeName.empty())
                                   {
                                       called.insert(node->calleeName);
                                   }
                                   for (const auto* name :
                                        {&node->secondaryCalleeName, &node->allocatorDeallocateCalleeName,
                                         &node->resultSuccessTestCalleeName, &node->resultSuccessExtractorCalleeName,
                                         &node->resultErrorExtractorCalleeName, &node->resultErrorFactoryCalleeName,
                                         &node->resultErrorConversionCalleeName})
                                   {
                                       if (!name->empty())
                                       {
                                           called.insert(*name);
                                       }
                                   }
                                   for (const auto& child : node->children)
                                   {
                                       pending.push_back(child.get());
                                   }
                               }
                           }
                           const auto* namespaceFunctions = compilation.namespaceFunctionModel();
                           for (const auto& function : mir.functions())
                           {
                               if ((!function.isImportedC && !function.isCppExternal) || function.cppDllImport ||
                                   !function.importDllName.empty())
                               {
                                   continue;
                               }
                               if (namespaceFunctions && function.namespaceFunctionOrdinal &&
                                   *function.namespaceFunctionOrdinal < namespaceFunctions->functions().size())
                               {
                                   const auto& symbol =
                                       namespaceFunctions->functions()[*function.namespaceFunctionOrdinal];
                                   if (symbol.cppClangUsr && symbol.cppClangUsr->ends_with("@nsc-byvalue") &&
                                       !called.contains(function.mangledName))
                                   {
                                       continue;
                                   }
                               }
                               const auto& symbol =
                                   function.cAbiName.empty() ? function.mangledName : function.cAbiName;
                               if (!symbol.empty())
                               {
                                   remaining.push_back(symbol);
                               }
                           }
                           if (compilation.namespaceFunctionModel())
                           {
                               for (const auto& state : compilation.namespaceFunctionModel()->states())
                               {
                                   if (state.isCppExternal && !state.storageName.empty())
                                   {
                                       remaining.push_back(state.storageName);
                                   }
                               }
                           }
                           if (compilation.memberModel())
                           {
                               for (const auto& member : compilation.memberModel()->members())
                               {
                                   if (member.isCppExternal && !member.cppExternalSymbol.empty())
                                   {
                                       remaining.push_back(member.cppExternalSymbol);
                                   }
                               }
                           }
                           // HN1: the heap adapters a lowered call names (no member names them). / Los adaptadores de
                           // heap que nombra una
                           //     llamada bajada.
                           for (const auto& name : called)
                           {
                               if (std::string_view(name).starts_with(interop::cppMemberThunkPrefix))
                               {
                                   remaining.push_back(name);
                               }
                           }
                           std::sort(remaining.begin(), remaining.end());
                           remaining.erase(std::unique(remaining.begin(), remaining.end()), remaining.end());
                           // Exclude symbols already emitted into the bundle by cpp-implicit-lifetime-objects.
                           // On cold runs, implicit-lifetime emission defines bodies in the live Clang AST, which would
                           // otherwise cause cpp-inline emission to redundantly re-emit them, whereas warm runs that
                           // hit the implicit-lifetime object cache leave those bodies un-synthesized and change
                           // remaining symbol digests for downstream sessions.
                           if (!alreadyEmittedSymbols.empty())
                           {
                               std::erase_if(remaining,
                                             [&](const std::string& symbol)
                                             {
                                                 return alreadyEmittedSymbols.contains(symbol);
                                             });
                           }
                       });
    // EN: L-020/L-026. The imported model lists every C++ function and member of the referenced headers (thousands
    //     with the standard library behind GLM or Assimp), used or not. Only a definition some generated object
    //     leaves undefined has to be emitted; asking Clang for all of them instantiates declarations no program
    //     reaches and crashed the compiler on an empty Main. When the objects cannot be inspected the complete list
    //     is kept, as before.
    // ES: L-020/L-026. El modelo importado lista cada funcion y miembro C++ de los encabezados referidos (miles con
    //     la biblioteca estandar detras de GLM o Assimp), se usen o no. Solo hay que emitir una definicion que algun
    //     objeto generado deja indefinida; pedir todas a Clang instancia declaraciones que ningun programa alcanza
    //     y hacia fallar al compilador con un Main vacio. Si los objetos no se pueden inspeccionar se conserva la
    //     lista completa, como antes.
    // EN: T10-012. Only an executable filters. A library (static or DLL) keeps the complete list: a consumer
    //     instantiates the library's precompiled templates, whose calls to these inline functions are in no object of
    //     the library, and a consumer without the header can take the definitions only from the library.
    // ES: T10-012. Solo un ejecutable filtra. Una biblioteca (estatica o DLL) conserva la lista completa: un
    //     consumidor instancia sus plantillas precompiladas, cuyas llamadas a estas funciones inline no estan en ningun
    //     objeto de la biblioteca, y un consumidor sin el encabezado solo puede tomar las definiciones de ella.
    const auto& referenced = symbols.names;
    if (referencedOnly)
    {
        // AB0 T198: inspect only objects appended since the last scan.
        const bool scanned = measureDriverPhase("codegen.cpp-inline-undefined-scan",
                                                [&]
                                                {
                                                    return collectBundleUndefinedSymbols(bundle, symbols, error);
                                                });
        if (!scanned)
        {
            return false;
        }
        std::erase_if(remaining,
                      [&](const std::string& symbol)
                      {
                          return !referenced.contains(symbol);
                      });
    }
    // AB0 T199: the definitions this phase is asked for.
    basic::PhaseCounters::add("cpp.inline-objects.symbols-requested", remaining.size());
    const interop::CppDebugInformation cppDebugInformation =
        debugInformation == llvm_backend::DebugInformationKind::Full ? interop::CppDebugInformation::Full
        : debugInformation == llvm_backend::DebugInformationKind::LineTablesOnly
            ? interop::CppDebugInformation::LineTables
            : interop::CppDebugInformation::None;
    // TR1: with NSC_TRACE_CPP_EMIT set, each Clang module is named before LLVM compiles it.
#ifdef _WIN32
    char* traceEnv = nullptr;
    std::size_t traceLength = 0;
    const bool traced = _dupenv_s(&traceEnv, &traceLength, "NSC_TRACE_CPP_EMIT") == 0 && traceEnv != nullptr &&
                        traceEnv[0] != '\0' && traceEnv[0] != '0';
    std::free(traceEnv);
#else
    const char* traceEnv = std::getenv("NSC_TRACE_CPP_EMIT");
    const bool traced = traceEnv != nullptr && traceEnv[0] != '\0' && traceEnv[0] != '0';
#endif
    const bool recordTiming = activeExecutionScope != nullptr && activeExecutionScope->reportTiming;
    std::chrono::steady_clock::duration optDuration{};
    std::size_t streamedObjectCount = 0;
    const std::string_view optTag = llvm_backend::llvmOptimizationLevelName(level);
    const std::string_view debugTag = cppDebugInfoCacheTag(cppDebugInformation);
    std::vector<std::vector<std::uint8_t>>* activeCaptureObjects = nullptr;
    const auto streamBitcodeObject = [&](std::span<const std::uint8_t> bitcode,
                                         std::span<const std::string> preservedSymbols,
                                         std::string& streamError) -> bool
    {
        const auto optStart = recordTiming ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
        const bool ok = bundle.appendGeneratedObject(
            [&](const std::filesystem::path& path, std::string& emitError)
            {
                ++streamedObjectCount;
                if (traced)
                {
                    std::fprintf(stderr, "-- NSC cpp-emit: streamed object %zu\n", streamedObjectCount);
                    std::fflush(stderr);
                }
                if (!llvm_backend::emitCppInlineBitcodeObject(bitcode, preservedSymbols, level, path, emitError))
                {
                    return false;
                }
                if (activeCaptureObjects != nullptr)
                {
                    std::vector<std::uint8_t> bytes;
                    std::string readErr;
                    if (interop::CppInteropProjectCache::readFileBytes(path, bytes, readErr))
                    {
                        activeCaptureObjects->push_back(std::move(bytes));
                    }
                }
                return true;
            },
            streamError);
        if (recordTiming)
        {
            optDuration += std::chrono::steady_clock::now() - optStart;
        }
        return ok;
    };
    const auto streamTextObject = [&](const std::string& ir, std::span<const std::string> preservedSymbols,
                                      std::string& streamError) -> bool
    {
        const auto optStart = recordTiming ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
        const bool ok = bundle.appendGeneratedObject(
            [&](const std::filesystem::path& path, std::string& emitError)
            {
                ++streamedObjectCount;
                if (traced)
                {
                    std::fprintf(stderr, "-- NSC cpp-emit: streamed object %zu\n", streamedObjectCount);
                    std::fflush(stderr);
                }
                if (!llvm_backend::emitCppInlineObject(ir, preservedSymbols, level, path, emitError))
                {
                    return false;
                }
                if (activeCaptureObjects != nullptr)
                {
                    std::vector<std::uint8_t> bytes;
                    std::string readErr;
                    if (interop::CppInteropProjectCache::readFileBytes(path, bytes, readErr))
                    {
                        activeCaptureObjects->push_back(std::move(bytes));
                    }
                }
                return true;
            },
            streamError);
        if (recordTiming)
        {
            optDuration += std::chrono::steady_clock::now() - optStart;
        }
        return ok;
    };
    // EN: NSMeta X4-06. A precompiled project's source session (opened from its .nsmeta) generates only the member
    //     adapters a call of the program reaches: a consumer of a precompiled DLL does not link the producer's C++
    //     library, so an unused adapter that calls a non-inline C++ member would stay unresolved.
    // ES: NSMeta X4-06. La sesion de fuente de un proyecto precompilado genera solo los adaptadores de miembro que
    //     alcanza una llamada: un consumidor de una DLL precompilada no enlaza la biblioteca C++ del productor.
    const auto sourceSessionSymbols = [&](const interop::CppProjectSessions& project)
    {
        if (project.projectFile.extension() != ".nsmeta")
        {
            return remaining;
        }
        std::vector<std::string> reached;
        for (const auto& symbol : remaining)
        {
            if (!std::string_view(symbol).starts_with(interop::cppMemberThunkPrefix) || called.contains(symbol))
            {
                reached.push_back(symbol);
            }
        }
        return reached;
    };
    {
        const auto started = recordTiming ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
        const auto optBefore = optDuration;
        for (const auto& project : compilation.cppProjectSessions())
        {
            for (const auto& session : project.sessions)
            {
                if (remaining.empty() || !session)
                {
                    break;
                }
                std::vector<std::string> emitted;
                const auto offered = sourceSessionSymbols(project);
                // AB0 T199: one session asked, with how many symbols, and (below) how many it emitted.
                basic::PhaseCounters::add("cpp.inline-objects.inline-sessions");
                basic::PhaseCounters::add("cpp.inline-objects.inline-symbols-offered", offered.size());
                noteRepeatedInlineRequest(*session, "inline", offered);
                std::string context;
                const auto cacheId = emissionIdentity(*session, context);
                std::string specHash;
                bool cacheHit = false;
                if (cacheId)
                {
                    const auto reqDigest = context + hashStringListRequest("cpp-inline", offered);
                    specHash =
                        interop::CppInteropProjectCache::computeSpecializationHash(*session, "cpp-inline", reqDigest);
                    if (auto hit = interop::CppInteropProjectCache::lookupObjects(*cacheId, "cpp-inline", specHash,
                                                                                  optTag, debugTag);
                        hit && (hit->emittedSymbols.empty() || !hit->objectBytes.empty()))
                    {
                        if (!appendCachedObjectsToBundle(bundle, hit->objectBytes, &streamedObjectCount, error))
                        {
                            return false;
                        }
                        emitted = std::move(hit->emittedSymbols);
                        cacheHit = true;
                    }
                }
                if (!cacheHit)
                {
                    std::vector<std::vector<std::uint8_t>> capturedObjects;
                    activeCaptureObjects = cacheId ? &capturedObjects : nullptr;
                    bool emittedOk = true;
                    if (session->supportsBitcodeEmission())
                    {
                        emittedOk = session->emitCppInlineBitcodeChunks(offered, emitted, cppDebugInformation,
                                                                        streamBitcodeObject, error);
                    }
                    else
                    {
                        auto ir = session->emitCppInlineIR(offered, emitted, cppDebugInformation);
                        if (ir && !emitted.empty() && !streamTextObject(*ir, emitted, error))
                        {
                            emittedOk = false;
                        }
                    }
                    activeCaptureObjects = nullptr;
                    if (!emittedOk)
                    {
                        return false;
                    }
                    if (cacheId && session->cppInstantiationFailures().empty())
                    {
                        std::string storeErr;
                        (void)interop::CppInteropProjectCache::storeObjects(*cacheId, "cpp-inline", specHash, optTag,
                                                                            debugTag, emitted,
                                                                            std::move(capturedObjects), storeErr);
                    }
                }
                basic::PhaseCounters::add(cacheHit ? "cpp.inline-objects.inline-recovered"
                                                   : "cpp.inline-objects.inline-executed");
                basic::PhaseCounters::add(cacheHit ? "cpp.inline-objects.inline-symbols-recovered"
                                                   : "cpp.inline-objects.inline-symbols-emitted",
                                          emitted.size());
                if (emitted.empty())
                {
                    continue;
                }
                const std::unordered_set<std::string> done(emitted.begin(), emitted.end());
                std::erase_if(remaining,
                              [&](const std::string& symbol)
                              {
                                  return done.contains(symbol);
                              });
            }
        }
        if (recordTiming)
        {
            const auto total = std::chrono::steady_clock::now() - started;
            const auto optDelta = optDuration - optBefore;
            activeExecutionScope->recordPhase(
                "codegen.cpp-inline-ir", total > optDelta ? total - optDelta : std::chrono::steady_clock::duration{});
        }
    }
    // EN: AB0 T203. An executable's sessions emit nothing after the member adapters below unless a NativeSharp
    //     class implements a C++ interface (X3-04, which asks every session again): without one, each session's
    //     AST is released right after its last module instead of after the whole phase (the caller's release
    //     then finds nothing left). Its instantiation failures (SE1) are kept by the session. A library keeps
    //     the ASTs until the caller, as before.
    // ES: AB0 T203. Sin clase que implemente una interfaz C++, el AST de cada sesion se libera tras su ultimo
    //     modulo, no al final de la fase.
    std::vector<std::pair<const interop::CppProjectSessions*, interop::CppInteropSession*>> sessionOrder;
    for (const auto& project : compilation.cppProjectSessions())
    {
        for (const auto& session : project.sessions)
        {
            sessionOrder.emplace_back(&project, session.get());
        }
    }
    bool interfaceAdaptersPending = false;
    if (const auto* members = compilation.memberModel(); members && compilation.nameLookup())
    {
        for (const auto& field : members->members())
        {
            if (field.cppInterfaceTypeOrdinal && field.name == "__nsc_cpp_interface_vptr" &&
                !compilation.nameLookup()->namedTypes()[field.declaringTypeOrdinal].isPrecompiled)
            {
                interfaceAdaptersPending = true;
            }
        }
    }
    const bool releaseEarly = referencedOnly && !interfaceAdaptersPending;
    std::unordered_set<const interop::CppInteropSession*> releasedEarly;
    const auto releaseIfLast = [&](std::size_t position)
    {
        auto* session = sessionOrder[position].second;
        if (!releaseEarly || !session || releasedEarly.contains(session))
        {
            return;
        }
        for (std::size_t later = position + 1; later < sessionOrder.size(); ++later)
        {
            if (sessionOrder[later].second == session)
            {
                return;
            }
        }
        releasedEarly.insert(session);
        session->releaseAst();
        basic::PhaseCounters::add("cpp.inline-objects.ast-released-early");
    };
    // EN: T12-004. The member adapters still requested are generated by the session whose translation unit
    //     defines the derived record.
    // ES: T12-004. Los adaptadores de miembro que siguen pedidos los genera la sesion cuya unidad de
    //     traduccion define el record derivado.
    {
        const auto started = recordTiming ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
        const auto optBefore = optDuration;
        for (std::size_t position = 0; position < sessionOrder.size(); ++position)
        {
            const auto& [project, session] = sessionOrder[position];
            if (!session || std::none_of(remaining.begin(), remaining.end(),
                                         [](const std::string& symbol)
                                         {
                                             return std::string_view(symbol).starts_with(interop::cppMemberThunkPrefix);
                                         }))
            {
                break;
            }
            std::vector<std::string> emitted;
            const auto offered = sourceSessionSymbols(*project);
            // AB0 T199: as the inline loop above.
            basic::PhaseCounters::add("cpp.inline-objects.thunk-sessions");
            basic::PhaseCounters::add("cpp.inline-objects.thunk-symbols-offered", offered.size());
            noteRepeatedInlineRequest(*session, "thunk", offered);
            std::string context;
            const auto cacheId = emissionIdentity(*session, context);
            std::string specHash;
            bool cacheHit = false;
            if (cacheId)
            {
                const auto reqDigest =
                    context + hashStringListRequest("cpp-thunk-internal-globals-v4", offered, !referencedOnly);
                specHash = interop::CppInteropProjectCache::computeSpecializationHash(*session, "cpp-thunk", reqDigest);
                if (auto hit =
                        interop::CppInteropProjectCache::lookupObjects(*cacheId, "cpp-thunk", specHash, optTag, "none");
                    hit && (hit->emittedSymbols.empty() || !hit->objectBytes.empty()))
                {
                    if (!appendCachedObjectsToBundle(bundle, hit->objectBytes, &streamedObjectCount, error))
                    {
                        return false;
                    }
                    emitted = std::move(hit->emittedSymbols);
                    cacheHit = true;
                }
            }
            if (!cacheHit)
            {
                std::vector<std::vector<std::uint8_t>> capturedObjects;
                activeCaptureObjects = cacheId ? &capturedObjects : nullptr;
                bool emittedOk = true;
                if (session->supportsBitcodeEmission())
                {
                    // UM1: a library requests the adapter of every member.
                    emittedOk = session->emitCppMemberThunkBitcodeChunks(offered, emitted, !referencedOnly,
                                                                         streamBitcodeObject, error);
                }
                else
                {
                    auto irs = session->emitCppMemberThunkIR(offered, emitted, !referencedOnly);
                    for (const auto& ir : irs)
                    {
                        if (!streamTextObject(ir, emitted, error))
                        {
                            emittedOk = false;
                            break;
                        }
                    }
                }
                activeCaptureObjects = nullptr;
                if (!emittedOk)
                {
                    return false;
                }
                if (cacheId && session->cppInstantiationFailures().empty())
                {
                    std::string storeErr;
                    (void)interop::CppInteropProjectCache::storeObjects(*cacheId, "cpp-thunk", specHash, optTag, "none",
                                                                        emitted, std::move(capturedObjects), storeErr);
                }
            }
            basic::PhaseCounters::add(cacheHit ? "cpp.inline-objects.thunk-recovered"
                                               : "cpp.inline-objects.thunk-executed");
            basic::PhaseCounters::add(cacheHit ? "cpp.inline-objects.thunk-symbols-recovered"
                                               : "cpp.inline-objects.thunk-symbols-emitted",
                                      emitted.size());
            // AB0 T203: the session's last module is emitted here when it appears in no later position.
            releaseIfLast(position);
            if (emitted.empty())
            {
                continue;
            }
            const std::unordered_set<std::string> done(emitted.begin(), emitted.end());
            std::erase_if(remaining,
                          [&](const std::string& symbol)
                          {
                              return done.contains(symbol);
                          });
        }
        // AB0 T203: the loop stops early when no member adapter is left: every other session is done too.
        for (std::size_t position = 0; position < sessionOrder.size(); ++position)
        {
            releaseIfLast(position);
        }
        if (recordTiming)
        {
            const auto total = std::chrono::steady_clock::now() - started;
            const auto optDelta = optDuration - optBefore;
            activeExecutionScope->recordPhase(
                "codegen.cpp-thunk-ir", total > optDelta ? total - optDelta : std::chrono::steady_clock::duration{});
        }
    }
    // SE1: a definition the program needs that Clang could not instantiate or generate is reported with the reason
    //     (Clang's diagnostics, or the undefined specialization it reaches), instead of being left undefined for the
    //     linker to report without one. Only the symbols an executable's
    //     objects leave undefined are needed; a library keeps every member, used or not (T10-012), so an unusable
    //     member there stays out silently, as before.
    // AB0 T198: the SE1 report below runs in its own subphase.
    if (referencedOnly &&
        !measureDriverPhase("codegen.cpp-inline-failures",
                            [&]
                            {
                                {
                                    const std::set<std::string> needed(remaining.begin(), remaining.end());
                                    std::string reported;
                                    std::set<std::string> seen;
                                    for (const auto& project : compilation.cppProjectSessions())
                                    {
                                        for (const auto& session : project.sessions)
                                        {
                                            if (!session)
                                            {
                                                continue;
                                            }
                                            for (const auto& failure : session->cppInstantiationFailures())
                                            {
                                                if (!needed.contains(failure.symbol) ||
                                                    !seen.insert(failure.symbol).second)
                                                {
                                                    continue;
                                                }
                                                reported += "C/C++ definition '" + failure.declaration + "' (symbol '" +
                                                            failure.symbol +
                                                            "') cannot be generated from its C++ header:";
                                                for (const auto& diagnostic : failure.diagnostics)
                                                {
                                                    reported += "\n  " + diagnostic;
                                                }
                                                reported += "\n";
                                            }
                                        }
                                    }
                                    if (!reported.empty())
                                    {
                                        reported.pop_back();
                                        error = reported;
                                        return false;
                                    }
                                }
                                return true;
                            }))
    {
        return false;
    }
    // EN: X3-04. The C++ adapter of each NativeSharp class that implements an abstract C++ interface: Clang compiles
    //     its vtable and overrides, which call the C boundaries of the class's methods.
    // ES: X3-04. El adaptador C++ de cada clase NativeSharp que implementa una interfaz C++ abstracta: Clang compila
    //     su vtable y sus sobreescrituras, que llaman a los limites C de los metodos de la clase.
    // AB0 T198: the adapters get their own subphase, without the optimization of the objects they stream
    //     (counted in codegen.cpp-inline-opt), as the two loops above; recorded by the guard on every exit.
    const auto adaptersStarted =
        recordTiming ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    const auto adaptersOptBefore = optDuration;

    struct AdapterPhase
    {
        std::function<void()> record;

        ~AdapterPhase()
        {
            record();
        }
    } adapterPhase{[&]
                   {
                       if (!recordTiming)
                       {
                           return;
                       }
                       const auto total = std::chrono::steady_clock::now() - adaptersStarted;
                       const auto optDelta = optDuration - adaptersOptBefore;
                       activeExecutionScope->recordPhase("codegen.cpp-interface-adapters",
                                                         total > optDelta ? total - optDelta
                                                                          : std::chrono::steady_clock::duration{});
                   }};

    // AB0 V1 (C1): the requests are built first and emitted afterwards. Built one at a time and emitted as
    //     each one was built, as before, every adapter ran its own Clang action even when five of them
    //     belonged to the same session and could have shared a single translation unit.
    std::vector<std::pair<std::string, interop::CppInteropSession::CppInterfaceAdapterRequest>> adapterRequests;
    if (const auto* members = compilation.memberModel(); members && compilation.nameLookup())
    {
        for (const auto& field : members->members())
        {
            if (!field.cppInterfaceTypeOrdinal || field.name != "__nsc_cpp_interface_vptr")
            {
                continue;
            }
            // NSMeta X4-06: a precompiled class's adapter is in its producer's library. / El adaptador de una clase
            //     precompilada esta en la biblioteca de su productor.
            if (compilation.nameLookup()->namedTypes()[field.declaringTypeOrdinal].isPrecompiled)
            {
                continue;
            }
            const auto* interface = compilation.nameLookup()->cppImportedType(*field.cppInterfaceTypeOrdinal);
            if (!interface || !interface->clangUsr)
            {
                error = "C++ interface has no Clang identity";
                return false;
            }
            const auto classKey = compilation.nameLookup()->namedTypes()[field.declaringTypeOrdinal].identity.key();
            interop::CppInteropSession::CppInterfaceAdapterRequest request;
            request.interfaceUsr = *interface->clangUsr;
            request.adapterName = interop::cppInterfaceAdapterName(classKey, *interface->clangUsr);
            if (referencedOnly)
            {
                const std::string bindSymbol = interop::cppInterfaceBindSymbol(classKey, *interface->clangUsr);
                const std::string destroySymbol = request.adapterName + "_destroy";
                if (!referenced.contains(request.adapterName) && !referenced.contains(bindSymbol) &&
                    !referenced.contains(destroySymbol))
                {
                    continue;
                }
            }
            // X3-01: where the adapter lives in the object, for its destroy function. / Donde vive el adaptador.
            for (std::size_t member = 0; member < members->members().size(); ++member)
            {
                if (&members->members()[member] == &field && compilation.objectLayoutModel())
                {
                    if (const auto* layout = compilation.objectLayoutModel()->fieldLayoutForMember(member))
                    {
                        request.storageOffset = layout->offset;
                    }
                }
            }
            // X3-04: each C++ overload the class implements, matched by its NativeSharp signature; one it does not
            //     override keeps its C++ body. / Cada sobrecarga C++ que implementa la clase, por su firma NativeSharp.
            for (const auto& name : interface->cppInterfaceMethods)
            {
                for (const auto cppOrdinal : members->findMembers(*field.cppInterfaceTypeOrdinal, name))
                {
                    const auto& cpp = members->members()[cppOrdinal];
                    if (cpp.kind != frontend::ClassMemberKind::Method || cpp.isStatic)
                    {
                        continue;
                    }
                    const frontend::ProjectOopMirFunction* implementation = nullptr;
                    for (const auto member : members->findMembers(field.declaringTypeOrdinal, name))
                    {
                        const auto& own = members->members()[member];
                        if (own.kind != frontend::ClassMemberKind::Method ||
                            own.declaredTypeKey != cpp.declaredTypeKey ||
                            own.parameters.size() != cpp.parameters.size() ||
                            !std::equal(own.parameters.begin(), own.parameters.end(), cpp.parameters.begin(),
                                        [](const auto& left, const auto& right)
                                        {
                                            return left.typeKey == right.typeKey && left.passKind == right.passKind;
                                        }))
                        {
                            continue;
                        }
                        for (const auto& function : mir.functions())
                        {
                            if (!function.namespaceFunctionOrdinal && function.memberOrdinal == member)
                            {
                                implementation = &function;
                            }
                        }
                    }
                    if (!implementation)
                    {
                        continue;
                    }
                    request.methods.emplace_back(name, implementation->mangledName + "__c_boundary");
                    request.methodParameterSpellings.push_back(cpp.cppParameterSpellings);
                }
            }
            adapterRequests.emplace_back(classKey, std::move(request));
        }
    }
    std::vector<bool> adapterEmitted(adapterRequests.size(), false);
    // AB0 V1 (C1): every adapter a session declares is emitted in one object. A session that does not
    //     support the batch, or a batch Clang rejects, falls through to the loop below, which emits those
    //     adapters one by one exactly as before, so a rejected batch costs a parse and never a failed build.
    if (!adapterRequests.empty())
    {
        for (const auto& project : compilation.cppProjectSessions())
        {
            for (const auto& session : project.sessions)
            {
                if (!session || !session->supportsBitcodeEmission())
                {
                    continue;
                }
                std::vector<interop::CppInteropSession::CppInterfaceAdapterRequest> batch;
                std::vector<std::size_t> batched;
                for (std::size_t index = 0; index < adapterRequests.size(); ++index)
                {
                    if (adapterEmitted[index])
                    {
                        continue;
                    }
                    const auto declares = session->declaresRecordUsr(adapterRequests[index].second.interfaceUsr);
                    if (!declares.has_value() || !*declares)
                    {
                        continue;
                    }
                    batch.push_back(adapterRequests[index].second);
                    batched.push_back(index);
                }
                if (batch.empty())
                {
                    continue;
                }
                const auto cacheId = session->cacheIdentity();
                std::string specHash;
                bool batchCacheHit = false;
                if (cacheId)
                {
                    const auto reqDigest = hashInterfaceAdapterBatchRequest(batch);
                    specHash = interop::CppInteropProjectCache::computeSpecializationHash(
                        *session, "cpp-interface-adapter", reqDigest);
                    if (auto hit = interop::CppInteropProjectCache::lookupObjects(*cacheId, "cpp-interface-adapter",
                                                                                  specHash, optTag, "none");
                        hit && !hit->objectBytes.empty())
                    {
                        if (!appendCachedObjectsToBundle(bundle, hit->objectBytes, &streamedObjectCount, error))
                        {
                            return false;
                        }
                        for (const std::size_t index : batched)
                        {
                            adapterEmitted[index] = true;
                        }
                        basic::PhaseCounters::add("cpp.interface-adapters.batch-objects");
                        basic::PhaseCounters::add("cpp.interface-adapters.batch-adapters", batched.size());
                        batchCacheHit = true;
                    }
                }
                if (batchCacheHit)
                {
                    continue;
                }
                std::string batchError;
                if (auto bitcode = session->emitCppInterfaceAdapterBatchBitcode(batch, batchError))
                {
                    std::vector<std::vector<std::uint8_t>> capturedObjects;
                    activeCaptureObjects = cacheId ? &capturedObjects : nullptr;
                    const bool ok = streamBitcodeObject(*bitcode, {}, error);
                    activeCaptureObjects = nullptr;
                    if (!ok)
                    {
                        return false;
                    }
                    if (cacheId && !capturedObjects.empty())
                    {
                        std::string storeErr;
                        (void)interop::CppInteropProjectCache::storeObjects(*cacheId, "cpp-interface-adapter", specHash,
                                                                            optTag, "none", {},
                                                                            std::move(capturedObjects), storeErr);
                    }
                    for (const std::size_t index : batched)
                    {
                        adapterEmitted[index] = true;
                    }
                    basic::PhaseCounters::add("cpp.interface-adapters.batch-objects");
                    basic::PhaseCounters::add("cpp.interface-adapters.batch-adapters", batched.size());
                }
                else
                {
                    basic::PhaseCounters::add("cpp.interface-adapters.batch-fallback");
                    basic::DiagnosticTrace::write(
                        basic::DiagnosticTrace::Channel::Adapter,
                        "batch of " + std::to_string(batch.size()) + " adapters not emitted: " +
                            (batchError.empty() ? std::string("not supported by the session") : batchError));
                }
            }
        }
    }
    for (std::size_t index = 0; index < adapterRequests.size(); ++index)
    {
        if (!adapterEmitted[index])
        {
            const std::string& classKey = adapterRequests[index].first;
            const interop::CppInteropSession::CppInterfaceAdapterRequest& request = adapterRequests[index].second;
            std::string reason = "no Clang session declares the interface";
            bool emitted = false;
            for (const auto& project : compilation.cppProjectSessions())
            {
                for (const auto& session : project.sessions)
                {
                    if (!session)
                    {
                        continue;
                    }
                    // AB0 IA1: a session that can tell it does not declare the interface is skipped here. Asking
                    //     it to emit would build the adapter source and run a full Clang action only to fail.
                    //     nullopt keeps the old behaviour: the session is tried.
                    if (const auto declares = session->declaresRecordUsr(request.interfaceUsr);
                        declares.has_value() && !*declares)
                    {
                        basic::PhaseCounters::add("cpp.interface-adapters.sessions-skipped");
                        continue;
                    }
                    basic::PhaseCounters::add("cpp.interface-adapters.sessions-tried");
                    if (session->supportsBitcodeEmission())
                    {
                        if (auto bitcode = session->emitCppInterfaceAdapterBitcode(request, reason))
                        {
                            if (!streamBitcodeObject(*bitcode, {}, error))
                            {
                                return false;
                            }
                            emitted = true;
                            break;
                        }
                    }
                    else if (auto ir = session->emitCppInterfaceAdapterIR(request, reason))
                    {
                        if (!streamTextObject(*ir, {}, error))
                        {
                            return false;
                        }
                        emitted = true;
                        break;
                    }
                }
                if (emitted)
                {
                    break;
                }
            }
            if (!emitted)
            {
                error = "cannot generate the C++ adapter of '" + classKey + "': " + reason;
                return false;
            }
        }
    }
    if (recordTiming && streamedObjectCount > 0)
    {
        activeExecutionScope->recordPhase("codegen.cpp-inline-opt", optDuration);
    }
    // AB0 T199: the objects (one per emitted module) this phase added to the bundle.
    basic::PhaseCounters::add("cpp.inline-objects.objects", streamedObjectCount);
    return true;
#else
    (void)compilation;
    (void)mir;
    (void)bundle;
    (void)level;
    (void)debugInformation;
    (void)alreadyEmittedSymbols;
    (void)symbols;
    (void)referencedOnly;
    error.clear();
    return true;
#endif
}

bool appendCppImplicitLifetimeObjects(frontend::ProjectCompilation& compilation,
                                      const frontend::ProjectOopMirModel& mir,
                                      llvm_backend::ProjectOopObjectBundle& bundle,
                                      llvm_backend::LlvmOptimizationLevel level,
                                      std::unordered_set<std::string>& emittedSymbols, std::string& error)
{
    emittedSymbols.clear();
#ifdef NSC_ENABLE_CPP_INTEROP
    if (compilation.cppProjectSessions().empty())
    {
        error.clear();
        return true;
    }
    if (!compilation.projectGraph() || !compilation.nameLookup() || !compilation.memberModel() ||
        !compilation.constructionModel())
    {
        error = "C++ lifetime emission requires completed project models";
        return false;
    }
    std::vector<interop::CppImplicitLifetimeEmissionRequest> plan;
    if (!interop::planCppImplicitLifetimeFromValues(*compilation.projectGraph(), compilation.cppProjectSessions(),
                                                    *compilation.nameLookup(), *compilation.memberModel(),
                                                    compilation.constructionModel()->constructions(), mir, plan, error))
    {
        return false;
    }
    if (plan.empty())
    {
        error.clear();
        return true;
    }
    // AB0 S5 (T079): one generated object per session (emitCppImplicitLifetimeObjects groups the plan by session
    // in the same way), instead of one per request.
    std::vector<const interop::CppInteropSession*> sessions;
    for (const auto& request : plan)
    {
        if (std::find(sessions.begin(), sessions.end(), request.session) == sessions.end())
        {
            sessions.push_back(request.session);
        }
    }
    const std::string_view optTag = llvm_backend::llvmOptimizationLevelName(level);
    const bool ok = bundle.appendGeneratedObjects(
        sessions.size(),
        [&](std::span<const std::filesystem::path> paths, std::string& emitError)
        {
            for (std::size_t i = 0; i < sessions.size(); ++i)
            {
                std::vector<interop::CppImplicitLifetimeEmissionRequest> sessionPlan;
                std::vector<std::string> sessionSymbols;
                for (const auto& req : plan)
                {
                    if (req.session == sessions[i])
                    {
                        sessionPlan.push_back(req);
                        if (!req.abiSymbol.empty())
                        {
                            sessionSymbols.push_back(req.abiSymbol);
                        }
                    }
                }
                std::sort(sessionSymbols.begin(), sessionSymbols.end());
                sessionSymbols.erase(std::unique(sessionSymbols.begin(), sessionSymbols.end()), sessionSymbols.end());
                basic::PhaseCounters::add("cpp.implicit-lifetime.requests");
                std::string context;
                const auto cacheId = emissionIdentity(*sessions[i], context);
                std::string specHash;
                if (cacheId)
                {
                    const auto reqDigest = context + hashImplicitLifetimeRequest(sessionPlan);
                    specHash = interop::CppInteropProjectCache::computeSpecializationHash(
                        *sessions[i], "cpp-implicit-lifetime", reqDigest);
                    if (auto hit = interop::CppInteropProjectCache::lookupObjects(*cacheId, "cpp-implicit-lifetime",
                                                                                  specHash, optTag, "none");
                        hit && hit->objectBytes.size() == 1U && !hit->objectBytes.front().empty() &&
                        hit->emittedSymbols == sessionSymbols)
                    {
                        if (!interop::CppInteropProjectCache::writeFileBytes(paths[i], hit->objectBytes[0], emitError))
                        {
                            return false;
                        }
                        basic::PhaseCounters::add("cpp.implicit-lifetime.recovered");
                        continue;
                    }
                }
                std::vector<std::filesystem::path> generated;
                const std::array<std::filesystem::path, 1> singlePath{paths[i]};
                if (!llvm_backend::emitCppImplicitLifetimeObjects(sessionPlan, singlePath, level, generated, emitError))
                {
                    return false;
                }
                basic::PhaseCounters::add("cpp.implicit-lifetime.emitted");
                if (cacheId)
                {
                    std::vector<std::uint8_t> bytes;
                    std::string cacheErr;
                    if (interop::CppInteropProjectCache::readFileBytes(paths[i], bytes, cacheErr))
                    {
                        std::vector<std::vector<std::uint8_t>> objs;
                        objs.push_back(std::move(bytes));
                        (void)interop::CppInteropProjectCache::storeObjects(*cacheId, "cpp-implicit-lifetime", specHash,
                                                                            optTag, "none", sessionSymbols,
                                                                            std::move(objs), cacheErr);
                    }
                }
            }
            return true;
        },
        error);
    if (!ok)
    {
        return false;
    }
    for (const auto& request : plan)
    {
        if (!request.abiSymbol.empty())
        {
            emittedSymbols.insert(request.abiSymbol);
        }
    }
    return true;
#else
    (void)compilation;
    (void)mir;
    (void)bundle;
    (void)level;
    error.clear();
    return true;
#endif
}

using target::BuiltinLayoutKind;

// Interop Foundation: gather the project's `extern C from "<dll>"` declarations
// as (dll -> its symbols), in first-appearance order, for the linker's
// import-library step. The compiler learned no API by name at any point -- this
// is purely the shape the frontend recorded.
std::vector<linker::ExternalImportModule> collectExternalImports(const frontend::ProjectOopMirModel& mirModel)
{
    std::vector<linker::ExternalImportModule> modules;
    ExternalImportListBuilder moduleList(modules);
    bool anyRuntimeBoundImport = false;
    const auto addSymbol = [&moduleList](const std::string& dllName, const std::string& symbol)
    {
        moduleList.append(dllName, symbol);
    };
    for (const frontend::ProjectOopMirFunction& function : mirModel.functions())
    {
        if (!function.isImportedC || function.importDllName.empty())
        {
            continue;
        }
        // C1.2 "import identity": an import whose C symbol name is shared by two
        // libraries has NO import-library entry at all -- there is exactly one slot
        // per symbol name in a PE import table and the two would fight over it. The
        // backend binds those at first call instead.
        if (function.importRequiresRuntimeBinding)
        {
            anyRuntimeBoundImport = true;
            continue;
        }
        // The symbol that goes into the import library is the EXTERNAL one
        // (`cAbiName`), never the internal mangled name -- they coincide for a
        // statically resolved import, and this is the line that keeps them from
        // being confused if they ever stop coinciding.
        addSymbol(function.importDllName, function.cAbiName);
    }
    if (anyRuntimeBoundImport)
    {
        // The two entry points every runtime-bound import needs, requested through
        // the SAME door the project's own imports use, so the runtime's single
        // import table merges and deduplicates them (a project that never needs
        // runtime binding never imports them).
        addSymbol("KERNEL32.dll", "LoadLibraryA");
        addSymbol("KERNEL32.dll", "GetProcAddress");
    }
    return modules;
}

// An import library for the packaged name must precede the original import archive.
// Only declarations with an unambiguous Clang origin are added here; other cases
// retain the existing post-link diagnostic instead of selecting an arbitrary DLL.
static bool appendCppTlsAliasedFunctionImports(const frontend::ProjectCompilation& compilation,
                                               const std::vector<std::filesystem::path>& runtimeLibraries,
                                               std::vector<linker::ExternalImportModule>& imports, std::string& error)
{
#ifdef NSC_ENABLE_CPP_INTEROP
    if (!compilation.projectGraph() || !compilation.oopMirModel())
    {
        return true;
    }
    auto runtimeCandidates = runtimeLibraries;
    std::vector<std::filesystem::path> dynamicRuntimes;
    linker::PeExecutableInfo beforeLink;
    if (!appendReferencedCppRuntimes(compilation, beforeLink, runtimeCandidates, dynamicRuntimes, error))
    {
        return false;
    }
    CppTlsRuntimeAliases aliases;
    if (!selectCppTlsRuntimeAliases(compilation, dynamicRuntimes, aliases, error))
    {
        return false;
    }
    if (aliases.empty())
    {
        return true;
    }
    auto inventory =
        interop::collectCppSemanticFunctions(*compilation.projectGraph(), compilation.cppProjectSessions());
    if (const auto* failure = std::get_if<interop::CppSemanticInventoryFailure>(&inventory))
    {
        error = "C/C++ import inventory failed: " + failure->message;
        return false;
    }
    std::unordered_set<std::string> required;
    for (const auto& function : compilation.oopMirModel()->functions())
    {
        if (function.isImportedC && function.cppDllImport)
        {
            required.insert(function.mangledName);
        }
    }
    std::unordered_map<std::string, std::string> origins;
    const auto addOrigin = [&](const std::string& name, const std::string& identity)
    {
        const auto [it, inserted] = origins.emplace(name, identity);
        if (!inserted && it->second != identity)
        {
            it->second.clear();
        }
    };
    for (const auto& entry : std::get<std::vector<interop::CppSemanticInventoryEntry>>(inventory))
    {
        const auto* symbol = std::get_if<frontend::NamespaceFunctionSymbol>(&entry.projection);
        const std::string name = symbol ? symbol->mangledName : entry.declaration.externalSymbol.value_or("");
        if (!required.contains(name))
        {
            continue;
        }
        const auto& references = compilation.projectGraph()->projects()[entry.projectOrdinal].cppLibraryReferences();
        std::string identity;
        if (symbol && entry.referenceIndex < references.size() && !references[entry.referenceIndex].runtimePath.empty())
        {
            const auto& path = references[entry.referenceIndex].runtimePath;
            basic::Sha256Digest digest{};
            std::uintmax_t size = 0;
            if (!basic::sha256File(path, digest, size, error))
            {
                return false;
            }
            identity = pathToUtf8(path.filename()) + ":" + basic::sha256Hex(digest);
        }
        addOrigin(name, identity);
    }
    for (const auto& module : compilation.precompiledModules())
    {
        if (module.cppCTypeCatalog.empty())
        {
            continue;
        }
        std::vector<interop::CppCRecordSnapshot> records;
        std::vector<interop::CppCEnumSnapshot> enums;
        interop::metadata_detail::CDependencyCatalog dependencies;
        if (!interop::metadata_detail::decodeCTypeCatalogAndDependencies(module.cppCTypeCatalog, records, enums,
                                                                         dependencies, error))
        {
            return false;
        }
        for (const auto& function : dependencies.functions)
        {
            if (!required.contains(function.linkSymbol))
            {
                continue;
            }
            const auto marker = function.referenceIdentity.rfind("#dll:");
            addOrigin(function.linkSymbol,
                      marker == std::string::npos ? std::string{} : function.referenceIdentity.substr(marker + 5));
        }
    }
    std::unordered_set<std::string_view> knownAliases;
    knownAliases.reserve(aliases.size());
    for (const auto& item : aliases)
    {
        knownAliases.insert(item.second);
    }
    // Map each imported symbol to its folded DLL name (nullopt when already claimed by >= 2 distinct DLLs).
    std::unordered_map<std::string, std::optional<std::string>> existingSymbolFoldedDll;
    for (const auto& module : imports)
    {
        const std::string folded = foldedName(module.dllName);
        for (const std::string& sym : module.symbols)
        {
            auto [it, inserted] = existingSymbolFoldedDll.try_emplace(sym, folded);
            if (!inserted && it->second.has_value() && *it->second != folded)
            {
                it->second.reset();
            }
        }
    }
    ExternalImportListBuilder builder(imports);
    for (const auto& [symbol, identity] : origins)
    {
        if (identity.empty())
        {
            continue;
        }
        const std::string alias = interop::cppTlsDllAlias(identity);
        if (alias.empty() || !knownAliases.contains(alias))
        {
            continue;
        }
        const auto claimedIt = existingSymbolFoldedDll.find(symbol);
        const bool claimed = claimedIt != existingSymbolFoldedDll.end() &&
                             (!claimedIt->second.has_value() || *claimedIt->second != foldedName(alias));
        if (!claimed)
        {
            builder.append(alias, symbol);
        }
    }
#else
    (void)compilation;
    (void)runtimeLibraries;
    (void)imports;
    (void)error;
#endif
    return true;
}

std::unique_ptr<llvm_backend::ProjectOopObjectBundle>
generateProjectObjects(frontend::ProjectCompilation& compilation, llvm_backend::DebugInformationKind debugInformation,
                       llvm_backend::LlvmOptimizationLevel optimizationLevel,
                       const std::vector<llvm_backend::DebugPrefixMap>& debugPrefixMaps,
                       llvm_backend::LinkTimeOptimizationMode linkTimeOptimization, std::string& error,
                       bool captureThinLtoUnits = false,
                       std::vector<llvm_backend::ThinLtoLibraryUnits> thinLtoLibraries = {},
                       std::optional<std::vector<std::string>> thinLtoPreservedSymbols = std::nullopt,
                       bool referencedCppInlineOnly = false, std::string_view entryPointMangledName = {})
{
    llvm_backend::ProjectOopObjectGenerator objectGenerator;
    configureObjectGeneratorProgress(objectGenerator);
    if (activeExecutionScope != nullptr && !activeExecutionScope->addressSanitizerClang.empty())
    {
        objectGenerator.setAddressSanitizer(true);
    }
    if (activeExecutionScope != nullptr && activeExecutionScope->genei)
    {
        objectGenerator.setGenei(true, activeExecutionScope->geneiAppId);
    }
    if (referencedCppInlineOnly)
    {
        objectGenerator.setPruneFromEntryRoots(true, std::string(entryPointMangledName));
    }
    objectGenerator.setThinLtoUnitBitcodeCapture(captureThinLtoUnits);
    objectGenerator.setThinLtoLibraryUnits(std::move(thinLtoLibraries));
    // Native objects emitted from Clang sessions are appended after ThinLTO.
    // Their undefined references cannot be scanned before the backend runs,
    // so retain all externally visible definitions for mixed compilations.
    if (!compilation.cppProjectSessions().empty())
    {
        thinLtoPreservedSymbols.reset();
    }
    objectGenerator.setThinLtoPreservedSymbols(std::move(thinLtoPreservedSymbols));
    compilation.releaseHirAfterMir();
    std::unique_ptr<llvm_backend::ProjectOopObjectBundle> objectBundle = measureDriverPhase(
        "llvm-object-generation",
        [&]
        {
            return objectGenerator.generate(*compilation.nameLookup(), *compilation.memberModel(),
                                            *compilation.oopMirModel(), compilation.sourceManager(), debugInformation,
                                            optimizationLevel, effectiveCompilationJobs(), debugPrefixMaps,
                                            linkTimeOptimization, error, &compilation.lifetime().workerPool());
        });
    if (objectBundle == nullptr)
    {
        return nullptr;
    }
    // Each step that emits Clang objects is a measured phase, so --verbose and --time name the one that fails.
    std::unordered_set<std::string> emittedImplicitLifetimeSymbols;
    if (!measureDriverPhase("cpp-implicit-lifetime-objects",
                            [&]
                            {
                                return appendCppImplicitLifetimeObjects(compilation, *compilation.oopMirModel(),
                                                                        *objectBundle, optimizationLevel,
                                                                        emittedImplicitLifetimeSymbols, error);
                            }))
    {
        return nullptr;
    }
    BundleUndefinedSymbols undefinedSymbols;
    if (!measureDriverPhase("c-static-inline-objects",
                            [&]
                            {
                                return appendCStaticInlineObjects(compilation, *objectBundle, optimizationLevel, error,
                                                                  undefinedSymbols, referencedCppInlineOnly);
                            }))
    {
        return nullptr;
    }
    if (!measureDriverPhase("c-implementation-objects",
                            [&]
                            {
                                return appendCImplementationObjects(compilation, *objectBundle, optimizationLevel,
                                                                    error, undefinedSymbols, referencedCppInlineOnly);
                            }))
    {
        return nullptr;
    }
    if (!measureDriverPhase("cpp-inline-objects",
                            [&]
                            {
                                return appendCppInlineObjects(compilation, *compilation.oopMirModel(), *objectBundle,
                                                              optimizationLevel, debugInformation,
                                                              emittedImplicitLifetimeSymbols, error, undefinedSymbols,
                                                              referencedCppInlineOnly);
                            }))
    {
        return nullptr;
    }
#ifdef NSC_ENABLE_CPP_INTEROP
    if (referencedCppInlineOnly)
    {
        std::unordered_set<const interop::CppInteropSession*> released;
        for (const auto& group : compilation.cppProjectSessions())
        {
            for (const auto& session : group.sessions)
            {
                if (session && released.insert(session.get()).second)
                {
                    session->releaseAst();
                }
            }
        }
    }
#endif
    if (!measureDriverPhase("complete-code-generation",
                            [&]
                            {
                                return compilation.completeCodeGeneration(error);
                            }))
    {
        return nullptr;
    }
    return objectBundle;
}

bool prepareExecutableProject(std::string_view inputPath, compilation::CompilationInputManifest& manifest,
                              frontend::ProjectCompilation& compilation,
                              const frontend::ProjectOopMirFunction*& entryFunction, bool& restored,
                              std::ostream& error)
{
    configureProjectExecution(compilation);
    std::string loadError;
    if (!measureDriverPhase("precompiled-metadata",
                            [&]
                            {
                                return configurePrecompiledModules(manifest, compilation, loadError, true);
                            }))
    {
        error << "nsc: error: " << loadError << '\n';
        if (!compilation.diagnostics().diagnostics().empty())
        {
            diagnostics::DiagnosticRenderer(compilation.sourceManager()).renderAll(compilation.diagnostics(), error);
        }
        return false;
    }
    if (!restoreCompilationBundle(manifest, restored, loadError))
    {
        error << "nsc: error: compilation bundle restore failed: " << loadError << '\n';
        return false;
    }
    if (restored)
    {
        return true;
    }
    if (!compilation.compileProjectOopMir(pathFromUtf8(inputPath), loadError))
    {
        compilation.describeUnreportedFailure(loadError);
        if (!loadError.empty())
        {
            error << "nsc: error: " << loadError << '\n';
        }
        if (compilation.diagnostics().hasErrors())
        {
            diagnostics::DiagnosticRenderer renderer(compilation.sourceManager());
            renderer.renderAll(compilation.diagnostics(), error);
        }
        return false;
    }
    // EN: LKF-108. A successful build still shows its warnings (for example stackalloc in a loop);
    //     only a failed one rendered diagnostics before.
    // ES: LKF-108. Una compilacion correcta tambien muestra sus advertencias (por ejemplo stackalloc
    //     en un bucle); antes solo una fallida mostraba diagnosticos.
    if (compilation.diagnostics().warningCount() != 0U)
    {
        diagnostics::DiagnosticRenderer renderer(compilation.sourceManager());
        renderer.renderAll(compilation.diagnostics(), error);
    }
    if (compilation.nameLookup() == nullptr || compilation.memberModel() == nullptr ||
        compilation.oopMirModel() == nullptr)
    {
        error << "nsc: error: Stage 45.12 OOP executable compilation did not "
                 "produce required lowering models\n";
        return false;
    }
    if (compilation.namespaceFunctionModel() == nullptr)
    {
        error << "nsc: internal error: namespace function model is unavailable" << std::endl;
        return false;
    }
    bool ambiguousEntryPoint = false;
    entryFunction =
        compilation.oopMirModel()->executableEntryPoint(*compilation.namespaceFunctionModel(), ambiguousEntryPoint);
    if (ambiguousEntryPoint)
    {
        error << "nsc: error: OOP executable has multiple int Main() entry points" << std::endl;
        return false;
    }
    if (entryFunction == nullptr)
    {
        error << "nsc: error: OOP executable requires exactly one int Main() "
                 "or int Main(string[] args) function or static method"
              << std::endl;
        return false;
    }
    return true;
}

void printExecutableGenerationResult(const frontend::ProjectOopMirFunction& entryFunction,
                                     const llvm_backend::ProjectOopObjectBundle& objectBundle,
                                     const linker::WindowsExecutableBuilder& builder,
                                     llvm_backend::LlvmOptimizationLevel optimizationLevel,
                                     llvm_backend::DebugInformationKind debugInformation,
                                     llvm_backend::LinkTimeOptimizationMode linkTimeOptimization, bool incrementalLink,
                                     linker::WindowsExecutableSubsystem subsystem, std::size_t linkedLibraryCount,
                                     std::size_t packagedRuntimeCount, std::ostream& output)
{
    output << "project OOP PE executable emission: ok\n"
           << "entry-symbol: " << entryFunction.mangledName << '\n'
           << "machine: AMD64 (0x8664)\n"
           << "format: PE32+\n"
           << "subsystem: " << subsystemDisplayName(subsystem) << '\n'
           << "optimization: " << llvm_backend::llvmOptimizationLevelName(optimizationLevel) << '\n'
           << "debug-information: " << llvm_backend::debugInformationKindName(debugInformation) << '\n'
           << "link-time-optimization: " << llvm_backend::linkTimeOptimizationModeName(linkTimeOptimization) << '\n'
           << "code-units: " << objectBundle.codeUnitCount() << '\n'
           << "artifact-cache-hits: " << objectBundle.cacheHitCount() << '\n'
           << "artifact-cache-misses: " << objectBundle.cacheMissCount() << '\n'
           << "thinlto-summaries: " << objectBundle.thinLtoSummaryCount() << '\n'
           << "thinlto-index: "
           << (objectBundle.thinLtoIndexDigest().empty() ? "none" : objectBundle.thinLtoIndexDigest()) << '\n'
           << "thinlto-imports: " << objectBundle.thinLtoImportCount() << '\n'
           << "thinlto-cached-backends: " << objectBundle.thinLtoCachedBackendCount() << '\n'
           << "incremental-link: "
           << (incrementalLink ? (builder.reusedIncrementalLink() ? "hit" : "miss") : "disabled") << '\n'
           << "linked-libraries: " << linkedLibraryCount << '\n'
           << "packaged-runtimes: " << packagedRuntimeCount << '\n'
           << "sections: " << builder.info().sectionCount << '\n'
           << "entry-rva: " << builder.info().entryPointRva << '\n'
           << "exception-directory-rva: " << builder.info().exceptionDirectoryRva << '\n'
           << "exception-directory-size: " << builder.info().exceptionDirectorySize << '\n'
           << "imports:";
    for (const std::string& library : builder.info().importedLibraries)
    {
        output << ' ' << library;
    }
    output << '\n';
    if (activeExecutionScope != nullptr && activeExecutionScope->reportTiming)
    {
        appendCodeUnitTelemetry(output, objectBundle);
    }
}

/// EN: Freeze DEC-13. Under --validate-system-imports, checks the complete import list (own and
///     inherited) against the DLLs found on this host; without the option it does nothing, so the
///     artifact never depends on the host. Returns false and reports on `error` when a symbol is not
///     exported by its DLL.
/// ES: Congelamiento DEC-13. Con --validate-system-imports comprueba la lista completa de
///     imports (propios y heredados) contra las DLL que se encuentran en este host; sin la opcion no
///     hace nada, asi que el artefacto nunca depende del host. Devuelve false y lo reporta en `error`
///     cuando la DLL no exporta un simbolo.
bool validateSystemImportsWhenRequested(std::span<const linker::ExternalImportModule> externalImports,
                                        std::ostream& error)
{
    if (activeExecutionScope == nullptr || !activeExecutionScope->validateSystemImports)
    {
        return true;
    }
    std::string validationError;
    if (linker::validateExternalImportExports(externalImports, validationError))
    {
        return true;
    }
    error << "nsc: error: system import validation failed: " << validationError << '\n';
    return false;
}

// EN: T16-003. A C or C++ dynamic initializer (`.CRT$XCU`, `.CRT$XIU`) that the link takes, from a static library
//     member or from the C++ code emitted for the program, relies on the C runtime startup to call it. The entry
//     of NativeSharp does not, so the program would read the objects before their construction: the link is
//     rejected, naming the input, unless an executable starts through the C runtime (--crt-startup). A C or C++
//     DLL runs its own initializers.
// ES: T16-003. Un inicializador dinamico de C o C++ (`.CRT$XCU`, `.CRT$XIU`) que toma el enlace, de un miembro de
//     una biblioteca estatica o del codigo C++ emitido para el programa, depende de que el arranque del runtime
//     de C lo llame. La entrada de NativeSharp no lo hace, asi que el programa leeria los objetos antes de
//     construirlos: el enlace se rechaza nombrando la entrada, salvo en un ejecutable que arranca por el runtime
//     de C (--crt-startup). Una DLL C o C++ ejecuta sus propios inicializadores.
// CR3: an executable now selects the C runtime startup itself (selectCrtStartup); this check rejects such inputs in
//     a NativeSharp DLL, which does not start the C runtime.
static bool rejectUnstartedCrtInitializers(std::span<const std::filesystem::path> objects,
                                           std::span<const std::filesystem::path> linkLibraries, bool executable,
                                           std::ostream& error)
{
    if (executable && activeExecutionScope != nullptr && activeExecutionScope->crtStartup)
    {
        return true;
    }
    std::string input;
    std::string member;
    std::string inspectionError;
    // AB0 I3: the inspection already knows what made the input need the startup (`section <name>` or
    //     `symbol <name>`); the rejection names it, so the initializer can be found without a second run.
    std::string trigger;
    if (!llvm_backend::ProjectOopObjectGenerator::findLinkedCrtInitializers(objects, linkLibraries, input, member,
                                                                            inspectionError, &trigger))
    {
        error << "nsc: error: C/C++ initializer inspection failed: " << inspectionError << '\n';
        return false;
    }
    if (input.empty())
    {
        return true;
    }
    error << "nsc: error: C/C++ library '" << input << "' has dynamic initializers";
    if (!member.empty())
    {
        error << " in its linked member '" << member << "'";
    }
    if (!trigger.empty())
    {
        error << " (" << trigger << ")";
    }
    error << ", which only the C runtime startup runs; "
          << (executable ? "build the executable with --crt-startup and the C runtime libraries (--link-lib), or "
                           "reference the library as a DLL\n"
                         : "a NativeSharp DLL does not start the C runtime, so reference the library as a DLL\n");
    return false;
}

// EN: AB0 I3. The rejection above covers two different causes. A CR1 section (`.CRT$XC*`, `.CRT$XI*`, ...) holds
//     an initializer that the C runtime startup must run before the program reads the object, and a NativeSharp
//     DLL never runs it: that stays rejected. A CR4 symbol (`_Init_thread_header` and company, the /GS cookie)
//     only says the object was compiled for the MSVC C runtime and uses what its libraries define; a thread-safe
//     local static is initialized on first use, not at startup, so the DLL is correct as soon as those symbols
//     resolve. Bullet's `btTransform::getIdentity()` and its siblings are exactly this case, inlined into the C++
//     nsc emits for the external groups. So the DLL links the C runtime libraries of the target instead of being
//     rejected, keeping its own entry point.
// ES: AB0 I3. El rechazo de arriba cubre dos causas distintas. Una seccion CR1 (`.CRT$XC*`, `.CRT$XI*`, ...)
//     guarda un inicializador que el arranque del runtime de C debe correr antes de que el programa lea el
//     objeto, y una DLL de NativeSharp nunca lo corre: eso sigue rechazado. Un simbolo CR4
//     (`_Init_thread_header` y compania, la cookie de /GS) solo dice que el objeto se compilo para el runtime de
//     C de MSVC y usa lo que definen sus bibliotecas; un static local con seguridad de hilos se inicializa al
//     primer uso, no en el arranque, asi que la DLL es correcta en cuanto esos simbolos se resuelvan.
//     `btTransform::getIdentity()` de Bullet y sus hermanos son justo este caso, puestos inline en el C++ que nsc
//     emite para los grupos externos. Entonces la DLL enlaza las bibliotecas del runtime de C del objetivo en vez
//     de ser rechazada, conservando su propio punto de entrada.
static bool resolveCrtSupportForDynamicLibrary(std::span<const std::filesystem::path> objects,
                                               std::vector<std::filesystem::path>& linkLibraries,
                                               linker::WindowsLibraryBuilder& builder, std::ostream& error)
{
    std::string input;
    std::string member;
    std::string inspectionError;
    std::string trigger;
    if (!llvm_backend::ProjectOopObjectGenerator::findLinkedCrtInitializers(objects, linkLibraries, input, member,
                                                                            inspectionError, &trigger))
    {
        error << "nsc: error: C/C++ initializer inspection failed: " << inspectionError << '\n';
        return false;
    }
    if (input.empty())
    {
        builder.setExtraLinkLibraries(linkLibraries);
        return true;
    }
    // A CR1 section keeps the rejection above, which names the input, its member and the section.
    if (!trigger.starts_with("symbol "))
    {
        return rejectUnstartedCrtInitializers(objects, linkLibraries, false, error);
    }
    // AB0 I3: a CR4 symbol is lazy, so the link goes on. The C runtime libraries are not added for it: the static
    //     startup part of the MSVC runtime (msvcrt.lib) defines `_Init_thread_header` in a member that pulls the
    //     whole startup with it, which a NativeSharp DLL has no entry point for. The C++ nsc emits carries no such
    //     symbol (ScopedNonThreadsafeStatics), and one that comes from a referenced library is left to the
    //     linker, which names it as an undefined symbol instead of being guessed at here.
    builder.setExtraLinkLibraries(linkLibraries);
    return true;
}

// CR3: an executable whose link takes C runtime initializers or terminators (CR1) starts through the C runtime:
//     the startup runs them once before the program and the C runtime's termination runs the exit handlers, the
//     C++ global destructors and the terminators once after it (CR2). The selection is made from the inputs the
//     link takes, as T16-003 inspects them, so it applies to any object or static library member. The C runtime
//     startup libraries of the target are added (appendCrtStartupLibraries) and the executable is linked with
//     lld-link, which links the MSVC C runtime. An executable without such inputs keeps the NativeSharp entry and
//     its link unchanged. --crt-startup still selects the startup explicitly; it also adds the startup libraries
//     when the references identify them.
static bool selectCrtStartup(const frontend::ProjectCompilation& compilation,
                             std::span<const std::filesystem::path> objects,
                             std::vector<std::filesystem::path>& linkLibraries, std::string_view selectedLinker,
                             linker::WindowsExecutableBuilder& builder, std::ostream& error)
{
    const bool requested = activeExecutionScope != nullptr && activeExecutionScope->crtStartup;
    std::string input;
    std::string member;
    // AB0 I2 (T130): what made the input need the C runtime startup (`section <name>` or `symbol <name>`).
    std::string trigger;
    // AB0 I2 (T127): the linker NSC_LINKER names links the C runtime startup itself.
    bool configuredLinkerStartsCrt = false;
    if (!requested)
    {
        std::string inspectionError;
        if (!llvm_backend::ProjectOopObjectGenerator::findLinkedCrtInitializers(objects, linkLibraries, input, member,
                                                                                inspectionError, &trigger))
        {
            error << "nsc: error: C/C++ initializer inspection failed: " << inspectionError << '\n';
            return false;
        }
        if (input.empty())
        {
            return true;
        }
    }
    const std::string origin = input + (member.empty() ? std::string() : " (member '" + member + "')");
    if (!requested)
    {
        std::string linkerName;
        if (!selectedLinker.empty() && selectedLinker != "LLD")
        {
            linkerName = std::string(selectedLinker);
        }
        else if (selectedLinker.empty())
        {
            if (const auto configured = environmentValue("NSC_LINKER"))
            {
                std::string name = std::filesystem::path(*configured).filename().string();
                std::transform(name.begin(), name.end(), name.begin(),
                               [](unsigned char c)
                               {
                                   return static_cast<char>(std::tolower(c));
                               });
                if (name != "lld-link" && name != "lld-link.exe")
                {
                    linkerName = *configured;
                }
            }
        }
        // AB0 I2 (T127): accepted when that linker declares `crt-startup`; only NSC_LINKER is queried, so a
        //     selection without NSC_LINKER keeps the error.
        // AB0 T184: `nsc build` always passes a selection ("NSLink" by default, ProjectCommands.cpp), so a
        //     selection of NSLink is accepted too when NSC_LINKER names the NSLink that links it and it declares
        //     `crt-startup` (T176: the CrtInit probe was rejected with NSC_LINKER set).
        const bool nslinkSelection =
            selectedLinker.empty() || (selectedLinker == "NSLink" && environmentValue("NSC_LINKER").has_value());
        if (!linkerName.empty() && nslinkSelection && linker::LldLinker::configuredLinkerDeclares("crt-startup"))
        {
            configuredLinkerStartsCrt = true;
        }
        else if (!linkerName.empty())
        {
            // AB0 I2 (T130): the real cause. A CR4 symbol is not an initializer: the library uses what only the C
            //     runtime startup library defines (the /GS security cookie, thread-safe local statics).
            const bool bySymbol = trigger.rfind("symbol ", 0) == 0;
            const std::string cause = bySymbol ? trigger.substr(7) : trigger.substr(trigger.rfind(' ') + 1);
            error << "nsc: error: C/C++ library '" << origin << "' ";
            if (bySymbol)
            {
                error << "uses '" << cause << "', which only the C runtime startup library defines "
                      << (cause.rfind("__security", 0) == 0 ? "(the /GS security cookie)"
                                                            : "(thread-safe local statics)");
            }
            else
            {
                error << "has initializers that only the C runtime startup runs"
                      << (cause.empty() ? std::string() : " (section '" + cause + "')");
            }
            error << "; the executable starts through the C runtime, which links with lld-link, but the linker "
                  << "'" << linkerName << "' is selected and does not declare the 'crt-startup' capability\n";
            return false;
        }
    }
    std::string libraryError;
    std::vector<std::filesystem::path> startupLibraries = linkLibraries;
    if (!appendCrtStartupLibraries(compilation, startupLibraries, libraryError))
    {
        // An explicit --crt-startup names its C runtime libraries itself (--link-lib).
        if (!requested)
        {
            error << "nsc: error: C/C++ library '" << origin << "' has initializers that only the C runtime startup "
                  << "runs, so the executable starts through the C runtime, but " << libraryError << '\n';
            return false;
        }
    }
    else
    {
        linkLibraries = std::move(startupLibraries);
    }
    builder.setExtraLinkLibraries(linkLibraries);
    builder.setCrtStartup(true);
    if (!requested && selectedLinker.empty() && !configuredLinkerStartsCrt)
    {
        builder.setLinkerSelection("LLD");
    }
    return true;
}

// EN: T17-005, T17-006. After a failed link, each C/C++ function the program calls that no object defines and
//     no library provides is named with its declaration. When a library defines the same C++ name with another
//     decoration, the header and the library disagree on the declaration (types, convention or qualifiers),
//     which the linker alone reports as a missing symbol.
// ES: T17-005, T17-006. Tras un enlace fallido, cada funcion C/C++ que llama el programa y que ningun objeto
//     define ni ninguna biblioteca da se nombra con su declaracion. Si una biblioteca define el mismo nombre C++
//     con otra decoracion, el encabezado y la biblioteca discrepan en la declaracion (tipos, convencion o
//     calificadores), lo que el enlazador solo informa como simbolo ausente.
static void explainMissingCppSymbols(const frontend::ProjectCompilation& compilation,
                                     std::span<const std::filesystem::path> objects,
                                     std::span<const std::filesystem::path> linkLibraries, std::ostream& error)
{
    if (compilation.oopMirModel() == nullptr)
    {
        return;
    }
    std::vector<std::string> symbols;
    for (const auto& function : compilation.oopMirModel()->functions())
    {
        if ((!function.isImportedC && !function.isCppExternal) || !function.importDllName.empty())
        {
            continue;
        }
        const auto& symbol = function.cAbiName.empty() ? function.mangledName : function.cAbiName;
        if (!symbol.empty())
        {
            symbols.push_back(symbol);
        }
    }
    // EN: R2-08 (T17-005). An imported C/C++ global variable is explained like a function: its declaration exists
    //     and no linked library defines it. A macro accessor, a constant and a DLL import are not link symbols here.
    // ES: R2-08 (T17-005). Una variable global C/C++ importada se explica como una funcion: su declaracion existe y
    //     ninguna biblioteca enlazada la define. Un accesor de macro, una constante y una importacion de DLL no son
    //     simbolos de enlace aqui.
    std::map<std::string, std::string> globals;
    for (const auto& field : compilation.oopMirModel()->staticFields())
    {
        if (!field.isCppExternal || field.cppDllImport || field.cppMacroAccessor || field.hasConstantInitializer ||
            field.storageSymbol.empty())
        {
            continue;
        }
        symbols.push_back(field.storageSymbol);
        globals.emplace(field.storageSymbol, field.debugDisplayName.empty() ? field.name : field.debugDisplayName);
    }
    std::sort(symbols.begin(), symbols.end());
    symbols.erase(std::unique(symbols.begin(), symbols.end()), symbols.end());
    if (symbols.empty())
    {
        return;
    }
    std::vector<std::pair<std::string, std::vector<std::pair<std::string, std::string>>>> missing;
    std::string inspectionError;
    if (!llvm_backend::ProjectOopObjectGenerator::findMissingLinkSymbols(objects, linkLibraries, symbols, missing,
                                                                         inspectionError))
    {
        return;
    }
    for (const auto& [symbol, sameName] : missing)
    {
        if (const auto global = globals.find(symbol); global != globals.end())
        {
            error << "nsc: error: C/C++ global variable '" << global->second << "' (symbol '" << symbol << "')"
                  << (sameName.empty() ? " is declared by the header but not defined by any linked library\n"
                                       : " is not defined with this declaration: the header and the library disagree "
                                         "on it\n");
            for (const auto& [library, other] : sameName)
            {
                error << "nsc: note: '" << library << "' defines '"
                      << llvm_backend::ProjectOopObjectGenerator::demangleSymbol(other) << "' (symbol '" << other
                      << "')\n";
            }
            continue;
        }
        std::string location;
        if (compilation.namespaceFunctionModel())
        {
            for (const auto& function : compilation.namespaceFunctionModel()->functions())
            {
                if (function.mangledName == symbol && function.cppLocation)
                {
                    location = interop::describeCppSourcePoint(*function.cppLocation);
                    break;
                }
            }
        }
        error << "nsc: error: C/C++ function '" << llvm_backend::ProjectOopObjectGenerator::demangleSymbol(symbol)
              << "' (symbol '" << symbol << "')";
        if (!location.empty())
        {
            error << ", declared at " << location << ",";
        }
        // EN: Item 1.9. A wrapper or thunk that NSC generates from the header (`__nsc_` names, macro accessors)
        //     belongs to the code emitted for the program, not to a library: its absence is an emission failure.
        // ES: Item 1.9. Un wrapper o thunk que NSC genera desde el encabezado (nombres `__nsc_`, accesores de
        //     macros) pertenece al codigo emitido para el programa, no a una biblioteca: su ausencia es un fallo de
        //     emision.
        if (symbol.find("__nsc_") != std::string::npos)
        {
            error << " is a wrapper that NSC generates from the C/C++ header, and its code was not emitted; "
                     "this is a NativeSharp compiler defect, not a missing library\n";
            continue;
        }
        if (sameName.empty())
        {
            error << " is not defined by any linked library\n";
            continue;
        }
        error << " is not defined with this declaration: the header and the library disagree on it\n";
        for (const auto& [library, other] : sameName)
        {
            error << "nsc: note: '" << library << "' defines '"
                  << llvm_backend::ProjectOopObjectGenerator::demangleSymbol(other) << "' (symbol '" << other << "')\n";
        }
    }
}

bool prepareExecutableBuilder(const frontend::ProjectCompilation& compilation,
                              const std::vector<std::filesystem::path>& extraLinkLibraries,
                              llvm_backend::DebugInformationKind debugInformation, bool incrementalLink,
                              linker::WindowsExecutableSubsystem subsystem,
                              std::vector<std::filesystem::path>& linkLibraries,
                              std::vector<std::filesystem::path>& runtimeLibraries,
                              linker::WindowsExecutableBuilder& builder, std::ostream& error)
{
    linkLibraries = extraLinkLibraries;
    std::vector<linker::ExternalImportModule> inheritedImports;
    std::string referenceError;
    if (!appendValidatedLibraryReferences(compilation, linkLibraries, runtimeLibraries, referenceError,
                                          &inheritedImports))
    {
        error << "nsc: error: precompiled library reference validation failed: " << referenceError << '\n';
        return false;
    }
    builder.setProgramObjectsVerified(true);
    builder.setRuntimeLibrary(linker::configuredWindowsRuntimeLibrary());
    builder.setSubsystem(subsystem);
    const bool crtStartup = activeExecutionScope != nullptr && activeExecutionScope->crtStartup;
    builder.setCrtStartup(crtStartup);
    if (activeExecutionScope != nullptr && activeExecutionScope->genei)
    {
        builder.setGenei(true);
    }
    builder.setDebugInformation(debugInformation);
    builder.setIncrementalLink(incrementalLink);
    std::vector<linker::ExternalImportModule> externalImports = collectExternalImports(*compilation.oopMirModel());
    ExternalImportListBuilder externalImportList(externalImports);
    for (const linker::ExternalImportModule& module : inheritedImports)
    {
        for (const std::string& symbol : module.symbols)
        {
            externalImportList.append(module.dllName, symbol);
        }
    }
    if (!validateSystemImportsWhenRequested(externalImports, error))
    {
        return false;
    }
    if (!appendCppTlsAliasedFunctionImports(compilation, runtimeLibraries, externalImports, referenceError))
    {
        error << "nsc: error: C/C++ alias imports failed: " << referenceError << '\n';
        return false;
    }
    builder.setExternalImports(std::move(externalImports));
    builder.setExtraLinkLibraries(linkLibraries);
    return true;
}

// EN: The packaged runtimes a cached bundle must restore. A runtime already present with identical contents is
//     not staged again, but it is still part of the output. A name packaged only inside private assemblies
//     (T08-D05) has no copy next to the product.
// ES: Los runtimes empaquetados que un bundle de cache debe restaurar. Un runtime ya presente con el mismo
//     contenido no se vuelve a preparar, pero sigue formando parte de la salida. Un nombre empaquetado solo
//     dentro de ensamblados privados (T08-D05) no tiene copia junto al producto.
static void addRuntimeBundleOutputs(compilation::CompilationInputManifest& manifest,
                                    std::span<const std::filesystem::path> packagedRuntimes,
                                    std::span<const std::filesystem::path> runtimeLibraries,
                                    const CppTlsRuntimeAliases& aliases)
{
    std::unordered_set<std::string> rootNames;
    std::unordered_set<std::string> isolatedNames;
    for (const std::filesystem::path& runtime : packagedRuntimes)
    {
        const std::filesystem::path relative = runtimePackageRelativePath(runtime);
        manifest.addRequiredBundleRelativeOutput(relative);
        (relative.has_parent_path() ? isolatedNames : rootNames).insert(foldedPathKey(relative.filename()));
    }
    for (const std::filesystem::path& runtime : runtimeLibraries)
    {
        const auto alias = aliases.find(foldedPathKey(runtime));
        const std::filesystem::path name = alias == aliases.end() ? runtime.filename() : pathFromUtf8(alias->second);
        const std::string key = foldedPathKey(name);
        if (isolatedNames.contains(key) && !rootNames.contains(key))
        {
            continue;
        }
        manifest.addRequiredBundleOutput(name);
    }
}

bool publishExecutableArtifact(std::string_view outputPath, const frontend::ProjectCompilation& compilation,
                               const frontend::ProjectOopMirFunction& entryFunction,
                               const llvm_backend::ProjectOopObjectBundle& objectBundle,
                               llvm_backend::LlvmOptimizationLevel optimizationLevel,
                               llvm_backend::DebugInformationKind debugInformation, bool incrementalLink,
                               std::vector<std::filesystem::path>& runtimeLibraries,
                               linker::WindowsExecutableBuilder& builder,
                               std::vector<std::filesystem::path>& packagedRuntimes, CppTlsRuntimeAliases& aliases,
                               std::ostream& error)
{
    std::string buildError;
    std::string referenceError;
    const std::filesystem::path destination = pathFromUtf8(outputPath);
    ArtifactPublisher artifactPublisher;
    ExecutablePublication publication;
    const bool publishPdb = debugInformation != llvm_backend::DebugInformationKind::None;
    if (!artifactPublisher.prepareExecutable(destination, publishPdb, incrementalLink, publication, buildError))
    {
        error << "nsc: error: executable output preflight failed: " << buildError << '\n';
        return false;
    }
    if (incrementalLink && !ArtifactPublisher::seedExecutable(publication, buildError))
    {
        error << "nsc: error: incremental-link staging failed: " << buildError << '\n';
        return false;
    }
    if (incrementalLink && publishPdb && !ArtifactPublisher::seedExecutablePdb(publication, buildError))
    {
        error << "nsc: error: incremental-link PDB staging failed: " << buildError << '\n';
        return false;
    }
    if (!measureDriverPhase("executable-build",
                            [&]
                            {
                                return builder.buildObjects(objectBundle.objectFiles(), objectBundle.combinedLlvmText(),
                                                            publication.stage, optimizationLevel,
                                                            entryFunction.mangledName, buildError);
                            }))
    {
        error << "nsc: error: OOP Windows executable generation failed: " << buildError << '\n';
        return false;
    }
    std::vector<std::filesystem::path> dynamicallyLoadedRuntimes;
    if (!appendReferencedCppRuntimes(compilation, builder.info(), runtimeLibraries, dynamicallyLoadedRuntimes,
                                     referenceError))
    {
        error << "nsc: error: C/C++ runtime selection failed: " << referenceError << '\n';
        return false;
    }
    if (!computeCppTlsRuntimeAliases(compilation, dynamicallyLoadedRuntimes, runtimeLibraries, builder.info(), aliases,
                                     referenceError))
    {
        error << "nsc: error: C/C++ runtime alias selection failed: " << referenceError << '\n';
        return false;
    }
    if (!verifyLinkedRuntimeLibraries(runtimeLibraries, builder.info(), publication.stage, dynamicallyLoadedRuntimes,
                                      referenceError))
    {
        error << "nsc: error: precompiled DLL/import-library mismatch: " << referenceError << '\n';
        return false;
    }
    std::vector<std::filesystem::path> runtimeClosure(runtimeLibraries.begin(), runtimeLibraries.end());
    if (activeExecutionScope != nullptr && !activeExecutionScope->addressSanitizerRuntime.empty())
    {
        runtimeClosure.push_back(activeExecutionScope->addressSanitizerRuntime);
    }
    if (!validateCppRuntimeDestinations(compilation, runtimeLibraries, aliases, destination.parent_path(),
                                        referenceError))
    {
        error << "nsc: error: C/C++ runtime output preflight failed: " << referenceError << '\n';
        return false;
    }
    if (!packageRuntimeClosure(runtimeClosure, dynamicallyLoadedRuntimes, aliases, publication.stage, packagedRuntimes,
                               referenceError))
    {
        removePackagedFiles(packagedRuntimes);
        error << "nsc: error: runtime packaging failed: " << referenceError << '\n';
        return false;
    }
    bool protectExistingRuntimes = false;
    if (!validatePackagedCppRuntimeDestinations(compilation, runtimeLibraries, packagedRuntimes,
                                                destination.parent_path(), protectExistingRuntimes, referenceError))
    {
        removePackagedFiles(packagedRuntimes);
        error << "nsc: error: C/C++ runtime output preflight failed: " << referenceError << '\n';
        return false;
    }
    if (publishPdb && !artifactPublisher.addExecutablePdb(publication, buildError))
    {
        error << "nsc: error: PDB output preflight failed: " << buildError << '\n';
        return false;
    }
    if (incrementalLink && !artifactPublisher.addExecutableState(publication, buildError))
    {
        error << "nsc: error: incremental-state output preflight failed: " << buildError << '\n';
        return false;
    }
    if (!artifactPublisher.addRuntimeArtifacts(destination.parent_path(), packagedRuntimes, buildError,
                                               protectExistingRuntimes))
    {
        error << "nsc: error: runtime output preflight failed: " << buildError << '\n';
        return false;
    }
    if (!artifactPublisher.commit(buildError))
    {
        error << "nsc: error: executable publication failed: " << buildError << '\n';
        return false;
    }
    return true;
}

ExitCode Driver::runProjectOopExecutableGeneration(std::string_view inputPath, std::string_view outputPath,
                                                   llvm_backend::LlvmOptimizationLevel optimizationLevel,
                                                   llvm_backend::DebugInformationKind debugInformation,
                                                   const std::vector<llvm_backend::DebugPrefixMap>& debugPrefixMaps,
                                                   llvm_backend::LinkTimeOptimizationMode linkTimeOptimization,
                                                   bool incrementalLink, linker::WindowsExecutableSubsystem subsystem,
                                                   const std::vector<std::filesystem::path>& extraLinkLibraries,
                                                   std::string_view linkerSelection, std::ostream& output,
                                                   std::ostream& error)
{
    std::string loadError;
    std::optional<compilation::CompilationInputManifest> manifest =
        loadCompilationInputManifest(pathFromUtf8(inputPath), loadError);
    if (!manifest.has_value())
    {
        error << "nsc: error: " << loadError << '\n';
        return ExitCode::CompilationError;
    }
    const std::string selectedLinker = selectDirectLinkedProductLinker(*manifest, linkerSelection, extraLinkLibraries);
    addCompilationProductIdentity(*manifest, "executable", pathFromUtf8(outputPath));
    addCompilationCodegenIdentity(*manifest, optimizationLevel, debugInformation, debugPrefixMaps,
                                  linkTimeOptimization);
    addCompilationLinkIdentity(*manifest, incrementalLink, subsystem, extraLinkLibraries, selectedLinker);
    frontend::ProjectCompilation compilation;
    compilation.setReceiverRequiresThinLtoSidecar(
        llvm_backend::ProjectOopObjectGenerator::thinLtoRuns(linkTimeOptimization, optimizationLevel));
    const frontend::ProjectOopMirFunction* entryFunction = nullptr;
    bool restored = false;
    if (!prepareExecutableProject(inputPath, *manifest, compilation, entryFunction, restored, error))
    {
        return ExitCode::CompilationError;
    }
    if (restored)
    {
        output << manifest->bundleLookup().resultOutput;
        return ExitCode::Success;
    }
    std::string codeGenerationError;
    ThinLtoLibraryLinking thinLtoLibraries;
    if (!thinLtoLibraries.collect(compilation, linkTimeOptimization, optimizationLevel, debugInformation,
                                  codeGenerationError))
    {
        error << "nsc: error: " << codeGenerationError << '\n';
        return ExitCode::CompilationError;
    }
    // The link inputs are known before code generation, so ThinLTO can keep visible exactly the
    // program symbols they need and internalize the rest (item 50).
    // Las entradas del enlace se conocen antes de generar codigo, asi que ThinLTO puede dejar visibles
    // exactamente los simbolos del programa que necesitan e internalizar el resto (punto 50).
    std::vector<std::filesystem::path> linkLibraries;
    std::vector<std::filesystem::path> runtimeLibraries;
    linker::WindowsExecutableBuilder builder;
    builder.setLinkerSelection(selectedLinker);
    std::vector<std::filesystem::path> packagedRuntimes;
    if (!prepareExecutableBuilder(compilation, extraLinkLibraries, debugInformation, incrementalLink, subsystem,
                                  linkLibraries, runtimeLibraries, builder, error))
    {
        return ExitCode::CompilationError;
    }
    builder.setMainArguments(!entryFunction->parameterTypeKeys.empty());
    if (activeExecutionScope != nullptr && !activeExecutionScope->addressSanitizerClang.empty())
    {
        builder.setAddressSanitizerClang(activeExecutionScope->addressSanitizerClang);
    }
    const std::vector<std::string> entrySymbols = {entryFunction->mangledName};
    std::optional<std::vector<std::string>> preservedSymbols =
        thinLtoLibraries.preservedSymbols(linkLibraries, entrySymbols);
    std::unique_ptr<llvm_backend::ProjectOopObjectBundle> objectBundle = generateProjectObjects(
        compilation, debugInformation, optimizationLevel, debugPrefixMaps, linkTimeOptimization, codeGenerationError,
        false, thinLtoLibraries.takeLibraries(), std::move(preservedSymbols), true, entryFunction->mangledName);
    if (objectBundle == nullptr)
    {
        error << "nsc: error: " << codeGenerationError << '\n';
        return ExitCode::CompilationError;
    }
    if (!thinLtoLibraries.replaceLinkLibraries(*objectBundle, linkLibraries, codeGenerationError))
    {
        error << "nsc: error: ThinLTO library linking failed: " << codeGenerationError << '\n';
        return ExitCode::CompilationError;
    }
    builder.setExtraLinkLibraries(linkLibraries);
    if (!selectCrtStartup(compilation, objectBundle->objectFiles(), linkLibraries, selectedLinker, builder, error))
    {
        return ExitCode::CompilationError;
    }
    builder.setRemoveUnreferencedSections(objectBundle->thinLtoInternalized());
    CppTlsRuntimeAliases aliases;
    if (!publishExecutableArtifact(outputPath, compilation, *entryFunction, *objectBundle, optimizationLevel,
                                   debugInformation, incrementalLink, runtimeLibraries, builder, packagedRuntimes,
                                   aliases, error))
    {
        explainMissingCppSymbols(compilation, objectBundle->objectFiles(), linkLibraries, error);
        return ExitCode::CompilationError;
    }
    addRuntimeBundleOutputs(*manifest, packagedRuntimes, runtimeLibraries, aliases);
    std::ostringstream resultOutput;
    printExecutableGenerationResult(*entryFunction, *objectBundle, builder, optimizationLevel, debugInformation,
                                    linkTimeOptimization, incrementalLink, subsystem, linkLibraries.size(),
                                    packagedRuntimes.size(), resultOutput);
    thinLtoLibraries.printResult(resultOutput);
    if (activeExecutionScope != nullptr && !activeExecutionScope->addressSanitizerClang.empty())
    {
        resultOutput << "address-sanitizer: enabled (precompiled libraries are not instrumented)\n";
    }
    manifest->setBundleResultOutput(resultOutput.str());
    publishCompilationBundle(*manifest);
    output << resultOutput.str();
    return ExitCode::Success;
}

#if defined(_WIN32)
namespace
{
constexpr std::string_view kReceiverContractUnknown = "NSC-RECEIVER-UNKNOWN\n";

std::filesystem::path receiverContractPath(const std::filesystem::path& library)
{
    std::filesystem::path result = library;
    result += ".nsreceiver";
    return result;
}

bool receiverContractState(const std::filesystem::path& path, bool& exists, bool& marker, std::string& error)
{
    std::error_code ec;
    exists = std::filesystem::exists(path, ec);
    if (ec)
    {
        error = "cannot inspect previous receiver contract: " + ec.message();
        return false;
    }
    marker = false;
    if (!exists)
    {
        return true;
    }
    const auto size = std::filesystem::file_size(path, ec);
    if (ec)
    {
        error = "cannot inspect previous receiver contract: " + ec.message();
        return false;
    }
    if (size != kReceiverContractUnknown.size())
    {
        return true;
    }
    std::ifstream input(path, std::ios::binary);
    if (!input)
    {
        error = "cannot read previous receiver contract";
        return false;
    }
    std::string bytes(kReceiverContractUnknown.size(), '\0');
    input.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    if (!input)
    {
        error = "cannot read previous receiver contract";
        return false;
    }
    marker = bytes == kReceiverContractUnknown;
    return true;
}

bool stageReceiverContract(const frontend::ProjectCompilation& compilation, const StaticLibraryPublication& publication,
                           const linker::CoffArchiveInfo& archive, bool previousExists, bool& staged,
                           std::string& error)
{
    staged = false;
    frontend::ReceiverContractManifest contract;
    const auto* graph = compilation.projectGraph();
    const auto* names = compilation.nameLookup();
    if (graph != nullptr && names != nullptr && graph->rootProject() != nullptr)
    {
        const auto projects = graph->projects();
        std::optional<std::size_t> root;
        for (std::size_t i = 0; i < projects.size(); ++i)
        {
            if (&projects[i] == graph->rootProject())
            {
                root = i;
                break;
            }
        }
        if (root.has_value())
        {
            for (std::size_t i = 0; i < names->namedTypes().size(); ++i)
            {
                const auto proof = frontend::inspectImplicitLifecycleEvidence(compilation, i, *root);
                if (!proof.has_value())
                {
                    continue;
                }
                if (std::ranges::find(archive.symbolNames, proof->constructorSymbol) == archive.symbolNames.end() ||
                    std::ranges::find(archive.symbolNames, proof->objectDestructionSymbol) == archive.symbolNames.end())
                {
                    continue;
                }
                frontend::ReceiverContractRecord constructor{frontend::ReceiverContractKind::Constructor,
                                                             proof->typeIdentity};
                frontend::ReceiverContractRecord destructor{frontend::ReceiverContractKind::Destructor,
                                                            proof->typeIdentity};
                if (frontend::validReceiverContractRecord(constructor) &&
                    frontend::validReceiverContractRecord(destructor))
                {
                    contract.records.push_back(std::move(constructor));
                    contract.records.push_back(std::move(destructor));
                }
            }
        }
    }
    std::ranges::sort(contract.records, frontend::receiverContractRecordLess);
    std::string bytes;
    if (!contract.records.empty())
    {
        std::uintmax_t size = 0;
        if (!basic::sha256File(publication.stage, contract.libraryDigest, size, error) ||
            !basic::sha256File(publication.metadataStage, contract.metadataDigest, size, error))
        {
            return false;
        }
        const auto encoded = frontend::encodeReceiverContractManifest(contract);
        if (encoded.has_value())
        {
            bytes.assign(encoded->begin(), encoded->end());
        }
    }
    // No complete representable proof: invalidate only an existing sidecar.
    if (bytes.empty() && previousExists)
    {
        bytes = kReceiverContractUnknown;
    }
    if (bytes.empty())
    {
        return true;
    }
    std::ofstream output(publication.receiverContractStage, std::ios::binary | std::ios::trunc);
    if (!output)
    {
        error = "cannot stage receiver contract";
        return false;
    }
    output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    output.close();
    if (!output)
    {
        error = "cannot finish receiver contract";
        return false;
    }
    staged = true;
    return true;
}
} // namespace
#endif

bool prepareStaticLibraryProject(std::string_view inputPath, compilation::CompilationInputManifest& manifest,
                                 frontend::ProjectCompilation& compilation,
                                 std::vector<std::filesystem::path>& referencedLibraries,
                                 std::vector<std::filesystem::path>& runtimeLibraries,
                                 std::vector<linker::ExternalImportModule>& inheritedImports, bool& restored,
                                 std::ostream& error)
{
    configureProjectExecution(compilation);
    std::string loadError;
    if (!measureDriverPhase("precompiled-metadata",
                            [&]
                            {
                                return configurePrecompiledModules(manifest, compilation, loadError, true);
                            }))
    {
        error << "nsc: error: " << loadError << '\n';
        if (!compilation.diagnostics().diagnostics().empty())
        {
            diagnostics::DiagnosticRenderer(compilation.sourceManager()).renderAll(compilation.diagnostics(), error);
        }
        return false;
    }
    if (!restoreCompilationBundle(manifest, restored, loadError))
    {
        error << "nsc: error: compilation bundle restore failed: " << loadError << '\n';
        return false;
    }
    if (restored)
    {
        return true;
    }
    if (!compilation.compileProjectOopMir(pathFromUtf8(inputPath), loadError))
    {
        compilation.describeUnreportedFailure(loadError);
        if (!loadError.empty())
        {
            error << "nsc: error: " << loadError << '\n';
        }
        if (compilation.diagnostics().hasErrors())
        {
            diagnostics::DiagnosticRenderer renderer(compilation.sourceManager());
            renderer.renderAll(compilation.diagnostics(), error);
        }
        return false;
    }
    // EN: LKF-108. A successful build still shows its warnings (for example stackalloc in a loop);
    //     only a failed one rendered diagnostics before.
    // ES: LKF-108. Una compilacion correcta tambien muestra sus advertencias (por ejemplo stackalloc
    //     en un bucle); antes solo una fallida mostraba diagnosticos.
    if (compilation.diagnostics().warningCount() != 0U)
    {
        diagnostics::DiagnosticRenderer renderer(compilation.sourceManager());
        renderer.renderAll(compilation.diagnostics(), error);
    }
    if (compilation.projectGraph() == nullptr || compilation.nameLookup() == nullptr ||
        compilation.memberModel() == nullptr || compilation.oopMirModel() == nullptr)
    {
        error << "nsc: error: Stage 46 static-library compilation did not produce required models\n";
        return false;
    }
    const compilation::Project* rootProject = compilation.projectGraph()->rootProject();
    if (rootProject == nullptr || rootProject->outputKind() != compilation::ProjectOutputKind::Library)
    {
        error << "nsc: error: --emit-project-oop-lib requires root OutputType Library or StaticLibrary\n";
        return false;
    }
    std::string referenceError;
    if (!appendValidatedLibraryReferences(compilation, referencedLibraries, runtimeLibraries, referenceError,
                                          &inheritedImports))
    {
        error << "nsc: error: precompiled library reference validation failed: " << referenceError << '\n';
        return false;
    }
    return true;
}

bool stageCppStaticDependencies(const frontend::ProjectCompilation& compilation,
                                const StaticLibraryPublication& publication, ArtifactPublisher& publisher,
                                std::string& error)
{
    interop::LibraryMetadataCodec codec;
    interop::LibraryMetadata metadata;
    if (!codec.read(publication.metadataStage, metadata, error))
    {
        return false;
    }
    if (metadata.cppBinaryDependencies.empty())
    {
        return true;
    }
    std::vector<interop::LibraryMetadataCppBinaryDependency> current;
    if (!interop::collectCppGraphBinaryMetadataDependencies(*compilation.projectGraph(), current, error))
    {
        return false;
    }
    if (current != metadata.cppBinaryDependencies)
    {
        error = "C/C++ binary dependencies changed after metadata generation";
        return false;
    }
    std::unordered_map<std::string, const interop::LibraryMetadataCppBinaryDependency*> declaredRuntimes;
    for (const auto& record : current)
    {
        if (!record.runtimeFileName.empty())
        {
            declaredRuntimes.emplace(foldedName(record.runtimeFileName), &record);
        }
    }
    for (const auto& project : compilation.projectGraph()->projects())
    {
        for (const auto& reference : project.cppLibraryReferences())
        {
            if (reference.runtimePath.empty())
            {
                continue;
            }
            linker::PeExecutableVerifier verifier;
            if (!verifier.verifyDynamicLibrary(reference.runtimePath))
            {
                error = "invalid C/C++ runtime '" + reference.runtimePath.string() + "': " + verifier.error();
                return false;
            }
            for (const auto& imported : verifier.info().importedLibraries)
            {
                const auto leaf = pathFromUtf8(imported);
                if (leaf.empty() || leaf != leaf.filename() || leaf.has_root_name())
                {
                    error = "invalid DLL import name in C/C++ runtime: " + imported;
                    return false;
                }
                const auto sibling = reference.runtimePath.parent_path() / leaf;
                std::error_code siblingError;
                const bool present = std::filesystem::is_regular_file(sibling, siblingError);
                if (siblingError && siblingError != std::errc::no_such_file_or_directory)
                {
                    error = "cannot inspect C/C++ runtime dependency: " + siblingError.message();
                    return false;
                }
                if (!present)
                {
                    continue;
                }
                const auto found = declaredRuntimes.find(foldedName(imported));
                if (found == declaredRuntimes.end())
                {
                    error = "C/C++ runtime dependency must be declared for publication: " + imported;
                    return false;
                }
                basic::Sha256Digest digest{};
                std::uintmax_t size = 0;
                if (!basic::sha256File(sibling, digest, size, error))
                {
                    return false;
                }
                if (size != found->second->runtimeSize || digest != found->second->runtimeDigest)
                {
                    error = "C/C++ runtime dependency differs from declared runtime: " + imported;
                    return false;
                }
            }
        }
    }
    std::error_code ec;
    const auto outputDirectory = std::filesystem::absolute(publication.destination, ec).parent_path();
    if (ec)
    {
        error = "cannot resolve static-library output directory: " + ec.message();
        return false;
    }
    std::unordered_set<std::string> reserved;
    for (const auto& path : {publication.destination, publication.headerDestination, publication.metadataDestination,
                             publication.productSidecarDestination, publication.thinLtoSidecarDestination})
    {
        reserved.insert(foldedPathKey(outputDirectory / path.filename()));
    }
    std::unordered_set<std::string> stagedNames;
    std::vector<std::filesystem::path> staged;
    const auto stageArtifact =
        [&](const std::filesystem::path& source, std::uint64_t expectedSize, const basic::Sha256Digest& expectedDigest)
    {
        const auto destination = outputDirectory / source.filename();
        const auto key = foldedPathKey(destination);
        if (reserved.contains(key))
        {
            error = "C/C++ binary dependency conflicts with a NativeSharp product: " + destination.string();
            return false;
        }
        if (!stagedNames.insert(key).second)
        {
            return true;
        }
        const auto stage = publication.stage.parent_path() / "cpp-static-dependencies" / source.filename();
        if (!basic::seedArtifactStage(source, stage, error))
        {
            return false;
        }
        basic::Sha256Digest digest{};
        std::uintmax_t size = 0;
        if (!basic::sha256File(stage, digest, size, error))
        {
            return false;
        }
        if (size != expectedSize || digest != expectedDigest)
        {
            error = "C/C++ binary dependency changed while being staged: " + source.string();
            return false;
        }
        staged.push_back(stage);
        return true;
    };
    std::size_t index = 0;
    for (const auto& project : compilation.projectGraph()->projects())
    {
        for (const auto& reference : project.cppLibraryReferences())
        {
            if (reference.libraryPath.empty())
            {
                continue;
            }
            const auto& record = current[index++];
            if (!stageArtifact(reference.libraryPath, record.librarySize, record.libraryDigest))
            {
                return false;
            }
            if (!reference.runtimePath.empty() &&
                !stageArtifact(reference.runtimePath, record.runtimeSize, record.runtimeDigest))
            {
                return false;
            }
        }
    }
    return publisher.addRuntimeArtifacts(outputDirectory, staged, error, true);
}

bool publishStaticLibraryArtifact(std::string_view outputPath, const frontend::ProjectCompilation& compilation,
                                  const llvm_backend::ProjectOopObjectBundle& objectBundle,
                                  std::span<const std::filesystem::path> referencedLibraries,
                                  std::span<const linker::ExternalImportModule> inheritedImports,
                                  llvm_backend::LlvmOptimizationLevel optimizationLevel,
                                  linker::WindowsLibraryBuilder& builder, StaticLibraryPublication& publication,
                                  bool previousReceiverContract, std::ostream& error)
{
    builder.setProgramObjectsVerified(true);
    builder.setRuntimeLibrary(linker::configuredWindowsRuntimeLibrary());
    std::vector<linker::ExternalImportModule> externalImports = collectExternalImports(*compilation.oopMirModel());
    ExternalImportListBuilder externalImportList(externalImports);
    for (const linker::ExternalImportModule& module : inheritedImports)
    {
        for (const std::string& symbol : module.symbols)
        {
            externalImportList.append(module.dllName, symbol);
        }
    }
    builder.setExternalImports(std::move(externalImports));
    builder.setExtraLinkLibraries(
        std::vector<std::filesystem::path>(referencedLibraries.begin(), referencedLibraries.end()));
    std::string buildError;
    ArtifactPublisher artifactPublisher;
    if (!artifactPublisher.prepareStaticLibrary(pathFromUtf8(outputPath), publication, buildError))
    {
        error << "nsc: error: static-library output preflight failed: " << buildError << '\n';
        return false;
    }
    if (!measureDriverPhase("static-library-build",
                            [&]
                            {
                                return builder.buildStaticObjects(objectBundle.objectFiles(), publication.stage,
                                                                  optimizationLevel, buildError);
                            }))
    {
        error << "nsc: error: NativeSharp static-library generation failed: " << buildError << '\n';
        return false;
    }
    interop::CHeaderGenerator headerGenerator;
    std::string headerError;
    if (!measureDriverPhase("host-header",
                            [&]
                            {
                                return headerGenerator.writeHeader(compilation, publication.headerStage, headerError);
                            }))
    {
        error << "nsc: error: Stage 48.1 static-library C header generation failed: " << headerError << '\n';
        return false;
    }
    std::string metadataError;
    if (!measureDriverPhase("library-metadata",
                            [&]
                            {
                                return writeVerifiedLibraryMetadata(compilation, publication.metadataStage,
                                                                    metadataError);
                            }))
    {
        error << "nsc: error: Stage 48.2 static-library metadata generation failed: " << metadataError << '\n';
        return false;
    }
    publishPrecompiledSnapshot(compilation, publication.metadataStage);
    // Sidecar v3 carries generated native objects alongside bitcode; otherwise
    // the writer keeps the existing v2 representation.
#if defined(_WIN32)
    if (!stageReceiverContract(compilation, publication, builder.archiveInfo(), previousReceiverContract,
                               publication.receiverContractStaged, buildError) ||
        (publication.receiverContractStaged &&
         !artifactPublisher.addStaticLibraryReceiverContract(publication, buildError)))
    {
        error << "nsc: error: static-library receiver contract staging failed: " << buildError << '\n';
        return false;
    }
#else
    (void)previousReceiverContract;
#endif
    if (!objectBundle.thinLtoUnitBitcode().empty())
    {
        // The sidecar binds the staged .lib and .nsmeta, so it is written after both (item 48).
        // El sidecar liga la .lib y la .nsmeta en staging, asi que se escribe despues de ambas.
        if (!ThinLtoLibraryLinking::writeSidecar(objectBundle, compilation, publication.stage,
                                                 publication.metadataStage, publication.thinLtoSidecarStage,
                                                 buildError) ||
            !artifactPublisher.addStaticLibraryThinLtoSidecar(publication, buildError))
        {
            error << "nsc: error: static-library ThinLTO sidecar generation failed: " << buildError << '\n';
            return false;
        }
        publication.thinLtoSidecarStaged = true;
    }
    if (!stageCppStaticDependencies(compilation, publication, artifactPublisher, buildError))
    {
        error << "nsc: error: C/C++ static dependency staging failed: " << buildError << '\n';
        return false;
    }
    if (!artifactPublisher.commit(buildError))
    {
        error << "nsc: error: static-library publication failed: " << buildError << '\n';
        return false;
    }
    if (!publication.thinLtoSidecarStaged)
    {
        // A sidecar left by an earlier ThinLTO build would only be rejected; remove it anyway.
        // Un sidecar de un build ThinLTO anterior solo seria rechazado; se borra de todos modos.
        std::error_code staleError;
        std::filesystem::remove(publication.thinLtoSidecarDestination, staleError);
        // EN: LKF-246: the stale sidecar is harmless (its fingerprints reject it) but a removal
        //     that failed is reported instead of silently ignored.
        // ES: LKF-246: el sidecar viejo no hace daño (sus huellas lo rechazan), pero una eliminación
        //     fallida se informa en lugar de ignorarse.
        if (staleError)
        {
            error << "nsc: warning: stale ThinLTO sidecar '" << publication.thinLtoSidecarDestination.string()
                  << "' could not be removed: " << staleError.message() << '\n';
        }
    }
    return true;
}

void printStaticLibraryGenerationResult(const llvm_backend::ProjectOopObjectBundle& objectBundle,
                                        const linker::WindowsLibraryBuilder& builder,
                                        const StaticLibraryPublication& publication,
                                        llvm_backend::LlvmOptimizationLevel optimizationLevel,
                                        llvm_backend::DebugInformationKind debugInformation,
                                        llvm_backend::LinkTimeOptimizationMode linkTimeOptimization,
                                        std::size_t referencedLibraryCount, std::ostream& output)
{
    output << "project OOP static library emission: ok\n"
           << "format: COFF archive (.lib)\n"
           << "machine-members: AMD64 COFF\n"
           << "optimization: " << llvm_backend::llvmOptimizationLevelName(optimizationLevel) << '\n'
           << "debug-information: " << llvm_backend::debugInformationKindName(debugInformation) << '\n'
           << "link-time-optimization: " << llvm_backend::linkTimeOptimizationModeName(linkTimeOptimization) << '\n'
           << "code-units: " << objectBundle.codeUnitCount() << '\n'
           << "artifact-cache-hits: " << objectBundle.cacheHitCount() << '\n'
           << "artifact-cache-misses: " << objectBundle.cacheMissCount() << '\n'
           << "runtime-object-cache: "
           << (!builder.runtimeObjectCacheAttempted() ? "disabled-or-external"
                                                      : (builder.reusedRuntimeObject() ? "hit" : "miss"))
           << '\n'
           << "static-archive-cache: "
           << (!builder.staticArchiveCacheAttempted() ? "disabled" : (builder.reusedStaticArchive() ? "hit" : "miss"))
           << '\n'
           << "thinlto-summaries: " << objectBundle.thinLtoSummaryCount() << '\n'
           << "thinlto-index: "
           << (objectBundle.thinLtoIndexDigest().empty() ? "none" : objectBundle.thinLtoIndexDigest()) << '\n'
           << "thinlto-imports: " << objectBundle.thinLtoImportCount() << '\n'
           << "thinlto-cached-backends: " << objectBundle.thinLtoCachedBackendCount() << '\n'
           << "debug-companion: "
           << (debugInformation == llvm_backend::DebugInformationKind::None ? "none"
                                                                            : "CodeView in COFF archive members")
           << '\n'
           << "library-references: " << referencedLibraryCount << '\n'
           << "archive-members: " << builder.archiveInfo().memberCount << '\n'
           << "host-header: " << pathToUtf8(publication.headerDestination) << '\n'
           << "library-metadata: " << pathToUtf8(publication.metadataDestination) << '\n';
    if (publication.thinLtoSidecarStaged)
    {
        output << "thinlto-library-sidecar: " << pathToUtf8(publication.thinLtoSidecarDestination) << '\n';
    }
    if (activeExecutionScope != nullptr && activeExecutionScope->reportTiming)
    {
        appendCodeUnitTelemetry(output, objectBundle);
    }
}

ExitCode Driver::runProjectOopStaticLibraryGeneration(std::string_view inputPath, std::string_view outputPath,
                                                      llvm_backend::LlvmOptimizationLevel optimizationLevel,
                                                      llvm_backend::DebugInformationKind debugInformation,
                                                      const std::vector<llvm_backend::DebugPrefixMap>& debugPrefixMaps,
                                                      llvm_backend::LinkTimeOptimizationMode linkTimeOptimization,
                                                      std::string_view linkerSelection, std::ostream& output,
                                                      std::ostream& error)
{
    bool previousReceiverContract = false;
#if defined(_WIN32)
    const std::filesystem::path receiverOutput = pathFromUtf8(outputPath);
    std::error_code receiverError;
    const auto absoluteOutput = std::filesystem::absolute(receiverOutput, receiverError);
    if (receiverError)
    {
        error << "nsc: error: cannot resolve static-library destination: " << receiverError.message() << '\n';
        return ExitCode::CompilationError;
    }
    std::filesystem::create_directories(absoluteOutput.parent_path(), receiverError);
    if (receiverError)
    {
        error << "nsc: error: cannot prepare static-library destination: " << receiverError.message() << '\n';
        return ExitCode::CompilationError;
    }
    contract_lock_prototype::ProductLock receiverLock;
    if (!receiverLock.acquire(receiverOutput, true))
    {
        error << "nsc: error: cannot acquire static-library receiver-contract lock\n";
        return ExitCode::CompilationError;
    }
    bool previousReceiverMarker = false;
    std::string receiverStateError;
    if (!receiverContractState(receiverContractPath(receiverOutput), previousReceiverContract, previousReceiverMarker,
                               receiverStateError))
    {
        error << "nsc: error: " << receiverStateError << '\n';
        return ExitCode::CompilationError;
    }
#endif
    std::string loadError;
    std::optional<compilation::CompilationInputManifest> manifest =
        loadCompilationInputManifest(pathFromUtf8(inputPath), loadError);
    if (!manifest.has_value())
    {
        error << "nsc: error: " << loadError << '\n';
        return ExitCode::CompilationError;
    }
    addCompilationProductIdentity(*manifest, "static-library", pathFromUtf8(outputPath));
#if defined(_WIN32)
    // The bundle must not reuse entries created before receiver sidecars were
    // part of the product. This is a cache identity, not a language version.
    manifest->addIdentityField("receiver-contract-transport", "implicit-root-v1");
    if (previousReceiverContract && !previousReceiverMarker)
    {
        manifest->addRequiredBundleOutput(receiverContractPath(receiverOutput));
    }
#endif
    addCompilationCodegenIdentity(*manifest, optimizationLevel, debugInformation, debugPrefixMaps,
                                  linkTimeOptimization);
    addCompilationLinkToolIdentity(*manifest, linkerSelection);
    frontend::ProjectCompilation compilation;
    compilation.setReceiverRequiresThinLtoSidecar(
        llvm_backend::ProjectOopObjectGenerator::thinLtoRuns(linkTimeOptimization, optimizationLevel));
    std::vector<std::filesystem::path> referencedLibraries;
    std::vector<std::filesystem::path> runtimeLibraries;
    std::vector<linker::ExternalImportModule> inheritedImports;
    bool restored = false;
    if (!prepareStaticLibraryProject(inputPath, *manifest, compilation, referencedLibraries, runtimeLibraries,
                                     inheritedImports, restored, error))
    {
        return ExitCode::CompilationError;
    }
    if (restored)
    {
        output << manifest->bundleLookup().resultOutput;
        return ExitCode::Success;
    }

    // A static library publishes a ThinLTO sidecar only when its archive holds exactly the objects of
    // its units, that is, with the NativeSharp runtime configured as a separate library (item 48).
    // Una biblioteca estatica publica sidecar ThinLTO solo cuando su archivo contiene exactamente los
    // objetos de sus unidades, es decir, con el runtime de NativeSharp configurado aparte (punto 48).
    const bool captureThinLtoUnits =
        llvm_backend::ProjectOopObjectGenerator::thinLtoRuns(linkTimeOptimization, optimizationLevel) &&
        !linker::configuredWindowsRuntimeLibrary().empty();
    std::string codeGenerationError;
    std::unique_ptr<llvm_backend::ProjectOopObjectBundle> objectBundle =
        generateProjectObjects(compilation, debugInformation, optimizationLevel, debugPrefixMaps, linkTimeOptimization,
                               codeGenerationError, captureThinLtoUnits);
    if (objectBundle == nullptr)
    {
        error << "nsc: error: " << codeGenerationError << '\n';
        return ExitCode::CompilationError;
    }

    linker::WindowsLibraryBuilder builder;
    builder.setLinkerSelection(std::string(linkerSelection));
    if (activeExecutionScope != nullptr && activeExecutionScope->genei)
    {
        builder.setGenei(true);
    }
    StaticLibraryPublication publication;
    if (!publishStaticLibraryArtifact(outputPath, compilation, *objectBundle, referencedLibraries, inheritedImports,
                                      optimizationLevel, builder, publication, previousReceiverContract, error))
    {
        return ExitCode::CompilationError;
    }
#if defined(_WIN32)
    if (publication.receiverContractStaged)
    {
        manifest->addRequiredBundleOutput(publication.receiverContractDestination);
    }
#endif
    std::ostringstream resultOutput;
    printStaticLibraryGenerationResult(*objectBundle, builder, publication, optimizationLevel, debugInformation,
                                       linkTimeOptimization, referencedLibraries.size(), resultOutput);
    manifest->setBundleResultOutput(resultOutput.str());
    publishCompilationBundle(*manifest);
    output << resultOutput.str();
    return ExitCode::Success;
}

bool prepareDynamicLibraryProject(std::string_view inputPath, compilation::CompilationInputManifest& manifest,
                                  frontend::ProjectCompilation& compilation, bool& restored, std::ostream& error)
{
    configureProjectExecution(compilation);
    std::string loadError;
    if (!measureDriverPhase("precompiled-metadata",
                            [&]
                            {
                                return configurePrecompiledModules(manifest, compilation, loadError, true);
                            }))
    {
        error << "nsc: error: " << loadError << '\n';
        if (!compilation.diagnostics().diagnostics().empty())
        {
            diagnostics::DiagnosticRenderer(compilation.sourceManager()).renderAll(compilation.diagnostics(), error);
        }
        return false;
    }
    if (!restoreCompilationBundle(manifest, restored, loadError))
    {
        error << "nsc: error: compilation bundle restore failed: " << loadError << '\n';
        return false;
    }
    if (restored)
    {
        return true;
    }
    if (!compilation.compileProjectOopMir(pathFromUtf8(inputPath), loadError))
    {
        compilation.describeUnreportedFailure(loadError);
        if (!loadError.empty())
        {
            error << "nsc: error: " << loadError << '\n';
        }
        if (compilation.diagnostics().hasErrors())
        {
            diagnostics::DiagnosticRenderer renderer(compilation.sourceManager());
            renderer.renderAll(compilation.diagnostics(), error);
        }
        return false;
    }
    // EN: LKF-108. A successful build still shows its warnings (for example stackalloc in a loop);
    //     only a failed one rendered diagnostics before.
    // ES: LKF-108. Una compilacion correcta tambien muestra sus advertencias (por ejemplo stackalloc
    //     en un bucle); antes solo una fallida mostraba diagnosticos.
    if (compilation.diagnostics().warningCount() != 0U)
    {
        diagnostics::DiagnosticRenderer renderer(compilation.sourceManager());
        renderer.renderAll(compilation.diagnostics(), error);
    }
    if (compilation.projectGraph() == nullptr || compilation.nameLookup() == nullptr ||
        compilation.memberModel() == nullptr || compilation.oopMirModel() == nullptr)
    {
        error << "nsc: error: Stage 47 DLL compilation did not produce required models\n";
        return false;
    }
    const compilation::Project* rootProject = compilation.projectGraph()->rootProject();
    if (rootProject == nullptr || rootProject->outputKind() != compilation::ProjectOutputKind::SharedLibrary)
    {
        error << "nsc: error: --emit-project-oop-dll requires root OutputType SharedLibrary\n";
        return false;
    }
    return true;
}

void collectDynamicMethodExports(const frontend::ProjectCompilation& compilation,
                                 std::span<const frontend::NamedTypeDeclaration> types,
                                 std::span<const frontend::ClassMemberSymbol> members, std::size_t rootProjectOrdinal,
                                 std::vector<std::string>& exportSymbols)
{
    // EN: T08-D19: non-public members named by published templates are part of the consumable surface.
    // ES: T08-D19: los miembros no publicos que nombran las plantillas publicadas son parte de la superficie.
    const auto templateDependencies =
        interop::metadata_detail::templateDependencyMemberOrdinals(compilation, rootProjectOrdinal);
    for (const frontend::ProjectOopMirFunction& function : compilation.oopMirModel()->functions())
    {
        if (function.isLambda || function.destructor || function.declaringTypeOrdinal >= types.size())
        {
            continue;
        }
        // EN: Item 2.8. The constructors and methods of an imported C/C++ type belong to the C/C++ library, or to
        //     the code NSC emits for it; a NativeSharp DLL that uses the type does not export them.
        // ES: Item 2.8. Los constructores y metodos de un tipo C/C++ importado son de la biblioteca C/C++, o del
        //     codigo que NSC emite para ella; una DLL NativeSharp que usa el tipo no los exporta.
        if (function.isCppExternal || function.isImportedC)
        {
            continue;
        }
        const frontend::NamedTypeDeclaration& type = types[function.declaringTypeOrdinal];
        if (function.isSyntheticImplicitConstructor)
        {
            if (type.projectOrdinal == rootProjectOrdinal &&
                isPubliclyReachableNamedType(types, function.declaringTypeOrdinal))
            {
                exportSymbols.push_back(function.mangledName);
            }
            continue;
        }
        if (function.memberOrdinal >= members.size())
        {
            continue;
        }
        const frontend::ClassMemberSymbol& member = members[function.memberOrdinal];
        const bool isDispatchSlotMethod = member.kind == frontend::ClassMemberKind::Method &&
                                          (member.isVirtual || member.isOverride || member.isAbstract);
        if (type.projectOrdinal != rootProjectOrdinal ||
            !isPubliclyReachableNamedType(types, function.declaringTypeOrdinal) ||
            (!hasConsumerCallableAccessibility(member.accessibility) &&
             !templateDependencies.contains(function.memberOrdinal) && !isDispatchSlotMethod))
        {
            continue;
        }
        if (function.constructor)
        {
            exportSymbols.push_back(function.mangledName);
            continue;
        }
        if (member.kind != frontend::ClassMemberKind::Method ||
            (!member.isStatic && type.kind != frontend::NamedTypeDeclarationKind::Struct &&
             type.kind != frontend::NamedTypeDeclarationKind::Class &&
             type.kind != frontend::NamedTypeDeclarationKind::Interface) ||
            member.isAbstract || member.isCompilerGenerated || (member.isExternC && !member.isExportedC))
        {
            continue;
        }
        exportSymbols.push_back(function.mangledName);
        if (member.isExportedC)
        {
            exportSymbols.push_back(member.cAbiName);
        }
    }
}

void collectDynamicNamespaceExports(const frontend::ProjectCompilation& compilation, std::size_t rootProjectOrdinal,
                                    std::vector<std::string>& exportSymbols)
{
    if (compilation.namespaceFunctionModel() == nullptr)
    {
        return;
    }
    const auto namespaceFunctions = compilation.namespaceFunctionModel()->functions();
    for (const frontend::ProjectOopMirFunction& function : compilation.oopMirModel()->functions())
    {
        if (!function.namespaceFunctionOrdinal.has_value() ||
            *function.namespaceFunctionOrdinal >= namespaceFunctions.size())
        {
            continue;
        }
        const frontend::NamespaceFunctionSymbol& symbol = namespaceFunctions[*function.namespaceFunctionOrdinal];
        if (symbol.projectOrdinal != rootProjectOrdinal ||
            symbol.accessibility != frontend::NamespaceFunctionAccessibility::Public || function.isImportedC ||
            function.isImportedNative)
        {
            continue;
        }
        exportSymbols.push_back(function.mangledName);
        if (function.isExportedC && !function.cAbiName.empty())
        {
            exportSymbols.push_back(function.cAbiName);
        }
    }
}

void collectDynamicLayoutExports(const frontend::ProjectCompilation& compilation,
                                 std::span<const frontend::NamedTypeDeclaration> types, std::size_t rootProjectOrdinal,
                                 std::vector<std::string>& exportSymbols)
{
    for (const frontend::ProjectOopMirDispatchTable& table : compilation.oopMirModel()->dispatchTables())
    {
        if (table.isImported || table.typeOrdinal >= types.size())
        {
            continue;
        }
        const frontend::NamedTypeDeclaration& type = types[table.typeOrdinal];
        if (type.projectOrdinal == rootProjectOrdinal && !type.isStatic &&
            isPubliclyReachableNamedType(types, table.typeOrdinal))
        {
            exportSymbols.push_back(table.descriptorAccessorName);
        }
    }
    for (const frontend::ProjectOopMirStructLayout& layout : compilation.oopMirModel()->structLayouts())
    {
        if (layout.isImported || !layout.requiresDrop || layout.dropGlueEntryName.empty() ||
            layout.typeOrdinal >= types.size())
        {
            continue;
        }
        const frontend::NamedTypeDeclaration& type = types[layout.typeOrdinal];
        if (type.projectOrdinal == rootProjectOrdinal && isPubliclyReachableNamedType(types, layout.typeOrdinal))
        {
            exportSymbols.push_back(layout.dropGlueEntryName);
        }
    }
}

void collectDynamicStateExports(const frontend::ProjectCompilation& compilation,
                                std::span<const frontend::NamedTypeDeclaration> types,
                                std::span<const frontend::ClassMemberSymbol> members, std::size_t rootProjectOrdinal,
                                std::vector<std::string>& exportSymbols)
{
    const auto templateDependencies =
        interop::metadata_detail::templateDependencyMemberOrdinals(compilation, rootProjectOrdinal);
    for (const frontend::ProjectOopMirStaticField& field : compilation.oopMirModel()->staticFields())
    {
        if (field.isImported || field.isConst || field.declaringTypeOrdinal >= types.size() ||
            field.memberOrdinal >= members.size())
        {
            continue;
        }
        const frontend::NamedTypeDeclaration& type = types[field.declaringTypeOrdinal];
        const frontend::ClassMemberSymbol& member = members[field.memberOrdinal];
        // Item 2.8: a static member of an imported C/C++ type is the library's storage, not a DLL export.
        //     / Un miembro static de un tipo C/C++ importado es almacenamiento de la biblioteca.
        if (member.isCppExternal || member.isImportedC)
        {
            continue;
        }
        if (type.projectOrdinal == rootProjectOrdinal &&
            isPubliclyReachableNamedType(types, field.declaringTypeOrdinal) &&
            (hasConsumerCallableAccessibility(member.accessibility) ||
             templateDependencies.contains(field.memberOrdinal)))
        {
            exportSymbols.push_back(field.accessorName);
        }
    }
    if (compilation.namespaceFunctionModel() == nullptr)
    {
        return;
    }
    for (const frontend::NamespaceStateSymbol& state : compilation.namespaceFunctionModel()->states())
    {
        if (state.projectOrdinal == rootProjectOrdinal &&
            state.accessibility == frontend::NamespaceFunctionAccessibility::Public && !state.isConst &&
            !state.isPrecompiled && !state.isCppExternal)
        {
            exportSymbols.push_back("__nsc_get_" + state.storageName);
        }
    }
}

bool hasDynamicPublicMetadataSurface(const frontend::ProjectCompilation& compilation,
                                     std::span<const frontend::NamedTypeDeclaration> types,
                                     std::size_t rootProjectOrdinal)
{
    const bool hasPublicType = std::ranges::any_of(
        types,
        [&](const auto& type)
        {
            return type.projectOrdinal == rootProjectOrdinal &&
                   isPubliclyReachableNamedType(types, static_cast<std::size_t>(&type - types.data()));
        });
    const bool hasPublicFunction =
        compilation.namespaceFunctionModel() != nullptr &&
        std::ranges::any_of(compilation.namespaceFunctionModel()->functions(),
                            [&](const auto& function)
                            {
                                return function.projectOrdinal == rootProjectOrdinal &&
                                       function.accessibility == frontend::NamespaceFunctionAccessibility::Public &&
                                       !function.isPrecompiled;
                            });
    const bool hasPublicState =
        compilation.namespaceFunctionModel() != nullptr &&
        std::ranges::any_of(compilation.namespaceFunctionModel()->states(),
                            [&](const auto& state)
                            {
                                return state.projectOrdinal == rootProjectOrdinal &&
                                       state.accessibility == frontend::NamespaceFunctionAccessibility::Public &&
                                       !state.isPrecompiled;
                            });
    const bool hasPublicGeneric =
        compilation.genericModel() != nullptr &&
        std::ranges::any_of(compilation.genericModel()->templates(),
                            [&](const auto& generic)
                            {
                                if (generic.projectOrdinal != rootProjectOrdinal || generic.syntax == nullptr)
                                {
                                    return false;
                                }
                                return generic.kind == frontend::GenericTemplateKind::Method
                                           ? generic.syntax->hasModifier(lexer::TokenKind::KwPublic)
                                           : generic.syntax->tokenKind() == lexer::TokenKind::KwPublic;
                            });
    return hasPublicType || hasPublicFunction || hasPublicState || hasPublicGeneric;
}

bool collectDynamicLibraryExports(const frontend::ProjectCompilation& compilation,
                                  std::vector<std::string>& exportSymbols, std::ostream& error)
{
    const auto types = compilation.nameLookup()->namedTypes();
    const auto members = compilation.memberModel()->members();
    const std::size_t rootProjectOrdinal = compilation.projectGraph()->projects().size() - 1;
    collectDynamicMethodExports(compilation, types, members, rootProjectOrdinal, exportSymbols);
    collectDynamicNamespaceExports(compilation, rootProjectOrdinal, exportSymbols);
    collectDynamicLayoutExports(compilation, types, rootProjectOrdinal, exportSymbols);
    collectDynamicStateExports(compilation, types, members, rootProjectOrdinal, exportSymbols);
    std::sort(exportSymbols.begin(), exportSymbols.end());
    exportSymbols.erase(std::unique(exportSymbols.begin(), exportSymbols.end()), exportSymbols.end());
    if (!exportSymbols.empty() || hasDynamicPublicMetadataSurface(compilation, types, rootProjectOrdinal))
    {
        return true;
    }
    error << "nsc: error: NativeSharp DLL requires at least one publishable "
             "public type or method in the root project\n";
    return false;
}

bool prepareDynamicLibraryBuilder(const frontend::ProjectCompilation& compilation,
                                  const std::vector<std::filesystem::path>& extraLinkLibraries,
                                  std::vector<std::filesystem::path>& linkLibraries,
                                  std::vector<std::filesystem::path>& runtimeLibraries,
                                  linker::WindowsLibraryBuilder& builder, std::ostream& error)
{
    linkLibraries = extraLinkLibraries;
    std::vector<linker::ExternalImportModule> inheritedImports;
    std::string referenceError;
    if (!appendValidatedLibraryReferences(compilation, linkLibraries, runtimeLibraries, referenceError,
                                          &inheritedImports))
    {
        error << "nsc: error: precompiled library reference validation failed: " << referenceError << '\n';
        return false;
    }
    builder.setProgramObjectsVerified(true);
    builder.setRuntimeLibrary(linker::configuredWindowsRuntimeLibrary());
    std::vector<linker::ExternalImportModule> externalImports = collectExternalImports(*compilation.oopMirModel());
    ExternalImportListBuilder externalImportList(externalImports);
    for (const linker::ExternalImportModule& module : inheritedImports)
    {
        for (const std::string& symbol : module.symbols)
        {
            externalImportList.append(module.dllName, symbol);
        }
    }
    if (!validateSystemImportsWhenRequested(externalImports, error))
    {
        return false;
    }
    if (!appendCppTlsAliasedFunctionImports(compilation, runtimeLibraries, externalImports, referenceError))
    {
        error << "nsc: error: C/C++ alias imports failed: " << referenceError << '\n';
        return false;
    }
    builder.setExternalImports(std::move(externalImports));
    builder.setExtraLinkLibraries(linkLibraries);
    return true;
}

bool buildDynamicLibraryProduct(const std::filesystem::path& destination,
                                const frontend::ProjectCompilation& compilation,
                                const llvm_backend::ProjectOopObjectBundle& objectBundle,
                                std::span<const std::string> exportSymbols,
                                std::vector<std::filesystem::path>& runtimeLibraries, CppTlsRuntimeAliases& aliases,
                                llvm_backend::LlvmOptimizationLevel optimizationLevel,
                                llvm_backend::DebugInformationKind debugInformation,
                                linker::WindowsLibraryBuilder& builder, ArtifactPublisher& artifactPublisher,
                                DynamicLibraryPublication& publication, std::string& buildError,
                                std::vector<std::filesystem::path>& dynamicallyLoadedRuntimes, std::ostream& error)
{
    const bool publishPdb = debugInformation != llvm_backend::DebugInformationKind::None;
    if (!artifactPublisher.prepareDynamicLibrary(destination, publishPdb, publication, buildError))
    {
        error << "nsc: error: DLL output preflight failed: " << buildError << '\n';
        return false;
    }
    if (!measureDriverPhase("dynamic-library-build",
                            [&]
                            {
                                return builder.buildDynamicObjects(objectBundle.objectFiles(),
                                                                   objectBundle.combinedLlvmText(), exportSymbols,
                                                                   publication.stage, publication.importLibraryStage,
                                                                   optimizationLevel, debugInformation, buildError);
                            }))
    {
        error << "nsc: error: NativeSharp DLL generation failed: " << buildError << '\n';
        return false;
    }
    std::string referenceError;
    dynamicallyLoadedRuntimes.clear();
    if (!appendReferencedCppRuntimes(compilation, builder.dynamicLibraryInfo(), runtimeLibraries,
                                     dynamicallyLoadedRuntimes, referenceError))
    {
        error << "nsc: error: C/C++ runtime selection failed: " << referenceError << '\n';
        return false;
    }
    if (!computeCppTlsRuntimeAliases(compilation, dynamicallyLoadedRuntimes, runtimeLibraries,
                                     builder.dynamicLibraryInfo(), aliases, referenceError))
    {
        error << "nsc: error: C/C++ runtime alias selection failed: " << referenceError << '\n';
        return false;
    }
    if (!validateCppRuntimeDestinations(compilation, runtimeLibraries, aliases, destination.parent_path(),
                                        referenceError))
    {
        error << "nsc: error: C/C++ runtime output preflight failed: " << referenceError << '\n';
        return false;
    }
    if (!verifyLinkedRuntimeLibraries(runtimeLibraries, builder.dynamicLibraryInfo(), publication.stage,
                                      dynamicallyLoadedRuntimes, referenceError))
    {
        error << "nsc: error: precompiled DLL/import-library mismatch: " << referenceError << '\n';
        return false;
    }
    interop::CHeaderGenerator headerGenerator;
    std::string headerError;
    if (!measureDriverPhase("host-header",
                            [&]
                            {
                                return headerGenerator.writeHeader(compilation, publication.headerStage, headerError);
                            }))
    {
        error << "nsc: error: Stage 48.1 DLL C header generation failed: " << headerError << '\n';
        return false;
    }
    std::string metadataError;
    if (!measureDriverPhase("library-metadata",
                            [&]
                            {
                                return writeVerifiedLibraryMetadata(compilation, publication.metadataStage,
                                                                    metadataError);
                            }))
    {
        error << "nsc: error: Stage 48.2 DLL metadata generation failed: " << metadataError << '\n';
        return false;
    }
    publishPrecompiledSnapshot(compilation, publication.metadataStage);
    return true;
}

bool commitDynamicLibraryProduct(const std::filesystem::path& destination,
                                 const frontend::ProjectCompilation& compilation,
                                 std::span<const std::filesystem::path> runtimeLibraries,
                                 std::span<const std::filesystem::path> dynamicallyLoadedRuntimes,
                                 const CppTlsRuntimeAliases& aliases, bool publishPdb,
                                 ArtifactPublisher& artifactPublisher, DynamicLibraryPublication& publication,
                                 std::string& buildError, std::vector<std::filesystem::path>& packagedRuntimes,
                                 std::ostream& error)
{
    std::string referenceError;
    if (!packageRuntimeClosure(runtimeLibraries, dynamicallyLoadedRuntimes, aliases, publication.stage,
                               packagedRuntimes, referenceError))
    {
        removePackagedFiles(packagedRuntimes);
        error << "nsc: error: runtime packaging failed: " << referenceError << '\n';
        return false;
    }
    bool protectExistingRuntimes = false;
    if (!validatePackagedCppRuntimeDestinations(compilation, runtimeLibraries, packagedRuntimes,
                                                destination.parent_path(), protectExistingRuntimes, referenceError))
    {
        removePackagedFiles(packagedRuntimes);
        error << "nsc: error: C/C++ runtime output preflight failed: " << referenceError << '\n';
        return false;
    }
    if (publishPdb && !artifactPublisher.addDynamicLibraryPdb(publication, buildError))
    {
        error << "nsc: error: DLL PDB output preflight failed: " << buildError << '\n';
        return false;
    }
    if (!artifactPublisher.addRuntimeArtifacts(destination.parent_path(), packagedRuntimes, buildError,
                                               protectExistingRuntimes))
    {
        error << "nsc: error: DLL runtime output preflight failed: " << buildError << '\n';
        return false;
    }
    if (!artifactPublisher.commit(buildError))
    {
        error << "nsc: error: DLL publication failed: " << buildError << '\n';
        return false;
    }
    return true;
}

void printDynamicLibraryGenerationResult(const llvm_backend::ProjectOopObjectBundle& objectBundle,
                                         const linker::WindowsLibraryBuilder& builder,
                                         const DynamicLibraryPublication& publication,
                                         llvm_backend::LlvmOptimizationLevel optimizationLevel,
                                         llvm_backend::DebugInformationKind debugInformation,
                                         std::size_t linkLibraryCount, std::size_t packagedRuntimeCount,
                                         std::ostream& output)
{
    output << "project OOP DLL emission: ok\n"
           << "format: PE32+ DLL\n"
           << "machine: AMD64 (0x8664)\n"
           << "optimization: " << llvm_backend::llvmOptimizationLevelName(optimizationLevel) << '\n'
           << "debug-information: " << llvm_backend::debugInformationKindName(debugInformation) << '\n'
           << "code-units: " << objectBundle.codeUnitCount() << '\n'
           << "artifact-cache-hits: " << objectBundle.cacheHitCount() << '\n'
           << "artifact-cache-misses: " << objectBundle.cacheMissCount() << '\n'
           << "program-database: "
           << (debugInformation == llvm_backend::DebugInformationKind::None ? "none"
                                                                            : pathToUtf8(publication.pdbDestination))
           << '\n'
           << "linked-libraries: " << linkLibraryCount << '\n'
           << "packaged-runtimes: " << packagedRuntimeCount << '\n'
           << "import-library: " << pathToUtf8(publication.importLibraryDestination) << '\n'
           << "host-header: " << pathToUtf8(publication.headerDestination) << '\n'
           << "library-metadata: " << pathToUtf8(publication.metadataDestination) << '\n'
           << "exports: " << builder.dynamicLibraryInfo().exportedSymbols.size() << '\n';
    for (const std::string& symbol : builder.dynamicLibraryInfo().exportedSymbols)
    {
        output << "  " << symbol << '\n';
    }
    output << "exception-directory-rva: " << builder.dynamicLibraryInfo().exceptionDirectoryRva << '\n'
           << "exception-directory-size: " << builder.dynamicLibraryInfo().exceptionDirectorySize << '\n'
           << "clr-header-rva: " << builder.dynamicLibraryInfo().clrDirectoryRva << '\n';
    if (activeExecutionScope != nullptr && activeExecutionScope->reportTiming)
    {
        appendCodeUnitTelemetry(output, objectBundle);
    }
}

ExitCode Driver::runProjectOopDynamicLibraryGeneration(std::string_view inputPath, std::string_view outputPath,
                                                       llvm_backend::LlvmOptimizationLevel optimizationLevel,
                                                       llvm_backend::DebugInformationKind debugInformation,
                                                       const std::vector<llvm_backend::DebugPrefixMap>& debugPrefixMaps,
                                                       llvm_backend::LinkTimeOptimizationMode linkTimeOptimization,
                                                       const std::vector<std::filesystem::path>& extraLinkLibraries,
                                                       std::string_view linkerSelection, std::ostream& output,
                                                       std::ostream& error)
{
    std::string loadError;
    std::optional<compilation::CompilationInputManifest> manifest =
        loadCompilationInputManifest(pathFromUtf8(inputPath), loadError);
    if (!manifest.has_value())
    {
        error << "nsc: error: " << loadError << '\n';
        return ExitCode::CompilationError;
    }
    const std::string selectedLinker = selectDirectLinkedProductLinker(*manifest, linkerSelection, extraLinkLibraries);
    addCompilationProductIdentity(*manifest, "dynamic-library", pathFromUtf8(outputPath));
    addCompilationCodegenIdentity(*manifest, optimizationLevel, debugInformation, debugPrefixMaps,
                                  linkTimeOptimization);
    addCompilationLinkIdentity(*manifest, false, linker::WindowsExecutableSubsystem::Console, extraLinkLibraries,
                               selectedLinker);
    frontend::ProjectCompilation compilation;
    compilation.setReceiverRequiresThinLtoSidecar(
        llvm_backend::ProjectOopObjectGenerator::thinLtoRuns(linkTimeOptimization, optimizationLevel));
    bool restored = false;
    if (!prepareDynamicLibraryProject(inputPath, *manifest, compilation, restored, error))
    {
        return ExitCode::CompilationError;
    }
    if (restored)
    {
        output << manifest->bundleLookup().resultOutput;
        return ExitCode::Success;
    }

    std::vector<std::string> exportSymbols;
    if (!collectDynamicLibraryExports(compilation, exportSymbols, error))
    {
        return ExitCode::CompilationError;
    }
    std::string codeGenerationError;
    ThinLtoLibraryLinking thinLtoLibraries;
    if (!thinLtoLibraries.collect(compilation, linkTimeOptimization, optimizationLevel, debugInformation,
                                  codeGenerationError))
    {
        error << "nsc: error: " << codeGenerationError << '\n';
        return ExitCode::CompilationError;
    }
    // As for an executable, the link inputs come first so ThinLTO knows what to keep visible (item 50).
    // Igual que en un ejecutable, las entradas del enlace van primero para que ThinLTO sepa que dejar
    // visible (punto 50).
    const std::filesystem::path destination = pathFromUtf8(outputPath);
    std::vector<std::filesystem::path> linkLibraries;
    std::vector<std::filesystem::path> runtimeLibraries;
    linker::WindowsLibraryBuilder builder;
    builder.setLinkerSelection(selectedLinker);
    if (activeExecutionScope != nullptr && activeExecutionScope->genei)
    {
        builder.setGenei(true);
    }
    if (!prepareDynamicLibraryBuilder(compilation, extraLinkLibraries, linkLibraries, runtimeLibraries, builder, error))
    {
        return ExitCode::CompilationError;
    }
    std::optional<std::vector<std::string>> preservedSymbols =
        thinLtoLibraries.preservedSymbols(linkLibraries, exportSymbols);
    std::unique_ptr<llvm_backend::ProjectOopObjectBundle> objectBundle = generateProjectObjects(
        compilation, debugInformation, optimizationLevel, debugPrefixMaps, linkTimeOptimization, codeGenerationError,
        false, thinLtoLibraries.takeLibraries(), std::move(preservedSymbols));
    if (objectBundle == nullptr)
    {
        error << "nsc: error: " << codeGenerationError << '\n';
        return ExitCode::CompilationError;
    }
    if (!thinLtoLibraries.replaceLinkLibraries(*objectBundle, linkLibraries, codeGenerationError))
    {
        error << "nsc: error: ThinLTO library linking failed: " << codeGenerationError << '\n';
        return ExitCode::CompilationError;
    }
    // AB0 I3: sets the link libraries, adding the C runtime libraries when a CR4 symbol asks for them.
    if (!resolveCrtSupportForDynamicLibrary(objectBundle->objectFiles(), linkLibraries, builder, error))
    {
        return ExitCode::CompilationError;
    }
    builder.setRemoveUnreferencedSections(objectBundle->thinLtoInternalized());

    std::string buildError;
    ArtifactPublisher artifactPublisher;
    DynamicLibraryPublication publication;
    CppTlsRuntimeAliases aliases;
    std::vector<std::filesystem::path> dynamicallyLoadedRuntimes;
    if (!buildDynamicLibraryProduct(destination, compilation, *objectBundle, exportSymbols, runtimeLibraries, aliases,
                                    optimizationLevel, debugInformation, builder, artifactPublisher, publication,
                                    buildError, dynamicallyLoadedRuntimes, error))
    {
        explainMissingCppSymbols(compilation, objectBundle->objectFiles(), linkLibraries, error);
        return ExitCode::CompilationError;
    }

    const bool publishPdb = debugInformation != llvm_backend::DebugInformationKind::None;
    std::vector<std::filesystem::path> packagedRuntimes;
    if (!commitDynamicLibraryProduct(destination, compilation, runtimeLibraries, dynamicallyLoadedRuntimes, aliases,
                                     publishPdb, artifactPublisher, publication, buildError, packagedRuntimes, error))
    {
        return ExitCode::CompilationError;
    }
    addRuntimeBundleOutputs(*manifest, packagedRuntimes, runtimeLibraries, aliases);
    std::ostringstream resultOutput;
    printDynamicLibraryGenerationResult(*objectBundle, builder, publication, optimizationLevel, debugInformation,
                                        linkLibraries.size(), packagedRuntimes.size(), resultOutput);
    thinLtoLibraries.printResult(resultOutput);
    manifest->setBundleResultOutput(resultOutput.str());
    publishCompilationBundle(*manifest);
    output << resultOutput.str();
    return ExitCode::Success;
}

ExitCode Driver::runBuildCppCache(std::string_view inputPath, const std::filesystem::path& outCacheDirectory,
                                  std::ostream& output, std::ostream& error)
{
#ifndef NSC_ENABLE_CPP_INTEROP
    (void)inputPath;
    (void)outCacheDirectory;
    (void)output;
    error << "nsc: error: this compiler was built without C/C++ interoperability\n";
    return ExitCode::CommandLineError;
#else
    if (activeExecutionScope == nullptr || !activeExecutionScope->cppSessionEnvironment.has_value())
    {
        error << "nsc: error: --build-cpp-cache requires --cpp-clang-root=<absolute-directory>\n";
        return ExitCode::CommandLineError;
    }
    const std::filesystem::path inputFile = pathFromUtf8(inputPath);
    std::error_code ec;
    if (!std::filesystem::is_regular_file(inputFile, ec) || ec)
    {
        error << "nsc: error: --build-cpp-cache input file does not exist: '" << inputPath << "'\n";
        return ExitCode::CommandLineError;
    }

    std::vector<std::filesystem::path> projectFiles;
    if (inputFile.extension() == ".nsproj")
    {
        projectFiles.push_back(inputFile);
    }
    else
    {
        std::ifstream manifestStream(inputFile);
        if (!manifestStream)
        {
            error << "nsc: error: cannot open C/C++ cache manifest '" << inputPath << "'\n";
            return ExitCode::CompilationError;
        }
        std::string line;
        while (std::getline(manifestStream, line))
        {
            const auto first = line.find_first_not_of(" \t\r\n");
            if (first == std::string::npos || line[first] == '#')
            {
                continue;
            }
            const auto last = line.find_last_not_of(" \t\r\n");
            const std::string_view trimmed(line.data() + first, last - first + 1);
            std::filesystem::path entryPath = pathFromUtf8(trimmed);
            if (!entryPath.is_absolute())
            {
                entryPath = inputFile.parent_path() / entryPath;
            }
            entryPath = entryPath.lexically_normal();
            if (!std::filesystem::is_regular_file(entryPath, ec) || ec)
            {
                error << "nsc: error: C/C++ cache manifest entry does not exist: '" << pathToUtf8(entryPath) << "'\n";
                return ExitCode::CompilationError;
            }
            projectFiles.push_back(std::move(entryPath));
        }
        if (projectFiles.empty())
        {
            error << "nsc: error: C/C++ cache manifest '" << inputPath << "' contains no project paths\n";
            return ExitCode::CommandLineError;
        }
    }

    struct CacheBuildJob
    {
        std::string key;
        std::string displayName;
        interop::CppSessionOptions options;
    };

    std::vector<CacheBuildJob> jobs;
    std::unordered_set<std::string> seenKeys;
    const auto clangVersion = interop::cppHeaderIndexClangVersion();
    const auto& environment = *activeExecutionScope->cppSessionEnvironment;

    for (const auto& projectFile : projectFiles)
    {
        std::string loadError;
        auto manifest = loadCompilationInputManifest(projectFile, loadError);
        if (!manifest.has_value())
        {
            error << "nsc: error: " << loadError << '\n';
            return ExitCode::CompilationError;
        }
        for (const auto& project : manifest->projectGraph().projects())
        {
            for (const auto& reference : project.cppLibraryReferences())
            {
                auto options = interop::buildCppLibraryReferenceOptions(reference, environment);
                // AB0 T184: a prepared entry carries the preprocessing fingerprint and the dependencies, as a
                //     consuming session that captures them requires (CppCachedSessionFactory, T039); without it
                //     every consumer took it as a miss (T181, cpp-session-index-miss no-fingerprint). The key
                //     normalizes the flag away, so it is the key the consumer computes.
                options.capturePreprocessingFingerprint = true;
                auto key = interop::computeCppHeaderCacheKey(options, kCompilerReleaseVersion, clangVersion);
                if (!seenKeys.insert(key).second)
                {
                    continue;
                }
                std::string label = reference.headerPath.empty() ? key : pathToUtf8(reference.headerPath.filename());
                jobs.push_back(CacheBuildJob{std::move(key), std::move(label), std::move(options)});
            }
        }
    }

    std::filesystem::create_directories(outCacheDirectory, ec);
    if (ec)
    {
        error << "nsc: error: cannot create --out-cache directory '" << pathToUtf8(outCacheDirectory)
              << "': " << ec.message() << '\n';
        return ExitCode::CompilationError;
    }

    if (jobs.empty())
    {
        output << "C/C++ header cache built: 0 index(es), 0 PCH file(s) in " << pathToUtf8(outCacheDirectory) << '\n';
        return ExitCode::Success;
    }

    std::vector<std::string> jobErrors(jobs.size());
    std::vector<std::uint8_t> emittedPchFlags(jobs.size(), 0);
    const std::size_t workerCount =
        std::max<std::size_t>(1U, std::min<std::size_t>(effectiveCompilationJobs(), jobs.size()));
    interop::CppClangSessionFactory clangFactory;

    auto runOne = [&](std::size_t idx)
    {
        auto opened = clangFactory.open(jobs[idx].options, interop::CppCancellationToken{});
        if (const auto* fail = std::get_if<interop::CppSessionOpenFailure>(&opened))
        {
            jobErrors[idx] = "failed to open C/C++ session for '" + jobs[idx].displayName + "': " + fail->message;
            return;
        }
        auto& session = std::get<std::unique_ptr<interop::CppInteropSession>>(opened);
        if (!session || session->state() != interop::CppSessionState::Ready)
        {
            jobErrors[idx] = "C/C++ session for '" + jobs[idx].displayName + "' is not ready";
            return;
        }
        std::string keyOut;
        bool emittedPch = false;
        std::string publishErr;
        if (!interop::CppCachedSessionFactory::publishSessionCacheEntry(
                *session, outCacheDirectory, true, kCompilerReleaseVersion, keyOut, emittedPch, publishErr))
        {
            jobErrors[idx] = "failed to publish cache entry for '" + jobs[idx].displayName + "': " + publishErr;
            return;
        }
        emittedPchFlags[idx] = emittedPch ? 1U : 0U;
        session->close();
    };

    if (workerCount <= 1U)
    {
        for (std::size_t i = 0; i < jobs.size(); ++i)
        {
            runOne(i);
        }
    }
    else
    {
        CompilationWorkerPool pool(workerCount);
        for (std::size_t i = 0; i < jobs.size(); ++i)
        {
            pool.submit(
                [&runOne, i](std::size_t)
                {
                    runOne(i);
                });
        }
        pool.wait();
    }

    bool anyFailed = false;
    std::size_t pchCount = 0;
    for (std::size_t i = 0; i < jobs.size(); ++i)
    {
        if (!jobErrors[i].empty())
        {
            error << "nsc: error: " << jobErrors[i] << '\n';
            anyFailed = true;
        }
        else if (emittedPchFlags[i] != 0U)
        {
            ++pchCount;
        }
    }
    if (anyFailed)
    {
        return ExitCode::CompilationError;
    }

    output << "C/C++ header cache built: " << jobs.size() << " index(es), " << pchCount << " PCH file(s) in "
           << pathToUtf8(outCacheDirectory) << '\n';
    return ExitCode::Success;
#endif
}
} // namespace nativesharp::driver
