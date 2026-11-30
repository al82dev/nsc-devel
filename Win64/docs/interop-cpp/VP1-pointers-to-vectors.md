# VP1 — Pointers to vector types

## Problem

A C/C++ parameter that points to a Clang vector type was not imported:

```cpp
typedef __m128 vec4;
mat4 __vectorcall inverse(vec4* determinant, mat4 m);
```

```
C/C++ function 'inverse' cannot be imported: C/C++ parameter 0 ('vec4 *') is not yet mapped
```

## Cause

A vector by value maps to its `NativeSharp.Core.Numerics` carrier through `cppVectorValueType` (VA1). That
mapping exists only for the parameter or result itself. `mapFunctionType` maps a pointer by mapping its element,
and for a vector element it fell through to `mapCppScalarType`, which has no vector entry.

## Correction

`mapFunctionType` maps a vector behind a pointer (depth > 0) to its carrier's type key, which
`vectorCarrierTypeKey` finds in the name lookup as `cppVectorValueType` does. `const` on the vector becomes the
readonly pointee mark. Behind a pointer only the vector's memory layout matters, so no calling-convention plan is
needed. A `volatile` vector is not mapped. Functions, methods and records share `mapFunctionType`, so all of
them get the mapping.

`cppCallableRecordIsVisible` (member model) accepts a `NativeSharp.Core.Numerics` carrier behind a pointer as
a NativeSharp type visible to every project, as it already did for the `_Float16` carrier. Without that, a C++
method with such a parameter stopped the whole compilation.

## Verified

The dev compiler was built, and programs that call such functions and methods were compiled with it.
