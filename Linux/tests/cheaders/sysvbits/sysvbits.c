#include "sysvbits.h"

unsigned bits_sizes(void)
{
    return (unsigned)sizeof(BitsMixed) | (unsigned)sizeof(BitsAfterChar) << 4 | (unsigned)sizeof(BitsSizes) << 8 |
        (unsigned)sizeof(BitsWide) << 12 | (unsigned)sizeof(BitsZero) << 20 | (unsigned)sizeof(BitsVolatile) << 24 |
        (unsigned)sizeof(BitsSeven) << 28;
}
BitsMixed bits_mixed_make(int a, int b, int c) { BitsMixed r; r.a = a; r.b = b; r.c = c; return r; }
int bits_mixed_sum(BitsMixed v) { return v.a + v.b * 100 + v.c * 1000000; }
BitsAfterChar bits_after_make(int a, int b) { BitsAfterChar r; r.a = a; r.b = b; return r; }
int bits_after_check(BitsAfterChar v, int a, int b) { return v.a == a && v.b == b; }
BitsSizes bits_sizes_make(unsigned a, unsigned b, unsigned c) { BitsSizes r; r.a = a; r.b = b; r.c = c; return r; }
unsigned bits_sizes_sum(BitsSizes v) { return v.a + v.b * 10 + v.c * 100000; }
BitsWide bits_wide_make(long long a, int b, unsigned d) { BitsWide r; r.a = a; r.b = b; r.d = d; return r; }
long long bits_wide_sum(BitsWide v) { return v.a + (long long)v.b * 3 + v.d * 7; }
BitsZero bits_zero_make(int a, int b) { BitsZero r = { 0 }; r.a = a; r.b = b; return r; }
int bits_zero_sum(BitsZero v) { return v.a * 10 + v.b; }
void bits_volatile_set(BitsVolatile* v, unsigned b, unsigned c) { v->b = b; v->c = c; }
unsigned bits_volatile_sum(const BitsVolatile* v) { return v->a + v->b * 2 + v->c * 3; }
BitsSeven bits_seven_make(int tag, unsigned long long value, int flag)
{
    BitsSeven r;
    r.tag = tag;
    r.value = value;
    r.flag = flag;
    return r;
}
unsigned long long bits_seven_sum(BitsSeven v) { return v.tag + v.value * 2 + v.flag; }

/* Not declared in the header: the NativeSharp program declares these with its own bit-field structs. */
int native_mixed_sum(BitsMixed value) { return bits_mixed_sum(value); }
BitsMixed native_mixed_make(int a, int b, int c) { return bits_mixed_make(a, b, c); }
unsigned native_sizes_sum(BitsSizes value) { return bits_sizes_sum(value); }
BitsSizes native_sizes_make(unsigned a, unsigned b, unsigned c) { return bits_sizes_make(a, b, c); }
long long native_wide_sum(BitsWide value) { return bits_wide_sum(value); }
BitsWide native_wide_make(long long a, int b, unsigned d) { return bits_wide_make(a, b, d); }
int native_zero_sum(BitsZero value) { return bits_zero_sum(value); }
int native_after_check(BitsAfterChar value, int a, int b) { return bits_after_check(value, a, b); }
