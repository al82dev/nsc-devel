# Language changes decided by the owner

The two compilers share one language. A rule of the language (conversions, type diagnostics) is added or removed
only by the owner's decision. The changes below were made in `Linux/` while writing C headers (L17); both were
approved by the owner on 2026-12-01.

## 1. A string literal converts to `void const*` (2026-11-30, approved by the owner 2026-12-01)

- Change: a string literal converts without a cast to a readonly `void*` parameter or local, besides `sbyte const*`
  and `byte const*`.
- Reason: C functions that take a buffer as `const void*` (hashing, writing) received a literal only through a
  local of a byte pointer type.
- Where: `src/Frontend/Bodies/CallAnalyzer.cpp`, `src/Frontend/Bodies/ConversionAndPassKindChecks.cpp`.

## 2. A cast of a string literal to a pointer is rejected (2026-11-30, approved by the owner 2026-12-01)

- Change: `(byte*)"text"` is an error ("a string literal is not cast to a pointer; it converts without a cast to a
  'sbyte const*', 'byte const*' or 'void const*' parameter or local").
- Reason: the cast compiled, but gave the address of the string object, not of its bytes, so C code read the
  object header as text.
- Where: `src/Frontend/Bodies/ExpressionCore/ConversionExpressions.cpp`; test `linux.diagnostic.string-literal-cast`.

# Pending the owner's decision

## 3. A view over `stackalloc` returned through a local (found 2026-12-01, pending; not changed)

- Defect: `Span<int> s = stackalloc int[4]; return s;` compiles, and the caller receives a view of a stack frame that
  no longer exists. Returning `stackalloc` directly is rejected; the local hides it because a view held in a local is
  judged by its slot, and the view root does not see `stackalloc`.
- Owner decision of 2026-12-02: it is an error of the language; it is recorded here and is not corrected until the
  owner decides the rule (both compilers share it).
- Where the rule would live: the escape analysis of views (`src/Frontend/Bodies/EscapeAnalyzer.cpp`).

## 4. Element ownership of an owned array after `delete[]` (found 2026-12-02, pending; not changed)

- Defect: `tests/examples/project_stage52` aborts with a double free. `Dictionary<int, string>.TryGetValue(key,
  string[] result)` (`TValue : copy`; `string` is copyable as a reference) stores in `result[0]` the string that the
  dictionary keeps; the caller's `delete[] result` frees the buffer and, because the buffer is owned, every element
  whose type needs destruction (`emitNativeArrayDestroy`, `destroyElements` = the buffer is owned), so the string is
  freed again by the dictionary's destructor.
- NS-ARRAY-001 says the ownership of the buffer and of each element are analyzed separately; the lowering ties them.
  Either `delete[]` destroys only elements proven owned (a `new string[n]` filled with owned strings would then need
  another rule to release them), or a `copy` store of a reference into an owned array must clone or be refused (the
  library's out-slot idiom would change).
- The same code is in the Windows tree (`src/LLVM/Lowering/OopLlvmCleanup.cpp`, `OopLlvmConstruction.cpp`, the
  library's `Dictionary.TryGetValue`); no Windows test runs this program. Pending the owner's decision.
- Owner decision of 2026-12-02 (3): storing a borrowed alias (a `copy` of a reference) into an owned array is
  rejected at compile time, with a diagnostic that suggests an explicit clone; `project_stage52` stays an expected
  failure of the examples matrix until the owner updates the example.
- Not implemented yet, a question for the owner (2026-12-02): the alias store is not in the program but in the
  library, `result[0] = entryValues[index]` of `Dictionary/SortedDictionary/SortedList.TryGetValue` and
  `HashSet.TryGetValue`, into a parameter array that the library documents as a non-owning write; the owned array is
  the caller's `new string[1]`. Rejecting the store where it is written rejects every `TryGetValue` whose value
  type is a reference (`Dictionary<int, string>`), in every program. The two ways to apply the decision:
  1. Reject the store into an array parameter whose elements need destruction, and change the four library methods
     to store a clone (the caller then owns the element and `delete[]` frees it once): a library change.
  2. Keep the library store and reject at the caller: an owned array passed to a parameter that receives borrowed
     aliases may not be `delete[]`d with its elements (an interprocedural summary of each array parameter).

  Until the owner chooses, nothing changed; the examples baseline keeps `project_stage52` as an expected failure.

## Other language rules kept for the owner (not changed)

- `win64` (`ms_abi`) stays a calling convention of the language.
- `extern C from "<lib>"` library names and module identities compare case-insensitively (`upperAsciiText`,
  `canonicalModuleIdentity`).
