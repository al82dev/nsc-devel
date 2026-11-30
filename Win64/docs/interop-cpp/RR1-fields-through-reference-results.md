# RR1 — Fields read through a call that returns a reference

## Problem

Reading a field through a C++ call that returns a reference to a non-trivial record was rejected:

```cpp
struct State { /* members with destructors */ float rate; };
State& state();
```

```
float r = Lib.state().rate;
error: experimental C++ local cannot copy or transfer a C++ value (temporary-address of 'State' under field-value)
```

## Cause

A call that returns a reference lowers, outside an address context, to `PointerLoad(call)`. A field access on
such a receiver asked for a receiver temporary, so the HIR stored the loaded object in a `TemporaryAddress`.
That is a byte copy of the object. The C++ lifetime check correctly rejects it for a non-trivial record.

## Correction

When the field frame would materialize a receiver temporary and its receiver is a `PointerLoad` of a node with
`referenceResult`, the field is read through that address: the load is dropped and no temporary is made. That is
what C++ does, because the reference already denotes the object in place. Other receivers keep the temporary.
