#pragma once

#include <string_view>

namespace nativesharp::runtime::internal
{
// LLVM assembly of the linux-x64 runtime support functions (src/Runtime/Linux), compiled when nsc is
// built and embedded by cmake/EmbedLinuxRuntimeIr.cmake.
std::string_view linuxRuntimeSupportIr() noexcept;
}
