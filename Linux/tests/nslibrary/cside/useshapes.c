/* A C program that uses a NativeSharp library through its C interface. */
#include <stdio.h>

int shapes_area(int side);

int main(void)
{
    int failures = 0;
    if (shapes_area(7) != 49)
    {
        printf("FAIL area\n");
        failures++;
    }
    printf("failures %d\n", failures);
    return failures;
}
