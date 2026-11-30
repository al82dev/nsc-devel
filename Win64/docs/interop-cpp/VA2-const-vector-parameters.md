# VA2 — By-value vector parameters with a const qualifier

## Problem

A function whose vector parameter is declared `const` by value could not be imported:

```cpp
typedef __m128 vec4;
typedef const vec4 cvec4;                          // a "pass by value, read only" spelling
mat4 __vectorcall look_at(cvec4 eye, cvec4 at, cvec4 up);
```

```
C/C++ function 'look_at' cannot be imported: C/C++ vector parameter 0 is not yet mapped:
only 128-bit, 256-bit and 512-bit vectors are mapped
```

The vector is 128 bits wide. The message hid the actual reason: `cppVectorValueType` rejects a qualified vector
(`type.isConst || type.isVolatile`) with the same text as a vector of another width.

## Cause

A top-level `const` or `volatile` on a by-value parameter qualifies the callee's local copy only. It changes
neither the caller's value nor the ABI. The parameter projection already removes these qualifiers from a by-value
pointer (Item 2.6), but not from a by-value vector, so the vector reached `cppVectorValueType` still qualified.

## Correction

`projectFunction` removes the top-level `const` and `volatile` from a by-value vector parameter, as it does for a
by-value pointer, before mapping it to its `NativeSharp.Core.Numerics` carrier. `cppVectorValueType` keeps all its
other checks (width, lanes, calling convention, carrier visibility, Clang's ABI plan).

## Not verified

- Nothing was compiled or run. The change was checked only by reading the code.
- A qualified vector as a result, or as an alias used directly as a NativeSharp type (`cvec4 v = ...`), is not
  changed. `cppVectorValueType` still reports the qualified case with the width message.
