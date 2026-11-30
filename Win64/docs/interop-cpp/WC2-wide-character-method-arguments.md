# WC2 — String arguments to `const wchar_t*` parameters of C++ methods

## Problem

WC1 lets a `string` or a string literal reach a `const wchar_t*` parameter of a C/C++ function. The same
argument to a C++ method, static method or constructor was still rejected:

```cpp
class Loader
{
public:
    void SetDirectory(const wchar_t* path);
    static std::unique_ptr<Loader> Open(const wchar_t* file);
    explicit Loader(const wchar_t* root);
};
```

```
loader.SetDirectory("assets");        // no conversion from string literal to ushort*
Loader.Open("assets/model.bin");
```

## Cause

`classifyCFrontierConversion` already runs for C++ methods (`candidate.isCppExternal`). It accepts the
conversion only when `MethodParameterSymbol::cppPointerPointeeWideCharacter` is set. WC1 sets that flag in
`projectFunction`, the projection of free functions. Methods take a different route:

1. `projectCppSemanticInstanceMethod`, `projectCppSemanticStaticMethod` and `projectCppSemanticLifetimeMethod`
   map each parameter to a `CppScalarTypeMapping`.
2. `toCppImportedInstanceMethod`, `toCppImportedStaticMethod` and `toCppImportedLifetimeMethod` copy the
   mappings into the imported method records.
3. `ProjectMemberModel` builds a `MethodParameterSymbol` from those records.

None of these steps carried the mark, so a method parameter never had the flag.

## Correction

- `CppScalarTypeMapping::wideCharacterPointee` is set by the three method projections for a by-value pointer
  whose element is `wchar_t`. The test is the same as WC1's: the element's `wideCharacter` mark, or its
  canonical spelling for a type read back from precompiled metadata.
- `CppImportedInstanceMethod`, `CppImportedStaticMethod` and `CppImportedLifetimeMethod` gain
  `parameterPointeeWideCharacter`. The three `toCppImported*` functions fill it, and so does the factory
  constructor path, from the projected function parameter.
- `ProjectMemberModel` sets `cppPointerPointeeWideCharacter` on each parameter of a C++ constructor, instance
  method and static method.

Conversion and lowering are WC1's: a NUL-terminated UTF-16 or UTF-32 copy on the stack for the call.

## Not verified

- Nothing was compiled or run.
- That every call lowering path of methods (virtual dispatch adapters, default-argument adapters) materializes
  the copy was not traced one by one. They use `materializeCStringArguments`, as calls do.
- A by-value `const` vector parameter of a method is still not stripped of its top-level qualifiers as VA2 does
  for functions. This is outside this change.
