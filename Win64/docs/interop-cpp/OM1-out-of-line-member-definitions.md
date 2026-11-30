# OM1 — Out-of-line member definitions are not free functions

## Problem

A member operator defined outside its class was never usable, and neither was any other operator of the same
name in that namespace:

```cpp
namespace Lib
{
    struct Matrix
    {
        Matrix operator*(Matrix m) const;
        friend Matrix operator*(float s, Matrix m);
    };
    inline Matrix Matrix::operator*(Matrix m) const { /* ... */ }
    inline Matrix operator*(float s, Matrix m) { /* ... */ }
}
```

```
Lib.Matrix c = a * b;
error: binary operator requires compatible numeric operands in Stage 34
note: C/C++ operator 'Lib::operator*(float, Matrix)' cannot be imported: conflicting C/C++ declarations:
      conflicting declarations for one Clang USR (external symbol '??DMatrix@Lib@@...' and '__nsc_cpp_call_...')
```

## Cause

`collectFreeFunctions` walks the declarations of each namespace and collects every `FunctionDecl`. An
out-of-line member definition (`Matrix Matrix::operator*(Matrix) const { ... }`) is lexically a declaration of
the namespace, and a `CXXMethodDecl` is a `FunctionDecl`, so the member definition was collected as a free
function. It carried the member's USR and its real mangled symbol.

`collectMemberOperators` publishes the same member as a free operator through its adapter (T12-004), with the
same USR and the adapter's symbol. When an operator demand selects declarations, `selectCppSemanticDemands`
also pulls in every entry that shares a selected USR. The two entries for the member then failed the USR check
in `groupCppSemanticFunctions` ("conflicting declarations for one Clang USR"). That failure made the whole
`operator*` demand of the expression unusable, and the built-in arithmetic reported its numeric error.

The same applies to any member function defined outside its class in a header: it also appeared as a stray free
function named by its qualified member name.

## Correction

`collectFreeFunctions` skips a `CXXMethodDecl` in a namespace's declaration list. Members are published by their
record: methods, static methods, constructors and member operator adapters. Friend functions are
`FunctionDecl`s, not methods, so they are still collected, either from the namespace or from the class when
they are defined there (Item 9.5).

## CF1 — what a declaration conflict is

The USR and external-symbol conflicts in `groupCppSemanticFunctions` now name the first field that differs:
target, external symbol, type, calling convention, object size contracts, language linkage or dllimport. They
also give both values. The message above comes from this change and is what exposed the cause.

## Verified

The dev compiler was built and the failing sample was compiled with it. Before OM1 the expression reported the
conflict above. The results of the full recompilation are in the report of this batch.
