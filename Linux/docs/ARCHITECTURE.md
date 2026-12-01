# Linux compiler: layout

The repository holds two independent compilers of the same language:

| Tree | Host | Status |
|---|---|---|
| `Win64/` | Windows | The Windows compiler. Linux work never changes it. |
| `Linux/` | Linux | The Linux compiler. Windows work never changes it. |

Neither tree reads files of the other one. The root `CMakeLists.txt` only selects the tree of the host
(`Win64/` when `WIN32`, `Linux/` otherwise); each tree can also be configured directly with `-S Win64` or
`-S Linux`.

## Origin of `Linux/`

1. Exact copy of the build inputs of `Win64/` at `9ccc3d35c` (`CMakeLists.txt`, `cmake`, `include`, `src`,
   `third_party`, `lib`, `sdk`, `selfhost`, `tools`).
2. The Linux work of the `linux-clean` branch applied on top of that copy (diff `cb67d3bf8..linux-clean`):
   platform box selected by `NSC_DEFAULT_TARGET` (`linux-x64` here), ELF objects, GNU archives, LLD inside nsc,
   C runtime embedded as IR, exception lowering to landing pads, panics, ThinLTO with GNU archives, host services
   (`HostSystem`), per-platform `Compile` items in `.nsproj` files.

The front end (lexer, parser, semantics, HIR/MIR, lowering) is the same language as in `Win64/`, but it is a copy:
any Linux change goes into `Linux/` only. Sharing a common tree between both compilers is a later decision.

## Build

`Linux/tools/build-linux.sh` builds everything from the toolchain in `/opt/clang-llvm` (Clang, LLVM and LLD 23.1.0):

1. `Linux/tools/lld`: a static `ld.lld` (ELF driver only) linked from the LLD, LLVM, zlib and zstd archives, in
   `/root/nsc-build-linux-lld`. The `ld.lld` of the toolchain is a shared executable that needs ICU 70, which the
   host does not have. The first link of the tool uses a bootstrap ELF linker (`/usr/bin/ld.lld`); the tool is
   then linked by itself twice and the script requires the last two links to be identical.
2. nsc in `/root/nsc-build-linux-compiler`, compiled by the toolchain Clang and linked with
   `-static -fuse-ld=lld --ld-path=<that ld.lld>`, with static zlib and zstd.
3. Checks: both executables are statically linked without `NEEDED` entries, `ld.lld --version` reports LLD 23.1.0,
   and the `.comment` of nsc names `Linker: LLD 23.1.0` and `clang version 23.1.0`.

Settings come from the environment (`NSC_TOOLCHAIN`, `NSC_LLD_BUILD`, `NSC_BUILD`, `NSC_BOOTSTRAP_LLD`,
`NSC_ZLIB_ARCHIVE`, `NSC_ZSTD_ARCHIVE`, `NSC_NSLINK`, `NSC_CLEAN=1`); see the header of the script.

`NSC_LIBRARIES_SOURCE_ROOT` defaults to the `nativesharp-libraries` checkout next to the repository.

## Linker

LLD (`ld.lld`, ELF) links nsc and, from inside nsc, the products it generates. NSLink and NSAsm are NativeSharp
tools for later; nsc does not depend on them, and their Linux versions will plug into the existing settings
(`NSC_NSLINK_EXECUTABLE`, `NSC_NSASM_EXECUTABLE`, `NSC_LINKER`).

Products (L13). nsc generates position-independent code for every product. `src/Platform/Linux/Linker`:
- `LinuxToolchain` finds the link inputs of each mode and gives the LLD arguments. A dynamic executable is a PIE
  (`-pie`, `PT_INTERP` `/lib64/ld-linux-x86-64.so.2`, `Scrt1.o`, `crti.o`, `crtbeginS.o` ... `crtendS.o`,
  `crtn.o`, the C library of the system and its compiler support library `libgcc`/`libgcc_s`, `-z relro -z now`,
  `--build-id`). A static executable keeps the static C library, the compiler runtime and the unwinder of the
  configured Clang. Directories: `NSC_LINUX_LIBC_DIRECTORY`, `NSC_LINUX_GCC_DIRECTORY` (dynamic),
  `NSC_LINUX_COMPILER_RT_DIRECTORY`, `NSC_LINUX_UNWIND_DIRECTORY` (static), detected by CMake from the C compiler.
- `LinuxExecutableBuilder` links the program objects with the runtime module; `ElfExecutableVerifier` checks the
  result by kind (dynamic executable: `ET_DYN`, the system interpreter, `DT_NEEDED` of the C library; static
  executable: `ET_EXEC`, no interpreter, no dynamic section; shared library: `ET_DYN`, `DT_SONAME`).
- `.nsproj` `OutputType`: `Executable` (PIE, default; `Exe` is an older name), `StaticExecutable`, `SharedLibrary`
  (`.so`), `StaticLibrary` (`.a`; `Library` is an older name). `-static` and `-pie` on the command line choose the
  executable mode over the project. `nsc build` names its products `<name>`, `lib<name>.a` and `lib<name>.so`.
- Runtime (L15): one per process. `LinuxRuntimeLibrary` writes the runtime library `libnativesharp.so.1` (the runtime
  support module, exporting every runtime symbol) next to each dynamic product; a dynamic executable links only its
  entry module and that library; a static executable keeps the whole runtime inside.
- Shared libraries (`--emit-project-oop-so`, OutputType `SharedLibrary`): `LinuxSharedLibraryBuilder` links the
  program objects with the runtime library using `-shared`, `-z defs` and a version script that exports the public
  NativeSharp surface of the root project and its `export extern C` functions. For `-o lib<name>.so` and project
  `Version` M.m.p the file is `lib<name>.so.M.m.p`, the soname `lib<name>.so.M`, with the links `lib<name>.so.M` and
  `lib<name>.so`; the metadata `lib<name>.nsmeta` is written next to it, so NativeSharp projects reference the
  library as they reference a static archive (`LibraryReference Include="lib<name>.so"`).
- Dynamic executables and shared libraries carry `DT_RUNPATH` `$ORIGIN`: libraries next to them are found first.
  A C or NativeSharp shared library is linked by naming it (`--link-lib <path>/lib<name>.so`), which adds its
  `DT_NEEDED`; a NativeSharp shared library is used through its C interface (`extern C from "lib<name>.so"`).
- An import whose symbol two libraries define is bound at its first call: the runtime loads the library of its
  `extern C from` with `dlopen` and looks the symbol up with `dlsym` (`__nsrt_library_open`, `__nsrt_library_symbol`,
  `LinuxRuntimeLibraries.c`); a signature with a record by value goes through the System V pointer-call adapter.

## State of the copy

`Linux/` builds only the Linux platform box and its default target is always `linux-x64`. The Windows mechanisms
that remain, with their Linux replacements, are listed in PROGRESS.md ("Windows mechanisms in `Linux/`").

## Tests

`Linux/tests` registers the tests of the Linux compiler with CTest (`NSC_LINUX_TESTS`, on by default):

```
ctest --test-dir /root/nsc-build-linux-compiler
```

| Test | What it checks |
|---|---|
| `linux.runtime-probe[.dynamic]` | the embedded runtime at O0-O3 (`linux-runtime/`), static and as a PIE |
| `linux.stdlib.O0` | the five stdlib packages at O0 (setup of the System V probe) |
| `linux.sysv-probe` | records by value across `extern C` at O0-O3, both directions, against the C compiler |
| `linux.sysv-zmm-asm` | 512-bit SIMD across `extern C` at O0-O3, compared in the assembly with Clang (not run) |
| `linux.diagnostic.<case>` | the diagnostics of a project of `diagnostics/` against its `expected.txt` |
| `linux.shared.<scenario>` | shared libraries at O0-O3 (`shared/`): `c-library`, `from-c`, `nativesharp`, `dlopen` |
| `.static` variants | `linux.sysv-probe`, `linux.sysv-wide-probe` and `linux.examples` linked statically |
| `linux.examples` | NativeSharp.Core and the programs of `examples/` at O0-O3 against `baselines/examples.txt` |
| `linux.libraries.O0` | every library package at O0 (setup of the regression cases) |
| `linux.regression.<case>` | each case of `baselines/regression-O0.txt`; expected failures in `baselines` |
| `linux.cc1-lto.O2` | the cc1 fixtures of `cc1/` (list in `cc1/fixtures.txt`) with ThinLTO against a ThinLTO stdlib |
| `linux.program.stage51` | the program of `programs/stage51` as a PIE and statically at O0-O3 |
| `linux.shared.foreign-exception` | a C++ exception through a NativeSharp shared library (L14) |
| `linux.cheaders.<case>` | C libraries through their headers (`cheaders/`), O0-O3, PIE and static (L17) |
| `linux.nslibrary.<shared\|static>` | NativeSharp libraries used by NativeSharp (types) and C (C interface), O0-O3 |

`regression-expected-failures.txt` gives the reason of each case expected to fail on Linux (registered with
`WILL_FAIL`).

`examples/`, `cc1/` and `programs/stage51` are Linux copies of the examples and fixtures of the Windows tree (the
suite reads no file of `Win64/`). A copy differs from its original only where the original needs Windows: the cc1
fixture `c31_cadena_c` measures C strings with `strlen` of the system C library and references the Linux Core.

Paths are cache settings: `NSC_TEST_WORK_ROOT` (default `<build>/linux-tests`), `NSC_LIBRARIES_SOURCE_ROOT`,
`NSC_TEST_C_COMPILER`, `NSC_TEST_CXX_COMPILER`, `NSC_TEST_ARCHIVER`, `NSC_TEST_OBJDUMP`. A regression case runs for
at most `NSC_TEST_CASE_TIMEOUT` seconds (120), and the cases of `NSC_TEST_LONG_CASES` (lib-090, lib-394) for
`NSC_TEST_LONG_CASE_TIMEOUT` (300). The cases of
`baselines/regression-long.txt` (lib-362) belong to the CTest configuration `Long` (label `long`,
`NSC_TEST_LONG_LABEL_TIMEOUT`, 1200 s): the default run leaves them out and `ctest -C Long` runs them with the rest.
