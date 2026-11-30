# GP1 — Globals and macro values that point to C++ records

## Problem

A C++ global or object-like macro whose value is a pointer to a non-trivial C++ class was not imported:

```cpp
#define DEFAULT_HANDLER ((Handler*)(uintptr_t)1)   // Handler has virtual functions
```

```
error: cannot import C/C++ global 'DEFAULT_HANDLER': C/C++ global type is not yet mapped
```

## Cause

`mapGlobalType` maps a pointer by mapping its pointee. For a C++ record pointee it applied the rule for a record
held by value (T10-004): only a trivial C++ value. A polymorphic or otherwise non-trivial class therefore failed,
although a pointer only addresses the object and never copies it.

## Correction

Behind a pointer (C++ only), the pointee may be any imported C++ record of the project, or one reconciled to it,
when its import has no deferred error and its USR matches. The by-value rule stays for a record held by value.
C globals keep their own rules (C1-02, T08-D26).
