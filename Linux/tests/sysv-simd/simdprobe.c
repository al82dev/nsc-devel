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
