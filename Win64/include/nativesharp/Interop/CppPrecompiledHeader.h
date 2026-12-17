#pragma once

#include "nativesharp/Interop/CppSessionOptions.h"

#include <filesystem>
#include <string>

namespace nativesharp::interop
{
// T15-02: Generates a Clang precompiled header (.pch) for `options` using clang::GeneratePCHAction
// and publishes it atomically to `pchOutPath`.
bool emitClangPrecompiledHeader(const CppSessionOptions& options, const std::filesystem::path& pchOutPath,
                                std::string& error);
} // namespace nativesharp::interop
