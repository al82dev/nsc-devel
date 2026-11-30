/* A C program linked against a NativeSharp shared library. */
#include <stdint.h>
#include <stdio.h>

typedef struct { double x; double y; } Point;
typedef int32_t (*Combine)(int32_t left, int32_t right);

int32_t ns_mul(int32_t left, int32_t right);
double ns_length2(Point point);
int32_t ns_fold(const int32_t* values, int32_t count, Combine combine);
int64_t ns_text_length(const char* text);

static int32_t subtract(int32_t left, int32_t right)
{
    return left - right;
}

int main(void)
{
    int failures = 0;
    Point point = { 3.0, 4.0 };
    int32_t values[4] = { 100, 1, 2, 3 };
    if (ns_mul(6, 7) != 42) { printf("FAIL mul\n"); failures++; }
    if (ns_length2(point) != 25.0) { printf("FAIL length2\n"); failures++; }
    if (ns_fold(values, 4, subtract) != 94) { printf("FAIL fold\n"); failures++; }
    if (ns_text_length("shared") != 6) { printf("FAIL text\n"); failures++; }
    printf("failures %d\n", failures);
    return failures;
}
