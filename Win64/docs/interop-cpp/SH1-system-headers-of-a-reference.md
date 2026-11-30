# SH1 — Referenced headers in system include directories are system headers

## Problem

Every compilation of a project that references Windows SDK headers printed dozens of Clang warnings from those
headers:

```
warning: .../um/d3d11_1.h:34:10: non-portable path to file '"Windows.h"' ... [-Wnonportable-include-path]
warning: .../um/ocidl.h:3401:31: 'uuid' attribute only applies to structs, unions, classes, and enums
```

The SDK directories are declared `Kind="System"` and passed as `-isystem`, where Clang keeps such warnings quiet.

## Cause

A reference with several headers is read through a generated group buffer (`__nsc_header_group.h`) that
included each header by its absolute path with quotes. A file reached that way is a user header, whatever
directory it lies in. The quoted includes of that header (`#include "windows.h"`) are found next to it and
inherit its user characteristic. So the whole SDK was compiled as user code, with its warnings shown.

## Correction

`cppLibraryReferenceInput` includes a header that lies in one of the reference's System include directories
through that directory (`#include <d3d11_1.h>`), so Clang classifies it as a system header, and every header it
reaches with it. The spelling is used only when an angled include resolves to that same file:

- it must not exist under any User directory, which Clang searches first;
- it must not exist under a System directory listed before its own.

Otherwise the absolute quoted include is kept. A single header in a System directory also goes through the
group buffer now. Headers outside System directories are included as before.

## Verified

The dev compiler was built, and two of the DirectX samples were compiled with it: 0 warnings, build succeeded.
