// Links a linux-x64 executable from ELF objects with LinuxExecutableBuilder, the path nsc uses for executables, so
// the builder can be tested before the driver reaches it. The executable is a PIE unless --static is given.
//
// Usage: nsc_linux_link_probe -o <output> --entry <symbol> [-O0|-O1|-O2|-O3] [--main-arguments] [--static]
//                             [--library <archive>]... <object>...

#include "nativesharp/LLVM/LlvmOptimizationLevel.h"
#include "nativesharp/Platform/Linux/Linker/LinuxExecutableBuilder.h"

#include <filesystem>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace
{
bool parseLevel(std::string_view text, nativesharp::llvm_backend::LlvmOptimizationLevel& level)
{
    if (text == "-O0")
    {
        level = nativesharp::llvm_backend::LlvmOptimizationLevel::O0;
        return true;
    }
    if (text == "-O1")
    {
        level = nativesharp::llvm_backend::LlvmOptimizationLevel::O1;
        return true;
    }
    if (text == "-O2")
    {
        level = nativesharp::llvm_backend::LlvmOptimizationLevel::O2;
        return true;
    }
    if (text == "-O3")
    {
        level = nativesharp::llvm_backend::LlvmOptimizationLevel::O3;
        return true;
    }
    return false;
}
}

int main(int argc, char** argv)
{
    std::filesystem::path output;
    std::string entry;
    bool mainArguments = false;
    nativesharp::linker::LinuxLinkMode mode = nativesharp::linker::LinuxLinkMode::Dynamic;
    nativesharp::llvm_backend::LlvmOptimizationLevel level = nativesharp::llvm_backend::LlvmOptimizationLevel::O0;
    std::vector<std::filesystem::path> objects;
    std::vector<std::filesystem::path> libraries;
    for (int index = 1; index < argc; ++index)
    {
        const std::string_view argument = argv[index];
        const bool hasValue = index + 1 < argc;
        if (argument == "-o")
        {
            if (!hasValue)
            {
                std::cerr << "-o needs a value\n";
                return 2;
            }
            output = argv[++index];
        }
        else if (argument == "--entry")
        {
            if (!hasValue)
            {
                std::cerr << "--entry needs a value\n";
                return 2;
            }
            entry = argv[++index];
        }
        else if (argument == "--library")
        {
            if (!hasValue)
            {
                std::cerr << "--library needs a value\n";
                return 2;
            }
            libraries.emplace_back(argv[++index]);
        }
        else if (argument == "--main-arguments")
        {
            mainArguments = true;
        }
        else if (argument == "--static")
        {
            mode = nativesharp::linker::LinuxLinkMode::Static;
        }
        else if (parseLevel(argument, level))
        {
            continue;
        }
        else
        {
            objects.emplace_back(argument);
        }
    }
    nativesharp::linker::LinuxExecutableBuilder builder;
    builder.setMainArguments(mainArguments);
    builder.setLinkLibraries(libraries);
    builder.setLinkMode(mode);
    std::string error;
    if (!builder.buildObjects(objects, output, level, entry, error))
    {
        std::cerr << "nsc_linux_link_probe: " << error << '\n';
        return 1;
    }
    std::cout << "linux-x64 executable: ok\n"
              << "entry-point: 0x" << std::hex << builder.info().entryPoint << std::dec << '\n'
              << "program-headers: " << builder.info().programHeaderCount << '\n'
              << "sections: " << builder.info().sectionCount << '\n';
    if (!builder.linkerMessages().empty())
    {
        std::cout << "linker-messages:\n" << builder.linkerMessages();
    }
    return 0;
}
