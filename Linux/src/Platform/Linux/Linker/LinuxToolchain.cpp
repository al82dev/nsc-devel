#include "nativesharp/Platform/Linux/Linker/LinuxToolchain.h"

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
#if !defined(NSC_LINUX_GCC_DIRECTORY_DEFAULT)
#define NSC_LINUX_GCC_DIRECTORY_DEFAULT ""
#endif

namespace nativesharp::linker
{
namespace
{
// Static executables: the archives of the C library and the startup files of a non-PIE program.
constexpr std::array<std::string_view, 5> kStaticLibcFiles = {"crt1.o", "crti.o", "crtn.o", "libc.a", "libm.a"};
constexpr std::array<std::string_view, 3> kCompilerRtFiles = {
    "clang_rt.crtbegin.o", "clang_rt.crtend.o", "libclang_rt.builtins.a"};
constexpr std::array<std::string_view, 1> kUnwindFiles = {"libunwind.a"};
// The system C++ standard library, linked only where a program uses it (C++ references): its archive for a static
// executable, the shared library (as needed) for a dynamic one.
constexpr std::array<std::string_view, 1> kStaticCppFiles = {"libstdc++.a"};
// Dynamic executables and shared libraries: the C library of the system and the startup files of a PIE.
constexpr std::array<std::string_view, 6> kDynamicLibcFiles = {
    "Scrt1.o", "crti.o", "crtn.o", "libc.so", "libc_nonshared.a", "libm.so"};
constexpr std::array<std::string_view, 5> kGccFiles = {
    "crtbeginS.o", "crtendS.o", "libgcc.a", "libgcc_s.so", "libstdc++.so"};
constexpr const char* kProgramInterpreter = "/lib64/ld-linux-x86-64.so.2";
// Shared libraries are looked up next to the program or library that needs them first (DT_RUNPATH).
constexpr const char* kOriginRunPath = "$ORIGIN";

void appendDynamicOptions(std::vector<std::string>& arguments)
{
    arguments.push_back("-z");
    arguments.push_back("relro");
    arguments.push_back("-z");
    arguments.push_back("now");
    arguments.push_back("--hash-style=gnu");
    arguments.push_back("--build-id");
    arguments.push_back("--enable-new-dtags");
    arguments.push_back("-rpath");
    arguments.push_back(kOriginRunPath);
}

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

void appendFiles(
    std::vector<std::filesystem::path>& files,
    const std::filesystem::path& directory,
    std::span<const std::string_view> names)
{
    for (const std::string_view name : names)
    {
        files.push_back(directory / std::string(name));
    }
}
}

const char* LinuxToolchain::programInterpreter() noexcept
{
    return kProgramInterpreter;
}

bool LinuxToolchain::locate(LinuxLinkMode mode, std::string& error)
{
    error.clear();
    libcDirectory_ = configuredDirectory("NSC_LINUX_LIBC_DIRECTORY", NSC_LINUX_LIBC_DIRECTORY_DEFAULT);
    compilerRtDirectory_ = configuredDirectory(
        "NSC_LINUX_COMPILER_RT_DIRECTORY", NSC_LINUX_COMPILER_RT_DIRECTORY_DEFAULT);
    unwindDirectory_ = configuredDirectory("NSC_LINUX_UNWIND_DIRECTORY", NSC_LINUX_UNWIND_DIRECTORY_DEFAULT);
    gccDirectory_ = configuredDirectory("NSC_LINUX_GCC_DIRECTORY", NSC_LINUX_GCC_DIRECTORY_DEFAULT);
    if (mode == LinuxLinkMode::Dynamic)
    {
        if (!checkFiles(libcDirectory_, kDynamicLibcFiles, "NSC_LINUX_LIBC_DIRECTORY", error))
        {
            return false;
        }
        if (!checkFiles(unwindDirectory_, kUnwindFiles, "NSC_LINUX_UNWIND_DIRECTORY", error))
        {
            return false;
        }
        return checkFiles(gccDirectory_, kGccFiles, "NSC_LINUX_GCC_DIRECTORY", error);
    }
    if (!checkFiles(libcDirectory_, kStaticLibcFiles, "NSC_LINUX_LIBC_DIRECTORY", error))
    {
        return false;
    }
    if (!checkFiles(compilerRtDirectory_, kCompilerRtFiles, "NSC_LINUX_COMPILER_RT_DIRECTORY", error))
    {
        return false;
    }
    if (!checkFiles(gccDirectory_, kStaticCppFiles, "NSC_LINUX_GCC_DIRECTORY", error))
    {
        return false;
    }
    return checkFiles(unwindDirectory_, kUnwindFiles, "NSC_LINUX_UNWIND_DIRECTORY", error);
}

void LinuxToolchain::appendDynamicStart(std::vector<std::string>& arguments) const
{
    arguments.push_back("-pie");
    arguments.push_back("--dynamic-linker");
    arguments.push_back(kProgramInterpreter);
    arguments.push_back((libcDirectory_ / "Scrt1.o").string());
    arguments.push_back((libcDirectory_ / "crti.o").string());
    arguments.push_back((gccDirectory_ / "crtbeginS.o").string());
}

// The order of the system C compiler driver: the compiler support library, its shared part only when needed,
// then the C library and the support library again for what the C library uses.
void LinuxToolchain::appendDynamicEnd(std::vector<std::string>& arguments) const
{
    arguments.push_back("-L" + gccDirectory_.string());
    arguments.push_back("-L" + libcDirectory_.string());
    arguments.push_back("--as-needed");
    arguments.push_back("-lstdc++");
    arguments.push_back("-lm");
    arguments.push_back("--no-as-needed");
    arguments.push_back("-lgcc");
    arguments.push_back("--as-needed");
    arguments.push_back("-lgcc_s");
    arguments.push_back("--no-as-needed");
    arguments.push_back("-lc");
    arguments.push_back("-lgcc");
    arguments.push_back("--as-needed");
    arguments.push_back("-lgcc_s");
    arguments.push_back("--no-as-needed");
    // Provisional (library phase): programs that call the unw_* stack walking API of the configured Clang's
    // unwinder get it from its archive. The _Unwind_* functions are already resolved by the compiler support
    // library above, so only the unw_* objects are taken from the archive.
    arguments.push_back((unwindDirectory_ / "libunwind.a").string());
    arguments.push_back((gccDirectory_ / "crtendS.o").string());
    arguments.push_back((libcDirectory_ / "crtn.o").string());
}

void LinuxToolchain::appendStaticStart(std::vector<std::string>& arguments) const
{
    arguments.push_back("-static");
    arguments.push_back("-L" + libcDirectory_.string());
    arguments.push_back((libcDirectory_ / "crt1.o").string());
    arguments.push_back((libcDirectory_ / "crti.o").string());
    arguments.push_back((compilerRtDirectory_ / "clang_rt.crtbegin.o").string());
}

void LinuxToolchain::appendStaticEnd(std::vector<std::string>& arguments) const
{
    arguments.push_back("--start-group");
    arguments.push_back((gccDirectory_ / "libstdc++.a").string());
    arguments.push_back((libcDirectory_ / "libc.a").string());
    arguments.push_back((libcDirectory_ / "libm.a").string());
    arguments.push_back((compilerRtDirectory_ / "libclang_rt.builtins.a").string());
    arguments.push_back((unwindDirectory_ / "libunwind.a").string());
    arguments.push_back("--end-group");
    arguments.push_back((compilerRtDirectory_ / "clang_rt.crtend.o").string());
    arguments.push_back((libcDirectory_ / "crtn.o").string());
}

std::vector<std::string> LinuxToolchain::linkArguments(
    LinuxLinkMode mode,
    const std::filesystem::path& output,
    std::span<const std::filesystem::path> objects,
    std::span<const std::filesystem::path> libraries) const
{
    std::vector<std::string> arguments = {
        "-m", "elf_x86_64", "--eh-frame-hdr", "-z", "noexecstack", "-o", output.string()};
    if (mode == LinuxLinkMode::Dynamic)
    {
        appendDynamicOptions(arguments);
        appendDynamicStart(arguments);
    }
    else
    {
        appendStaticStart(arguments);
    }
    for (const std::filesystem::path& object : objects)
    {
        arguments.push_back(object.string());
    }
    for (const std::filesystem::path& library : libraries)
    {
        arguments.push_back(library.string());
    }
    if (mode == LinuxLinkMode::Dynamic)
    {
        appendDynamicEnd(arguments);
    }
    else
    {
        appendStaticEnd(arguments);
    }
    return arguments;
}

std::vector<std::string> LinuxToolchain::sharedLibraryArguments(
    const std::filesystem::path& output,
    const std::string& soname,
    const std::filesystem::path& versionScript,
    std::span<const std::filesystem::path> objects,
    std::span<const std::filesystem::path> libraries) const
{
    std::vector<std::string> arguments = {
        "-m", "elf_x86_64", "--eh-frame-hdr", "-z", "noexecstack", "-o", output.string(), "-shared", "-soname",
        soname, "-z", "defs"};
    // Without a version script every global symbol is exported (the runtime library).
    if (!versionScript.empty())
    {
        arguments.push_back("--version-script");
        arguments.push_back(versionScript.string());
    }
    appendDynamicOptions(arguments);
    arguments.push_back((libcDirectory_ / "crti.o").string());
    arguments.push_back((gccDirectory_ / "crtbeginS.o").string());
    for (const std::filesystem::path& object : objects)
    {
        arguments.push_back(object.string());
    }
    for (const std::filesystem::path& library : libraries)
    {
        arguments.push_back(library.string());
    }
    appendDynamicEnd(arguments);
    return arguments;
}

std::vector<std::filesystem::path> LinuxToolchain::inputFiles(LinuxLinkMode mode) const
{
    std::vector<std::filesystem::path> files;
    if (mode == LinuxLinkMode::Dynamic)
    {
        appendFiles(files, libcDirectory_, kDynamicLibcFiles);
        appendFiles(files, gccDirectory_, kGccFiles);
        appendFiles(files, unwindDirectory_, kUnwindFiles);
        return files;
    }
    appendFiles(files, libcDirectory_, kStaticLibcFiles);
    appendFiles(files, compilerRtDirectory_, kCompilerRtFiles);
    appendFiles(files, gccDirectory_, kStaticCppFiles);
    appendFiles(files, unwindDirectory_, kUnwindFiles);
    return files;
}
}
