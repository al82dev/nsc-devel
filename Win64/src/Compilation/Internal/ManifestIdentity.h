#pragma once

#include "nativesharp/Compilation/CompilationInputManifest.h"
#include "nativesharp/Driver/CompilationWorkerPool.h"

namespace nativesharp::compilation
{
// The driver's coordinator owns the pool and its barrier for this phase.
struct ManifestIdentity final
{
    static bool calculate(CompilationInputManifest& manifest, const LibraryMetadataRepository& metadata,
                          driver::CompilationWorkerPool* pool, std::string& error)
    {
        return manifest.calculateIdentityWithPool(metadata, pool, error);
    }
};
} // namespace nativesharp::compilation
