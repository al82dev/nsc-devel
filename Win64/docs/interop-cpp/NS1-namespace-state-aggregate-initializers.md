# NS1 — Braced initializers of dynamic namespace states

## Problem

A namespace state with a braced initializer that is not a constant failed in the HIR:

```
namespace App
{
    Lib.Handle*[3] handles = { null, null, null };
}
```

```
nsc: error: Main.ns:3:30: aggregate/with initializer has no bound target type
```

## Cause

A namespace state whose initializer is not a constant is initialized dynamically (T18): its initializer moves
into an assignment `state = <initializer>` at the start of `Main`. The assignment analyzed its right-hand side as
an ordinary expression. A braced initializer has no type of its own, so nothing was bound for it, and the HIR
found no target type.

## Correction

When the assignment is such a namespace-state initializer and its right-hand side is a braced initializer, it is
bound against the state's type with `bindAggregateInitializer`, the same binder a local or a field declaration
uses (C7). Ordinary assignments are unchanged.
