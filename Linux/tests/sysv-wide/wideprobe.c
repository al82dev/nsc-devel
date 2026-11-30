/* __int128 and _Float16 by value across extern C, alone and inside records. */
#include <stdint.h>

typedef __int128 i128;
typedef struct { i128 v; } WI;
typedef struct { int64_t tag; i128 v; } TI;
typedef struct { _Float16 a; _Float16 b; float c; } HHF;
typedef i128 (*WideOperation)(i128 a, i128 b);
typedef _Float16 (*HalfOperation)(_Float16 h);

i128 c_i128_add(i128 a, i128 b) { return a + b; }
int64_t c_i128_high(i128 a) { return (int64_t)(a >> 64); }
i128 c_i128_after_regs(int64_t a, int64_t b, int64_t c, int64_t d, int64_t e, i128 x) { return x + a + b + c + d + e; }
WI c_wi_twice(WI w) { WI r = { w.v * 2 }; return r; }
int64_t c_ti_low(TI t) { return t.tag + (int64_t)t.v; }
TI c_ti_make(int64_t tag, i128 v) { TI r = { tag, v }; return r; }
i128 c_call_wide(WideOperation f) { return f(((i128)1 << 70) + 5, 7); }
static i128 c_sub_impl(i128 a, i128 b) { return a - b; }
WideOperation c_get_sub(void) { return c_sub_impl; }

_Float16 c_h_twice(_Float16 h) { return h * 2; }
float c_h_sum(_Float16 a, _Float16 b) { return (float)a + 10 * (float)b; }
float c_hhf(HHF s) { return (float)s.a + 10 * (float)s.b + 100 * s.c; }
HHF c_make_hhf(float a, float b, float c) { HHF r = { (_Float16)a, (_Float16)b, c }; return r; }
_Float16 c_call_half(HalfOperation f) { return f((_Float16)3); }
static _Float16 c_neg_impl(_Float16 h) { return -h; }
HalfOperation c_get_neg(void) { return c_neg_impl; }

extern i128 ns_i128_mul(i128 a, int64_t b);
extern i128 ns_i128_after_regs(int64_t a, int64_t b, int64_t c, int64_t d, int64_t e, i128 x);
extern WI ns_wi_add(WI a, WI b);
extern _Float16 ns_h_neg(_Float16 h);
extern HHF ns_hhf_swap(HHF s);

int32_t c_check_wide_exports(void)
{
    int32_t failures = 0;
    i128 big = ((i128)3 << 80) + 11;
    if (ns_i128_mul(big, 3) != big * 3) failures++;
    if (ns_i128_after_regs(1, 2, 3, 4, 5, big) != big + 15) failures++;
    WI a = { ((i128)1 << 100) + 1 };
    WI b = { 2 };
    WI s = ns_wi_add(a, b);
    if (s.v != ((i128)1 << 100) + 3) failures++;
    if (ns_h_neg((_Float16)2) != (_Float16)-2) failures++;
    HHF h = { (_Float16)1, (_Float16)2, 3 };
    HHF r = ns_hhf_swap(h);
    if (r.a != (_Float16)2 || r.b != (_Float16)1 || r.c != 3) failures++;
    return failures;
}
