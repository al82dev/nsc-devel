# MD1 - C flag constants in bitwise operations

## Problem

Combining a NativeSharp integer with C flag constants widened the result:

```
int active = flags & (FLAG_A | FLAG_B | FLAG_C);
// cannot initialize local 'active' of type 'builtin:int' from 'builtin:long'
```

## Cause

The flags are `unsigned int` macros in C (`#define FLAG_A 0x0001u`). NativeSharp follows C# for `int` and `uint`
operands and computes the operation in `long`, so the result no longer fits the `int` the code was written with. C
computes it in `unsigned int` and converts back to `int`; an `int` literal in NativeSharp (`flags & 0x7`) would also
give `int`.

## Correction

`src/Frontend/Bodies/OperatorExpressionAnalyzer.cpp`, `analyzeArithmeticBinary`: in `&`, `|` and `^`, an operand that
is a C/C++ integer constant, or `|`, `&` or `^` of such constants and integer literals, takes the promoted type of
the other, non-constant integral operand when its value fits that type. It behaves like an `int` literal there.
For these three operators every bit of the result is the one C computes, so nothing is lost. Arithmetic,
shifts and comparisons keep NativeSharp's rules, and so does a constant that does not fit (for example `0xFFFFFFFFu`
with an `int`) or a negative one.
