# NativeSharp Linux port: decisions log

Newest first. Each entry: date, context, options, choice, reason, how to revert.

## 2026-11-28 — linux-x64 static libraries without the runtime

- Context: the Win64 static library contains the runtime object unless a separate runtime library is configured;
  the Linux executable builder always links the runtime module.
- Options: put the runtime support object in every library archive; keep it only in the executable.
- Choice: only in the executable. A program that links several libraries then has one runtime, and the library
  archives only hold program code.
- Revert: add the support module of `LinuxRuntimeBuilder::buildSupport` to the archive in `LinuxLibraryBuilder`.

## 2026-11-28 — GNU archives written by LLVM; file names unchanged for now

- Context: the static library needs a symbol table that lld reads.
- Choice: `llvm::writeArchive` (GNU format, deterministic). The archive keeps the name given with `-o`
  (`NativeSharpCore.lib` in the current projects and `NSC_CORE_LIBRARY_ROOT`); the linux-x64 package layout and
  names are decided with the libraries build driver (Next 3).
- Revert: change `ElfArchiveWriter`.

## 2026-11-28 — static link inputs of linux-x64 executables

- Context: a static executable needs C startup files, a constructor/destructor frame (crtbegin/crtend), the
  compiler helper library and an unwinder (the runtime calls `_Unwind_RaiseException` and
  `_Unwind_Backtrace`).
- Options: GCC (`crtbeginT.o`, `crtend.o`, `libgcc.a`, `libgcc_eh.a`) or LLVM (`clang_rt.crtbegin.o`,
  `clang_rt.crtend.o`, `libclang_rt.builtins.a`, `libunwind.a` of `/opt/clang-llvm`).
- Choice: the LLVM pieces with glibc (`crt1.o`, `crti.o`, `crtn.o`, `libc.a`, `libm.a`). They come with the LLVM
  that nsc links, so the link does not depend on the GCC version installed. `libunwind.a` declares dependent
  libraries (`dl`, `pthread`); `-L<C library directory>` resolves them to the glibc stubs.
- Revert: point `NSC_LINUX_COMPILER_RT_DIRECTORY` and `NSC_LINUX_UNWIND_DIRECTORY` elsewhere, or change
  `LinuxStaticToolchain`.

## 2026-11-28 — lld inside the nsc process

- Context: the Windows builder links in process; `/opt/clang-llvm/bin/ld.lld` does not start on this system
  (missing `libicu*.so.70`).
- Options: run an external linker; link `liblldELF.a` and call `lld::lldMain`.
- Choice: in process, like Windows. lld keeps global state, so links are serialized with a mutex and a link
  after lld reports that it cannot run again is refused.
- Revert: replace `ElfExecutableLinker` with a process runner.

## 2026-11-28 — `.init_array` for static constructors on ELF

- Context: `LLVMCreateTargetMachine` leaves `TargetOptions::UseInitArray` false, so `llvm.global_ctors` went to
  `.ctors`, which the startup code of glibc does not run.
- Options: avoid constructors in the runtime; set the option through the C++ API.
- Choice: set the option for ELF targets (`ElfTargetMachineOptions`), as Clang does; any static constructor of
  generated code needs it, not only the runtime.
- Revert: remove the call in `LlvmTargetMachine::createWindows` and the source in `cmake/TargetLinuxX64.cmake`.

## 2026-11-28 — linux-x64 runtime written in C and embedded as LLVM IR

- Context: the Win64 runtime is ~7900 lines of LLVM C API calls. The Linux runtime must expose the same
  contract over the C library.
- Options: (a) a second C API IR builder; (b) C sources compiled to IR when nsc is built and embedded in nsc;
  (c) a prebuilt static library shipped next to nsc.
- Choice: (b). The C is readable and testable on its own, the contract check still runs on the module nsc
  hands out, nsc stays self-contained (no library to install), and the module goes through the same
  driver paths as the Win64 runtime module. The runtime is optimized once (`-O2`) whatever the program level.
- Revert: replace the embedded IR with a builder; the class interface does not change.

## 2026-11-28 — contract parser accepts nested parentheses

- Context: optimized IR has parameter attributes such as `initializes((0, 4))`; `canonicalFunctionType`
  stopped at the first `)` and split at every comma.
- Choice: match the closing parenthesis and split at top-level commas (`src/Runtime/RuntimeAbiContract.cpp`).
  For parameter lists without parentheses, which is all the Win64 builder emits, both give the same result.
- Revert: restore `find(')')` and `find(',')`.

## 2026-11-28 — Linux runtime behaviour choices

- Command line: captured from the arguments glibc passes to `.init_array` functions, the counterpart of
  `GetCommandLineW`; the count includes the program name.
- Console: line terminator `\n`. SIGPIPE is ignored so a write to a closed pipe fails like `WriteFile`;
  child processes get the default disposition back.
- Termination: a trap and `Environment.Exit` flush C streams and call `_exit`, like `ExitProcess`; a return
  from `main` runs the normal C exit.
- Monitors: a futex word at the start of each zero-initialised pointer-sized field (lock 0/1/2, condition
  sequence number); `Wait` returns false on timeout.
- Mutex, semaphore, event: one state object with the kernel-object semantics (recursive owned mutex, ignored
  foreign release, semaphore maximum, manual and auto-reset events); named objects live in POSIX shared
  memory `/nativesharp-sync.<name>` with process-shared robust primitives, one namespace for the three
  kinds, first creator decides the state, removed with the last handle. Abandoned mutexes are not reported.
- Directory listings are sorted (ASCII case-insensitive, then byte order) so they do not depend on file
  system order; NTFS lists in a case-insensitive order too.
- Processes: `posix_spawn`; the command line is split with the CommandLineToArgvW rules; an empty executable
  searches PATH for the first argument; stdin is `/dev/null`; a signal gives 128 + its number.
- Priority classes map to nice values (refused increases are ignored); allocation granularity is the page
  size; `OutputDebugString` goes to stderr only while a tracer is attached.
- Revert: each choice is local to one function of `src/Runtime/Linux/`.

## 2026-11-28 — provisional exception pieces of the Linux runtime

- Context: landing-pad lowering does not exist yet, but the contract requires the exception symbols.
- Choice: thread-local current exception; `__nativesharp_throw` publishes it and calls `_Unwind_RaiseException`
  with exception class `NSHPNSEX` carrying the object; with no handler it writes "Unhandled NativeSharp
  exception." and aborts; `__nativesharp_eh_filter` and `__nativesharp_panic_eh_filter` return 0; `eh_init`
  returns 1. To be confirmed or changed with the EH work (Next 4).

## 2026-11-28 — libstdc++ instead of libc++ for the host

- Context: the LLVM/Clang static archives in `/opt/clang-llvm` reference `std::__cxx11` (libstdc++) symbols and
  were built with `LLVM_ENABLE_RTTI OFF`.
- Options: libc++ (link fails), libstdc++.
- Choice: libstdc++ from GCC 15, linked statically.
- Revert: only possible with an LLVM build against libc++.

## 2026-11-28 — `ld.bfd` to link `nsc`

- Context: `/opt/clang-llvm/bin/ld.lld` needs `libicu*.so.70`, which Ubuntu 26.04 does not ship.
- Options: system `ld.lld-21`, `ld.bfd`, repairing `/opt/clang-llvm`.
- Choice: `ld.bfd` (system packages and `/opt/clang-llvm` stay untouched).
- Revert: change `-fuse-ld` in the configure command.

## 2026-11-28 — per-file `-fno-rtti` for Clang interop sources

- Context: `ClangCancellationFileSystem.cpp`, `ClangDiagnosticConsumer.cpp` and `ClangSessionAction.cpp` derive
  from LLVM/Clang classes whose type information does not exist in RTTI-less archives; `ClangSession.cpp` uses
  `dynamic_cast` and keeps RTTI.
- Choice: `set_source_files_properties(... COMPILE_OPTIONS -fno-rtti)` only when `NOT MSVC AND NOT
  LLVM_ENABLE_RTTI`.
- Revert: remove the block in `CMakeLists.txt`.

## 2026-11-28 — default target selected at build time

- Context: the compiler had no target parameter; 40 call sites created Windows x64 directly.
- Choice: `NSC_DEFAULT_TARGET` (win64 | linux-x64, default by host) and `DefaultX64()` factories. A command-line
  `--target` is deferred until cross-compilation is reconsidered (charter section 3).
- Revert: configure with `-DNSC_DEFAULT_TARGET=win64`.
