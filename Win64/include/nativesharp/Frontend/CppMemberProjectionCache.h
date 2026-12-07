#pragma once

#include "nativesharp/Compilation/ProjectGraph.h"
#include "nativesharp/Frontend/CppImportedInstanceField.h"
#include "nativesharp/Frontend/CppImportedInstanceMethod.h"
#include "nativesharp/Frontend/CppImportedStaticField.h"
#include "nativesharp/Frontend/CppImportedStaticMethod.h"
#include "nativesharp/Frontend/NamespaceFunctionSymbol.h"
#include "nativesharp/Frontend/NamespaceStateSymbol.h"
#include "nativesharp/Frontend/PrecompiledSyntaxModule.h"
#include "nativesharp/Frontend/ProjectNameLookup.h"
#include "nativesharp/Frontend/ProjectNamespaceFunctionModel.h"
#include "nativesharp/Interop/CppDeferredFunctionCandidate.h"
#include "nativesharp/Interop/CppProjectSessions.h"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace nativesharp::frontend
{
struct CppMemberProjectionBundle final
{
    std::vector<CppImportedLifetimeMethod> lifetimeMethods;
    std::vector<CppImportedInstanceMethod> instanceMethods;
    std::vector<CppImportedInstanceField> instanceFields;
    std::vector<CppImportedStaticMethod> staticMethods;
    std::vector<CppImportedStaticField> staticFields;
};

struct CppDeferredCandidateTemplate final
{
    std::string demandSignature;
    bool directCall = false;
    std::size_t consumerProject = 0;
    std::size_t declarationProject = 0;
    std::size_t referenceIndex = 0;
    std::filesystem::path declarationProjectFile;
    interop::CppFunctionDeclaration declaration;
    std::string reason;
    std::vector<interop::CppConflictingFunctionOrigin> conflictingOrigins;
};

struct CppFunctionProjectionBundle final
{
    std::vector<NamespaceFunctionSymbol> functions;
    std::vector<CppDeferredCandidateTemplate> deferredTemplates;
};

struct CppGlobalProjectionBundle final
{
    std::vector<NamespaceStateSymbol> globals;
};

struct CppMemberProjectionCacheKey final
{
    std::filesystem::path projectionsDir;
    std::string digestHex;
};

// Persistent + experimental RAM cache for C++ -> NativeSharp semantic projections:
// member providers (`members.cpp-providers`), free functions (`members.cpp-functions-provider`),
// and globals/enumerators (`members.cpp-globals-provider`).
// Stored under `<CppInterop>/_projections/`, keyed by compiler release, C++ session library identities
// (options, headers, Clang version, ABI), active specializations, NativeSharp mirror layouts,
// C++ imported type table, precompiled C catalogs, and canonicalized demand signatures.
class CppMemberProjectionCache final
{
public:
    static std::string canonicalFunctionDemandSignature(const CppFunctionDemand& demand);
    static std::string canonicalGlobalDemandSignature(const CppFunctionDemand& demand);
    static bool isCppOperatorDemandName(std::string_view name) noexcept;

    static std::optional<CppMemberProjectionCacheKey> computeKey(
        const compilation::ProjectGraph& graph,
        std::span<const interop::CppProjectSessions> sessions,
        const ProjectNameLookup& nameLookup,
        std::uint8_t activeProviderMask);

    static bool lookup(const CppMemberProjectionCacheKey& key,
                       CppMemberProjectionBundle& out);

    static void store(const CppMemberProjectionCacheKey& key,
                      const CppMemberProjectionBundle& bundle);

    static std::optional<CppMemberProjectionCacheKey> computeFunctionsKey(
        const compilation::ProjectGraph& graph,
        std::span<const interop::CppProjectSessions> sessions,
        const ProjectNameLookup& nameLookup,
        std::span<const PrecompiledSyntaxModule> precompiledModules,
        std::span<const CppFunctionDemand> demands);

    static bool lookupFunctions(const CppMemberProjectionCacheKey& key,
                                std::span<const CppFunctionDemand> demands,
                                std::vector<NamespaceFunctionSymbol>& outFunctions,
                                std::vector<interop::CppDeferredFunctionCandidate>& outDeferred);

    static void storeFunctions(const CppMemberProjectionCacheKey& key,
                               std::span<const CppFunctionDemand> demands,
                               std::span<const NamespaceFunctionSymbol> functions,
                               std::span<const interop::CppDeferredFunctionCandidate> deferred);

    static std::optional<CppMemberProjectionCacheKey> computeGlobalsKey(
        const compilation::ProjectGraph& graph,
        std::span<const interop::CppProjectSessions> sessions,
        const ProjectNameLookup& nameLookup,
        std::span<const PrecompiledSyntaxModule> precompiledModules,
        std::span<const CppFunctionDemand> demands);

    static bool lookupGlobals(const CppMemberProjectionCacheKey& key,
                              std::vector<NamespaceStateSymbol>& outGlobals);

    static void storeGlobals(const CppMemberProjectionCacheKey& key,
                             std::span<const NamespaceStateSymbol> globals);
};
}
