#include "sysvwide.h"

#include <stdarg.h>

__int128 wide_add(__int128 left, __int128 right) { return left + right; }
unsigned __int128 wide_multiply(unsigned __int128 value, unsigned long factor) { return value * factor; }
long wide_late(long a, long b, long c, long d, long e, __int128 x)
{
    return a + b + c + d + e + (long)(x >> 64) * 1000 + (long)x;
}
__int128 wide_call(wide_operation operation)
{
    return operation(((__int128)3 << 64) | 5, ((__int128)1 << 64) | 7);
}
static __int128 wide_subtract(__int128 left, __int128 right) { return left - right; }
wide_operation wide_get_subtract(void) { return wide_subtract; }
float wide_f4_sum(wide_f4 v) { return v[0] + 2 * v[1] + 3 * v[2] + 4 * v[3]; }
wide_f4 wide_f4_make(float a, float b, float c, float d) { wide_f4 r = { a, b, c, d }; return r; }
wide_f16 wide_f16_make(float first)
{
    wide_f16 r;
    for (int i = 0; i < 16; i++) r[i] = first + i;
    return r;
}
long wide_variadic(__int128 x, int count, ...)
{
    va_list arguments;
    va_start(arguments, count);
    long sum = (long)(x >> 64) * 1000 + (long)x;
    for (int i = 0; i < count; i++) sum += va_arg(arguments, int);
    va_end(arguments);
    return sum;
}
__int128 wide_variadic_result(int count, ...)
{
    va_list arguments;
    va_start(arguments, count);
    __int128 sum = (__int128)1 << 100;
    for (int i = 0; i < count; i++) sum += va_arg(arguments, int);
    va_end(arguments);
    return sum;
}
