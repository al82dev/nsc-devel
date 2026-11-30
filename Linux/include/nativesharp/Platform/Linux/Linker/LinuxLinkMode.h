#pragma once

namespace nativesharp::linker
{
// How an executable is linked (L13): a position-independent executable that the dynamic loader of the system
// starts with the C library of the system, or a static executable that carries the C library in it.
enum class LinuxLinkMode
{
    Dynamic,
    Static
};
}
