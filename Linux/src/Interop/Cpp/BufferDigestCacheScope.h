#pragma once

#include "BufferDigestCache.h"

namespace nativesharp::interop::detail
{
// Installs a BufferDigestCache as the cache of the current thread while the scope lives.
class BufferDigestCache::Scope final
{
public:
    explicit Scope(BufferDigestCache& cache);
    ~Scope();
    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;

private:
    BufferDigestCache* previous_;
};
}
