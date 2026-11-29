# MC4 — Macro parameters used as member names and designators

## Problem

A function-like macro parameter can stand for a name rather than a value:

```c
#define FIELD(ptr, member)          ((ptr)->member)
#define SET_FIELD(obj, member, v)   ((obj).member = (v))
#define OFFSET_OF(type, member)     __builtin_offsetof(type, member)
#define BYTE_OFFSET(type, member)   ((size_t)offsetof(type, member))
#define NEXT_ARG(list, type)        __builtin_va_arg(list, type)
```

NativeSharp classified each such parameter as a value, because it was neither stringified (`#`) nor pasted (`##`).
The frontend then analyzed the argument as a NativeSharp expression:

- `FIELD(node, next)` failed because `next` is not a name in scope.
- If a local with that name existed, its value was passed, and the wrapper spelled `(__nsc_a0)->__nsc_a1`. Clang
  rejected that expansion.

T19-042 and Item 5.9 already pass a type argument as written when the frontend recognizes a type name. A member
name or a builtin designator had no such path.

## Cause

`macroParameterUses` knew only three uses: value, stringified and pasted. The context of an occurrence that makes
it a name was not modeled:

- after `.` or `->`;
- next to `::`;
- inside the type or member-designator arguments of builtins.

## Correction

`MacroParameterUses` gains a `named` use. An occurrence is a name when:

- it follows `.` or `->` (a member access or a designated initializer `.member = ...`);
- it is next to `::` (a scope or a qualified name);
- it lies in an argument that `macroNamedTokens` marks as a type or member designator:
  - every argument of `__builtin_offsetof` and `__builtin_types_compatible_p`;
  - the second argument of `__builtin_va_arg` and `__builtin_convertvector`.

A named occurrence is neither a value nor an evaluation. The MC2 analysis carries the use through nested macros. As
a result, `BYTE_OFFSET` above, which reaches `__builtin_offsetof` through the `offsetof` macro of the compiler's
headers, gets the same result as `OFFSET_OF`.

A parameter that is never used as a value is a token parameter, so the frontend passes a named parameter as the
call wrote it, and Clang resolves the member or type in the wrapper. Variable arguments used only as names are
token parameters too:

- the macro list includes them (`kCppVariadicTokenParameters`);
- `expandCFunctionMacroCall` passes them as written.

## Not verified

- Nothing was compiled or run. The change was checked only by reading the code.
- A parameter used both as a name and as a value (`(s).x + x`) stays a value parameter. Its name occurrence still
  spells the wrapper's parameter, and Clang rejects the expansion as before.
- Other positions where a parameter is a type (a cast `(type)p`, a declaration, `sizeof(type)`) still depend on the
  frontend recognizing the argument as a type name (Item 5.9).
- The nested calls that a named argument contains are not followed by the MC2 analysis.
