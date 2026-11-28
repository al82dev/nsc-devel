# NativeSharp Linux port: progress log

Newest entry first. Each entry: date, session summary, evidence (verified / inference / not verified), and the
updated "Next" list. The "Next" list below is the single queue of work.

## Next

1. Exception handling strategy seam and `landingpad` lowering (audit 6.6), with a personality routine in the
   Linux runtime (a name outside the `__nativesharp_` prefix). Revisit the provisional runtime pieces recorded
   in the decisions log: `__nativesharp_throw` raises a foreign Itanium exception, the SEH filters decline
   everything, an unhandled exception aborts. Panics: the lowering declares `RaiseException` directly
   (`OopLlvmRuntimeDeclarations.cpp:669`); the Linux lowering needs its own panic path (exit code 142 on
   Win64).
2. Remaining runtime pieces of the Win64 builder not yet on Linux: sanitizer entry/heap adapters and the
   dynamic library anchor. Then G4 through NativeSharp programs (the runtime functions themselves pass the
   probe, see the 2026-11-28 runtime entry).
3. Library tooling still COFF-only on `linux-x64`: the library artifact verification command
   (`DriverLibraryCommands.cpp`), ThinLTO library archives (`ThinLtoLibraryLinking.cpp` `usableArchive`, and
   `UseInitArray` in the target options of `ThinLtoBackend.cpp`), and the libraries build driver
   (`nativesharp_libraries.py` in `/root/nativesharp-libraries`, branch `linux`, which knows only the
   `windows-x64` platform and `.lib` names). Decide the linux-x64 package layout and file names.
4. The other packages of `/root/nativesharp-libraries` on Linux; tutorials 12 and 19 after item 1; G5.
5. System V interop; G6.
6. Merge-readiness review; G7.

## 2026-11-28 — linux-x64 static libraries, NativeSharp.Core and first NativeSharp executables (G3)

What was done:

- `LinuxLibraryBuilder` (`include/nativesharp/Linker/LinuxLibraryBuilder.h`): `--emit-project-oop-lib` writes a
  GNU archive with a symbol table from the ELF program objects (`src/Linker/Internal/ElfArchiveWriter.cpp`, LLVM's
  archive writer, deterministic, member names without the temporary directory). The runtime is not put in the
  archive: the executable adds it once.
- `ElfArchiveVerifier` / `ElfArchiveInfo`: GNU archive with a symbol table (`/` or `/SYM64/`) whose object members
  are x86-64 ELF relocatable objects; returns the member count and the symbol names.
- Driver, guarded by `NSC_DEFAULT_TARGET_LINUX_X64` (Windows lines unchanged in the `#else` branches):
  - `DriverArtifactGeneration.cpp`: static library build through `LinuxLibraryBuilder` and its result lines
    (`format: GNU archive`, `machine-members: x86-64 ELF`); executables through `LinuxExecutableBuilder` with the
    validated precompiled libraries (`publishLinuxExecutableArtifact`), which replaces the PE-specific
    publication (C/C++ runtimes, PDB, incremental link).
  - `LibraryReferenceValidation.cpp`: precompiled library references are checked with `ElfArchiveVerifier` (alias
    `PrecompiledArchiveVerifier`); the C/C++ import-library checks stay COFF.
  - `CMakeLists.txt`: `nsc_driver` links `nsc_linux_backend` when that target exists.
- `/root/nativesharp-libraries` (branch `linux`) was read only; nothing there was changed. Its outputs went to
  `/root/nsc-linux-work`.

Evidence:

- [V] `ninja nsc`: no new warnings.
- [V] NativeSharp.Core (`stdlib/NativeSharp.Core/NativeSharp.Core.nsproj`) builds with
  `--emit-project-oop-lib` at O0, O1, O2 and O3 (`/root/nsc-linux-work/core-O<n>`): `.lib` (GNU archive, members
  `program-<n>.obj`), `.nsmeta`, `.h`, `.nsproducts`. The archive's undefined symbols outside itself are runtime
  functions (`__nativesharp_*`) plus `memcpy` and `memset`.
- [V] With `--library-reference-root`, the five stdlib packages build at O0 (`/root/nsc-linux-work/stdlib-O0`):
  Core, Core.Collections.Generic, Core.Threading, Core.IO, Core.Diagnostics.
- [V] G3: `nsc --emit-exe examples/tutorial_<nn>/Main.ns -O<n>` with `NSC_CORE_LIBRARY_ROOT` at the Core of the
  same level gives static ELF executables (`ET_EXEC`, no interpreter). Results in
  `/root/nsc-linux-work/tutorials`:

  | Tutorials | O0-O3 |
  | --- | --- |
  | 01-11, 13, 14, 17, 18, 20, 21, 22 (18) | build and run; exit code and output identical at the four levels |
  | 12, 19 | build; abort (exit 134) with "Unhandled NativeSharp exception." at the first `try`/`throw`: no landing pads on Linux yet (Next 1) |
  | 15, 16, 23 | same 3 language errors as the `--check` baseline |

  Example: tutorial 01 prints "Hola, mundo desde NativeSharp" / "Longitud del saludo: 29" and exits with 29.
- [NV] Outputs compared with the Windows build of the same tutorials.
- [NV] Windows build of the shared-file changes.

## 2026-11-28 — linux-x64 executable builder with in-process lld

What was done:

- `LinuxStaticToolchain` (`include/nativesharp/Linker/LinuxStaticToolchain.h`): finds the static link inputs
  and builds the lld argument list: `-m elf_x86_64 -static --eh-frame-hdr -z noexecstack`, `crt1.o`,
  `crti.o`, `clang_rt.crtbegin.o`, the objects and libraries, then `libc.a`, `libm.a`,
  `libclang_rt.builtins.a` and `libunwind.a` inside `--start-group`/`--end-group`, then `clang_rt.crtend.o`
  and `crtn.o`. The three directories (C library, compiler runtime, unwinder) are detected at configure time
  with the C compiler (`-print-file-name`, `-print-libgcc-file-name`) and can be overridden with
  `NSC_LINUX_LIBC_DIRECTORY`, `NSC_LINUX_COMPILER_RT_DIRECTORY` and `NSC_LINUX_UNWIND_DIRECTORY`.
- `ElfExecutableLinker`: runs the ELF driver of lld inside the process (`lld::lldMain`), captures its output,
  serializes links with a mutex and refuses further links when lld reports that it cannot run again.
- `ElfExecutableVerifier` and `ElfExecutableInfo`: the output must be an ELF64 little-endian `ET_EXEC` for
  x86-64 with no `PT_INTERP` and no `PT_DYNAMIC` (a static executable).
- `LinuxExecutableBuilder`: emits the runtime module of `LinuxRuntimeBuilder` (support functions and entry for
  the given entry symbol) as an ELF object in a temporary directory (`ScopedTemporaryDirectory`,
  `NSC_KEEP_LINK_TEMPS` keeps it), links it with the program objects and verifies the result.
- New target `nsc_linux_backend` (`cmake/TargetLinuxX64Link.cmake`, included from
  `cmake/TargetLinuxX64.cmake`) with lld from `/opt/clang-llvm` (`find_package(LLD CONFIG)`), and the tool
  `nsc_linux_link_probe` (`tests/linux-runtime/LinuxLinkProbe.cpp`, not built by default) that links objects
  through `LinuxExecutableBuilder`.
- Fix found by the first link: LLVM placed static constructors (`llvm.global_ctors`) in `.ctors`, which the
  C library never runs, so the runtime never saved the command line nor ignored SIGPIPE (the probe ended with
  exit code 253 and no output). `LlvmTargetMachine` now sets `UseInitArray` for ELF targets through the new
  `src/LLVM/Internal/ElfTargetMachineOptions.cpp` (C++ API, no RTTI), compiled and called only when
  `NSC_DEFAULT_TARGET_LINUX_X64` is defined. Shared file changed: `src/LLVM/LlvmTargetMachine.cpp` (guarded
  include and call; Windows lines unchanged).

Evidence:

- [V] `ninja nsc nsc_linux_link_probe` succeeds; no new warnings in the new files (the 102 warnings of the
  build are the existing ones of `ClassReceiverContractManifest.h`, `Path.cpp`, `CppMemberThunk.h` and
  `DynamicLibrary.cpp`).
- [V] Configure reports C library `/usr/lib/x86_64-linux-gnu`, compiler runtime
  `/opt/clang-llvm/lib/clang/23/lib/x86_64-unknown-linux-gnu`, unwinder
  `/opt/clang-llvm/lib/x86_64-unknown-linux-gnu`.
- [V] `LinuxRuntimeProbe.c` compiled with Clang at O0-O3 and linked by `nsc_linux_link_probe --entry Main
  --main-arguments -O<n>` (runtime emitted by nsc at the same level, lld in process): static ELF executables
  (`ET_EXEC`, 10 program headers, 31 sections, no `.ctors`), 91/91 checks pass at O0, O1, O2 and O3.
- [NV] ThinLTO: `ThinLtoBackend.cpp` builds its own target options (`llvm::lto::Config`) and does not set
  `UseInitArray` yet; it matters once ThinLTO runs for `linux-x64`.
- [NV] A NativeSharp program end to end (needs NativeSharp.Core for Linux, Next 2) and the driver selection
  (Next 1).
- [NV] Windows build of the shared-file change.

## 2026-11-28 — linux-x64 runtime (`LinuxRuntimeBuilder`)

What was done:

- New `LinuxRuntimeBuilder` (`include/nativesharp/Runtime/LinuxRuntimeBuilder.h`,
  `src/Runtime/LinuxRuntimeBuilder.cpp`) with the interface of `WindowsRuntimeBuilder` that the driver uses:
  `build`, `build(mainSymbol)`, `buildSupport`, `buildEntry`, `setMainArguments`. Every module is verified by
  LLVM and against the runtime ABI contract (`Executable`, `SupportLibrary`, `EntryPoint`).
- The support functions are C sources in `src/Runtime/Linux/` (foundation and console, environment and
  clock and system information, filesystem, process, threading and atomics and monitors, synchronization
  objects, exception state). `cmake/TargetLinuxX64.cmake` compiles them to bitcode with the configured Clang
  (`-O2 -fno-pic`), links them with `llvm-link` and embeds the LLVM assembly in nsc
  (`cmake/EmbedLinuxRuntimeIr.cmake`). `LinuxRuntimeContract.h` is the C view of the contract.
- The entry module defines `main` (called by the C library startup) and `__nativesharp_start`; both run the
  NativeSharp entry method through `__nsrt_entry_main`, which builds the argument array exactly like the
  Win64 entry.
- `nsc --dump-runtime-llvm` uses `LinuxRuntimeBuilder` when the default target is `linux-x64`.
- Shared files (Linux branch added, Windows lines unchanged): `CMakeLists.txt` (include of
  `cmake/TargetLinuxX64.cmake` when `NSC_DEFAULT_TARGET` is `linux-x64`), `src/Driver/Driver.cpp`
  (`#if defined(NSC_DEFAULT_TARGET_LINUX_X64)` around the include and the builder of `dumpRuntimeLlvm`),
  `src/Runtime/RuntimeAbiContract.cpp` (the contract parser matches nested parentheses in parameter lists;
  see the decisions log and audit section 12).
- New probe `tests/linux-runtime/LinuxRuntimeProbe.c` with `run_linux_runtime_probe.py`: dumps the runtime
  with nsc, compiles it at O0-O3, links it statically with the probe (which defines `Main`) and runs it.

Evidence:

- [V] `ninja nsc` succeeds; `file bin/nsc`: ELF 64-bit, statically linked (G1 still holds).
- [V] The build-time step "Windows runtime library written" still succeeds after the contract parser change,
  so the Win64 runtime IR still verifies against the contract on this build.
- [V] `nsc --dump-runtime-llvm` returns a module that passes LLVM verification and the `Executable` contract
  check (4538 lines; `@__nativesharp_exception_tls_index = global i32 -1`, `@main`, `@__nativesharp_start`).
- [V] Probe through the dumped runtime: O0 91/91, O1 91/91, O2 91/91, O3 91/91 checks pass (console write,
  readline with CR and end of input, environment variables, clock, files and directories with ordered
  listings, full paths, copy and move, child process with exit code, output capture and command-line
  splitting, process and system information, stack frame count, threads, interlocked operations, monitor
  wait/pulse with timeout, recursive mutex, semaphore limits, manual and auto-reset events, named objects
  shared by name and refused across kinds, command-line arguments, the entry with arguments).
- [V] `nsc --check` on the 23 `examples/tutorial_*` with
  `NSC_CORE_LIBRARY_ROOT=/mnt/c/native-sharp/packages/NativeSharp.Core/3.0.0-dev/windows-x64/O0`: 20 pass, the
  same 3 language errors as before.
- [V] `nsc --emit-obj examples/tutorial_01_hello_mundo/Main.ns -O0|-O1|-O2|-O3` gives ELF x86-64 relocatable
  objects.
- [NV] `buildSupport` and `buildEntry` on their own (no driver path calls them on Linux yet); they parse the
  same text as `build` minus or plus the declarations.
- [NV] Exceptions: the runtime raises them, but no landing pad lowering exists yet (Next 4).
- [NV] Windows build of the shared-file changes.

## 2026-11-28 — baseline before unattended work

- [V] Branch `nativesharp-linux` contains `interop-sdk-tandas` up to `e4f7ff45d` (merge `66eab8f1f`).
- [V] Portability fixes (13 files), `<cstring>` includes (2 files), per-file `-fno-rtti` for three Clang
  interop sources (non-MSVC only), NSLink gating, `NSC_DEFAULT_TARGET`, Linux target layer, ELF object
  verification: see section 12 of `NATIVESHARP-LINUX-WINDOWS-SEPARATION-AUDIT.md`.
- [V] `bin/nsc` statically linked; `nsc --print-target` = linux / ELF / System V AMD64 ABI /
  x86_64-unknown-linux-gnu; `--emit-obj` gives ELF x86-64 relocatable objects at O0-O3.
- [V] `nsc --check`: 20 of 23 tutorials pass (3 language errors present before the port).
- [NV] Windows build of these shared-file changes.
