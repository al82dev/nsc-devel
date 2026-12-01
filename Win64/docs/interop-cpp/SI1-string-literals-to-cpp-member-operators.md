# SI1 — String literals for `const char*` operands of C++ member operators

## Problem

An indexer of a C++ record taking a C string was not viable for a literal:

```
value["key"]    // no viable Stage 38 overload of 'get_Item' ... candidate: get_Item(sbyte*)
```

A literal reaches a `const char*` parameter of a C/C++ function and of a C++ method (Item 3.2, L-063), and of a
free C++ operator (X2). The rule of the synthetic operator calls (indexers and operators) applied it only to free
operators, so `operator[](const char*)` and member operators did not receive a literal.

## Correction

`evaluateSyntheticCandidates` applies the same rule to a candidate that is a member of a C++ record. The parameter
must still be a by-value pointer to a read-only `char`, `sbyte` or `byte`.

## Verified

Built with the development compiler and run as part of the DR1 program (indexers with literal keys, exit 0).
