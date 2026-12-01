#pragma once

#include <filesystem>
#include <mutex>
#include <string>

namespace nativesharp::llvm_backend
{
class CacheEntryLock final
{
public:
    CacheEntryLock() = default;
    CacheEntryLock(const CacheEntryLock&) = delete;
    CacheEntryLock& operator=(const CacheEntryLock&) = delete;

    ~CacheEntryLock();

    bool acquire(const std::filesystem::path& path, std::string& error);

private:
    inline static std::mutex globalMutex_;
    std::unique_lock<std::mutex> lock_;
};
}
