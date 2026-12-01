# CV1 — A class object as a `void*` context and back

## Problem

C APIs keep an untyped context pointer and hand it back to a callback (`userTaskContext`, `userData`, `void*
context`). A NativeSharp class object could not be passed as that pointer, nor recovered from it:

```
world.userTaskContext = (void*)this;   // invalid explicit reference conversion ... to 'builtin:void*'
Holder holder = (Holder)context;       // rejected as well
```

The only accepted spelling, `(Holder*)context`, names a pointer to a reference cell, not the object, so
`holder->field` read the wrong storage.

## Correction

`validateReferenceCast` accepts two explicit conversions:

- a reference to a NativeSharp class → `void*`: the object's address;
- `void*` → a reference to a NativeSharp class: the object at that address.

The backend already lowers a class reference and a pointer as the same address, in both directions, so no lowering
changed.

Rules:

- Explicit only; `world.userTaskContext = this;` stays an error.
- Only `void*`: a typed pointer (`Holder*`, `int*`) never reads the object as other storage.
- Only classes: not interfaces, delegates, strings, arrays or imported C/C++ records.
- No ownership moves: the pointer does not own the object and the reference made from it does not either. The object
  must outlive every use of the pointer, as for any address handed to C.

## Verified

Built with the development compiler and run: a class object converted to `void*`, recovered as a reference,
mutated through it and compared back gives the same object (exit 0).
