# Language changes pending the owner's decision

The two compilers share one language. A rule of the language (conversions, type diagnostics) is added or removed
only by the owner's decision. The changes below were made in `Linux/` while writing C headers (L17); each waits for
the owner's approval and is listed with its reason.

## 1. A string literal converts to `void const*` (2026-11-30, pending)

- Change: a string literal converts without a cast to a readonly `void*` parameter or local, besides `sbyte const*`
  and `byte const*`.
- Reason: C functions that take a buffer as `const void*` (hashing, writing) received a literal only through a
  local of a byte pointer type.
- Where: `src/Frontend/Bodies/CallAnalyzer.cpp`, `src/Frontend/Bodies/ConversionAndPassKindChecks.cpp`.

## 2. A cast of a string literal to a pointer is rejected (2026-11-30, pending)

- Change: `(byte*)"text"` is an error ("a string literal is not cast to a pointer; it converts without a cast to a
  'sbyte const*', 'byte const*' or 'void const*' parameter or local").
- Reason: the cast compiled, but gave the address of the string object, not of its bytes, so C code read the
  object header as text.
- Where: `src/Frontend/Bodies/ExpressionCore/ConversionExpressions.cpp`; test `linux.diagnostic.string-literal-cast`.
