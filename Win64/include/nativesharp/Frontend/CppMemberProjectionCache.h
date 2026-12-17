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
#include <unordered_map>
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

struct CppLibraryMemberProjectionKey final
{
    std::filesystem::path libraryDir;
    std::string digestHex;
};

struct CppSharedRecordPeerDigest final
{
    std::size_t peerProjectOrdinal = 0;
    std::size_t peerReferenceIndex = 0;
    std::string qualifiedName;
    std::uint64_t digest = 0;
};

struct CppLibraryMemberProjectionEntry final
{
    CppMemberProjectionBundle bundle;
    // (typeIdentityKey, sha256Hex of CppImportedTypeDeclaration) for every type owned or referenced by this library.
    std::vector<std::pair<std::string, std::string>> referencedTypeDigests;
    // Peer session record digests for records owned by this library that also appear in another session.
    std::vector<CppSharedRecordPeerDigest> sharedRecordPeers;
    // Qualified C++ names of records owned by this library (to detect newly introduced cross-session collisions).
    std::vector<std::string> ownedTypeKeys;
};

// Persistent + experimental RAM cache for C++ -> NativeSharp semantic projections:
// per-library member providers (`members.cpp-providers`, stored inside each library's `<CppInterop>/<lib>-<key8>/`),
// free functions (`members.cpp-functions-provider`), and globals/enumerators (`members.cpp-globals-provider`).
// Keyed by compiler release, C++ session library identities (options, headers, Clang version, ABI),
// active specializations, NativeSharp mirror layouts, C++ imported type table, precompiled C catalogs,
// and canonicalized demand signatures.
class CppMemberProjectionCache final
{
public:
    static std::string canonicalFunctionDemandSignature(const CppFunctionDemand& demand);
    static std::string canonicalGlobalDemandSignature(const CppFunctionDemand& demand);
    static bool isCppOperatorDemandName(std::string_view name) noexcept;

    // Precomputes per-type semantic digests for all CppImportedTypeDeclaration entries in nameLookup.
    static std::unordered_map<std::string, std::string> computeImportedTypeDigests(const ProjectNameLookup& nameLookup);

    static std::optional<CppLibraryMemberProjectionKey>
    computeLibraryKey(const compilation::ProjectGraph& graph, std::size_t projectOrdinal, std::size_t referenceIndex,
                      const interop::CppInteropSession& session, std::uint8_t activeProviderMask);

    static bool lookupLibrary(const CppLibraryMemberProjectionKey& key,
                              const std::unordered_map<std::string, std::string>& importedTypeDigests,
                              CppLibraryMemberProjectionEntry& out);

    static void storeLibrary(const CppLibraryMemberProjectionKey& key, const CppLibraryMemberProjectionEntry& entry);

    static std::vector<std::pair<std::string, std::string>>
    collectReferencedTypeDigests(const CppMemberProjectionBundle& bundle, std::span<const std::string> ownedTypeKeys,
                                 const std::unordered_map<std::string, std::string>& importedTypeDigests);

    static std::uint64_t computeRecordPeerDigest(const interop::CppRecordDeclaration& r,
                                                 std::optional<bool> microsoftVolatileSemantics) noexcept
    {
        std::uint64_t h = 14695981039346656037ULL;
        const auto mix = [&](std::uint64_t v) noexcept
        {
            h ^= v;
            h *= 1099511628211ULL;
        };
        mix(r.complete ? 1ULL : 0ULL);
        mix(r.sizeBits.value_or(0ULL));
        mix(r.alignmentBits.value_or(0ULL));
        mix(static_cast<std::uint64_t>(r.odrHash.value_or(0U)));
        mix(static_cast<std::uint64_t>(r.fields.size()));
        mix(static_cast<std::uint64_t>(r.methods.size()));
        mix(static_cast<std::uint64_t>(r.staticFields.size()));
        mix(static_cast<std::uint64_t>(r.deducedConstructors.size()));
        mix(microsoftVolatileSemantics ? (*microsoftVolatileSemantics ? 2ULL : 1ULL) : 0ULL);
        for (const auto& f : r.fields)
        {
            if (f.clangUsr)
            {
                for (const unsigned char c : *f.clangUsr)
                {
                    mix(c);
                }
            }
        }
        return h;
    }

    static std::optional<CppMemberProjectionCacheKey> computeKey(const compilation::ProjectGraph& graph,
                                                                 std::span<const interop::CppProjectSessions> sessions,
                                                                 const ProjectNameLookup& nameLookup,
                                                                 std::uint8_t activeProviderMask);

    static bool lookup(const CppMemberProjectionCacheKey& key, CppMemberProjectionBundle& out);

    static void store(const CppMemberProjectionCacheKey& key, const CppMemberProjectionBundle& bundle);

    static std::optional<CppMemberProjectionCacheKey>
    computeFunctionsKey(const compilation::ProjectGraph& graph, std::span<const interop::CppProjectSessions> sessions,
                        const ProjectNameLookup& nameLookup,
                        std::span<const PrecompiledSyntaxModule> precompiledModules,
                        std::span<const CppFunctionDemand> demands);

    static bool lookupFunctions(const CppMemberProjectionCacheKey& key, std::span<const CppFunctionDemand> demands,
                                std::vector<NamespaceFunctionSymbol>& outFunctions,
                                std::vector<interop::CppDeferredFunctionCandidate>& outDeferred);

    static void storeFunctions(const CppMemberProjectionCacheKey& key, std::span<const CppFunctionDemand> demands,
                               std::span<const NamespaceFunctionSymbol> functions,
                               std::span<const interop::CppDeferredFunctionCandidate> deferred);

    static std::optional<CppMemberProjectionCacheKey>
    computeGlobalsKey(const compilation::ProjectGraph& graph, std::span<const interop::CppProjectSessions> sessions,
                      const ProjectNameLookup& nameLookup, std::span<const PrecompiledSyntaxModule> precompiledModules,
                      std::span<const CppFunctionDemand> demands);

    static bool lookupGlobals(const CppMemberProjectionCacheKey& key, std::vector<NamespaceStateSymbol>& outGlobals);

    static void storeGlobals(const CppMemberProjectionCacheKey& key, std::span<const NamespaceStateSymbol> globals);
};
} // namespace nativesharp::frontend
