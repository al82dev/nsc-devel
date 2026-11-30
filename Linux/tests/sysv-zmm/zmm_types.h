/* The C vector types NativeSharp.Core.Numerics carries at 512 bits: __m512, __m512d and __m512i. */
#ifndef ZMM_TYPES_H
#define ZMM_TYPES_H
typedef float f16 __attribute__((vector_size(64)));
typedef double d8 __attribute__((vector_size(64)));
typedef int i16 __attribute__((vector_size(64)));
typedef long long l8 __attribute__((vector_size(64)));
typedef f16 (*operation16)(f16 left, f16 right);
#endif
