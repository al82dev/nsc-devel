# SC1 - Translation-unit scope for Sema after the parse

## Problem

Building a library that references a large C++ header crashed `nsc` with an access violation (0xC0000005) after
LLVM object generation, while Clang instantiated the inline definitions the library must carry. The crash happened
instantiating a member of a class template whose body assigns a record with an array member:

```
template <class T> struct Array {
    T* data;
    void swap(int a, int b) { T t = data[a]; data[a] = data[b]; data[b] = t; }
};
struct Node { float bounds[4]; int index; };
// Array<Node>::swap is requested; Node's implicit copy assignment is defined on demand
```

An executable did not crash, because it only asks for the definitions its objects reference.

## Cause

The session keeps the `ASTUnit` and uses its `Sema` after the parse: template instantiation, implicit special
members, deductions. The parser that owned the translation-unit scope is destroyed when the parse ends, but
`Sema::TUScope` keeps pointing to that freed scope. Defining the implicit copy assignment of a record with a trivially
copyable array member looks `__builtin_memcpy` up in `TUScope` and declares the builtin there, which read and wrote
freed memory.

## Correction

`src/Interop/Cpp/ClangSession.cpp`: every use of the session's `Sema` goes through `postParseSema()`. It installs a
translation-unit scope owned by the session (a `DeclScope` whose entity is the translation unit) as `Sema::TUScope`,
and creates a new one when the session parses a new translation unit.
