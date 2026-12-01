# EK1 — Inline definitions reached by a C++ interface adapter

## Problem

A NativeSharp class implementing an abstract C++ class (X3-01) failed to link when a base of that class has a
destructor declared in the class and defined `inline` outside it:

```
error NSL1020: unresolved external symbol: '??1Base@lib@@UEAA@XZ'
```

The adapter module is generated from the adapter's own functions only (`HandleTopLevelDecl` for the bind,
destroy and constructor entries). Clang emits an inline member defined inside its class when it is used, but an
inline function defined outside its class is emitted only when the code generator has seen that definition, which
it never did. The adapter's destructor called the base destructor as an external symbol that no library defines.

## Correction

The offering of vague-linkage definitions that member adapters already had (X2-05: inline functions, function
template specializations, members of class template specializations, inline and instantiated static variables)
is now a function, `offerVagueLinkageDefinitions`, used by both generators. Clang defers what is offered and emits
only what the adapter reaches.

## Verified

Built with the development compiler and run: a NativeSharp class implementing an abstract C++ class of a task
library, converted to a pointer to it, handed to the library's scheduler and waited for runs its overriding method
once through the virtual call and is destroyed (exit 0).
