#pragma once

#include <filesystem>
#include <string>

namespace nativesharp::linker
{
// The NativeSharp runtime as a shared library, for dynamic executables and NativeSharp shared libraries: one copy
// per process, found through the run path ($ORIGIN) of the images that need it. It is built from the runtime
// support module at a fixed optimization level, so every image built by the same nsc gets the same library, and
// it is written next to the product (replaced only when its bytes change).
class LinuxRuntimeLibrary final
{
public:
    static const char* soname() noexcept;
    // Builds the library into `directory` and returns its path in `library`.
    static bool publish(const std::filesystem::path& directory, std::filesystem::path& library, std::string& error);
};
}
