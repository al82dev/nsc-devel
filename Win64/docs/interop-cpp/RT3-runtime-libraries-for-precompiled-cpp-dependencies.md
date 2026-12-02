# RT3 - MSVC runtime libraries for C/C++ libraries of a precompiled library

## Problem

A precompiled NativeSharp library lists in its metadata the C/C++ libraries it links, for example C++ static
libraries compiled against the MSVC dynamic runtime. An executable that references only that precompiled
library linked those archives without the MSVC runtime import libraries they need. `lld-link` failed with
undefined symbols of the C++ standard library and the runtime:

```
undefined symbol: void __cdecl __ExceptionPtrCreate(void *)
undefined symbol: __declspec(dllimport) public: __cdecl std::_Lockit::_Lockit(int)
undefined symbol: __std_find_trivial_1
```

## Cause

`appendValidatedLibraryReferences` (`src/Driver/LibraryReferenceValidation.cpp`) adds `msvcprt.lib`,
`vcruntime.lib`, `msvcrt.lib`, `ucrt.lib` and `kernel32.lib` (RT1, RT2) only from the system include
directories of the project's own `CppLibraryReference` entries. C/C++ libraries that arrive through a
precompiled library's metadata had no such directories, so nothing added their runtime libraries.

## Correction

When a precompiled library contributes C/C++ libraries to the link, the compilation's system include
directories (`--cpp-system-include`, kept in the C/C++ session environment) identify the toolset and the
Windows SDK:
- `vcruntime.h` adds `msvcprt.lib`, `vcruntime.lib` and `msvcrt.lib`;
- `corecrt.h` adds `ucrt.lib` and the SDK user-mode directory for `kernel32.lib` (RT2).

Each library is added once (`addLinkedRuntimeLibrary`). An archive member is linked only when a symbol needs
it, so C-only libraries gain nothing from the C++ runtime libraries.
