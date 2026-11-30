/* SIMD values by value across extern C: the C vector types have the ABI of __m128, __m128d, __m128i and __m256. */
#include <stdint.h>

typedef float v4sf __attribute__((vector_size(16)));
typedef double v2df __attribute__((vector_size(16)));
typedef int32_t v4si __attribute__((vector_size(16)));
typedef int64_t v2di __attribute__((vector_size(16)));
typedef float v8sf __attribute__((vector_size(32)));
typedef v4sf (*VectorOperation)(v4sf left, v4sf right);

float c_f4_sum(v4sf v) { return v[0] + 2 * v[1] + 3 * v[2] + 4 * v[3]; }
v4sf c_f4_make(float a, float b, float c, float d) { v4sf r = { a, b, c, d }; return r; }
double c_d2_sum(v2df v) { return v[0] + 10 * v[1]; }
v2df c_d2_make(double a, double b) { v2df r = { a, b }; return r; }
int32_t c_i4_sum(v4si v) { return v[0] + 2 * v[1] + 3 * v[2] + 4 * v[3]; }
v4si c_i4_make(int32_t a, int32_t b, int32_t c, int32_t d) { v4si r = { a, b, c, d }; return r; }
int64_t c_l2_sum(v2di v) { return v[0] + 10 * v[1]; }
float c_f8_sum(v8sf v) { return v[0] + v[1] + v[2] + v[3] + v[4] + v[5] + v[6] + 100 * v[7]; }
v8sf c_f8_make(float a) { v8sf r = { a, a + 1, a + 2, a + 3, a + 4, a + 5, a + 6, a + 7 }; return r; }
double c_mixed(double a, v4sf b, int32_t c, v8sf d, v2df e, float f)
{
    return a + b[3] * 10 + c * 100 + d[7] * 1000 + e[1] * 10000 + f * 100000;
}
v4sf c_call_operation(VectorOperation operation)
{
    v4sf left = { 1, 2, 3, 4 };
    v4sf right = { 10, 20, 30, 40 };
    return operation(left, right);
}
static v4sf c_add_impl(v4sf left, v4sf right) { return left + right; }
VectorOperation c_get_add(void) { return c_add_impl; }

extern v4sf ns_f4_scale(v4sf v, float s);
extern float ns_f8_sum(v8sf v);
extern v8sf ns_f8_make(float a);
extern double ns_mixed(double a, v4sf b, int32_t c, v8sf d, v2df e, float f);

int32_t c_check_simd_exports(void)
{
    int32_t failures = 0;
    v4sf v = { 1, 2, 3, 4 };
    v4sf s = ns_f4_scale(v, 2);
    if (s[0] != 2 || s[1] != 4 || s[2] != 6 || s[3] != 8) failures++;
    v8sf w = { 1, 1, 1, 1, 1, 1, 1, 2 };
    if (ns_f8_sum(w) != c_f8_sum(w)) failures++;
    v8sf m = ns_f8_make(3);
    if (m[0] != 3 || m[7] != 10) failures++;
    v2df e = { 5, 6 };
    if (ns_mixed(1, v, 2, w, e, 3) != c_mixed(1, v, 2, w, e, 3)) failures++;
    return failures;
}

/* The same signature mixes plain float records and a SIMD vector: a record of four floats takes two XMM registers,
   the vector one, a record of three floats two. V4, v4sf, V3, V4 and v4sf take the eight XMM registers exactly, so
   the last float goes on the stack; a wrong class moves every later value. */
typedef struct { float x; float y; float z; float w; } V4;
typedef struct { float x; float y; float z; } V3;
typedef double (*LayoutOperation)(V4 a, v4sf b, V3 c, V4 d, v4sf e, float f);

double c_layout(V4 a, v4sf b, V3 c, V4 d, v4sf e, float f)
{
    return a.x + a.w * 2 + b[0] * 3 + b[3] * 4 + c.x * 5 + c.z * 6 + d.y * 7 + d.w * 8 + e[1] * 9 + e[2] * 10 +
           f * 11;
}
V4 c_ret_v4(float x, float y, float z, float w) { V4 r = { x, y, z, w }; return r; }
V3 c_ret_v3(float x, float y, float z) { V3 r = { x, y, z }; return r; }
double c_call_layout(LayoutOperation operation)
{
    V4 a = { 1, 2, 3, 4 };
    v4sf b = { 5, 6, 7, 8 };
    V3 c = { 9, 10, 11 };
    V4 d = { 12, 13, 14, 15 };
    v4sf e = { 16, 17, 18, 19 };
    return operation(a, b, c, d, e, 20);
}
LayoutOperation c_get_layout(void) { return c_layout; }

/* Vectors after the registers run out: s, v, t and w go on the stack, v at its 16-byte and w at its 32-byte
   alignment, with gaps after s and t; a vector placed at 8-byte alignment moves v, t and w. */
typedef double (*LateOperation)(double a, double b, double c, double d, double e, double f, double g, double h,
                                int64_t r1, int64_t r2, int64_t r3, int64_t r4, int64_t r5, int64_t r6, int64_t s,
                                v4sf v, int64_t t, v8sf w);

double c_late(double a, double b, double c, double d, double e, double f, double g, double h, int64_t r1,
              int64_t r2, int64_t r3, int64_t r4, int64_t r5, int64_t r6, int64_t s, v4sf v, int64_t t, v8sf w)
{
    return a + b + c + d + e + f + g + h + (double)(r1 + r2 + r3 + r4 + r5 + r6) + (double)s * 10 + v[0] * 100 +
           v[3] * 1000 + (double)t * 10000 + w[0] * 100000 + w[7] * 1000000;
}
double c_call_late(LateOperation operation)
{
    v4sf v = { 1, 2, 3, 4 };
    v8sf w = { 5, 6, 7, 8, 9, 10, 11, 12 };
    return operation(1, 2, 3, 4, 5, 6, 7, 8, 1, 2, 3, 4, 5, 6, 7, v, 9, w);
}
LateOperation c_get_late(void) { return c_late; }

extern double ns_late(double a, double b, double c, double d, double e, double f, double g, double h, int64_t r1,
                      int64_t r2, int64_t r3, int64_t r4, int64_t r5, int64_t r6, int64_t s, v4sf v, int64_t t,
                      v8sf w);
extern double ns_layout(V4 a, v4sf b, V3 c, V4 d, v4sf e, float f);
extern V4 ns_ret_v4(float x, float y, float z, float w);
extern V3 ns_ret_v3(float x, float y, float z);

int32_t c_check_layout_exports(void)
{
    int32_t failures = 0;
    V4 a = { 1, 2, 3, 4 };
    v4sf b = { 5, 6, 7, 8 };
    V3 c = { 9, 10, 11 };
    V4 d = { 12, 13, 14, 15 };
    v4sf e = { 16, 17, 18, 19 };
    if (ns_layout(a, b, c, d, e, 20) != c_layout(a, b, c, d, e, 20)) failures++;
    V4 r4 = ns_ret_v4(1, 2, 3, 4);
    if (r4.x != 1 || r4.y != 2 || r4.z != 3 || r4.w != 4) failures++;
    V3 r3 = ns_ret_v3(5, 6, 7);
    if (r3.x != 5 || r3.y != 6 || r3.z != 7) failures++;
    v4sf v = { 1, 2, 3, 4 };
    v8sf w = { 5, 6, 7, 8, 9, 10, 11, 12 };
    double late = c_late(1, 2, 3, 4, 5, 6, 7, 8, 1, 2, 3, 4, 5, 6, 7, v, 9, w);
    if (ns_late(1, 2, 3, 4, 5, 6, 7, 8, 1, 2, 3, 4, 5, 6, 7, v, 9, w) != late) failures++;
    return failures;
}
