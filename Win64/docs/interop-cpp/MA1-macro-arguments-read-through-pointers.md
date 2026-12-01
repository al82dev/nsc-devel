# MA1 - Macro arguments read through a pointer

## Problem

A C function-like macro that evaluates an argument more than once, or only under a condition, could not be called
with an argument that reads a field through a pointer:

```
SAME_ID(event->id, current)
CHECK(a.value == other->value)
```

Each call failed with "Clang cannot expand the C/C++ function-like macro ... with the argument types of this call"
and the note "the macro evaluates argument 1 more than once, and '...' may have side effects".

## Cause

NativeSharp evaluates a macro argument once and passes the value to the macro wrapper. That is only equivalent to the
C expansion when the argument has no side effect, which `ProjectCompilation::macroArgumentSideEffectFree` decides.
The parser writes `p->field` as `(*p).field`, and the rule rejected every unary `*`, so any access through a pointer
counted as a possible side effect. An index (`p[0]`), which reads the same memory, was already accepted.

## Correction

`src/Frontend/ProjectCompilation.cpp`, `macroArgumentSideEffectFree`: a dereference (`*p`, and `p->field`) is side
effect free when its operand is, as an index is. `++` and `--` are still rejected, and so are calls, assignments and
the other forms the rule did not accept.
