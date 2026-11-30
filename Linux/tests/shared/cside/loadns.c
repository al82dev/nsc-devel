/* A C program that loads a NativeSharp shared library with dlopen and calls one of its exports. */
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>

typedef int32_t (*Multiply)(int32_t left, int32_t right);

int main(int argc, char** argv)
{
    if (argc != 2) { printf("usage: loadns <library>\n"); return 2; }
    void* library = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    if (library == NULL) { printf("FAIL dlopen %s\n", dlerror()); return 1; }
    Multiply multiply = (Multiply)dlsym(library, "ns_mul");
    if (multiply == NULL) { printf("FAIL dlsym\n"); return 1; }
    if (dlsym(library, "__nativesharp_throw") != NULL) { printf("FAIL runtime symbol is visible\n"); return 1; }
    int32_t result = multiply(9, 9);
    if (dlclose(library) != 0) { printf("FAIL dlclose\n"); return 1; }
    if (result != 81) { printf("FAIL result %d\n", result); return 1; }
    printf("failures 0\n");
    return 0;
}
