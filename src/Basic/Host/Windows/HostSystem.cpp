// EN: Windows host.
// ES: Host Windows.
#include "nativesharp/Basic/HostSystem.h"

#include <process.h>

#include <string>

namespace nativesharp::basic
{
unsigned long hostProcessId() noexcept
{
    return static_cast<unsigned long>(_getpid());
}

std::filesystem::path hostProjectPath(std::string_view utf8)
{
    return std::filesystem::path(std::u8string(utf8.begin(), utf8.end()));
}
}
