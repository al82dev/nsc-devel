# MC5 — Object-like macros that expand to pragma operators

## Problem

When a session opens, the object-like macros of the header are evaluated in shared probe units. Each probe is the
header's source followed by one declaration per macro, in name order:

- the scalar-constant probe;
- the brace-initializer probe (C2-03);
- the value and type probes;
- the accessor probes (T19-003, T19-041).

Headers commonly define object-like macros that are pragma operators:

```c
#define LIB_WARNINGS_PUSH     _Pragma("clang diagnostic push")
#define LIB_PACK_BEGIN        _Pragma("pack(push, 1)")
#define LIB_NONNULL_BEGIN     _Pragma("clang assume_nonnull begin")
#define LIB_SAVE_MIN          _Pragma("push_macro(\"min\")")
#define LIB_SILENCE           __pragma(warning(disable: 4996))
```

Each such macro is written into the probe as if it were a value (`... __nsc_macro_X = (X);`). The preprocessor then
executes the pragma at that line, and the pragma stays in force for every later line of the probe. A pragma can:

- change diagnostic states, including turning a warning into an error;
- change structure packing;
- start an `assume_nonnull` region, which changes later pointer types and leaves an error at the end of the
  probe;
- push or pop macro definitions, so later probe lines expand a different definition;
- push attributes onto later declarations.

These effects depend on the alphabetical position of the macro among the others. Constants that follow it could be
dropped or typed differently, and the cause cannot be seen from those constants.

## Cause

The classification in `macroConstantsLocked` treated any balanced object-like expansion as a candidate value. It
did not distinguish a pragma operator from an expression. `_Pragma` and the Microsoft `__pragma` are builtin
operators of the preprocessor, so the macro looked like an ordinary call.

## Correction

`macroExpandsToPragma` reports whether an expansion reaches `_Pragma` or `__pragma`. It follows the macros named
in the expansion, but not the parameters of function-like macros. An object-like macro that does is kept out of
all shared probes:

- constants;
- argument lists;
- brace initializers;
- values, types and accessors.

Its name is still reported, so a use of it explains why it is not imported. As with a macro whose tokens are
unbalanced (`dc1d4997c`), a scalar constant that is written between two pragma operators is still found by the
isolated evaluation of a requested name (`evaluateObjectMacroConstant`), which uses its own probe unit.

## Not verified

- Nothing was compiled or run. The change was checked only by reading the code.
- A macro that wraps a non-scalar value between pragma operators (for example a string between `warning(push)` and
  `warning(pop)`) is no longer imported as a value. The isolated evaluation covers only scalar constants.
- Function-like macros that expand to pragma operators are not affected. Their wrappers place the pragma inside the
  wrapper's body, which has not been reviewed for every pragma kind.
- A pragma reached only through a function-like macro called in the expansion (`#define X F(1)` where `F` uses
  `_Pragma`) is detected, because the macros named in the expansion are followed. This is conservative.
