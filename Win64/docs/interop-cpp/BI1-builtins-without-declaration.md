# BI1 — Builtins C code calls without a declaration

## Problem

A C reference whose header makes compiler intrinsics available, as Clang's MSVC `intrin.h` does, did not import
them:

```
error: unknown identifier '__rdtsc' in callable/initializer context
```

Clang knows `__rdtsc` and the Microsoft intrinsics as builtins of the target and the language; C code calls them with
no declaration, and the header declares many of them nowhere. L-057 wrapped only the builtins a header declares
without a definition. Besides, the whole set of L-057 wrappers was dropped when Clang rejected one of them, and with
this header Clang rejected two (a parameter spelled `__size_t`, which a C unit does not declare), so none was
imported.

## Correction

`declareCBuiltinWrappers` (L-057):

- **Undeclared builtins.** Every builtin of the unit's identifier table that the unit does not declare, that is not a
  library function nor spelled `__builtin...`, has no custom type checking and a fixed (non-variadic) prototype,
  whose header (when the builtin names one) the unit includes and whose required target features the target has,
  gets the same `static inline` wrapper as a declared one, from the builtin's own prototype. It is imported under the
  builtin's name.
- **Canonical types.** Wrapper parameters and results are spelled with their canonical types, which need no
  declaration of the unit.
- **Rejected wrappers.** All the wrappers are tried in one reparse. Each wrapper is one line after the unit's source,
  so a wrapper Clang rejects (a builtin this target does not offer, one usable only inside `__except`, one whose
  argument must be a constant) is found by the line of its error and dropped, and the rest are tried again, six
  times at most. The reparses report every error (`-ferror-limit=0`). A set that is still rejected keeps the session
  as it was.

## Verified

Built with the development compiler and run: a program that reads `__rdtsc()` twice through Clang's `intrin.h`
gets an increasing count (exit 0).

## Not covered

C++ units (L-057 is limited to C). A builtin with custom type checking or a variadic prototype.
