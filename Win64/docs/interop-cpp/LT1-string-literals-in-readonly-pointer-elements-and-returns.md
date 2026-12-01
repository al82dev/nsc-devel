# LT1 - String literals in read-only pointer elements and returns

## Problem

A string literal could initialize a local or be assigned to a place declared as a pointer to read-only 8-bit
characters (L-078), and could be passed to such a C/C++ parameter (Item 3.2), but two other positions with the same
target rejected it:

```
sbyte const*[2] names = { "first", "second" };
// cannot initialize element 0 of 'builtin:sbyte*[2]' of type 'builtin:sbyte*' from 'string-literal'

sbyte const* Name()
{
    return "first";
    // cannot convert return expression from 'string-literal' to 'builtin:sbyte*'
}
```

The first is the usual way to build the `const char* const*` argument of a C API that takes an array of names.

## Cause

Both cases have the same cause. A string literal is an interned global holding its length and its NUL-terminated
UTF-8 bytes; a pointer to its characters is `StringLiteralToCharPointer`, which points 8 bytes into that global. The
general conversion classifier does not produce it, because whether the target may receive the literal depends on the
pointee qualifier of the target (`const`), which the type key does not carry. Each position therefore checks the
qualifier itself and accepts the literal explicitly: the local declaration and the assignment (L-078) and the call
arguments (Item 3.2) do; the element of an aggregate initializer and the `return` statement did not.

This is a gap in the implementation, not a language rule: the rule already stated by L-078 is that a literal may
initialize any place whose declared pointee is read-only, because the literal's bytes live for the whole program and
the read-only pointee keeps every write through the pointer an error.

## Correction

The rule is applied in the two missing positions, with the same targets as L-078 (`sbyte*`, `byte*`, `char*`, all
8-bit) and only when the declared pointee is read-only:

- Aggregate initializer elements (`ConstructionAnalyzer.cpp`, `bindAggregateValueEntry`). The type key of a fixed array
  does not keep the qualifier of its element pointers, so the binder now receives it from the declaration it fills:
  `aggregateArrayPointeeReadonly_` is set from the local's declared type (`StatementAnalyzer.cpp`), the field's
  declared qualifier (`MethodBodyBuildCoordinator.cpp`) or the namespace state's (`AssignmentAnalyzer.cpp`). A struct
  field element uses the field's own `declaredPointerPointeeReadonly`, and a nested aggregate receives the qualifier
  of the element it fills. Tuple elements carry no qualifier and are unchanged.
- Return statements (`StatementAnalyzer.cpp`, `analyzeReturn`): the callable's declared pointee qualifier
  (`declaredPointerPointeeReadonly`) decides.

HIR already lowers a literal stored into such a pointer as `StringLiteralToCharPointer`, so no lowering changed.

## Unchanged

- A pointer element or a return type whose pointee is not read-only (`sbyte*[N]`, `sbyte* F()`) still rejects the
  literal: the callee or the reader could write into the literal's bytes.
- Writing through an element (`names[0][0] = 65;`) and copying it into a mutable-pointee pointer remain errors.

## Verified

Built and run with exit code 0: a literal in a local, in each element of `sbyte const*[2]`, of `sbyte const*[2][2]`,
of `char const*[2]`, in a struct field `sbyte const*` of an aggregate, in a class field `sbyte const*[2]` initializer,
returned from `sbyte const*`, `byte const*` and `char const*` functions (and `null` from one), and read through
`sbyte const* const*`. The negative cases above were rejected with the diagnostics shown.
