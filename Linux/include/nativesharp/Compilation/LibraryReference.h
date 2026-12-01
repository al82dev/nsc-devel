#pragma once

#include <filesystem>

namespace nativesharp::compilation
{
// A precompiled library is a static archive (lib<name>.a) or a shared library (lib<name>.so) with its
// metadata; metadata is mandatory because a bare library cannot describe NativeSharp types, ownership,
// defaults, or ABI identity. `runtimePath`, when given, is an ELF shared library that exports the
// symbols the metadata publishes.
struct LibraryReference final
{
    std::filesystem::path libraryPath{};
    std::filesystem::path metadataPath;
    std::filesystem::path runtimePath;
    // Optional acceleration product; absence preserves the three-part library contract above.
    std::filesystem::path productSidecarPath{};
};
}
