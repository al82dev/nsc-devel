# SL2 — Static locals of a C++ record type

## Situation

A local of a C++ record type that is not a transport value has a copy or destruction that is not trivial. Such a
local was accepted only as an automatic local with direct construction and a lexical cleanup. A `static` local of
that type was rejected with "experimental C++ local requires direct automatic construction and cleanup".

## Contract

A static local of such a type has the lifetime that C++ gives a function-local static object.

### Storage

- The value lives in module storage, one per static local.
- The storage holds the record's bytes, with the size and alignment of the record's layout.
- The storage is zero-filled until the value is constructed.

### Construction on first use

- The value is constructed in place the first time the declaration is reached.
- The initializer must construct it directly:
  - `new T(...)`, which calls a constructor of the record; or
  - a call to a NativeSharp function that constructs its C++ result.
- A declaration without an initializer is rejected, as for an automatic local.

### Thread-safe initialization

The static-local guard (NS304-T01-F06) controls the construction:

- exactly one thread claims it;
- the other threads wait until it reaches a terminal state;
- a re-entry from the owning thread does not wait on itself.

If the constructor throws, the guard records the failure (state 3) and no destructor is registered.

### Lifetime and destruction

- The value is never destroyed when its scope ends.
- When the construction completes, the value's destructor is registered with the image's exit handlers (SL1).
- At normal termination the record's C++ destructor runs once, in reverse order of registration.
- A value that was never constructed is not destroyed.
- A trivial C++ destructor is not called.

### Lifetime planning

The planning step selects which implicit C++ constructors and destructors the compiler generates. It accepts a
static local without a lexical cleanup region, because the exit handler destroys the value. An automatic local
still requires its cleanup region.

### Interaction with the C runtime

- When the executable starts through the C runtime, the destructor is registered with the C runtime's `atexit`.
  The C++ library's static objects are destroyed by the same `exit`, in one order, and nothing is destroyed twice.
- The C runtime's startup does not construct the value, and the C runtime's termination does not run a second
  destructor for it.
