#pragma once

#include <cstdint>
#include <filesystem>

namespace nativesharp::interop
{
// The folder where the C/C++ sessions keep the precompiled headers of the leading system includes of their
// translation units, shared by every session of the process. Empty (the default) disables precompiled headers.
// The driver sets it to a folder of the artifact cache before it opens the sessions.
void setCppPrecompiledHeaderDirectory(const std::filesystem::path& directory);
std::filesystem::path cppPrecompiledHeaderDirectory();
// The size limit of that folder, in bytes: 512 MiB, or the MiB that the environment variable NSC_CPP_PCH_MAX_MB gives
// (a decimal number, fractions allowed). Least recently used precompiled headers leave first when a new one exceeds it.
std::uintmax_t cppPrecompiledHeaderMaximumBytes();
}
