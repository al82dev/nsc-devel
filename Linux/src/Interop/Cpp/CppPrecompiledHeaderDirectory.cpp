#include "nativesharp/Interop/CppPrecompiledHeaderDirectory.h"

#include <cstdlib>
#include <mutex>

namespace nativesharp::interop
{
namespace
{
std::mutex& directoryMutex()
{
    static std::mutex mutex;
    return mutex;
}

std::filesystem::path& directoryValue()
{
    static std::filesystem::path directory;
    return directory;
}
}

void setCppPrecompiledHeaderDirectory(const std::filesystem::path& directory)
{
    std::lock_guard lock(directoryMutex());
    directoryValue() = directory;
}

std::filesystem::path cppPrecompiledHeaderDirectory()
{
    std::lock_guard lock(directoryMutex());
    return directoryValue();
}

std::uintmax_t cppPrecompiledHeaderMaximumBytes()
{
    constexpr std::uintmax_t kMebibyte = 1024U * 1024U;
    constexpr std::uintmax_t kDefaultBytes = 512U * kMebibyte;
    const char* value = std::getenv("NSC_CPP_PCH_MAX_MB");
    if (value == nullptr)
    {
        return kDefaultBytes;
    }
    char* end = nullptr;
    const double mebibytes = std::strtod(value, &end);
    if (end == value ||
        *end != '\0' ||
        !(mebibytes >= 0.0) ||
        mebibytes > 1048576.0)
    {
        return kDefaultBytes;
    }
    return static_cast<std::uintmax_t>(mebibytes * static_cast<double>(kMebibyte));
}
}
