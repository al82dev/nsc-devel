#pragma once

#include "nativesharp/Compilation/ProjectGraph.h"
#include "nativesharp/Frontend/CppImportedInstanceField.h"
#include "nativesharp/Frontend/CppImportedInstanceMethod.h"
#include "nativesharp/Frontend/CppImportedStaticField.h"
#include "nativesharp/Frontend/CppImportedStaticMethod.h"
#include "nativesharp/Frontend/ProjectNameLookup.h"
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

struct CppMemberProjectionCacheKey final
{
    std::filesystem::path projectionsDir;
    std::string digestHex;
};

// Persistent + experimental RAM cache for the C++ -> NativeSharp member projection (`members.cpp-providers`).
// Stored under `<CppInterop>/_projections/members-<digest16>.nscppproj`, keyed by compiler release,
// every C++ session's full library identity (options, headers, Clang version, ABI), active specializations,
// NativeSharp mirror struct layouts, and the exact C++ imported type table.
class CppMemberProjectionCache final
{
public:
    static std::optional<CppMemberProjectionCacheKey> computeKey(
        const compilation::ProjectGraph& graph,
        std::span<const interop::CppProjectSessions> sessions,
        const ProjectNameLookup& nameLookup,
        std::uint8_t activeProviderMask);

    static bool lookup(const CppMemberProjectionCacheKey& key,
                       CppMemberProjectionBundle& out);

    static void store(const CppMemberProjectionCacheKey& key,
                      const CppMemberProjectionBundle& bundle);
};
}
