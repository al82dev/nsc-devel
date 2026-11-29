#pragma once

#include <filesystem>
#include <span>
#include <string>
#include <vector>

namespace nativesharp::linker
{
// The files a static linux-x64 executable is linked with, besides the program and its libraries: the C
// library startup objects and archives, the compiler runtime (builtins and the crtbegin/crtend objects)
// and the unwinder.
//
// Each directory comes from an environment variable when it is set and from the configuration of nsc
// otherwise:
//   NSC_LINUX_LIBC_DIRECTORY         crt1.o, crti.o, crtn.o, libc.a, libm.a
//   NSC_LINUX_COMPILER_RT_DIRECTORY  clang_rt.crtbegin.o, clang_rt.crtend.o, libclang_rt.builtins.a
//   NSC_LINUX_UNWIND_DIRECTORY       libunwind.a
class LinuxStaticToolchain final
{
public:
    // Resolves the directories and checks that every file exists.
    bool locate(std::string& error);

    // Arguments of an ELF linker invocation (without the program name) that link `objects` and
    // `libraries`, in that order, into the static executable `output`.
    std::vector<std::string> linkArguments(
        const std::filesystem::path& output,
        std::span<const std::filesystem::path> objects,
        std::span<const std::filesystem::path> libraries) const;

    // The C library, compiler runtime and unwinder files that every link reads, in a fixed order. Valid after a
    // successful locate.
    std::vector<std::filesystem::path> inputFiles() const;

private:
    std::filesystem::path libcDirectory_;
    std::filesystem::path compilerRtDirectory_;
    std::filesystem::path unwindDirectory_;
};
}
