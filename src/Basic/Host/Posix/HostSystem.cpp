// EN: POSIX host (Linux).
// ES: Host POSIX (Linux).
#include "nativesharp/Basic/HostSystem.h"

#include <unistd.h>

#include <algorithm>
#include <string>

namespace nativesharp::basic
{
unsigned long hostProcessId() noexcept
{
    return static_cast<unsigned long>(getpid());
}

std::filesystem::path hostProjectPath(std::string_view utf8)
{
    std::u8string text(utf8.begin(), utf8.end());
    std::replace(text.begin(), text.end(), u8'\\', u8'/');
    return std::filesystem::path(text);
}
}
