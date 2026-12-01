# FA1 - C aliases of function types

## Problem

A C typedef can name a function type rather than a pointer to one:

```c
typedef float Callback(int value, void* context);
float apply(Callback* function, int value);
```

Its uses write the pointer (`Callback* p`, `Callback*[4] table`). NativeSharp rejected every such use:

```
C/C++ type alias cannot yet be represented without losing type information: 'Callback'
```

An alias of a pointer to a function type (`typedef float (*CallbackPtr)(int, void*);`) worked only with pointer
modifiers at the use site: `CallbackPtr[4]` was rejected with "C function pointer alias has unsupported use-site
modifiers". Finally, a method group written as an element of an aggregate initializer of function pointers
(`{ First, Second }`) was not bound to the element type, as it is for a local's initializer.

## Cause

Clang reports the alias with its complete function type: signature, parameter and result types, calling convention and
prototype. The name lookup (`QualifiedTypeNames.cpp`) expands a C alias at each use. Its two callback branches only
accepted an alias whose underlying type is a pointer to a function type; an alias whose underlying type is the
function type itself fell through to the scalar alias mapping, which has no function types, and was reported as
unrepresentable. The information was not lost in the import; the expansion had no branch for it. Both callback
branches also required every use-site modifier to be a pointer.

The aggregate initializer analyzed each element without allowing a method group, so a function name could not
initialize an element of function pointer type.

## Correction

- `src/Frontend/NameLookup/QualifiedTypeNames.cpp`: an alias of a function type is expanded as the alias of a
  pointer to that function type, with the same captured signature, and the pointer written next to the alias name is
  absorbed by that expansion (`Callback*` is one function pointer, `Callback*[4]` an array of four). The remaining
  use-site modifiers apply to the function pointer as before, and both callback branches now accept fixed arrays
  besides pointers. A use without the pointer (`Callback f;`) names a function, not an object, and is rejected with
  a diagnostic that says so.
- `include/nativesharp/AST/TypeSyntax.h`, `src/AST/TypeSyntax.cpp`: `TypeSyntax::removeFirstModifier`, which the
  expansion uses to absorb that pointer.
- `src/Frontend/Bodies/ConstructionAnalyzer.cpp`, `bindAggregateValueEntry`: an element of function pointer type
  accepts a method group and binds it to the element type, as a local's initializer does; a method group without an
  exactly matching signature is still rejected.

The resulting type is the same function pointer type a parameter `Callback*` of an imported function has, so values
of the alias of the function type, the alias of the pointer and the function's parameter are interchangeable.

## Verified

Built and run with exit code 0, with a C header declaring both aliases and functions taking each: a local of
`Callback*` initialized from a function and called; an array `Callback*[2]` initialized with two functions, an element
read and called, and elements passed to C functions taking `Callback*` and the pointer alias; a value of the pointer
alias passed to the `Callback*` parameter. An array of the pointer alias (`CallbackPtr[2]`) compiled. Rejected as
expected: `Callback f = ...` (function, not object), a function with another signature in a `Callback*[1]`
initializer, and a function assigned to `int*`.
