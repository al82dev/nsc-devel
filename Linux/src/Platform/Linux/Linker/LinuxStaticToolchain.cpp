#include "nativesharp/Platform/Linux/Linker/LinuxStaticToolchain.h"

#include <array>
#include <cstdlib>
#include <string_view>
#include <system_error>

#if !defined(NSC_LINUX_LIBC_DIRECTORY_DEFAULT)
#define NSC_LINUX_LIBC_DIRECTORY_DEFAULT ""
#endif
#if !defined(NSC_LINUX_COMPILER_RT_DIRECTORY_DEFAULT)
#define NSC_LINUX_COMPILER_RT_DIRECTORY_DEFAULT ""
#endif
#if !defined(NSC_LINUX_UNWIND_DIRECTORY_DEFAULT)
#define NSC_LINUX_UNWIND_DIRECTORY_DEFAULT ""
#endif

namespace nativesharp::linker
{
namespace
{
constexpr std::array<std::string_view, 5> kLibcFiles = {"crt1.o", "crti.o", "crtn.o", "libc.a", "libm.a"};
constexpr std::array<std::string_view, 3> kCompilerRtFiles = {
    "clang_rt.crtbegin.o", "clang_rt.crtend.o", "libclang_rt.builtins.a"};
constexpr std::array<std::string_view, 1> kUnwindFiles = {"libunwind.a"};

std::filesystem::path configuredDirectory(const char* variable, const char* fallback)
{
    const char* value = std::getenv(variable);
    if (value != nullptr)
    {
        if (value[0] != '\0')
        {
            return std::filesystem::path(value);
        }
    }
    return std::filesystem::path(fallback);
}

bool checkFiles(
    const std::filesystem::path& directory,
    std::span<const std::string_view> files,
    const char* variable,
    std::string& error)
{
    if (directory.empty())
    {
        error = std::string("no directory is configured for the linux-x64 link; set ") + variable;
        return false;
    }
    for (const std::string_view file : files)
    {
        const std::filesystem::path path = directory / std::string(file);
        std::error_code statusError;
        if (!std::filesystem::is_regular_file(path, statusError))
        {
            error = "linux-x64 link input '" + path.string() + "' was not found (directory from " + variable +
                " or the nsc configuration)";
            return false;
        }
    }
    return true;
}
}

bool LinuxStaticToolchain::locate(std::string& error)
{
    error.clear();
    libcDirectory_ = configuredDirectory("NSC_LINUX_LIBC_DIRECTORY", NSC_LINUX_LIBC_DIRECTORY_DEFAULT);
    compilerRtDirectory_ = configuredDirectory(
        "NSC_LINUX_COMPILER_RT_DIRECTORY", NSC_LINUX_COMPILER_RT_DIRECTORY_DEFAULT);
    unwindDirectory_ = configuredDirectory("NSC_LINUX_UNWIND_DIRECTORY", NSC_LINUX_UNWIND_DIRECTORY_DEFAULT);
    if (!checkFiles(libcDirectory_, kLibcFiles, "NSC_LINUX_LIBC_DIRECTORY", error))
    {
        return false;
    }
    if (!checkFiles(compilerRtDirectory_, kCompilerRtFiles, "NSC_LINUX_COMPILER_RT_DIRECTORY", error))
    {
        return false;
    }
    return checkFiles(unwindDirectory_, kUnwindFiles, "NSC_LINUX_UNWIND_DIRECTORY", error);
}

// Static, non-position-independent executable: the C library startup objects frame the program, the
// compiler runtime objects run the .init_array/.fini_array tables, and the archives are searched as one
// group because the C library, the builtins and the unwinder refer to each other. The unwinder archive
// names "dl" and "pthread" as dependent libraries; the C library directory is on the search path so they
// resolve to its static archives.
std::vector<std::string> LinuxStaticToolchain::linkArguments(
    const std::filesystem::path& output,
    std::span<const std::filesystem::path> objects,
    std::span<const std::filesystem::path> libraries) const
{
    std::vector<std::string> arguments = {
        "-m", "elf_x86_64", "-static", "--eh-frame-hdr", "-z", "noexecstack", "-o", output.string(),
        "-L" + libcDirectory_.string(),
        (libcDirectory_ / "crt1.o").string(),
        (libcDirectory_ / "crti.o").string(),
        (compilerRtDirectory_ / "clang_rt.crtbegin.o").string()};
    for (const std::filesystem::path& object : objects)
    {
        arguments.push_back(object.string());
    }
    for (const std::filesystem::path& library : libraries)
    {
        arguments.push_back(library.string());
    }
    arguments.push_back("--start-group");
    arguments.push_back((libcDirectory_ / "libc.a").string());
    arguments.push_back((libcDirectory_ / "libm.a").string());
    arguments.push_back((compilerRtDirectory_ / "libclang_rt.builtins.a").string());
    arguments.push_back((unwindDirectory_ / "libunwind.a").string());
    arguments.push_back("--end-group");
    arguments.push_back((compilerRtDirectory_ / "clang_rt.crtend.o").string());
    arguments.push_back((libcDirectory_ / "crtn.o").string());
    return arguments;
}

std::vector<std::filesystem::path> LinuxStaticToolchain::inputFiles() const
{
    std::vector<std::filesystem::path> files;
    for (const std::string_view file : kLibcFiles)
    {
        files.push_back(libcDirectory_ / std::string(file));
    }
    for (const std::string_view file : kCompilerRtFiles)
    {
        files.push_back(compilerRtDirectory_ / std::string(file));
    }
    for (const std::string_view file : kUnwindFiles)
    {
        files.push_back(unwindDirectory_ / std::string(file));
    }
    return files;
}
}
