#include <stdint.h>

typedef struct { int32_t a; } S4;
typedef struct { int32_t a; int32_t b; } S8;
typedef struct { float x; float y; } F8;
typedef struct { int32_t a; int32_t b; int32_t c; } S12;
typedef struct { float x; float y; float z; } F12;
typedef struct { int64_t a; int64_t b; } S16;
typedef struct { double x; double y; } D16;
typedef struct { int64_t a; double x; } M16;
typedef struct { int64_t a; int64_t b; int64_t c; } S24;
typedef int32_t (*Transform)(int32_t);
typedef double (*Combine)(D16, S12);

int32_t c_add(int32_t a, int32_t b) { return a + b; }
double c_mix(int32_t a, double b, int64_t c, float d) { return a + b + (double)c + d; }
int64_t c_ints(int64_t a, int64_t b, int64_t c, int64_t d, int64_t e, int64_t f, int64_t g, int64_t h)
{
    return a + 2 * b + 3 * c + 4 * d + 5 * e + 6 * f + 7 * g + 8 * h;
}
double c_doubles(double a, double b, double c, double d, double e, double f, double g, double h, double i, double j)
{
    return a + 2 * b + 3 * c + 4 * d + 5 * e + 6 * f + 7 * g + 8 * h + 9 * i + 10 * j;
}
int32_t c_s4(S4 s) { return s.a; }
int32_t c_s8(S8 s) { return s.a * 10 + s.b; }
float c_f8(F8 s) { return s.x * 10 + s.y; }
int32_t c_s12(S12 s) { return s.a * 100 + s.b * 10 + s.c; }
float c_f12(F12 s) { return s.x * 100 + s.y * 10 + s.z; }
int64_t c_s16(S16 s) { return s.a * 10 + s.b; }
double c_d16(D16 s) { return s.x * 10 + s.y; }
double c_m16(M16 s) { return (double)s.a * 10 + s.x; }
int64_t c_s24(S24 s) { return s.a * 100 + s.b * 10 + s.c; }
int64_t c_after_regs(int64_t a, int64_t b, int64_t c, int64_t d, int64_t e, S16 s) { return a + b + c + d + e + s.a * 10 + s.b; }
S8 c_ret_s8(int32_t a, int32_t b) { S8 r = { a, b }; return r; }
F8 c_ret_f8(float x, float y) { F8 r = { x, y }; return r; }
S12 c_ret_s12(int32_t a, int32_t b, int32_t c) { S12 r = { a, b, c }; return r; }
F12 c_ret_f12(float x, float y, float z) { F12 r = { x, y, z }; return r; }
S16 c_ret_s16(int64_t a, int64_t b) { S16 r = { a, b }; return r; }
D16 c_ret_d16(double x, double y) { D16 r = { x, y }; return r; }
M16 c_ret_m16(int64_t a, double x) { M16 r = { a, x }; return r; }
S24 c_ret_s24(int64_t a, int64_t b, int64_t c) { S24 r = { a, b, c }; return r; }
int32_t c_callback(Transform f, int32_t v) { return f(v) + 1; }
double c_callback_records(Combine f)
{
    D16 d = { 1.5, 2.5 };
    S12 s = { 1, 2, 3 };
    return f(d, s);
}

/* Records for the exports and pointer calls. */
typedef struct { int32_t a; float b; } MF8;
typedef struct { F8 f; S8 s; } N16;
typedef struct { float x; float y; double z; } FD16;
typedef struct { uint8_t a; uint8_t b; uint8_t c; } C3;
typedef struct { double a; double b; double c; } B24;
typedef N16 (*MakeN16)(float x, float y, int32_t a, int32_t b);
typedef S24 (*Make24)(int64_t a, int64_t b, int64_t c);
typedef int64_t (*Mixed)(MF8 m, N16 n, FD16 f, C3 c);

/* Exports defined by NativeSharp. */
extern int64_t ns_mixed(MF8 m, N16 n, FD16 f, C3 c);
extern N16 ns_ret_n16(float x, float y, int32_t a, int32_t b);
extern B24 ns_ret_b24(double a, double b, double c);
extern C3 ns_ret_c3(uint8_t a, uint8_t b, uint8_t c);
extern double ns_doubles_then_d16(double a, double b, double c, double d, double e, double f, double g, double h,
                                  D16 s);
extern int64_t ns_after_regs(int64_t a, int64_t b, int64_t c, int64_t d, int64_t e, S16 s);
extern FD16 ns_ret_fd16(float x, float y, double z);
extern S12 ns_echo_s12(S12 s);

static int64_t c_mixed_impl(MF8 m, N16 n, FD16 f, C3 c)
{
    return (int64_t)(m.a + m.b) * 1000000 + (int64_t)(n.f.x + n.f.y + n.s.a + n.s.b) * 10000 +
           (int64_t)(f.x + f.y + f.z) * 100 + c.a + c.b + c.c;
}
static N16 c_make_n16(float x, float y, int32_t a, int32_t b) { N16 r = { { x, y }, { a, b } }; return r; }
static S24 c_make24(int64_t a, int64_t b, int64_t c) { S24 r = { a, b, c }; return r; }
MakeN16 c_get_make_n16(void) { return c_make_n16; }
Make24 c_get_make24(void) { return c_make24; }
Mixed c_get_mixed(void) { return c_mixed_impl; }

/* C calls the NativeSharp exports and counts the wrong answers. */
int32_t c_check_exports(void)
{
    int32_t failures = 0;
    MF8 m = { 1, 2.0f };
    N16 n = { { 3.0f, 4.0f }, { 5, 6 } };
    FD16 f = { 1.0f, 2.0f, 3.0f };
    C3 c = { 7, 8, 9 };
    if (ns_mixed(m, n, f, c) != c_mixed_impl(m, n, f, c)) failures++;
    N16 rn = ns_ret_n16(1.5f, 2.5f, 3, 4);
    if (rn.f.x != 1.5f || rn.f.y != 2.5f || rn.s.a != 3 || rn.s.b != 4) failures++;
    B24 rb = ns_ret_b24(1.0, 2.0, 3.0);
    if (rb.a != 1.0 || rb.b != 2.0 || rb.c != 3.0) failures++;
    C3 rc = ns_ret_c3(1, 2, 3);
    if (rc.a != 1 || rc.b != 2 || rc.c != 3) failures++;
    D16 d = { 4.0, 2.0 };
    if (ns_doubles_then_d16(1, 1, 1, 1, 1, 1, 1, 1, d) != 50.0) failures++;
    S16 s = { 4, 2 };
    if (ns_after_regs(1, 1, 1, 1, 1, s) != 47) failures++;
    FD16 rf = ns_ret_fd16(1.0f, 2.0f, 3.0);
    if (rf.x != 1.0f || rf.y != 2.0f || rf.z != 3.0) failures++;
    S12 e = { 7, 8, 9 };
    S12 re = ns_echo_s12(e);
    if (re.a != 7 || re.b != 8 || re.c != 9) failures++;
    return failures;
}

int64_t c_mixed(MF8 m, N16 n, FD16 f, C3 c) { return c_mixed_impl(m, n, f, c); }
double c_doubles_then_d16(double a, double b, double c, double d, double e, double f, double g, double h, D16 s)
{
    return a + b + c + d + e + f + g + h + s.x * 10 + s.y;
}
