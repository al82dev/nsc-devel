#pragma once

#include <cstdint>

namespace nativesharp::linker
{
struct ElfExecutableInfo final
{
    std::uint64_t entryPoint = 0;
    std::uint16_t programHeaderCount = 0;
    std::uint16_t sectionCount = 0;
};
}
