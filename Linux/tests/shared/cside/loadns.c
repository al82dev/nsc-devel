/* A C program that loads a NativeSharp shared library with dlopen and calls one of its exports. The runtime is
   not part of the library: its symbols come from the runtime library of the process (L15). */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef int32_t (*Multiply)(int32_t left, int32_t right);

int main(int argc, char** argv)
{
    if (argc != 2) { printf("usage: loadns <library>\n"); return 2; }
    void* library = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    if (library == NULL) { printf("FAIL dlopen %s\n", dlerror()); return 1; }
    Multiply multiply = (Multiply)dlsym(library, "ns_mul");
    if (multiply == NULL) { printf("FAIL dlsym\n"); return 1; }
    void* runtimeSymbol = dlsym(library, "__nativesharp_throw");
    Dl_info owner;
    if (runtimeSymbol == NULL || dladdr(runtimeSymbol, &owner) == 0 || owner.dli_fname == NULL ||
        strstr(owner.dli_fname, "libnativesharp.so.1") == NULL)
    {
        printf("FAIL the runtime does not come from the runtime library\n");
        return 1;
    }
    int32_t result = multiply(9, 9);
    if (dlclose(library) != 0) { printf("FAIL dlclose\n"); return 1; }
    if (result != 81) { printf("FAIL result %d\n", result); return 1; }
    printf("failures 0\n");
    return 0;
}
