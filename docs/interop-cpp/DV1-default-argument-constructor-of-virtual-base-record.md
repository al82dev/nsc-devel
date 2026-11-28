# DV1 — Default-argument constructor of a record with virtual bases

## Situation

Two adapters meet on one constructor call:

- T19-006 calls a C++ constructor that has default arguments with fewer arguments than it declares. The projection
  gives one constructor per number of written arguments. Its identity is
  `cppDefaultArgumentThunkUsr(constructorUsr, arity)`.
- X3-03 constructs a record with virtual bases through a lifetime adapter (`new (self) T(args)` in the caller's
  storage). That adapter passes the Microsoft most-derived flag. It is named
  `cppVirtualBaseLifetimeSymbol(recordUsr, memberUsr)`.

Constructing a record with virtual bases through one of those shorter constructors requests the lifetime adapter
named after the default-argument identity. For example, a stream type deriving virtually from its I/O base and
constructed with only its first argument.

The session generated lifetime adapters only for each constructor's own identity. It generated default-argument
adapters only under their own symbol. So the requested adapter was never emitted and the link failed:

```
nsc: error: C/C++ function '__nsc_cpp_call_<hash>' ... is a wrapper that NSC generates from the C/C++ header, and its
code was not emitted
```

## Change

When the session collects the adapters of a record with virtual bases, it also matches the following for every
non-implicit constructor and every number of written arguments that its default arguments allow:

```
cppVirtualBaseLifetimeSymbol(recordUsr, cppDefaultArgumentThunkUsr(constructorUsr, arity))
```

The adapter is generated like any other virtual-base lifetime adapter:

- it takes `self` and the first `arity` parameters;
- it constructs the object in the caller's storage, with no placement delete;
- Clang supplies the remaining default arguments and the most-derived flag.

## Not covered

- Records without virtual bases keep the T19-006 constructor adapter.
- Destructors and implicit constructors are unchanged.
