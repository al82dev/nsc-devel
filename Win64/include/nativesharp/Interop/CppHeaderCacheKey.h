#pragma once

#include "nativesharp/Basic/Sha256.h"
#include "nativesharp/Interop/CppSessionOptions.h"

#include <filesystem>
#include <string>
#include <string_view>

namespace nativesharp::interop
{
// Returns the embedded Clang version string linked into nsc_cpp_interop.
std::string_view cppHeaderIndexClangVersion() noexcept;

// Normalizes a filesystem path into a deterministic UTF-8 slash-separated string for cache keys.
std::string normalizePathForCppCacheKey(const std::filesystem::path& path);

// Returns a copy of options with paths normalized (separators, lexical normalization, duplicate include
// suppression preserving search order) so equivalent invocations map to the same cache key.
CppSessionOptions normalizeCppSessionOptionsForCacheKey(const CppSessionOptions& options);

// Computes SHA-256 of an arbitrary text string (used for compilerBuildHash, clangVersionHash, configHash).
basic::Sha256Digest cppHeaderIndexHashString(std::string_view text);

// Computes the deterministic 64-hex-character cache key combining format version, nsc build hash,
// Clang version, normalized cppSessionConfigurationIdentity(options), and normalized entry input.
std::string computeCppHeaderCacheKey(const CppSessionOptions& options,
                                     std::string_view nscBuildHash,
                                     std::string_view clangVersion);

// Computes the 32-byte configHash stored inside the .nscppidx header (matches computeCppHeaderCacheKey's config portion).
basic::Sha256Digest computeCppHeaderConfigHash(const CppSessionOptions& options);
}
