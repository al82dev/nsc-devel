# WC1 — Strings passed to C/C++ `const wchar_t*` parameters

## Problem

A NativeSharp `string`, or a string literal, could not be passed to a C or C++ function that takes a wide
character string:

```c
HRESULT open_resource(LPCWSTR path, unsigned flags);   /* LPCWSTR: const wchar_t* */
```

```csharp
hr = open_resource(path, 0);   // error: argument 1 of type 'string' does not convert to 'ushort*'
```

The `const char*` case already works:
- a literal reaches it as its static NUL-terminated UTF-8 bytes (Item 3.2);
- a runtime `string` reaches it through a NUL-terminated copy on the stack that lives for the call (L-003).

Nothing did the same for `const wchar_t*`. NativeSharp imports `wchar_t` as `ushort` (16-bit, Windows) or `int`
(32-bit), so the parameter became a plain integer pointer, and no conversion from text reached it.
NativeSharp.Core has no UTF-16 facility either. Every API that takes wide text (the "W" functions of the Windows
headers, for example) was therefore unusable without hand-written conversion code.

## Cause

- The C/C++ boundary conversions (`classifyCFrontierConversion`) knew only the narrow string target.
- The imported parameter carried no mark of a `wchar_t` pointee:
  - the CppType of a pointer describes its element from the canonical pointee, which in C is
    `unsigned short` — C has no builtin `wchar_t`, only the C library's typedef;
  - the frontend parameter keeps only the NativeSharp type key `ushort*`, which is also the key of a pointer to
    plain 16-bit integers.

## Correction

- **Interop.** `CppType::wideCharacter` marks a type that is `wchar_t`: the C++ builtin, or in C the `wchar_t`
  typedef, reached through any chain of typedefs (`WCHAR`). `describeType` sets it from the written type, and for
  a pointer it sets it on the element from the written pointee, which keeps the typedefs that the canonical
  pointee loses. The precompiled metadata does not carry the mark.
- **Imported namespace functions.** A by-value parameter that is a pointer to `wchar_t` gets
  `MethodParameterSymbol::cppPointerPointeeWideCharacter`. The canonical spelling `wchar_t` also sets it, so a C++
  signature read back from precompiled metadata keeps it.
- **Conversion.** At the C/C++ boundary, a `string` or a literal converts to such a parameter
  (`StringToWideCharPointer`, rank 4, as the narrow conversion) when:
  - the pointee is read-only;
  - the parameter type is `ushort*`, `short*`, `uint*` or `int*`.

  A writable `wchar_t*`, and a pointer to plain integers, receive nothing.
- **Lowering.** The conversion is a string argument like L-003's. The call saves the stack pointer, makes the
  copy, and restores the stack after the call. A copy outside a materializing call is made in place, with the
  existing loop-iteration stack scoping. A literal has the same `{i64 length, bytes}` layout as a runtime string,
  so both take the same path.
- **The copy (`buildWideStringStackCopy`).** It decodes the UTF-8 text and stores it in units of the pointee's
  width:
  - 2 bytes give UTF-16, and a code point above U+FFFF becomes a surrogate pair;
  - 4 bytes give UTF-32.

  It allocates `length + 1` units, because no code point takes more units than it has UTF-8 bytes. A null string
  gives a null pointer. A lead byte without a complete sequence inside the text, and a code point above U+10FFFF,
  become U+FFFD.

## Not verified

- Nothing was compiled or run. The change was checked only by reading the code. The generated IR (blocks, phis,
  the switch over the sequence length) has not been through the LLVM verifier.
- **Scope.** The conversion applies only to direct calls of imported namespace functions, C functions and C++
  free functions alike. The parameters of imported C++ methods and constructors, of C function pointers, and of
  variadic arguments do not carry the mark, so they still reject a string.
- **C signatures from precompiled metadata.** In a C signature read back from precompiled metadata, the pointee
  is `unsigned short`, and the mark is lost there.
- **Decoding.** Continuation bytes are not validated, because a NativeSharp string is UTF-8. Overlong and
  surrogate encodings are decoded as written.
- **Literals.** A literal is converted on each call, on the stack, like a runtime string. It is not encoded once
  as static UTF-16 data.
