# CR4 / CR5 — Static libraries that need the MSVC C runtime startup

## Problem

An executable that links a static library compiled by MSVC for the DLL runtime (`/MD`) failed to link:

```
error NSL1020: unresolved external symbol: '_Init_thread_epoch'
lld-link: error: undefined symbol: __security_cookie
```

A library whose objects have C++ dynamic initializers was rejected because the startup library's path was wrong:

```
... the C runtime startup library 'C:\Program Files (x86)\Windows Kits\10\Include\lib\ucrt\x64\ucrt.lib' does not exist
```

## Cause

- **CR4.** The executable starts through the C runtime only when a linked input has entries in the C runtime
  startup sections (CR1). An MSVC object can depend on the startup library without having any: thread-safe
  function-local statics (`_Init_thread_header`, `_Init_thread_footer`, `_Init_thread_abort`,
  `_Init_thread_epoch`) and the `/GS` security cookie (`__security_cookie`, `__security_check_cookie`) are
  defined in `msvcrt.lib` / `libcmt.lib`. Such an object kept the NativeSharp entry and its link lacked those
  definitions.
- **CR5.** `appendCrtStartupLibraries` derived the Windows SDK library folder as `<include>/../../lib`. That holds
  for a flattened SDK (`include/ucrt` → `lib/ucrt/x64`), but an installed SDK keeps `Include/<version>/ucrt` next
  to `Lib/<version>/ucrt/x64`.

## Correction

- **CR4.** `findLinkedCrtInitializers` also counts a linked object that leaves one of those symbols undefined. The
  executable then starts through the C runtime: lld-link, with the startup libraries added (CR3).
- **CR5.** When the include folder's grandparent is `Include` and `Lib/<version>/ucrt` exists beside it, that is
  the SDK library folder. Otherwise the flattened layout is used as before.

The program still has to reference the libraries the static library itself imports, such as `user32.lib` or its
own dependencies.
