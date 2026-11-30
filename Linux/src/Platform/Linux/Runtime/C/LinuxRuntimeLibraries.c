// Shared libraries loaded at run time.
//
// An import whose C symbol is claimed by two libraries cannot be resolved by the link, so generated code binds it
// at its first call: it loads the library named by `extern C from` with the dynamic loader and looks the symbol up
// in it. The library is searched like any library loaded at run time: the run path of the program, the library
// path of the environment and the directories of the system.

#define _GNU_SOURCE
#include "LinuxRuntime.h"

#include <dlfcn.h>
#include <stddef.h>

void* __nsrt_library_open(const char* name)
{
    if (name == NULL)
    {
        return NULL;
    }
    return dlopen(name, RTLD_NOW | RTLD_LOCAL);
}

void* __nsrt_library_symbol(void* library, const char* name)
{
    if (library == NULL)
    {
        return NULL;
    }
    if (name == NULL)
    {
        return NULL;
    }
    return dlsym(library, name);
}
