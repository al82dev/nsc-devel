# IA1 — Aggregate arguments that already arrive as an address

## Situation

On Windows x64, an aggregate argument that does not fit in a register is passed by the address of a copy. Most call
lowerings call `wrapIndirectArgument` to make that copy:

- instance and virtual method calls;
- constructors;
- delegates;
- thunks.

`wrapIndirectArgument` stores the argument's value into an entry-block carrier of the aggregate's size and passes
the carrier's address.

Some arguments already arrive as an address. One case is a temporary materialized for an `in` parameter, for
example `prog.setUniform("M", a * b)` where `setUniform` takes `in Matrix`. Another is a C++ `const T&`. In those
cases the value given to `wrapIndirectArgument` is a pointer, and it stored the pointer into the aggregate-sized
carrier. The callee then read the pointer's bits and uninitialized bytes as the aggregate. The program compiled and
ran, but used wrong values: matrices and vectors passed from expressions to `in` parameters were garbage.

The static-call lowering already guarded against this case. The other call shapes did not.

## Rule

`wrapIndirectArgument` returns an argument whose LLVM value is a pointer unchanged. An aggregate's carrier is its
bytes, never a pointer, so a pointer value can only be the address of the aggregate, which is exactly what the callee
receives. Arguments that arrive as values are still copied, as before.

## Scope

The rule applies to every call shape that uses `wrapIndirectArgument`, so they all behave like the static-call
lowering.
