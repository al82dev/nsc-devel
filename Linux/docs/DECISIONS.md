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
