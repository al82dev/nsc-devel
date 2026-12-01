/* A C program that loads a NativeSharp shared library at run time and calls its C interface. */
#include <dlfcn.h>
#include <stdio.h>

typedef int (*Area)(int side);

int main(int argc, char** argv)
{
    if (argc != 2)
    {
        printf("usage: loadshapes <library>\n");
        return 2;
    }
    void* library = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    if (library == NULL)
    {
        printf("FAIL dlopen: %s\n", dlerror());
        return 1;
    }
    Area area = (Area)dlsym(library, "shapes_area");
    if (area == NULL)
    {
        printf("FAIL dlsym: %s\n", dlerror());
        return 1;
    }
    int failures = 0;
    if (area(5) != 25)
    {
        printf("FAIL area\n");
        failures++;
    }
    printf("failures %d\n", failures);
    return failures;
}
