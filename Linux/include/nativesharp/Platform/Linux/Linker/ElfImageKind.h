#pragma once

namespace nativesharp::linker
{
// The kinds of linked ELF files nsc produces on linux-x64.
enum class ElfImageKind
{
    DynamicExecutable,
    StaticExecutable,
    SharedLibrary
};
}
