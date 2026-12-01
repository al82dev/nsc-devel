# OE1 - Imported operators do not hide built-in comparison

## Problem

A program that imports C++ headers with free operator functions could not compare two of its own objects:

```
if (current == this) { ... }
```

failed with "no viable Stage 38 overload of 'op_Equality'". The note listed C++ operators such as
`op_Equality(Vec3*, Vec3*)` and `std` operators. The same happened in generic code instantiated with a NativeSharp
class, for example `items[index] != value` in a collection.

## Cause

The overload lookup of a binary operator finds the namespace operator functions by name only, so every operator
imported from the headers is a candidate for any operands. With candidates present, `analyzeOverloadedBinary` resolved
the call and reported the failure, and the built-in operation (reference identity, struct equality) was never tried.
Without such headers the candidate list is empty and the built-in path applies, which is why the same code compiled
before.

## Correction

`src/Frontend/Bodies/OperatorExpressionAnalyzer.cpp`, `analyzeOverloadedBinary`: when neither operand is an imported
type and every candidate is an imported C or C++ operator function, the candidates are probed without diagnostics.
If none accepts the operands, the expression keeps its built-in meaning, as it has without those headers. The same
pattern already applied to enum operands (Item 9.9).

A NativeSharp operator among the candidates, or an operand of an imported type, keeps the previous behavior: the
overload diagnostic, the C++ operator notes (OP1) and the operator template deduction.

## Verified

A program importing a C++ physics library with free `operator==`/`operator!=` compared two class objects with `==`
and `!=` (same object and different objects) and returned the expected results.
