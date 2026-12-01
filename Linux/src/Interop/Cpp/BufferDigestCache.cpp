#include "BufferDigestCache.h"
#include "BufferDigestCacheScope.h"

#include "nativesharp/Basic/Sha256.h"

#include <cstdint>
#include <span>

namespace nativesharp::interop::detail
{
thread_local BufferDigestCache* BufferDigestCache::current_ = nullptr;

namespace
{
std::string hashed(std::string_view contents)
{
    const auto* data = reinterpret_cast<const std::uint8_t*>(contents.data());
    return basic::sha256Hex(basic::sha256(std::span(data, contents.size())));
}
}

BufferDigestCache::Scope::Scope(BufferDigestCache& cache) : previous_(BufferDigestCache::current_)
{
    BufferDigestCache::current_ = &cache;
}

BufferDigestCache::Scope::~Scope()
{
    BufferDigestCache::current_ = previous_;
}

std::string BufferDigestCache::digest(std::string_view name, std::string_view contents)
{
    if (current_ == nullptr)
    {
        return hashed(contents);
    }
    auto found = current_->digests_.find(name);
    if (found != current_->digests_.end())
    {
        if (found->second.first == contents)
        {
            return found->second.second;
        }
    }
    std::string value = hashed(contents);
    current_->digests_.insert_or_assign(std::string(name), std::make_pair(std::string(contents), value));
    return value;
}
}
