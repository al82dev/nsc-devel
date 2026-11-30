#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace nativesharp::linker
{
struct ElfExecutableInfo final
{
    std::uint64_t entryPoint = 0;
    std::uint16_t programHeaderCount = 0;
    std::uint16_t sectionCount = 0;
    // The program interpreter (PT_INTERP) of a dynamic executable.
    std::string interpreter;
    // DT_NEEDED, DT_SONAME and DT_RUNPATH of a dynamic file.
    std::vector<std::string> needed;
    std::string soname;
    std::string runpath;
};
}
