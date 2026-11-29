# RT2 — kernel32.lib with the MSVC runtime libraries

## Situation

The C and C++ references of a project link import libraries from the MSVC toolset of their system include
directory (RT1):

- `msvcprt.lib` and `vcruntime.lib` for a C++ reference;
- `vcruntime.lib` and `msvcrt.lib` for a static library.

Some of these libraries contain static members as well as imports. One example is the processor-feature support in
`msvcrt.lib`. These members call Windows functions such as `IsProcessorFeaturePresent` from `KERNEL32.dll`. The MSVC
linker resolves those calls through `kernel32.lib`, which is one of its default libraries.

An executable built by NativeSharp links with `/nodefaultlib`. The only import library it has for `KERNEL32.dll` is
the one generated for NativeSharp's own runtime. That library covers only the functions the runtime calls. So when
the program used code that pulled such a member, the link failed with an undefined `__imp_` symbol of `KERNEL32.dll`.

## Contract

- **When `kernel32.lib` is linked.** If any MSVC runtime library is linked for a C or C++ reference, the
  `kernel32.lib` of the Windows SDK is linked too. The SDK is the one that the referenced system include directories
  identify: the directory that contains `corecrt.h`, whose library directory is `lib/um/x64`.
- **Order.** The library comes after NativeSharp's runtime. A function that both import keeps NativeSharp's import.
- **Without an SDK.** If no system include directory identifies an SDK, nothing is added, and the link reports the
  missing symbols as before.
- **C runtime startup.** An executable started through the C runtime already links the SDK's `kernel32.lib` (CR3).
  The library is linked only once.
