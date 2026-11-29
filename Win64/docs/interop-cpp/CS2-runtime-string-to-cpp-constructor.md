# CS2 - A runtime string as a C++ constructor's `const char*`

## Situation

A runtime NativeSharp `string` reaches a C/C++ function's `const char*` parameter through a NUL-terminated copy
(L-003), and a string literal reaches a C++ constructor's `const char*` (X2). A runtime `string` passed to a C++
constructor's `const char*` (`new ns.Stream(path)` for `Stream(const char*)`) had no conversion, so the constructor
was not viable.

## Change

- Construction candidates (`ConstructorCandidateEvaluation.cpp`): for an imported C++ constructor, a `string`
  argument written without `ref`/`in`/`out` converts to a by-value `const char*`, `const signed char*` or
  `const unsigned char*` parameter whose pointee is read-only, with the same `StringToCharPointer` conversion as
  L-003. A parameter that may write through the pointer does not receive it.
- Backend (`OopLlvmExpressionMachine.cpp`): a C++ value construction and an allocate-and-construct claim their
  runtime-string arguments, make the NUL-terminated stack copies right before constructing (after saving the stack
  pointer) and restore the stack right after, as a direct call does. The copies live exactly for the
  construction, so a construction inside a loop does not grow the stack. A null string passes null.
- The constructed object's storage is reserved in the entry block, so restoring the stack does not affect it.

## Preserved behavior

- NativeSharp constructors keep NativeSharp's conversions.
- Literal arguments keep X2's conversion; other argument kinds are unchanged.
- The pointer is valid during the construction only, as `c_str()` of a temporary in C++: a constructor that keeps
  the pointer after returning keeps a dangling pointer, exactly as it would in C++ with a temporary string.
