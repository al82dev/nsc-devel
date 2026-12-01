# HN1 - C++ records on the heap: `T* p = new T(...)` and `delete p`

## Problem

A C++ record could only be created as a value. `new T(args)` produced a `T`, so

```
Base* shape = new Derived(size);
world = new World(dispatcher);     // field of type World*
```

failed with "cannot convert 'Derived' to 'Base*'". There was no way to create a C++ object that outlives a scope,
which is how C++ libraries expect long-lived objects (a world, its bodies, their shapes) to be held. `delete p` of a
pointer to a C++ record released it as NativeSharp raw storage, without the destructor.

Raw allocation followed by placement construction is not a correct substitute: a class may declare its own
`operator new`/`operator delete`, and `delete` through a pointer to a base must run the virtual deleting destructor of
the most-derived object, which frees with that object's own deallocation function.

## Rule

- `new T(args)` of a C++ record that is the whole initializer of a pointer local, or the whole source of an assignment
  to a pointer, creates the object on the heap, as C++ does. The expression is a `T*`; the usual pointer conversions
  apply (`Base* p = new Derived(...)`). The constructor is selected exactly as for a value construction.
- `delete p`, with `p` a pointer to a C++ record, is C++'s `delete p`: the destructor (virtually dispatched when it is
  virtual) and the class's deallocation function. `delete` of null does nothing.
- Anywhere else, `new T(args)` keeps creating the C++ value in its destination, as before.

## Implementation

The allocation and the release are Clang's: each goes through an adapter generated in the translation unit of the
record, so the class's `operator new`/`operator delete`, alignment, default arguments and virtual destruction are
C++'s own.

- `include/nativesharp/Interop/CppMemberThunk.h`: `cppHeapConstructSymbol(constructorSymbol)` and
  `cppHeapDeleteSymbol(recordUsr)`.
- Semantic analysis (`ConstructionAndLifetimeExpressions.cpp`): the creation is a heap creation when its syntax is the
  whole target-typed source (`targetTypedSource_`, set by the local initializer and the assignment analysis) and the
  target is a pointer. The construction site and binding carry `cppHeap`; the expression type is `T*` and no owner is
  created.
- HIR (`HirConstructionFrameLowering.cpp`): a heap creation is a `ValueConstruction` typed `T*` without a target type
  ordinal, so no rule for a C++ value (construction in a destination, temporary cleanup) applies to it.
- MIR (`MirNodeMachine.cpp`): that node keeps its constructor as callee and names the heap adapter of the constructor's
  symbol as secondary callee. A scalar `delete` of a pointer to a C++ record names the record's delete adapter.
- LLVM (`OopLlvmConstruction.cpp`): the heap adapter is declared with the constructor's parameters (the unused object
  first) and returns the new object; the arguments are lowered exactly as for that constructor. The delete adapter
  takes the pointer.
- Clang (`ClangSession.cpp`, `emitCppMemberThunkIR`): for each record, the delete adapter `void f(T* self) { delete
  self; }`, and for each constructor and each symbol its member can have (the constructor itself, a default-argument
  adapter, a virtual-base lifetime adapter), the heap adapter `T* f(T* self, P... a) { return new T(a...); }`.
- Driver (`DriverArtifactGeneration.cpp`): the adapter names reached by lowered calls are offered to the sessions.

## Limits

- An argument of a call, a `return` operand or any other position keeps the value meaning; such a creation needs a
  local or an assignment first.
- A C++ factory constructor (a function returning the record by value) has no heap form.
- If a constructor throws, the exception passes through the adapter, where C++ frees the storage; NativeSharp code
  around it is not unwound differently from any other C++ call.

## Verified

- A header-only C++ class with its own `operator new`/`operator delete` (counting allocations) and a derived class with
  a constructor default argument and a virtual destructor: `Base* p = new Derived(5, 3)` used the class allocator, read
  the field through the pointer, and `delete p` ran both destructors and the class deallocation; the same through a
  `Base*` field of a NativeSharp class; `delete` of null. Exit 0.
- A C++ physics library: its configuration, dispatcher, broadphase, solver and world created into fields, a shape, a
  motion state and a rigid body created into locals and base pointers, 60 simulation steps (the body fell as
  expected), and every object deleted, through base pointers where declared so. Exit 0.
