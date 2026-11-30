/* Reference of the 512-bit probe: each boundary of the NativeSharp program written in C, so that the registers and
 * stack slots Clang uses can be compared with those of nsc. ref_call_* call the C functions as the program does and
 * store the result, ns_* are the exports, ref_callback is the callback and ref_call_pointer calls a function
 * pointer. */
#include "zmm_types.h"

float c_f16_sum(f16 v);
f16 c_f16_make(float a);
double c_mixed(double a, f16 b, int c, d8 d, i16 e, float f);
l8 c_l8_twice(l8 v);
float c_nine(f16 a, f16 b, f16 c, f16 d, f16 e, f16 f, f16 g, f16 h, f16 i);
float c_late(f16 a, f16 b, f16 c, f16 d, f16 e, f16 f, f16 g, f16 h, long r1, long r2, long r3, long r4,
    long r5, long r6, long s, f16 v);
f16 c_call_op(operation16 operation);
operation16 c_get_op(void);

void ref_call_c_f16_sum(f16 *v, float *out)
{
    *out = c_f16_sum(*v);
}

void ref_call_c_f16_make(float *a, f16 *out)
{
    *out = c_f16_make(*a);
}

void ref_call_c_mixed(f16 *b, d8 *d, i16 *e, double *out)
{
    *out = c_mixed(1.0, *b, 2, *d, *e, 3.0f);
}

void ref_call_c_l8_twice(l8 *v, l8 *out)
{
    *out = c_l8_twice(*v);
}

void ref_call_c_nine(f16 *v, f16 *m, float *out)
{
    *out = c_nine(*v, *m, *v, *m, *v, *m, *v, *m, *v);
}

void ref_call_c_late(f16 *v, f16 *m, float *out)
{
    *out = c_late(*v, *m, *v, *m, *v, *m, *v, *m, 1, 2, 3, 4, 5, 6, 7, *v);
}

float ns_f16_sum(f16 v)
{
    return v[0] + v[11];
}

f16 ns_f16_make(float a)
{
    f16 r = {0};
    r[0] = a;
    r[11] = a + 1.0f;
    return r;
}

double ns_mixed(double a, f16 b, int c, d8 d, i16 e, float f)
{
    return a + b[0] + c + d[0] + e[0] + f;
}

l8 ns_l8_twice(l8 v)
{
    v[0] = v[0] * 2;
    return v;
}

float ns_nine(f16 a, f16 b, f16 c, f16 d, f16 e, f16 f, f16 g, f16 h, f16 i)
{
    return a[0] + b[0] + c[0] + d[0] + e[0] + f[0] + g[0] + h[0] + i[11];
}

float ns_late(f16 a, f16 b, f16 c, f16 d, f16 e, f16 f, f16 g, f16 h, long r1, long r2, long r3, long r4,
    long r5, long r6, long s, f16 v)
{
    float vectors = a[0] + b[0] + c[0] + d[0] + e[0] + f[0] + g[0] + h[0];
    return (float)(r1 + r2 + r3 + r4 + r5 + r6 + s) + vectors + v[0] + v[11];
}

f16 ref_callback(f16 left, f16 right)
{
    f16 r = left;
    r[0] = left[0] + right[0];
    return r;
}

void ref_call_pointer(operation16 operation, f16 *left, f16 *right, f16 *out)
{
    *out = operation(*left, *right);
}
