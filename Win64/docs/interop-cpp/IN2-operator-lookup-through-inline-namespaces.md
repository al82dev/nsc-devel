# IN2 — Operator lookup through inline namespaces

## Problem

A free C++ operator declared in an inline namespace is not found for operands declared in the same inline
namespace:

```cpp
namespace Lib
{
    inline namespace V1
    {
        struct Vec { float x, y; };
        Vec operator+(const Vec& a, const Vec& b);
    }
}
```

```
Lib.Vec c = a + b;   // no C++ operator+ is a candidate
```

This affects every library that versions its namespace with an inline one. Standard libraries do this as
`std::__1` (libc++) and `std::__cxx11` (libstdc++).

## Cause

`cppDemandNamespaces` adds to an operator demand the namespaces of the operators that are associated with an
operand type, as C++ argument-dependent lookup does. It compared:

- the namespace of the operator, taken from `qualifiedName`; with
- the namespace of the operand record, taken from its identity.

The two are spelled differently. `qualifiedName` comes from Clang's qualified name, which drops redundant inline
namespaces (`Lib::operator+`). The record identity keeps every namespace (`Lib.V1`). They never matched, so the
operator's namespace was never added and the operator never became a candidate. A member operator was not
affected, because its adapter is named with the full namespace path.

## Correction

The association test now runs over every name of the operator: `qualifiedName` and `alternateQualifiedNames`.
The alternate names already hold the path through the inline namespaces (T10-002). Each matching namespace is
added to the demand. Function selection already looks a declaration up by its alternate names as well, so the
added `Lib.V1` namespace selects the operator.

The enum test compares the same way. An enum's owner comes from Clang's qualified name, which is the shorter
form, so it matches `qualifiedName` as before.

Only the loop changed. The body is the same, re-indented, and two existing lines over 120 columns were wrapped.

## Not verified

- Nothing was compiled or run.
- Operators reached only through a using-directive or a namespace alias were not traced, beyond the fact that
  they also appear as alternate names.
