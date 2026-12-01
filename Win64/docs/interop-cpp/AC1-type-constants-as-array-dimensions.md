# AC1 - A type's own constants as array dimensions

## Problem

A fixed array whose dimension names a constant of its own type was not a fixed array when another type of the
project declared a constant with the same name and a different value:

```
class A { const int count = 7; int[count] values; }
class B { const int count = 4; int[count] values; }
```

Every index of `values` then failed with "fixed-array indices must be integral and cannot exceed its rank; raw
pointers require exactly one integral index", although the index was an `int`.

## Cause

`ProjectMemberModel::installConstantArrayCountNames` resolves a dimension that is a simple name through one
project-wide table of constant names. When several constants share a simple name with different values, the name
is marked ambiguous and left unresolved, so the canonical key of the field kept the syntax fingerprint of the
dimension (`int[47:count:2:0]`) instead of its count (`int[4]`). Such a key is not a fixed array, and the indexer
rejected it.

## Correction

`src/Frontend/MemberModel/TypeIdentity.cpp`: after the project-wide table is built, each type's own constants are
evaluated, and every array dimension written inside that type (fields, locals, parameters, nested type arguments,
element and return types) that names one of them is recorded with that constant's value. `namedArrayCount` reads
this per-type record first, so inside a type its own constant wins, as it does in C#. Nested types are their own
scope. Names that are not constants of the enclosing type keep the project-wide resolution, including its
ambiguity rule.
