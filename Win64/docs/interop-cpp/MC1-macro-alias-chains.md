# MC1 — Calls through chains of object-like macro aliases

## Problem

A header can make one name stand for another with an object-like macro whose whole expansion is a single name:

```c
#define open_file      open_file_utf8
#define open_file_utf8(path, mode) open_file_impl((path), (mode), 1)
#define make_handle    create_handle
#define create_handle  create_handle_v2
handle_t create_handle_v2(int flags);
```

Item C2-09 already expanded a call through `#define compress real_compress` when `real_compress` is a function the
translation unit declares. Two forms of the same construction were rejected:

- an alias whose name is a **function-like macro** (`open_file(p, m)`), and
- an alias whose name is **another alias** (`make_handle(0)` → `create_handle` → `create_handle_v2`).

Both macros were classified as plain object-like macros. Their constant probe failed, because a function-like macro
name without arguments is not expanded and the name is undeclared, so NativeSharp reported "does not expand to a
scalar constant" and the call was not accepted.

## Cause

`macroAliasesFunction` looked at exactly one level. It required the single token of the expansion to be found as a
`FunctionDecl` by a lookup in the translation unit. A macro name is not a declaration, so both forms failed the
lookup.

The C preprocessor rescans each replacement. After `open_file` is replaced by `open_file_utf8`, the rescan sees
`open_file_utf8` followed by the call's `(`, and expands it as a function-like macro. A call through such an alias
is therefore a call to the function-like macro at the end of the chain.

## Correction

- `macroAliasEnd` follows object-like macros whose whole expansion is one identifier. It stops at:
  - the first function-like macro, which it returns as `macro`;
  - a name that is not a macro, which it returns as `name`;
  - an expansion that is not exactly one identifier, or a macro already passed in the chain (C does not expand a
    macro inside its own expansion). In these cases it returns nothing.
- `macroAliasesFunction` accepts the alias when the chain reaches a function-like macro. It keeps the previous rule
  (a function the translation unit declares) for the final name.
- `expandCFunctionMacroCall` uses the parameters of the function-like macro at the end of the chain for:
  - the argument count and variadic check;
  - the parameter uses: a value evaluated several times, a written parameter, token parameters, and stringified or
    pasted variable arguments.

  The previous code used the zero parameters of the object-like alias, so none of the single-evaluation and `ref`
  checks applied to a call through an alias. An alias of a function keeps the previous behavior: any argument
  count, each argument evaluated once by the function.
- The macro list reports the alias as function-like, with the token parameters of the macro it reaches, so the
  frontend passes those arguments as written.

The wrapper still calls the alias by its own name (`open_file(...)`), so Clang performs the whole chain of
replacements exactly as a C caller would.

## Not verified

- Nothing was compiled or run. The change was checked only by reading the code.
- An alias whose single identifier is a function-like macro but whose use in the header is not followed by `(` is
  still accepted as a call target. Only calls written in NativeSharp reach the wrapper, so this does not change any
  value import. It has not been checked against headers that rely on the alias also being used as a value.
- An alias that names a function through a C++ namespace qualification (`ns::f`) is more than one token and is
  still not an alias.
