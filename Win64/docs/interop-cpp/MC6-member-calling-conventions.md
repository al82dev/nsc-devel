# MC6 — Member adapters of members with a calling convention

## Problem

A member operator or method declared with a calling convention, such as `__vectorcall`, was imported but its
adapter was never emitted:

```cpp
struct Matrix { Matrix __vectorcall operator*(Matrix m) const; };
```

```
C/C++ function '__nsc_cpp_call_...' ... is a wrapper that NSC generates from the C/C++ header, and its code was
not emitted; this is a NativeSharp compiler defect, not a missing library
```

## Cause

The adapter names the member through a pointer to member of its exact type,
`static_cast<R (Owner::*)(P) const>(&Owner::operator*)`. That type has the default convention for members, while
the member's own type carries `__vectorcall`. Clang rejects the cast. A rejected adapter is left out without a
diagnostic, so the symbol stayed undefined.

## Correction

When the member's calling convention differs from Clang's default for a member function, the adapter spells it
in the pointer-to-member type (`R (__vectorcall Owner::*)(P) const`). This covers `__cdecl`, `__stdcall`,
`__fastcall`, `__thiscall`, `__vectorcall` and `__regcall`. Other conventions keep the previous spelling.
