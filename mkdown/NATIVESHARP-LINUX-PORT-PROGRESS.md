# NativeSharp Linux port: progress log

Newest entry first. Each entry: date, session summary, evidence (verified / inference / not verified), and the
updated "Next" list. The "Next" list below is the single queue of work.

## Next

1. ELF executable builder with in-process lld (`liblldELF.a`): program objects, the runtime module of
   `LinuxRuntimeBuilder` emitted as an ELF object, `crt1.o`/`crti.o`/`crtn.o`, `crtbeginT.o`/`crtend.o`,
   `libc.a`, `libm.a`, `libgcc.a` and an unwinder (`libgcc_eh.a` or `/opt/clang-llvm` `libunwind.a`; the runtime
   calls `_Unwind_RaiseException` and `_Unwind_Backtrace`), linked with `-static` semantics inside the
   process. Select it from the target in the driver (`--emit-exe`, `--emit-project-oop-exe`, `nsc build`).
   Record the decision on the unwinder and on crtbegin (GCC vs compiler-rt).
2. ELF static library builder for `linux-x64` (archive of ELF objects plus `.nsmeta`), so NativeSharp.Core and
   the stdlib packages build for Linux (`--emit-project-oop-lib`); copies of the library sources go to
   `/root/nsc-linux-work`. Point `NSC_CORE_LIBRARY_ROOT` at the result.
3. G3: first static `linux-x64` executable for a program without exceptions; record output at O0-O3.
4. Exception handling strategy seam and `landingpad` lowering (audit 6.6), with a personality routine in the
   Linux runtime (a name outside the `__nativesharp_` prefix). Revisit the provisional runtime pieces recorded
   in the decisions log: `__nativesharp_throw` raises a foreign Itanium exception, the SEH filters decline
   everything, an unhandled exception aborts. Panics: the lowering declares `RaiseException` directly
   (`OopLlvmRuntimeDeclarations.cpp:669`); the Linux lowering needs its own panic path (exit code 142 on
   Win64).
5. Remaining runtime pieces of the Win64 builder not yet on Linux: sanitizer entry/heap adapters and the
   dynamic library anchor. Then G4 through NativeSharp programs (the runtime functions themselves pass the
   probe, see the 2026-11-28 runtime entry).
6. Core and stdlib on Linux; tutorials end to end; G5.
7. System V interop; G6.
8. Merge-readiness review; G7.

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
