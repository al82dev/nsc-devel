#pragma once

#include <filesystem>
#include <string>
#include <string_view>

namespace nativesharp::llvm_backend
{
class CompilationArtifactCache;

/// Publish one verified, immutable object under the input key and optional IR key.
/// Each entry retains its own lock and metadata. The caller owns the file until return.
bool storeGeneratedObject(const CompilationArtifactCache& cache, std::string_view inputKey, std::string_view irKey,
                          const std::filesystem::path& source, std::string& error);
} // namespace nativesharp::llvm_backend
