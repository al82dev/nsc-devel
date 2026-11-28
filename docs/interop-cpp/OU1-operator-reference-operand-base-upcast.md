# OU1 - A derived C++ record as an operator's base reference operand

## Situation

An imported C++ operator whose operand is a reference to a base class (`B& operator>>(B&, X&)`, possibly a
specialization Clang deduced from the operands, X2) could not take a place of a derived record (`D d; d >> x;`).
The operator was rejected with "no viable overload", while the same derived place bound the same parameter of a
call written with `ref` (`f(ref d, ...)`), through the record pointer upcast of T12-003.

## Cause

An operator cannot write `ref`: an operand bound to a C++ `T&` or `const T&` is passed by address implicitly
(T19-007). The candidate evaluation of synthetic operator calls classified such an operand against the referent
type and accepted only the identity conversion, so a derived record (`D` against `B`) was never viable. No
by-value conversion from `D` to `B` exists, and none is wanted.

## Change

For an addressable operand of a C++ operator whose parameter is a `T&` or `const T&` (not `T&&`), when the
operand's type is not the referent, the operand's address is classified against the parameter's pointer type. A
`CppPointerUpcast` (a public non-virtual base reached by one path, identified by Clang USR, with Clang's offset) is
accepted as that operand's conversion. Lowering already applies the selected conversion to the operand's address,
so the operator receives the address of the base subobject, as C++ binds it.

## Preserved behavior

- A temporary operand is not upcast: it is still materialized as its own type (T19-007).
- `T&&` operands, identity bindings and their ranking are unchanged.
- No new conversion between record values is introduced.
