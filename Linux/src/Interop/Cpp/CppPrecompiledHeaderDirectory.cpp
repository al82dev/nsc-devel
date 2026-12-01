#include "nativesharp/Interop/CppPrecompiledHeaderDirectory.h"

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
}
