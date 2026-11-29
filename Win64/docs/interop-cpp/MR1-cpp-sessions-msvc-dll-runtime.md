# MR1 - C and C++ sessions compiled for the MSVC DLL runtime

## Situation

The references of a project are linked with the MSVC DLL runtime import libraries: `ucrt.lib` for any reference,
`msvcprt.lib` and `vcruntime.lib` for C++ references with an MSVC toolset (RT1). The Clang sessions were compiled
with the plain driver for `x86_64-pc-windows-msvc` and no runtime selection, so neither `_MT` nor `_DLL` was
defined and the MSVC and UCRT headers declared their libraries for the static runtime. Code a C++ session emits that
uses data the standard library keeps in its DLL (for example the `std::locale::id` objects of the facets used by
streams) referenced the static runtime's definitions, which the import libraries do not provide, and the link
failed with undefined symbols.

Selecting the DLL runtime for C++ sessions only is not consistent: the UCRT headers then declare their functions
`dllimport` in C++ sessions and without it in C sessions, and a function both see (`fminf`) has two conflicting
declarations for one Clang USR.

## Rule

Every C and C++ session for an MSVC target (`*-windows-msvc`) is compiled with `-fms-runtime-lib=dll`, as clang-cl
`/MD`: `_MT` and `_DLL` are defined, the runtime headers import their functions and data from the runtime DLLs, and
C and C++ sessions see the same declarations.

- The rule is defined once (`cppSessionUsesMsvcDllRuntime`, `CppSessionOptions.h`) and used by the Clang
  invocation (`ClangInvocationBuilder.cpp`) and by the session configuration identity
  (`CppSessionConfigurationIdentity.cpp`), so both always agree and no cached session or artifact produced without
  the selection is reused.
- Other targets are unchanged.
- A reference's own `<Define>`/`<Undefine>` options are placed after the selection in the invocation, so an explicit
  macro of the reference still applies.

## Not covered

References built against the static runtime (`/MT`) are not given `libcmt.lib`/`libcpmt.lib`; RT1's limits apply.
