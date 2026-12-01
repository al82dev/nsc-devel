#include "CacheEntryLock.h"

#include <chrono>
#include <system_error>
#include <thread>

namespace nativesharp::llvm_backend
{
CacheEntryLock::~CacheEntryLock()
{
}

namespace
{
// EN: UTF-8 text for diagnostics; `path::string()` threw for names outside the active code page (T08-002).
// ES: Texto UTF-8 para diagnosticos; `path::string()` lanzaba con nombres fuera de la pagina activa (T08-002).
[[maybe_unused]] std::string lockPathText(const std::filesystem::path& path)
{
    const std::u8string encoded = path.u8string();
    return std::string(reinterpret_cast<const char*>(encoded.data()), encoded.size());
}
}

bool CacheEntryLock::acquire(const std::filesystem::path& path, std::string& error)
{
    lock_ = std::unique_lock(globalMutex_);
    (void)path;
    (void)error;
    return true;
}
}
