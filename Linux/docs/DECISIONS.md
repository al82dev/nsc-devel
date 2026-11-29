# Linux compiler: decisions

## L1 (2026-11-29) Two separate compilers

`Win64/` and `Linux/` are separate trees of the same language. The Linux compiler starts as a copy of the
Windows sources and is adapted in place; no file outside `Linux/` changes for Linux, apart from the root
`CMakeLists.txt` that selects the tree of the host.

## L3 (2026-11-29) No Windows test suite in the Linux build

The tests of `Win64/` are not copied into `Linux/`, so `Linux/CMakeLists.txt` no longer registers them. The Linux
compiler is validated with the runtime probe (`Linux/tests/linux-runtime`) and the scripts in
`/root/nsc-linux-work/tools-compiler`, which read the examples and fixtures of `Win64/` without changing them.

## L4 (2026-11-29) Link identity of Linux products

The bundle identity names LLD inside nsc (covered by the compiler identity) and, for executables, the files of
LinuxStaticToolchain. ThinLTO keeps every definition (`preservedSymbols` returns none) because the Linux runtime is
built with the program after ThinLTO; that was already the effective behavior, since the Windows runtime library
path it read does not exist on Linux.

## L5 (2026-11-29) LLD until NSLink and NSAsm exist for Linux

nsc does not use NSLink or NSAsm; they are NativeSharp tools for later. Until they are built for Linux, LLD is the
linker: `ld.lld` links nsc (`-fuse-ld=lld`) and the LLD inside nsc links its products. `lld-link` is the Windows (PE/
COFF) mode of LLD and is not used on Linux. The NSLink and NSAsm settings and the `nslink` discovery stay so the
Linux versions can be plugged in.

## L2 (2026-11-29) Libraries source root

`NSC_LIBRARIES_SOURCE_ROOT` defaults to `../../nativesharp-libraries` from `Linux/`, the checkout next to the
repository.

## L6 (2026-11-29) Static ld.lld built from the toolchain libraries

The `ld.lld` of `/opt/clang-llvm` is a shared executable that needs ICU 70, missing on the host. `Linux/tools/lld`
builds a static ELF-only `ld.lld` from the LLD 23 archives of the toolchain; it links nsc. The distribution
`ld.lld` (LLD 21) is used only for the first link of that tool, which is then relinked by itself until the
result is identical. The tool always runs the ELF driver, whatever its file name.
Provisional: `NSC_NSLINK_EXECUTABLE` is left empty in the reproducible build (earlier builds pointed it at the
toolchain `lld-link`, the PE/COFF driver, which Linux does not use).

## L7 (2026-11-29) Libraries for Linux: copies under `nativesharp-libraries/Linux`

Same model as the compiler: the files of the libraries repository are the Windows libraries and do not change.
`Linux/` there holds a copy of the sources of each package that needs Linux code (same relative path, its own
`.nsproj`, its Linux files in place of the Windows ones) and Linux copies of the build scripts, which read the root
manifest and build a package from `Linux/` when its project exists there. Only `src/` is copied: tests stay in the
shared tree and link the Linux build through their library references.
Provisional: the copy duplicates the shared sources of each package; a later decision may reduce it to the
platform files.

## L8 (2026-11-29, provisional) TLS and certificates are blocked on Linux

There is no TLS provider or certificate store on Linux without an external library, and writing TLS 1.2/1.3 and
X.509 validation inside the libraries is out of reach for now. The Linux `Secur32`, `Crypt32` (Net) and the
certificate functions of `TransferCrypt32` keep their members and fail (`SEC_E_UNSUPPORTED_FUNCTION`,
`CRYPT_E_NOT_FOUND`), so TLS streams and certificate checks report an error; plain TCP, UDP, DNS and HTTP work.
SHA-256 for SPKI pins comes from NativeSharp.Hashing.

## L9 (2026-11-29, provisional) No shared libraries at run time

nsc links Linux executables statically, so `LoadLibraryExW` of NativeSharp.System fails with
`ERROR_MOD_NOT_FOUND` and symbolization through a debugging library is unavailable (Diagnostics reports it).
