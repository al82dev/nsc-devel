#pragma once

#include <llvm/ADT/IntrusiveRefCntPtr.h>
#include <llvm/Support/VirtualFileSystem.h>

#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace clang { class ASTUnit; }

namespace nativesharp::interop::detail
{
// A precompiled header of the leading system includes of a session source (its preamble), kept in the folder of
// cppPrecompiledHeaderDirectory and reused by every parse of the source. Its key is the preamble text, the Clang
// arguments, the driver and the compiler build; next to it a list of the files and folders it read (with their sizes
// and modification times) decides whether it is still valid, and the preprocessing trace of the preamble stands in
// for the part of the session trace the parse no longer sees.
class ClangPrecompiledPreamble final
{
public:
    // The length of the leading region of `source` made only of blank lines, comments, `#pragma once` and
    // `#include <...>` lines, up to the end of its last include; 0 when it has no include.
    static std::size_t preambleLength(std::string_view source);
    // Finds a valid precompiled header of `preamble` for `arguments` (the parse arguments without the input) or
    // builds it. False when there is none: no folder is set, the preamble reports a diagnostic, or Clang failed.
    bool prepare(std::string_view preamble, const std::vector<std::string>& arguments,
                 llvm::IntrusiveRefCntPtr<llvm::vfs::FileSystem> filesystem);
    const std::string& precompiledHeaderPath() const noexcept;
    // The key and the preprocessing trace of the preamble, recorded in the trace of a parse that uses it.
    const std::string& identity() const noexcept;
    // The files the precompiled header of `unit` was built from, without its preamble header; nullopt when the unit
    // uses no precompiled header of a preamble or its list cannot be read.
    static std::optional<std::vector<std::filesystem::path>> inputFiles(const clang::ASTUnit& unit);
    // Whether `file` is the preamble header of the precompiled header `unit` uses.
    static bool isPreambleHeader(const clang::ASTUnit& unit, const std::filesystem::path& file);

private:
    bool load(const std::filesystem::path& directory, const std::string& key);
    bool build(const std::filesystem::path& directory, const std::string& key, std::string_view preamble,
               const std::vector<std::string>& arguments, llvm::IntrusiveRefCntPtr<llvm::vfs::FileSystem> filesystem);

    std::string precompiledHeaderPath_;
    std::string identity_;
};
}
