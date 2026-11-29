# NativeSharp Linux, branch linux-clean: progress

Marks: [V] verified with the command shown, [I] inferred, [NV] not verified.

## Setup (2026-11-29)

- [V] Branch `linux-clean` in `/root/nsc-devel` from `cb67d3bf8`, and in `/root/nativesharp-libraries` from
  `9e3a9b2`.
- [V] `/root/nsc-build-linux-base-win64/build/bin/nsc`: `cb67d3bf8` unchanged, win64 (decision D2).
- [V] Reference objects: `tools-clean/coffref.sh` gives 80 COFF objects (20 tutorials x O0-O3); tutorials 15,
  16 and 23 fail with language errors, as on the reference branch. Two runs are identical byte by byte.
- [V] `tools-clean/`: copies of the scripts, with `/root/nsc-build-linux-clean`, `/tmp/nscclean` and
  `/root/nsc-linux-work/clean-*`; new `coffref.sh`, `coffcmp.sh` and `corewin.sh`.
- Build trees: `/root/nsc-build-linux-clean-win64` (win64), `/root/nsc-build-linux-clean` (linux-x64, once the
  Linux box exists).

## Architecture

- [V] Step 1 (2026-11-29): default target through the box. `TargetInfo::DefaultX64`,
  `TargetDataLayout::DefaultX64` declared in common code, defined by
  `src/Platform/Windows/Target/DefaultTarget.cpp`;
  `LlvmTargetMachine::createDefaultX64` in common code. Common callers (parser, frontend, HIR/MIR, LLVM
  lowering, driver, language service) use `DefaultX64`; the Windows builders and runtime keep `WindowsX64`.
  CMake: `NSC_DEFAULT_TARGET` (only `win64` for now) selects `NSC_PLATFORM_BOX`, no compile definition.
  Evidence: `ninja nsc` in `/root/nsc-build-linux-clean-win64` with no warning on the changed lines;
  `tools-clean/coffcmp.sh`: 80/80 tutorial COFF objects identical to the base, same exit codes; win64
  NativeSharp.Core O0-O3: every object member identical, only the long-name member (`//`, temporary paths
  derived from the compiler identity) differs.
- [V] Step 2 (2026-11-29): object verifier. `include/nativesharp/LLVM/TargetObjectVerifier.h` (common), Windows
  implementation over `CoffObjectVerifier` in `src/Platform/Windows/LLVM/`, where `CoffObjectVerifier.cpp` moved.
  The driver and the object generator use it; texts are unchanged ("COFF object emission: ok", "machine: AMD64
  (0x8664)", "Stage 44 emitted invalid COFF object"). `cmake/PlatformWindows.cmake` lists the box sources;
  `src/Platform/*` joined the code generation identity. Evidence: `coffcmp.sh`: 80/80 objects identical, driver
  output of the 92 emissions identical except the build hash; Core O0-O3 objects identical;
  `--emit-project-oop-obj` of NativeSharp.Core O0: same object and same output.
- [V] Step 3a (2026-11-29): archive verifier. `include/nativesharp/Linker/TargetArchiveVerifier.h` (common),
  Windows implementation over `CoffArchiveVerifier` (moved to `src/Platform/Windows/Linker/`). Used by library
  reference validation, `--verify-library-artifacts` and the ThinLTO archive reuse check. Evidence: `coffcmp.sh`
  as in step 2; `--verify-library-artifacts` of Core O0 with a valid and an invalid archive: same output as the
  base.
- [V] Step 3b (2026-11-29): product generation. The executable, static library and DLL generation of the driver
  (`printExecutableGenerationResult`, `prepareExecutableBuilder`, `publishExecutableArtifact`, receiver contracts,
  `publishStaticLibraryArtifact`, the DLL builder and the three `Driver::runProjectOop*Generation`) moved
  verbatim to `src/Platform/Windows/Driver/WindowsProductGeneration.cpp`; the common steps they call are declared
  in `src/Driver/Internal/ProductGeneration.h` (only `static` and default arguments changed). Evidence: script
  check that the moved blocks equal the base lines; `coffcmp.sh` as before; Core O0 and O3 build output equal
  to the base; `--emit-exe` fails the same way as the base (missing import libraries, decision D5).
  [NV] PE executables and DLLs (cannot be linked on this host).
- [V] Step 3c (2026-11-29): code generation steps. `src/LLVM/Internal/TargetCodeGeneration.h` (common); the
  Windows box (`src/Platform/Windows/LLVM/TargetCodeGeneration.cpp`) keeps `legalizeWinEhCatchSwitchPhiUses` and
  the CodeView procedure ranges, which moved with `CoffObjectFile` to `src/Platform/Windows/LLVM/Internal/`.
  Evidence: `coffcmp.sh` as before; NativeSharp.Core with `-g` (CodeView) at O0 and O2: same project object and
  same archive members as the base.

## Linux box

- [V] Step 4 (2026-11-29): Linux box. `NSC_DEFAULT_TARGET=linux-x64` builds `src/Platform/Linux/`: target
  (`LinuxX64` added to the common target descriptions; `DefaultTarget.cpp`), `TargetObjectVerifier` over
  `ElfObjectVerifier`, `TargetArchiveVerifier` over `ElfArchiveVerifier`, `TargetCodeGeneration` (ELF machine
  options, `ElfExceptionLowering` for landing pads and panics), runtime (`Runtime/C/*.c` to LLVM IR embedded by
  `cmake/PlatformLinuxTargets.cmake`, `LinuxRuntimeBuilder`), `nsc_linux_backend` (LLD ELF, static toolchain,
  executable and library builders) and `Driver/LinuxProductGeneration.cpp` (static ELF executables, GNU archives;
  DLLs rejected). Common change: `RuntimeAbiContract` reads nested parentheses of optimized IR (same result for
  IR without them). Code taken from `nativesharp-linux`, rewritten into the box without `#if`.
  Evidence (`/root/nsc-build-linux-clean`, `tools-clean/g10.sh`): `nsc` statically linked; runtime probe 91/91
  at O0-O3; NativeSharp.Core O0-O3 and stdlib O0 (5 packages) build; tutorial matrix identical to
  `tools-clean/c.txt` (80 runs; 15, 16, 23 fail with language errors). Win64 after the change: `coffcmp.sh`
  80/80 objects and driver output identical, Core objects identical.
- [V] Step 5 (2026-11-29): host services, ThinLTO and per-platform project items.
  - `Basic/HostSystem.h` (`hostProcessId`, `hostProjectPath`), `src/Basic/Host/Windows|Posix`, chosen by CMake
    with `WIN32` (decision D6). Temporary names of artifact transactions and of the ThinLTO cache carry the
    process id on Linux hosts; project paths written with '\\' work on Linux hosts.
  - `LLVM/Internal/ThinLtoTargetFormat.h` (box): cached backend objects, sidecar native objects and LTO options
    (`.init_array` on Linux); `Linker/TargetArchiveWriter.h` (box): archives of consumed ThinLTO libraries
    (Windows: `LldLinker`; Linux: `ElfArchiveWriter`).
  - `<Compile ... Platform="win64|linux-x64">` in `.nsproj`: the item counts only when it names the default
    target of the compiler; other values are an error; projects without the attribute are unchanged.
  Evidence: `g10.sh` as in step 4 (probe 91/91 O0-O3, Core O0-O3, stdlib O0, tutorials identical to `c.txt`).
  ThinLTO (`tools-clean/cc1lto.sh O2`): the 5 stdlib packages build with `-O2 -flto=thin`, pass
  `--verify-library-artifacts` and carry a sidecar; cc1 fixtures with `-flto=thin` 68/70 (`c31` calls kernel32,
  `c26` needs the `Path` fix of the libraries; same as `nativesharp-linux` before that fix); fresh ThinLTO
  archives are GNU archives of ELF objects. Platform items: a project with `Platform/Linux/Which.ns` and
  `Platform/Windows/Which.ns` returns 64 on linux-x64 and compiles with one `Which` on win64; `Platform="mac"`
  is rejected. Win64: `coffcmp.sh` 80/80 objects and driver output identical, Core objects identical.

## Separation check

- [V] `tools/check_platform_separation.py` (2026-11-29): every `#if`/`#ifdef`/`#ifndef`/`#elif` on a platform
  symbol in common sources (outside `src/Platform`, `include/nativesharp/Platform`, `src/Basic/Host`) must exist
  with the same text in `cb67d3bf8`; common sources must not include box headers. `linux-clean`: 2026 common
  files, 0 problems. Applied to four files of `nativesharp-linux` it reports their new
  `NSC_DEFAULT_TARGET_LINUX_X64` conditions.

## Next

1. Libraries (`/root/nativesharp-libraries`, `linux-clean`): per-platform files with `Platform` items; Linux
   files for Memory, Jobs, Logging and the `Path` fix; then System, Diagnostics, ConsoleUtils, Math, Net,
   Transfer; `tools-clean/libs.sh` and `regr.py` (at least 120 cases with exit 0, as `nativesharp-linux`).
2. Architecture, rest of the Windows box (section 6 of the architecture document): runtime library and import
   libraries, PE/PDB checks of library artifacts, DLL names of import libraries, `LldLinker` users, runtime
   symbol names, POST_BUILD step; then stop compiling the COFF readers in the Linux build.
3. G6: System V classification of records by value.
4. G7: script that finds platform `#if` in common code; Windows box identical to the base; architecture document.

## Blocked

(none)
