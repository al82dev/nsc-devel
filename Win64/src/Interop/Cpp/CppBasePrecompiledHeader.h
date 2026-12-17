#pragma once

// EN: AB0 S8 (T210-T214). A base precompiled header shared by the header groups of a project, and the group .pch
//     stacked on it.
//
//     The base of a session is the leading run of its buffer made only of `#include <...>` lines (blank lines and
//     `//` comment lines may sit between them): the STL, CRT and Windows headers a group names first. The group's
//     .pch is then generated from the rest of the buffer with `-include-pch <base>`, so Clang reads exactly the same
//     text in the same order (base first, then the rest), only split in two files. A buffer whose first directive
//     is anything else (a `#define` before <windows.h>, a quoted include) has no base and keeps its whole .pch.
//
//     Identity (gate 1). The base key is computeCppHeaderCacheKey of the session options with the input replaced
//     by the base text: target, language, standard, flags, include paths, macros, resource directory, compiler
//     build and Clang version all enter it, so two groups share a base only when Clang would parse that text the
//     same way. The freshness of the headers inside a base is checked by Clang itself when the base is loaded
//     (input file size and time), which makes a stacked generation fail; the group then gets its complete .pch
//     (T214). Gate 3: a base and a stacked .pch are published by emitClangPrecompiledHeader, which writes a
//     temporary file and renames it, never a partial file.
//
//     Opt-in. Nothing is stacked unless NSC_CPP_BASE_PCH is set to a value other than 0: the default output of
//     the compiler does not change (bounded option of tanda 20; written down in AB0-results.md).
// ES: AB0 S8 (T210-T214). Un PCH base compartido por los grupos de headers de un proyecto, y el .pch de cada grupo
//     apilado sobre el; solo con NSC_CPP_BASE_PCH.

#include "nativesharp/Interop/CppSessionOptions.h"

#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace nativesharp::interop
{
struct CppBasePchPlan
{
    // The leading `#include <...>` run of the session buffer, and everything after it.
    std::string baseSource;
    std::string restSource;
    std::size_t baseHeaderCount = 0;
    // computeCppHeaderCacheKey of the options with the base text as input.
    std::string baseKey;
};

// True when NSC_CPP_BASE_PCH is set to a value other than 0.
bool cppBasePchEnabled();

// T210: the base of a session buffer, or nullopt when it has none (not a buffer, no leading angle includes,
// nothing after them, or a .pch already given in the options).
std::optional<CppBasePchPlan> planCppBasePch(const CppSessionOptions& options, std::string_view compilerBuildId,
                                             std::string_view clangVersion);

// The path of a base .pch in a cache directory, named after its key.
std::filesystem::path cppBasePchPath(const std::filesystem::path& directory, const CppBasePchPlan& plan);

// T211: the base .pch of `plan` at `path`, built once (when the file is not there yet) and published in the cache.
// `built` tells whether this call built it.
bool ensureCppBasePch(const CppSessionOptions& options, const CppBasePchPlan& plan, const std::filesystem::path& path,
                      bool& built, std::string& error);

// T212: the group .pch generated from the rest of the buffer on top of the base (`-include-pch <base>`).
bool emitStackedCppGroupPch(const CppSessionOptions& options, const CppBasePchPlan& plan,
                            const std::filesystem::path& basePath, const std::filesystem::path& groupPath,
                            std::string& error);
} // namespace nativesharp::interop
