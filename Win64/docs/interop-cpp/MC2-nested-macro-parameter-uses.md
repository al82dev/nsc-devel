# MC2 — Parameter uses through nested function-like macros

## Problem

A call from NativeSharp to a C function-like macro is expanded by Clang inside a wrapper whose parameters receive
the call's arguments (T19-003). Before the wrapper is built, NativeSharp reads how the macro uses each parameter:

- **as a value** — the argument is analyzed, typed and passed to the wrapper;
- **as tokens** (`#x`, `a##b`, or not used at all) — the argument is passed as the call wrote it;
- **evaluated more than once or conditionally** — an argument with side effects is rejected, because the wrapper
  evaluates it once (Item 5.3, C2-05);
- **written or addressed** — the argument must be passed with `ref` (Item 5.10).

These uses were read only from the tokens of the called macro's own body. A body that hands a parameter to another
function-like macro was treated as using it once, as a plain value:

```c
#define SQUARE(v)       ((v) * (v))
#define AREA(side)      SQUARE(side)            /* side is evaluated twice */
#define JOIN_(a, b)     a##b
#define JOIN(a, b)      JOIN_(a, b)             /* a and b are pasted after expansion */
#define TEXT_(t)        #t
#define TEXT(t)         TEXT_(t)                /* t is turned into a string after expansion */
#define BUMP_(slot)     ((slot)++)
#define BUMP(slot)      BUMP_(slot)             /* slot is written */
#define IGNORE_(u)      ((void)0)
#define IGNORE(u)       IGNORE_(u)              /* u is never evaluated */
```

The consequences were:

- `AREA(next())` was accepted, and the wrapper called `next()` once where C calls it twice.
- `JOIN(prefix, suffix)` and `TEXT(name)` required each argument to be a NativeSharp value. For `JOIN`, the
  wrapper then pasted its own parameter names and Clang rejected the expansion. `TEXT` recovered the call's text
  through T19-040, but only for an argument that NativeSharp could analyze as a value.
- `BUMP(counter)` was accepted without `ref`, so the macro incremented the wrapper's copy and not the caller's
  variable.
- `IGNORE(next())` evaluated `next()` once where C never evaluates it.

The two-level forms (`JOIN`, `TEXT`) are the usual way C headers force the arguments to be expanded before they
are pasted or stringified, so this is a common construction and not a rare one.

## Cause

`macroParameterUses` scanned only `info.tokens()` of the macro being called. It never looked at what a nested
function-like macro does with the tokens written in its argument list. C rescans the replacement of the outer
macro, so every nested call is expanded with the arguments substituted. The use of an outer parameter is therefore
the use that the nested macro makes of the argument that contains it.

The detection of a written parameter also unwrapped any pair of parentheses around the parameter, including the
parentheses of a call (`f(x)`). It then looked at the tokens around the call instead of the tokens around the
parameter.

## Correction

`macroParameterUses(info, preprocessor)` follows nested function-like macros:

- **Nested calls.** A defined function-like macro followed by `(` in the body is a nested call. It must not be the
  operand of `#` or `##`, and it must not be a macro that is already being expanded, because C does not expand a
  macro inside its own expansion. Its arguments are split at the top-level commas, as the preprocessor splits
  them, at parentheses only.
- **Uses of the nested macro.** The nested macro's parameter uses are computed by the same analysis, recursively,
  and each argument range is analyzed again with the use of its parameter:
  - **value** — each occurrence counts as many evaluations as the nested macro makes;
  - **stringified or pasted** — the occurrence is used as tokens; nested calls inside such an argument are not
    expanded, as in C;
  - **written** — the occurrence is written when the argument is exactly that parameter, possibly in parentheses;
  - **not used** — the occurrence is not used at all, so a parameter that only reaches dropped arguments becomes a
    token parameter.

  A nested macro that evaluates its parameter conditionally marks the outer macro as conditional when an outer
  parameter reaches that parameter.
- **Variable arguments.** When an argument range contains the outer macro's variable arguments, they can spread
  over the remaining parameters of the nested macro, so the uses of all those parameters are combined.
- **Limits.** Counts saturate at 1000, nested expansion stops at a depth of 64, and the uses of each macro are
  computed once per analysis.
- **Call parentheses.** The written-parameter check no longer treats the parentheses of a call as grouping
  parentheses.

The token parameters that the macro list reports, and the checks of `expandCFunctionMacroCall`, both use this
analysis. The frontend therefore passes the arguments of `JOIN` and `TEXT` as written, and the wrapper rejects
`AREA(next())` with the existing message that suggests storing the value in a local first.

## Not verified

- Nothing was compiled or run. The change was checked only by reading the code.
- A nested call whose name or `(` comes from a parameter (`#define APPLY(m, x) m(x)`), or from an object-like
  macro, is not followed. Its arguments keep the previous one-level analysis.
- The cache is per analysis, and a cycle is cut where it is first found. A nested macro that is reached through
  two paths with different cycles uses the uses of the first path. This affects only macros that call each other
  recursively.
- A use through a nested macro is an approximation of the preprocessor's own rescanning. It has not been checked
  against macros that build a function-like macro name by pasting (`CAT(F_, n)(x)`).
