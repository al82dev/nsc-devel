# MB1 - C macros that give a condition

## Problem

A C function-like macro whose expansion is a comparison or a logical operation could not be used as a condition:

```
assert(IS_NULL(handle));               // assert() condition must have type bool
if (SAME_ID(a, b) == false) { }        // comparison operands have incompatible types
```

## Cause

In C a comparison and a logical operation give an `int`. The C wrapper of the macro was declared with
`__typeof__(MACRO(...))`, so it returned `int`, and NativeSharp does not convert `int` to `bool`.

## Correction

`src/Interop/Cpp/ClangSession.cpp`, macro wrapper generation for C: the probe that already deduces the type of the
expansion also looks at the expression. When it is a comparison, `&&`, `||` or `!` (after parentheses and implicit
conversions), the first form tried declares the wrapper as returning `_Bool`. Such a value is only ever 0 or 1, so
the result is the same, and NativeSharp sees a `bool`. Every other macro keeps its C type, and when Clang rejects the
`_Bool` form the existing forms are tried as before. C++ headers are unchanged: there a comparison is already `bool`.
