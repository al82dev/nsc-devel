# VO1 — Built-in operators of C++ vector types

## Problem

An arithmetic expression on a C++ vector value had no operator:

```cpp
typedef float vec4 __attribute__((vector_size(16)));   // or __m128
vec4 load(const float* p);
```

```
Lib.vec4 v = 5.0f * load(p);
error: no viable Stage 38 overload of 'op_Multiply' accepts the operand/argument types
```

Under Clang, vector types have built-in arithmetic: element-wise between two vectors, and with a scalar that is
splatted to every lane. Headers depend on it. DirectXMath, for one, declares no XMVECTOR operator overloads when
it is compiled by Clang, because the built-in ones already exist.

## Cause

A vector maps to its `NativeSharp.Core.Numerics` carrier (VA1). The carrier is a NativeSharp struct without
operators, and C++ has no operator declaration for a built-in operation that NativeSharp could import.

## Correction

After the macros are evaluated, `declareCppVectorOperators` takes each distinct canonical vector type that a
namespace-scope typedef of the unit names and that has a Numerics carrier. For each one it appends inline
`__vectorcall` helpers to the unit, three shapes per operator: vector-vector, vector-scalar and scalar-vector.
Each helper's body is the built-in operation:

```cpp
inline __m128 __vectorcall __nsc_vec_op_Multiply__0__sv(float a, __m128 b) { return a * b; }
```

- The operators are `+`, `-`, `*` and `/`. Integer lanes also get `&`, `|` and `^`.
- The scalar is the element type, and the unit is reparsed with the helpers.
- `freeFunctionsSnapshot` names each helper as the global operator it stands for (`operator*`). The existing
  path (T10-016) then imports it as an extension operator on the carrier, and operator demands find it in the
  global namespace.
- Clang compiles the bodies and the inline emission produces them like any inline header function, so the result
  is the one C++ computes, ABI plan included.

Bool lanes and types without a carrier get no helpers. A session that only expands macros adds none.

## Verified

The dev compiler was built, and a program that multiplies a scalar by a `__m128` value obtained from
DirectXMath was compiled and linked with it. The program was not run.
