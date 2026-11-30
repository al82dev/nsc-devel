/* The C side of the 512-bit probe. The program is only built: the host has no AVX-512. */
#include "zmm_types.h"

float ns_f16_sum(f16 v);
f16 ns_f16_make(float a);
double ns_mixed(double a, f16 b, int c, d8 d, i16 e, float f);
l8 ns_l8_twice(l8 v);
float ns_nine(f16 a, f16 b, f16 c, f16 d, f16 e, f16 f, f16 g, f16 h, f16 i);
float ns_late(f16 a, f16 b, f16 c, f16 d, f16 e, f16 f, f16 g, f16 h, long r1, long r2, long r3, long r4,
    long r5, long r6, long s, f16 v);

float c_f16_sum(f16 v)
{
    return v[0] + v[11];
}

f16 c_f16_make(float a)
{
    f16 r = {0};
    r[0] = a;
    r[11] = a + 1.0f;
    return r;
}

double c_mixed(double a, f16 b, int c, d8 d, i16 e, float f)
{
    return a + b[0] + c + d[0] + e[0] + f;
}

l8 c_l8_twice(l8 v)
{
    v[0] = v[0] * 2;
    return v;
}

float c_nine(f16 a, f16 b, f16 c, f16 d, f16 e, f16 f, f16 g, f16 h, f16 i)
{
    return a[0] + b[0] + c[0] + d[0] + e[0] + f[0] + g[0] + h[0] + i[11];
}

float c_late(f16 a, f16 b, f16 c, f16 d, f16 e, f16 f, f16 g, f16 h, long r1, long r2, long r3, long r4,
    long r5, long r6, long s, f16 v)
{
    float vectors = a[0] + b[0] + c[0] + d[0] + e[0] + f[0] + g[0] + h[0];
    return (float)(r1 + r2 + r3 + r4 + r5 + r6 + s) + vectors + v[0] + v[11];
}

static f16 c_add(f16 left, f16 right)
{
    return left + right;
}

f16 c_call_op(operation16 operation)
{
    f16 a = {1.0f};
    f16 b = {2.0f};
    return operation(a, b);
}

operation16 c_get_op(void)
{
    return c_add;
}

int c_check_exports(void)
{
    f16 a = {1.0f};
    d8 d = {2.0};
    i16 e = {3};
    l8 l = {4};
    double total = ns_f16_sum(a) + ns_f16_make(1.0f)[0] + ns_mixed(1.0, a, 2, d, e, 3.0f) + ns_l8_twice(l)[0];
    total = total + ns_nine(a, a, a, a, a, a, a, a, a);
    total = total + ns_late(a, a, a, a, a, a, a, a, 1, 2, 3, 4, 5, 6, 7, a);
    return total == 0.0;
}
