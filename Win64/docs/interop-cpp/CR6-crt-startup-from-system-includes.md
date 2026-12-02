# CR6 - C runtime startup libraries from the compilation's system include directories

## Problem

An executable that uses a precompiled NativeSharp library whose archive carries C/C++ static libraries with
static initializers (a C++ library such as a GUI toolkit linked statically into the precompiled library) must
start through the C runtime. The executable itself has no `CppLibraryReference`, so the build failed:

```
nsc: error: C/C++ library '...\widgets.lib (member '...')' has initializers that only the C runtime startup
runs, so the executable starts through the C runtime, but no referenced C/C++ system include directory
identifies the MSVC toolset whose C runtime startup libraries the executable needs; pass --crt-startup with
those libraries (--link-lib)
```

Passing the toolset and Windows SDK with `--cpp-system-include` did not help.

## Cause

`appendCrtStartupLibraries` (`src/Driver/LibraryReferenceValidation.cpp`) looked for `vcruntime.h` (MSVC
toolset) and `corecrt.h` (Windows SDK) only in the system include directories of the project's own C/C++
references. The system include directories of the compilation, given with `--cpp-system-include` and kept in
the C/C++ session environment, were not inspected.

## Correction

The inspection of one directory moved to `identifyCrtStartupDirectories`. `appendCrtStartupLibraries` applies
it to the references' system include directories first, as before, and then to the session environment's
`systemIncludePaths`. An executable whose C/C++ code arrives only through precompiled libraries now finds the C
runtime startup libraries from `--cpp-system-include`, the same directories its producer was built with.
