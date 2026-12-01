/* A C library with 128-bit integers and SIMD vectors by value, which System V passes in registers: a 128-bit
   integer in two general registers (or wholly on the stack when only one is left), a 128-bit vector in one XMM
   register, and a 512-bit vector result in vector registers. */
#ifndef SYSVWIDE_H
#define SYSVWIDE_H

typedef float wide_f4 __attribute__((vector_size(16)));
typedef float wide_f16 __attribute__((vector_size(64)));
typedef __int128 (*wide_operation)(__int128 left, __int128 right);

__int128 wide_add(__int128 left, __int128 right);
unsigned __int128 wide_multiply(unsigned __int128 value, unsigned long factor);
/* Five integer registers are taken, so x goes on the stack, not split between r9 and the stack. */
long wide_late(long a, long b, long c, long d, long e, __int128 x);
__int128 wide_call(wide_operation operation);
wide_operation wide_get_subtract(void);
float wide_f4_sum(wide_f4 value);
wide_f4 wide_f4_make(float a, float b, float c, float d);
wide_f16 wide_f16_make(float first);
/* A variadic function with a fixed 128-bit integer and a 128-bit result. */
long wide_variadic(__int128 x, int count, ...);
__int128 wide_variadic_result(int count, ...);

#endif
