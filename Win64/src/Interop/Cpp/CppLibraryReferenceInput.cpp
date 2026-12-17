// The session input of a C/C++ library reference, and the check that an input is that one.
//
// These two live apart from CppProjectSessions.cpp on purpose: they only read the reference and the file
// system, with no Clang API, while that translation unit needs Clang to validate a language standard. A
// consumer that links no Clang -- the compiler suite, which closes the product with the LLVM C ABI alone --
// would otherwise have to pull Clang in for these two functions.
#include "nativesharp/Interop/CppProjectSessions.h"

#include "nativesharp/Compilation/Project.h"
#include "nativesharp/Interop/CppSessionOptions.h"

#include <cstddef>
#include <filesystem>
#include <string>
#include <system_error>
#include <utility>
#include <variant>
#include <vector>

namespace nativesharp::interop
{
namespace
{
// SH1: the spelling under which an angled include of `header` resolves to that same file in a System include
//     directory of the reference, or empty. Clang searches every User (-I) directory before the System (-isystem)
//     ones, so the path must not exist in any User directory nor in a System directory listed before its own.
std::string systemHeaderSpelling(const compilation::CppLibraryReference& reference, const std::filesystem::path& header)
{
    std::error_code ec;
    for (std::size_t index = 0; index < reference.includePaths.size(); ++index)
    {
        const auto& include = reference.includePaths[index];
        if (include.kind != CppIncludeKind::System)
        {
            continue;
        }
        const auto relative = header.lexically_relative(include.path);
        if (relative.empty() || relative.is_absolute() || *relative.begin() == "..")
        {
            continue;
        }
        if (!std::filesystem::equivalent(include.path / relative, header, ec) || ec)
        {
            continue;
        }
        bool shadowed = false;
        for (std::size_t other = 0; other < reference.includePaths.size() && !shadowed; ++other)
        {
            const auto& earlier = reference.includePaths[other];
            if (earlier.kind == CppIncludeKind::System && other >= index)
            {
                continue;
            }
            shadowed = std::filesystem::exists(earlier.path / relative, ec);
        }
        if (shadowed)
        {
            return {};
        }
        const auto spelled = relative.generic_u8string();
        return std::string(reinterpret_cast<const char*>(spelled.data()), spelled.size());
    }
    return {};
}
} // namespace

std::variant<CppFileInput, CppBufferInput> cppLibraryReferenceInput(const compilation::CppLibraryReference& reference)
{
    // SH1: a header that lies in a System include directory is included through that directory (`<d3d11.h>`), so
    //     Clang treats it, and every header it reaches, as a system header and keeps their warnings quiet, as for a
    //     header the program reaches with an angled include. Included by its absolute path it was a user header,
    //     and its quoted includes, found next to it, were user headers too.
    std::vector<std::string> systemSpellings;
    bool anySystem = false;
    for (const auto& header : reference.headerPaths)
    {
        systemSpellings.push_back(systemHeaderSpelling(reference, header));
        anySystem |= !systemSpellings.back().empty();
    }
    if (reference.headerPaths.size() <= 1 && !anySystem)
    {
        return CppFileInput{reference.headerPath};
    }
    std::string contents;
    for (std::size_t index = 0; index < reference.headerPaths.size(); ++index)
    {
        if (!systemSpellings[index].empty())
        {
            contents += "#include <" + systemSpellings[index] + ">\n";
            continue;
        }
        const auto spelled = reference.headerPaths[index].generic_u8string();
        contents += "#include \"";
        contents.append(reinterpret_cast<const char*>(spelled.data()), spelled.size());
        contents += "\"\n";
    }
    return CppBufferInput{reference.headerPaths.front().parent_path() / "__nsc_header_group.h", std::move(contents)};
}

bool isCppLibraryReferenceInput(const std::variant<CppFileInput, CppBufferInput>& input,
                                const compilation::CppLibraryReference& reference)
{
    const auto expected = cppLibraryReferenceInput(reference);
    if (input.index() != expected.index())
    {
        return false;
    }
    if (const auto* file = std::get_if<CppFileInput>(&input))
    {
        std::error_code ec;
        return std::filesystem::equivalent(file->path, std::get<CppFileInput>(expected).path, ec) && !ec;
    }
    const auto& buffer = std::get<CppBufferInput>(input);
    const auto& wanted = std::get<CppBufferInput>(expected);
    return buffer.virtualPath == wanted.virtualPath && buffer.contents == wanted.contents;
}
} // namespace nativesharp::interop
