# MC3 — Macro parameters in operands that are not evaluated

## Problem

Item 5.3 and C2-05 reject a call to a function-like macro when the macro evaluates a parameter more than once, or
conditionally, and the argument may have side effects. The wrapper evaluates each value argument once, so accepting
the call would change its result. The count included every occurrence of the parameter, including occurrences in
operands that C never evaluates:

```c
#define BYTES_OF(v)     (sizeof(v) * 8)                 /* v is never evaluated */
#define TYPED_ABS(v)    _Generic((v), int: abs_i, double: abs_d)(v)   /* v is evaluated once */
#define FOLD(v)         (__builtin_constant_p(v) ? fold_constant(v) : fold_runtime(v))
```

`TYPED_ABS(next())` was rejected as "evaluates argument 1 more than once", although C evaluates `next()` exactly
once. The controlling expression of `_Generic` only selects an association. The same happened to any macro that
checks or selects on the type or size of its argument before using it, which is the usual shape of type-generic
macros. Occurrences inside `sizeof (x = 1)` were also reported as writes that need `ref`.

## Cause

`macroParameterUses` counted each occurrence that was not stringified or pasted as one evaluation. It did not
recognize the C and C++ operators whose operand is not evaluated.

## Correction

`macroUnevaluatedTokens` marks the tokens of a macro body that lie in an operand that is not evaluated:

- the parenthesized operand of `sizeof`, `_Alignof`, `alignof`, `__alignof`, `__alignof__`, `typeof`, `__typeof`,
  `__typeof__`, `typeof_unqual` and its GNU spellings, `decltype`, `__decltype`, the `noexcept` operator,
  `_Static_assert`, `static_assert` and `__builtin_constant_p`;
- the single token after `sizeof` when no parenthesis follows (`sizeof x`);
- the controlling expression of `_Generic`, up to its first top-level comma. The associations remain evaluated.

The names are compared by spelling, so they are found whether the language mode lexes them as keywords or as
identifiers.

An occurrence in such a region still makes the parameter a value parameter, because its type matters to the
expansion. It does not add an evaluation and it is not a write. The analysis of nested macros (MC2) computes these
regions for each nested macro body too. For example, a parameter that reaches only `sizeof` inside a nested macro
is a value with no evaluation.

## Not verified

- Nothing was compiled or run. The change was checked only by reading the code.
- C evaluates the operand of `sizeof` and `typeof` when its type is a variably modified type. NativeSharp does not
  pass variable-length arrays to a wrapper, because pointers to them are flattened. This exception is therefore
  not modeled, and it has not been checked.
- Occurrences in different `_Generic` associations are still added together, although only one association is
  evaluated. Such a macro can still be rejected as evaluating its argument more than once.
- `sizeof *p` and other operands without parentheses are marked only for their first token.
