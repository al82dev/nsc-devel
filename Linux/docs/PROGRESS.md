# Linux compiler: progress

Legend: [V] verified, [I] inferred, [NV] not verified.

## Done

- [V] `Linux/` created as an exact copy of the `Win64/` build inputs at `9ccc3d35c`; `Win64/` unchanged.
- Linux work of `linux-clean` applied in `Linux/` (see ARCHITECTURE.md). One conflict with Windows commits after
  `cb67d3bf8` (`src/Driver/DriverArtifactGeneration.cpp`): the Windows product generation stays in the Windows box
  of the copy, as in `linux-clean`.
- [V] Image exit handlers in the Linux runtime (`__nativesharp_at_exit`, `__nativesharp_at_exit_install`,
  `__nativesharp_process_exit_install`), required by the runtime contract of the copy.
- [V] Validation of `/root/nsc-build-linux-compiler/bin/nsc` (2026-11-29):
  - runtime probe 91/91 at O0, O1, O2 and O3;
  - Core at O0-O3 and the five stdlib projects at O0;
  - examples matrix equal to the baseline (15, 16 and 23 keep their language errors);
  - the 33 library packages at O0, no failures;
  - regression cases at O0: 119 exit 0 and lib-394 over the 120 s limit, case by case the same as `linux-clean`;
  - configuring from the root `CMakeLists.txt` selects `Linux/`.
- [V] Build (2026-11-29): `Linux/tools/build-linux.sh` builds a static `ld.lld` of LLD 23.1.0 from the toolchain
  archives (`Linux/tools/lld`, linked by itself, reproducible) and then nsc, compiled by Clang 23.1.0 and linked
  statically by that `ld.lld`. nsc: `statically linked`, no `NEEDED`, `.comment` with `Linker: LLD 23.1.0` and
  `clang version 23.1.0`. See ARCHITECTURE.md, "Build".
- [V] Validation of the nsc linked by LLD 23 (2026-11-29): probe 91/91 at O0-O3, Core O0-O3, stdlib O0, examples
  equal to the baseline, 33 library packages at O0, regression O0 119 exit 0 plus lib-394 over the 120 s limit with
  four cases in parallel (alone it exits 0 in 115.6 s, as before), ThinLTO fixtures at O2 69/70.

- [V] Windows removed from the Linux build (2026-11-29):
  - no Windows platform box (`src/Platform/Windows`, `cmake/PlatformWindows*`) and no Windows host services;
  - `Linux/CMakeLists.txt` without MSVC/WIN32 branches, NSLink, the Win32 runtime library step or the
    registration of the Windows test suite (9,717 -> 1,224 lines; 116 helper scripts removed);
  - `--print-linker` and `--dump-runtime-llvm` describe the Linux toolchain and runtime; the Windows runtime
    library and PE verification commands and the `/subsystem` option are gone;
  - bundle identity: LLD inside nsc plus the static C library, compiler runtime and unwinder files; ThinLTO
    runtime line `runtime embedded`.
- [V] Validation after the removal: probe 91/91 at O0-O3, Core O0-O3, stdlib O0, examples equal to the baseline,
  ThinLTO fixtures at O2 69/70 (c31 refers to a library path that only exists in the Windows tree), 33 library
  packages, regression O0: 120 exit 0 (lib-394 now ends within the limit), the rest case by case as before.

## Libraries for Linux (`nativesharp-libraries`, branch `linux-compiler`)

Model in DECISIONS.md (L7): the shared files are the Windows libraries; `Linux/` holds copies of the packages that
need Linux code and Linux copies of the build scripts (`python3 Linux/nativesharp_libraries.py ... build`).

- [V] `stdlib/NativeSharp.Core.IO` (Path with '/' only), Memory, Jobs, Logging (from `linux-clean`).
- [V] NativeSharp.System: Linux `Kernel32`, `NtDll` and `BCrypt` over the C library (files, processes,
  environment, events, mutexes, semaphores, named objects in `/dev/shm`, mappings, timers, volumes, processor
  information, version, random). Smoke program in `/root/nsc-linux-work/systest`: every check passes.
- [V] NativeSharp.Diagnostics: stack capture with the static unwinder, the executable as the only module.
- [V] NativeSharp.ConsoleUtils: the Win32 console over a terminal; pseudo-terminal test in
  `/root/nsc-linux-work/contest` (cursor, colors, MoveText, keys with scan codes) passes.
- [V] NativeSharp.Math: no copy needed; 86 regression cases that use it exit 0.
- [V] NativeSharp.Net: Winsock over BSD sockets (`select` over `poll`, ADDRINFOW records, Winsock error codes);
  loopback test in `/root/nsc-linux-work/nettest` passes. TLS is blocked (L8).
- [I] NativeSharp.Transfer: SHA-256 pins through NativeSharp.Hashing; certificate stores and chains blocked (L8;
  `lib-188` reads the Windows ROOT store and exits 90).
- [V] Regression O0 grew from 119 to 180 cases with exit 0 as the packages were added (System +24, Diagnostics +1,
  ConsoleUtils through ConVision +15, Net and Transfer +21); no case that passed before fails.
  Remaining failures are mostly language errors in the cases themselves and
  Windows path assumptions (`lib-144` writes `dir\file`).

- [V] Revalidation (2026-11-29, after G6, the terminal restore of ConsoleUtils and the tests): probe 91/91 at
  O0-O3, Core O0-O3, stdlib O0, examples equal to the baseline, 33 library packages, regression O0 181 exit 0 (the
  only change from the previous run is lib-394, which ended within the limit), ThinLTO fixtures at O2 69/70 (c31).
  No case that passed before fails.
- [V] ConsoleUtils restores the terminal at exit (normal end, runtime error, SIGTERM, SIGKILL, Ctrl-C): pseudo-
  terminal test `/root/nsc-linux-work/contest-exit`, no mouse reporting left on and the terminal mode restored.

## System V records by value (G6)

- [V] `extern C` imports, `export extern C` functions, `extern C delegate` callbacks and calls through C pointers
  pass records by value with the System V AMD64 ABI (DECISIONS.md L10, `src/LLVM/Lowering/OopLlvmSysVAbi.cpp`).
  Probe `Linux/tests/sysv`: no failures at O0, O1, O2 and O3, in both directions against Clang 23 (nsc calls C,
  C calls nsc exports and callbacks, nsc calls C function pointers); records of 3 to 24 bytes, SSE, INTEGER and
  mixed eightbytes, nested records, MEMORY records and register exhaustion.

## Tests (`Linux/tests`, CTest)

CTest is the reference for validation from 2026-11-29: `ctest --test-dir /root/nsc-build-linux-compiler` and
`ctest -C Long` for the long cases. The scripts of `/root/nsc-linux-work/tools-compiler` are older tools kept as
they are: `regr.py` in particular runs every case with 120 s and four at a time, so lib-394 can go over its limit
there although it passes in CTest with 300 s; its results no longer decide a regression.

- [V] `ctest --test-dir /root/nsc-build-linux-compiler`: 190 tests; exit 0, 100% passed (189 run,
  lib-362 disabled), 453 s.
- Expected failures on Linux (WILL_FAIL, reason in `baselines/regression-expected-failures.txt`): lib-144 (hard-coded
  '\' paths), lib-188 (Windows ROOT certificate store). Disabled: lib-362 (4294967295 cycles, beyond 300 s at O0;
  alone it exits 0 in 809 s).
- The scripts of `/root/nsc-linux-work/tools-compiler` stay as the working copies; the cc1 scripts now write to
  `/root/nsc-linux-work/comp-cc1` with an explicit artifact cache, so nothing is written below `/root/nsc-devel/tests`
  any more.

## Session 2026-11-29 (3)

- [V] Fixed arrays inside records (`float[4] v;`) classified element by element at `extern C` (L10).
- [V] SIMD carriers as `__m128`/`__m256` (base level and x86-64-v3), `_Float16` alone and in records, records with
  `__int128` fields: probes `sysv-simd` (base and AVX) and `sysv-wide` at O0-O3 against Clang 23, both directions.
  Pending a language decision (L10): `__int128` alone and `long double` at C boundaries (the language rejects them);
  512-bit carriers not verified (no AVX-512 on the host).
- [V] Library test programs (System, Diagnostics, ConsoleUtils with its pseudo-terminal and exit tests, Net) moved
  to `nativesharp-libraries/Linux/tests`; CTest builds the libraries at O0-O3 and runs each program at every
  level: all pass, none fails only at O1-O3.
- [V] lib-362 runs with `ctest -L long` (label long, 1200 s): 844 s, exit 0; it is left out of the default run.
- [V] Revalidation: probe 91/91 at O0-O3, Core O0-O3, stdlib O0, examples equal to the baseline, 33 library
  packages, regression O0 180 exit 0 (only change: lib-394 over 120 s with four cases in parallel in `regr.py`; it
  passes in CTest with its 300 s limit), ThinLTO fixtures at O2 69/70 (c31), `ctest` 215/215, `ctest -L long` 2/2.

## Session 2026-11-29 (4)

- [V] Long tests in the CTest configuration Long (`CONFIGURATIONS Long`): the default run leaves lib-362 out and
  `ctest -C Long` runs it (873 s, exit 0); no command-line filter any more.
- [V] One System V signature mixes a record of four floats (two XMM), a Float32x4 (`__m128`, one XMM) and a record of
  three floats (two XMM), filling the eight XMM registers: the SIMD rule only applies to the Numerics carriers.
  Imports, returns, exports, callbacks and C pointers at O0-O3, base level and x86-64-v3, against Clang 23.
- [V] `__int128` alone crosses `extern C` in the Linux compiler (L11): arguments, results, exports, callbacks, C
  pointers and the stack case, at O0-O3 against Clang 23 (`sysv-wide`).
- [V] `long double` stays rejected; NS3049 now says it is not supported on Linux (80-bit x87) and to use `double`.
- [V] Revalidation: `ctest` 215/215, `ctest -C Long` 2/2, probe 91/91 at O0-O3, Core O0-O3, examples equal to the
  baseline, ThinLTO fixtures at O2 69/70 (c31).

## Session 2026-11-30

- [V] The cc1 scripts write only below `/root/nsc-linux-work/comp-cc1`: a full `cc1.py O0` run (69/70, c31) left
  `/root/nsc-devel/tests` with the same files and dates (39727 files, last change 2026-11-29). That folder is
  output of earlier runs and is kept.
- [V] `long double` locals, casts, pointers and arrays report NS3049 (L11); CTest `linux.diagnostic.long-double`.
- [V] A SIMD value that finds no vector register left was passed `byval` with 8-byte alignment, moving it and every
  later stack argument (128 and 256 bits too; a `__m128` after a stack integer failed in both directions). It stays a
  vector now, as Clang passes it (L10); `sysv-simd` covers it in the four directions, base and x86-64-v3.
- [V] 512-bit SIMD compared in the assembly, not run (no AVX-512 on the host): `sysv-zmm`, CTest
  `linux.sysv-zmm-asm`, same argument registers, stack bytes and result registers as Clang 23 at O0-O3 (L10).
- [V] Linux test programs for Memory, Jobs, Logging and Transfer (plain HTTP against a local server) at O0-O3. They
  found a defect in the Linux last-error layer of NativeSharp.System: codes of 0x80000000 and above read back as 31;
  fixed (they are stored from 4096 up in errno).
- [V] Revalidation: `ctest` 233/233, `ctest -C Long` 234/234 (lib-362 784 s), probe 91/91 at O0-O3, Core O0-O3,
  examples equal to the baseline, ThinLTO fixtures at O2 69/70 (c31).
- Load-sensitive: lib-090 runs about 100 s of its 120 s limit and lib-394 about 118 s of its 300 s; with other
  builds running at the same time lib-090 went over its limit twice. Run CTest serially on an idle machine.

## Session 2026-11-30 (2): Linux products, shared libraries, failures

- [V] Phase 1: audit of the Windows mechanisms in `Linux/` (below) and L12, L13; L9 revoked; L7 and L8 on hold.
- [V] Phase 2: PIE executables by default and static ones as an option (L13), PIC code, Linux output types in
  `.nsproj`, `-static`/`-pie`; CTest runs the runtime probe, System V probes and examples in both modes; g10 passes
  in both.
- [V] Phase 3: shared libraries (`.so` with soname and a version script exporting only `export extern C`
  functions, L15), `DT_RUNPATH` `$ORIGIN`, C and NativeSharp `.so` used by NativeSharp and C, run-time binding with
  `dlopen`/`dlsym` in the runtime (`linux.shared.*`).
- [ ] Phase 4, C++ interop with the Itanium ABI: stopped by its size (see "C++ interop on Linux" below); only the
  first pieces are done (the Clang driver is `<root>/bin/clang`, C and C++ references take `.a` and `.so`). The
  interop of `Linux/` does not work with C++ today: it is gated on the MSVC target and no MSVC code is to be used.
- [V] Phase 5, failures: DWARF 5 instead of the CodeView flag that left `-g` programs without debug information
  (verified with the DWARF verifier and gdb; `.debug_names` left out as the system compilers do); a stack overflow
  writes a message on an alternate signal stack and every fault ends the program with its signal, installed by the
  program entry only (`linux.faults`); panics are raised through the runtime directly (no Win32 name); the names
  reserved for `export extern C` are the Linux runtime and C startup ones.
- [V] Phase 6: `Win64/examples/project_stage51` (the largest example without platform libraries, 499 lines) built
  from start to end as a PIE and statically at O0-O3 (`linux.program.stage51`).
- [V] Phase 7, revalidation: `ctest` 244/244, `ctest -C Long` 245/245 (lib-362 777 s), g10 as a PIE and static
  (probe 91/91 at O0-O3, Core O0-O3, tutorials equal to the baseline), ThinLTO fixtures at O2 69/70 (c31).
- `g10.sh` compared an old output file before; it now compares the output of its own run (the round before also
  matched the baseline when checked against its fresh output).

## Session 2026-11-30 (3): exceptions for Linux, L14, Linux test copies

- [V] Exceptions are emitted for Itanium unwinding by the lowering itself (`OopLlvmExceptionDispatch.cpp`): a block
  where an exception arrives starts with a phi of the {exception, selector} pair; cleanups and handlers are
  ordinary code; `LandingPadCompletion` adds the selector tests and one landing pad per invoke when the module is
  complete. `ElfExceptionLowering`, `WinEhCatchSwitchPhiLegalization`, the funclet operand bundles, the
  `__C_specific_handler` and `__CxxFrameHandler3` personalities and the O0 legalization history are gone; the
  personality of every function is `__nsrt_personality_v0`. The C++ destructor boundary ends the process through
  the NativeSharp trap when a destructor throws during unwinding. The lowering's handler bookkeeping is
  `HandlerRegion` (formerly the funclet stack).
- [V] L14 registered and implemented: a call through a C function pointer inside a protected region becomes an
  invoke, and the dispatch of a `try` passes an exception its filter does not take to the enclosing cleanups and
  `finally` blocks. `linux.shared.foreign-exception`: a C++ exception thrown by a callback crosses a NativeSharp
  shared library at O0-O3; its two `finally` blocks run, its `catch` clauses do not take it and the C++ caller
  catches it. Before this change the `finally` blocks did not run (found by the new test).
- [V] The Linux suite reads its own copies of the cc1 fixtures (`tests/cc1`, list in `cc1/fixtures.txt`), the
  examples of the matrix (`tests/examples`) and stage51 (`tests/programs/stage51`). The copy of c31 uses `strlen`
  of the system C library instead of a Windows call and the Linux Core.
- [V] lib-090 (gigabytes of real data at O0) has the long case limit (300 s), like lib-394.
- The PE/COFF product chain still builds inside `Linux/` and is the only user of the funclet builders kept in
  `LlvmCApi.h`; it is a Next item.
- Commits: `d53521a2b` (landing pads), `d2da770ea` (L14), `5eeaff33d` (Linux test copies), `ea7e50fff`
  (lib-090 limit). ctest complete before each commit, dynamic and static (runtime probes, System V probes,
  examples, stage51, faults, shared libraries) at O0-O3.

## Session 2026-11-30 (3), continued: PE/COFF product chain

- [V] Removed from `Linux/`: the PE executable, DLL and runtime library builders, the Windows runtime builder,
  the Windows import libraries, the MSVC C runtime startup option (`--crt-startup`) and its COFF initializer
  inspection, the unused runtime closure packaging, the Unicode DLL loader, the COFF object reader, the COFF link
  methods of the external linker (now discovery only, with `nslink`/`ld.lld`), the Windows AddressSanitizer
  option and the check of imports against Windows system DLLs (L16). Commits `e3f373fb9`, `59710b53d`,
  `783d66f78`; ctest 245/245 before each.
- The PE, PDB and COFF archive readers stay only for the library-reference runtime checks (library phase) and the
  MSVC C++ import runtimes (phase 4); Next says where each leaves.

- [V] Close of the session: ctest 245/245, `ctest -C Long` 246/246 (lib-362 in 797 s), g10 dynamic and static
  NO_REGRESSION, ThinLTO cc1 O2 70/70 (the work script now reads the Linux copies of the fixtures). The ThinLTO
  stdlib of the work folder had to be rebuilt: precompiled metadata of the Windows triple is rejected now.

## Owner specification 2026-11-30: libraries, C headers, C++, own tests

### 1. NativeSharp libraries (L15 corrected) - done
- [V] `2c04af1a8`: one runtime library per process (`libnativesharp.so.1`, next to every dynamic product); NativeSharp
  `.so` with its public surface, metadata, soname and version (`Version` property); `.a` and `.so` references used
  by type. Tests `linux.nslibrary.shared` and `linux.nslibrary.static` at O0-O3: two libraries (one needs the
  other through `$ORIGIN`), a program that uses their types, static state, generics and exceptions, the runtime
  mapped once, C programs that use the C interface (linked, static archive with its closure, `dlopen`). The
  `linux.shared` tests follow the new contract (the runtime symbols come from the runtime library).
- [I] `linux.libraries.O0` failed once under `ctest -j4` without leaving an error in the build log; it passed alone
  and in the next full run.

- [V] Close of the session (after point 1): ctest 247/247, `ctest -C Long` 248/248 (lib-362 in 796 s), g10 dynamic
  and static NO_REGRESSION, ThinLTO cc1 O2 70/70.

### 2. C headers - done
- [V] The sessions use the Linux triple and the system include directories; every check that required the MSVC
  triple compares with `kCppTargetTriple` (`include/nativesharp/Interop/CppTargetTriple.h`). L17 records the choices.
- [V] Tests `linux.cheaders.<case>` at O0-O3, PIE and static: the system C library (`libc`, `posix`: threads with
  `pthread_create`, `qsort` and signal callbacks, `printf`/`snprintf`, errno), an own C library (`ownlib`: records
  by value and pointer, union, enum, macros, variadic, callbacks passed and stored, errno, thread-local, 32-bit
  `wchar_t`), compression (with allocation callbacks stored by the library), cryptography (PIE only: its static
  archive needs an entropy library whose archive is not installed), database (row callback), XML, regular
  expressions (two libraries) and terminal.
- [V] Found on the way: `-o <name>` without a folder failed to publish; a cast of a string literal to a pointer
  produced a pointer to the string object (now rejected, `linux.diagnostic.string-literal-cast`); the examples
  matrix built the Core with the default artifact cache inside the libraries checkout, shared by its two tests.
- [I] Ignored `obj/` caches remain inside the libraries checkout from earlier runs; nothing in the suite writes
  there now.

### 3. C++ with the Itanium ABI - working, MSVC interop still to remove
- [V] Close of the session: ctest -j8 259/259 three times in a row, `ctest -C Long` 260/260 (lib-362 in 807 s),
  g10 dynamic and static NO_REGRESSION, ThinLTO cc1 O2 70/70.
- [V] An own C++ library (classes, inheritance, virtual functions, a base class reference, std::string,
  std::vector) used by its header at O0-O3, PIE and static (`linux.cppheaders.cpplib`); a C++ exception that no
  frame catches ends the process with SIGABRT and the C++ runtime message; a NativeSharp exception thrown by a
  callback that C++ called ends the process at the callback boundary (`linux.cppheaders.cppcallback`). L18.
- [V] Fixed: Microsoft mangling assumptions (`?` prefix, `_purecall`, `??3@`, the identifier filter of mangled
  symbols, the demangler of missing symbol reports) now follow the Itanium ABI; the link adds the system C++
  standard library as needed.
- [I] A build that includes `<string>` and `<vector>` takes about 35 s at every level (the session analyses the
  standard headers each time); to look at.
- [I] `linux.library-test.NativeSharp.ConsoleUtils.Exit.O3` failed once under `ctest -j8`: its driver
  (`Linux/tests/NativeSharp.ConsoleUtils.Exit/driver.py` of the libraries checkout) reads the terminal mode after
  `pty.fork()`, when the program may already have switched to raw mode, so `before` is the raw mode and the final
  comparison fails although the program restored the terminal. Library phase: read the mode before starting the
  program.
  The test runs alone (`RUN_SERIAL`) until then.
- [V] MSVC interop removed so far: the lowering no longer emits Win32 module loading, activation contexts or DLL
  thread-local helpers (`cppDllTlsExportHelper`, `cppDllTlsAddressHelper`, the on-demand TLS guard) nor the
  `__nsc_cpp_tls_import_` paths; a C or C++ `thread_local` is an ordinary TLS global on Linux (checked by
  `linux.cheaders.ownlib`).

### Owner decisions of 2026-12-01: rest of the MSVC interop, build time, C++ boundaries
- [V] `13392d37f`: the Windows DLL runtime interop of C and C++ libraries left `Linux/`: the `Runtime` and
  `RuntimeTls` attributes of `CppLibraryReference`, the runtime identities and TLS DLL aliases, the runtime closure
  staging and its PE checks, the `dllimport` flag of C/C++ declarations, `VolatileMode="Microsoft"`, the MSVC
  runtime library option, the MSVC include roots and runtime libraries (about 2000 lines). ctest 259/260 before the
  commit (the one failure was the C++ boundary test changed for the next point).
- [V] `dd4d25a85`: the Microsoft C++ ABI paths that were dead under the Itanium ABI left too: the Microsoft
  destructor variants, the by-value direct call path (X2-05), the on-demand TLS initialization model and the
  Microsoft volatile flags (now a known-mode flag). ctest 260/260.
- [V] Build time with C++ headers, measured on `cppheaders/cpplib` (`<string>`, `<vector>`, O0):
  - before: 44 s for every build, first or second, with or without changes. The time was not Clang (5 parses,
    1.2 s in all) but two lookups of nsc: every record query walked the whole translation unit printing the
    canonical type of every class template specialization, and every function projection rebuilt the index of all
    record groups.
  - after: an index of the records by qualified name per session, kept until Clang completes a record or adds a
    specialization (it listens to the AST); the records snapshot kept while the AST does not change; the record
    group index built once per projection run (functions, then instance, static and lifetime methods). An edited
    program builds in 4.3-4.7 s (the same build with the first two changes only: 6.5 s; the machine varies by
    half during the day); an unchanged one in 1.2 s (compilation bundle hit), against 0.2-0.3 s for a program
    without C++. Phases of the edited build: opening the session 1.4 s (five Clang parses of about 0.2 s each and
    the macro values), members 0.9 s, method bodies 0.7 s, MIR 0.3 s.
  - [I] Not reached yet: an edited program in under 3 s. A precompiled header of the reference's headers (key:
    headers, flags, compiler build) would save most of the five parses (about 0.8 s); the rest is the analysis nsc
    makes of the session for every build.
- [V] L18 changed: a NativeSharp exception thrown by a callback passed to a function with C++ linkage unwinds the C++
  frames (their destructors run, a C++ catch-all handler sees it and may rethrow it) and reaches the NativeSharp
  `catch` that waits for it; the boundary thunk of such a callback (`<target>__cpp__c_boundary`) calls the target
  without a handler. A callback passed to a function with C linkage keeps the terminating boundary (128 + 13).
  Tests `linux.cppheaders.cppcallback` (destructor, rethrowing catch-all) and `linux.cppheaders.cboundary`
  (`extern "C"` function of a C++ library) at O0-O3, PIE and static.
  - [V] Replaced by the correction below (the type decides, not the call).
- [V] L18 corrected: the callback boundary follows where the function pointer type comes from. The frontend records
  the C function pointer types that the declarations of C++ references use and no C reference does
  (`CppCallbackTypeOrigins`, kept in the name lookup); every conversion to such a type gets the boundary that lets
  the exception through, wherever the callback goes (local, static field, record field, argument, result); C types,
  types of both languages and NativeSharp `extern C delegate` types terminate (128 + 13). Methods that implement an
  abstract C++ interface are called through `<method>__cpp__c_boundary`. An `extern "C"` function of a C++ header
  uses C++ types. Tests `linux.cppheaders.cppcallback`, `linux.cppheaders.cboundary` (now crossing),
  `linux.cppheaders.cppinterface`, `linux.cheaders.cboundary` at O0-O3, dynamic and static. DECISIONS L18.
  - [I] Not covered: a C++ typedef of a function pointer that no function, method or record field of the header
    uses (only NativeSharp code names it) is not recorded and keeps the terminating boundary; C++ globals of function
    pointer type are not inspected either (their type is almost always used by a function of the header).

- [V] `f398de8bd`: interop paths that still followed Windows x64 rules, found with probes against the system C
  compiler: C++ methods, static methods and constructors with records by value (System V adapter, hidden result
  pointer before `this`, constructors return nothing); `thread_local` with dynamic initialization through its TLS
  wrapper; bit-fields of C headers and NativeSharp structs laid out and accessed as the system C compiler does
  (checked against Clang's layout of 3600 random records); 128-bit integers in variadic C calls. Tests
  `cheaders.sysvbits`, `cheaders.sysvwide`, `cppheaders.itaniumcalls`, `cppheaders.threadlocal`. ctest 268/268.
  - [I] Left: 256/512-bit vector arguments without the CPU level (clear error); C++ instance methods with
    `__int128` (build error, older check); static C++ methods returning a non-value C++ class that Clang returns
    in registers (untested); records whose copy constructors are all deleted passed byval; no multithreaded
    `thread_local` test.

### Library phase (2026-12-01)
- [V] L7: `nativesharp-libraries/Linux/` is the complete Linux tree: a copy of every package built for Linux, the
  regression cases (`Linux/tests/regression`, which the compiler tests now read) and a Linux manifest; the build
  scripts read only that tree (libraries `45d6d30`, `e046b6a`).
- [V] The ConsoleUtils terminal driver reads the terminal mode before starting the program (libraries `959eb25`);
  the test no longer runs alone.
- [V] Diagnostics (libraries `93b863e`): see the unwinder notes below; dynamic mode links no `libunwind.a`; a static
  project (`OutputType StaticExecutable`) with library references was built dynamic because the project was
  loaded without the invocation's options (fixed in `LinuxProductGeneration.cpp`).

- [V] Library phase, continued (libraries `f81cd8a`, `e7c6000`, `91a1ff9`): TLS in Net and Transfer over the system
  TLS library loaded at first use (L8; chain against the system CA store, host name or IP, custom trust, SPKI pins;
  a static executable gets `TlsErrorKind.Unavailable` with a clear message, detected with `getauxval(AT_BASE) == 0`);
  Linux platform layers with Linux names for Memory, Jobs, Logging, Net (sockets, UDP truncation now reported) and
  ConsoleUtils (termios, ANSI, raw input, restore on exit and fatal signals). `ctest -L libraries` 53/53, regression
  184/184.
- [V] Compiler (`a7e386585`): the PE, PDB and COFF verifiers left `Linux/`; a library reference's runtime is checked
  as an ELF shared library whose dynamic symbols hold the exports its metadata requires (`linux.library-artifacts`).
- [V] Compiler (`a9ec06cb6`): precompiled header of the leading system includes of every C/C++ session parse, kept in
  the artifact cache (`cpp-pch`) and revalidated against its inputs; edited rebuild of `cppheaders/cpplib` 2.9 s
  median (4.0 s before, same window), unchanged 0.56 s. Executables byte-identical at O0-O3.

### 4. System libraries with a header in /usr/include and a library in /usr/lib/x86_64-linux-gnu (inventory)
| Area | Header | Shared | Static |
|---|---|---|---|
| C library, math, POSIX threads, dynamic loading, regular expressions, iconv, termios | `stdio.h`, `math.h`, `pthread.h`, `dlfcn.h`, `regex.h`, `iconv.h`, `termios.h` | `libc.so`, `libm.so` | `libc.a`, `libm.a` |
| Compression | `zlib.h`, `bzlib.h`, `lzma.h`, `zstd.h` | `libz`, `libbz2`, `liblzma`, `libzstd` | all four |
| Cryptography | `openssl/evp.h`, `openssl/ssl.h` | `libcrypto`, `libssl` | both |
| Database | `sqlite3.h` | `libsqlite3` | yes |
| XML | `libxml2/libxml/parser.h`, `expat.h` | `libxml2`, `libexpat` | both |
| Regular expressions | `pcre2.h` | `libpcre2-8` | yes |
| Terminal | `ncurses.h`, `curses.h`, `readline/readline.h`, `editline/readline.h` | `libncurses(w)`, `libreadline`, `libedit` | yes |
| Other | `uuid/uuid.h`, `png.h`, `jpeglib.h`, `magic.h`, `selinux/selinux.h`; `gmp.h`, `ffi.h`, `curl/curl.h` under `/usr/include/x86_64-linux-gnu` | `libuuid`, `libpng16`, `libjpeg`, `libmagic`, `libselinux`, `libgmp`, `libffi`, `libcurl` | yes |
Without a development header (library only): `liblz4`, `libjansson`, `libarchive`, `libacl`, `libattr`, `libsystemd`,
`libgcrypt`, `libsodium`, `libpcap`, `libgdbm`.

## C++ interop on Linux (phase 4, not done)

State on 2026-11-30 (3): the modules and the library metadata use the Linux triple (`4bd63d9e5`). A C or C++
library reference still stops at `ProjectCompilation.cpp` (the check that every session of the reference is ready
requires the MSVC triple) and at `CompilationInputManifest::calculateIdentity` (sessions not captured); the C++
sessions are created for the Linux triple by `CompilerSession.cpp` when `--cpp-clang-root` is given. Next step: a
probe project with a C header reference (no C++ yet) built against the system C library, to find, one gate at a
time, which of the MSVC-gated paths have a Linux equivalent that Clang already computes for the Linux triple
(mangling, record layout, calling convention) and which must be written for the Itanium ABI.

To be written for Linux, not taken from the MSVC interop (L12):
- Sessions for `x86_64-unknown-linux-gnu` against the system C++ standard library headers.
- An Itanium layer under `src/Platform/Linux/Interop`: names from Clang's Itanium mangling, vtable layout and
  offsets from the Itanium vtable context, constructor (C1/C2) and destructor (D0/D1/D2) variants, `_ZTI`/`_ZTS`
  type information; classes that are not trivial for calls passed and returned through a hidden reference, the
  others classified by the System V rules of L10.
- Exceptions: a C++ exception (class `GNUCC++`) that crosses NativeSharp frames runs their cleanups and continues
  (the personality already does this for foreign classes); where it reaches the program entry, the process ends
  as an uncaught C++ exception does. NativeSharp exceptions do not enter C++ frames (C boundaries catch them).
- The frontend gates on the MSVC target (79 places) replaced by the Linux model, then the MSVC interop removed
  from `Linux/`.
- A probe against `clang++` 23 in both directions at O0-O3 (namespaces, classes, virtual dispatch, RTTI, classes
  by value, exceptions).

## TLS (blocked, L8): what a static TLS library inside `Linux/` needs

- A TLS 1.2/1.3 client with X.509 chain and name checks, linked statically into the programs nsc produces. The host
  has static OpenSSL 3.5.5 archives (`/usr/lib/x86_64-linux-gnu/libssl.a`, `libcrypto.a`) and the CA bundle
  `/etc/ssl/certs/ca-certificates.crt`, but programs linked by nsc only get the archives nsc links (C library,
  compiler runtime, unwinder): a TLS library needs a way to name extra static archives per package (the libraries
  catalog or `.nsproj`), or its sources copied and built inside `Linux/` with the toolchain Clang.
- The Linux `Secur32`/`Crypt32` (Net) and the certificate calls of `TransferCrypt32` would map the SSPI handshake,
  EncryptMessage/DecryptMessage and chain verification onto that library, keeping their members and contracts.
- Owner decision pending: which library (OpenSSL from the host, or a small library vendored as source), and its
  license.

## NSLink and NSAsm

nsc does not depend on NSLink or on the NativeSharp assembler (NSAsm): they are NativeSharp tools for later. Until
their Linux versions exist, LLD (`ld.lld`, ELF) is the linker on Linux: nsc itself is linked with it, and nsc links
the programs and libraries it produces with the LLD inside it.

The hooks for them stay in the Linux compiler: `NSC_NSLINK_EXECUTABLE`, `NSC_NSLINK_ROOT` and `NSC_NSASM_EXECUTABLE` in
`Linux/CMakeLists.txt`, the external linker discovery and `--linker` selection (`LldLinker`), reported by
`--print-linker` and part of the bundle identity. Discovery looks for the Linux `nslink` (NSC_LINKER, beside nsc,
PATH), not the Windows `nslink.exe` that PATH can reach through a mounted Windows drive. Linux products are linked
with LLD inside nsc until a Linux NSLink is used.

## Windows mechanisms in `Linux/` (audit 2026-11-30, L12)

Each Windows mechanism still in `Linux/`, where it is, and what replaces it on Linux ("removed" when Linux has no
equivalent). The phase is the one of the 2026-11-30 plan that handles it. Code that only builds or reads Windows
products leaves `Linux/` when its Linux replacement works; the NSLink and NSAsm hooks stay (owner decision).

### Products and linking
| Mechanism | Where | Linux replacement | Phase |
|---|---|---|---|
| PE/COFF executables and DLLs, import libraries | `src/Linker/WindowsExecutableBuilder`, `WindowsLibraryBuilder`, `WindowsRuntimeLibrary`, `WindowsRuntimeImports` | ELF: PIE executable (default, L13), static executable, `.so`, `.a` | 2, 3 |
| (done 2026-12-01) PE, PDB, COFF verifiers; subsystem (GUI/CUI) | `src/Linker/PeExecutableVerifier`, `PdbVerifier`, `CoffArchiveVerifier`, `src/LLVM/CoffObjectVerifier` | ELF verifiers: `ElfDynamicSymbols` (x86-64 DYN), `ElfArchiveVerifier`; subsystem removed | 2 |
| DLL loading with a private loader, `ExternalImportValidation` | `src/Linker/UnicodeDllLoader`, `ExternalImportValidation` | `DT_NEEDED` and the dynamic loader; `dlopen`/`dlsym` | 3 |
| COFF side of LLD (`lld-link`, MSVC target, ASan DLL) | `src/Linker/LldLinker.cpp` | ELF LLD only | 2 |
| (done 2026-11-30) Static executables only (L9) | `Platform/Linux/Linker/LinuxExecutableBuilder`, `LinuxStaticToolchain` | PIE with `PT_INTERP`, `Scrt1.o`, `crtbeginS.o`/`crtendS.o`, C library of the system; static as an option | 2 |
| (pdb done 2026-11-30) Companion `.lib` import library and `.pdb` of a product | `src/Driver/ArtifactPublisher.cpp` | none: a `.so` is linked directly; debug information stays in the ELF file (DWARF) | 2, 5 |
| `--emit-project-oop-dll`, OutputType values of Windows | `src/Driver/*`, `src/Compilation/ProjectLoader.cpp` | `.nsproj` output types with Linux names: executable (PIE or static), shared library `.so`, static library `.a` | 2, 3 |
| Product file names `.lib` (packages and `LibraryReference`) | driver, product cache, library metadata, the libraries' build scripts | `lib<name>.a` and `lib<name>.so`; references to `.lib` stay readable while the libraries are published under that name (open, see "Windows-shaped leftovers", 2026-12-01) | 2 (provisional) |
| MSVC runtime DLLs copied next to programs, PE runtime and DLL names checked | `src/Driver/RuntimeClosurePackaging`, `LibraryReferenceValidation`, `DriverLibraryCommands`, `--validate-system-imports` | `DT_NEEDED`, `DT_RUNPATH` `$ORIGIN`; the system C++ library | 3, 4 |
| C runtime startup and TLS aliases of the Windows CRT | `src/Driver/DriverArtifactGeneration.cpp` | the startup objects of the system C runtime | 2 |
| PE TLS import directory rewriting of DLLs | `src/Compilation/Internal/RuntimeTlsImportDirectory` | removed (ELF TLS needs no rewriting) | 4 |

### Code generation
| Mechanism | Where | Linux replacement | Phase |
|---|---|---|---|
| Exceptions lowered to Windows funclets (`catchswitch`, `catchpad`, `cleanuppad`, funclet bundles, `__C_specific_handler`) and rewritten to landing pads afterwards | `src/LLVM/Lowering/*` (control flow, cleanups, thunks, static locals), `src/LLVM/Internal/WinEhCatchSwitchPhiLegalization`, `Platform/Linux/LLVM/Internal/ElfExceptionLowering` | Itanium landing pads and the DWARF unwinder (the runtime already uses them); the funclet form leaves the Linux pipeline | 5 |
| (done 2026-11-30, name) Panics through `RaiseException` with the Win64 exception code | lowering; `LinuxRuntimeExceptions.c` | a runtime raise call of its own; the code becomes an internal constant | 5 |
| (done 2026-11-30) No debug information: the `CodeView` module flag made the ELF backend emit no DWARF | `src/LLVM/Lowering/Support/DebugInfoEmission.cpp` | `Dwarf Version` 5 module flag | 5 |
| `dllimport` declarations of Win32 functions (`GetModuleHandleExA/W`, `GetModuleFileNameW`, `LoadLibraryExW`, `GetProcAddress`, `MultiByteToWideChar`, `GetFileAttributesW`, activation contexts) for C++ DLL TLS | `src/LLVM/Lowering/OopLlvmCalls.cpp` | removed with the MSVC interop; `dlopen`/`dlsym` for run-time loading | 3, 4 |
| (done 2026-11-30) Reserved names of Win32 and the Windows CRT (`ExitProcess`, `GetProcessHeap`, `HeapAlloc`, `TlsAlloc`, `RaiseException`, `__chkstk`, `__C_specific_handler`, ...) | `src/Frontend/MemberModel/BuildAndDeclaration.cpp` | the symbols of the Linux runtime and of the C runtime startup | 5 |
| (builder done) Runtime symbol names taken from the Windows runtime builder | frontend and lowering | a Linux runtime contract (`Platform/Linux/Runtime`); the names shared with the libraries stay (see "Windows-shaped leftovers") | 5 |
| (done 2026-12-01) Target named Windows x64 (`TargetInfo::WindowsX64`, `selectedWindowsX64CpuFeatureLevel`, `target=x86_64-pc-windows-msvc` in language manifests) | `src/Target`, `src/Language` | the `x86_64-unknown-linux-gnu` target | 5 |
| Internal calling convention shaped like Win64 (records of 1, 2, 4, 8 bytes by value) with System V adapters at C boundaries (L10) | `src/LLVM/Lowering` | kept as NativeSharp's own convention inside an image (provisional); every boundary that leaves the image (C imports and exports, `.so` exports, callbacks, C pointers) is System V | 3 |

### C and C++ interop
| Mechanism | Where | Linux replacement | Phase |
|---|---|---|---|
| Clang sessions for `x86_64-pc-windows-msvc`, Microsoft C++ ABI (mangling, record layout, vtables, RTTI), MSVC header workarounds, C++ imports from DLLs | `src/Interop/Cpp/*`, `src/Interop/Internal/*`, `src/Frontend/NameLookup`, `src/Frontend/ProjectNameLookup.cpp` | Itanium C++ ABI against the system C++ library, written for Linux; the MSVC interop leaves `Linux/` once it works | 4 |

### Runtime
| Mechanism | Where | Linux replacement | Phase |
|---|---|---|---|
| (done 2026-11-30) Hardware faults: no handler | `Platform/Linux/Runtime/C` | signals; a fault ends the process as a Linux program does (default action), with a message for stack overflow on an alternate signal stack | 5 |
| Exception state and unwinding | `LinuxRuntimeExceptions.c` | already Itanium/DWARF (`_Unwind_RaiseException`, personality, LSDA); the filters keep SEH-style arguments to be simplified | 5 |

### Outside the compiler
- Windows build inputs copied into `Linux/`: `sdk/win64`, `selfhost` (Windows bootstrap), `tools/*.ps1`,
  `tools/detect_windows_sdk.py`; Windows comments in `Linux/CMakeLists.txt`: removed or rewritten (phase 5).
- The libraries keep Win32-named Linux shims (`Kernel32`, `HeapImports`, `JobsKernel32`, `LoggingKernel32`, Win32 error
  codes): library phase (L7 on hold); not touched in this round.

## Review 2026-11-30: open items

- [V] Exceptions (done, session 2026-11-30 (3)): the lowering emits Itanium landing pads itself; there are no
  funclets at any stage and no MSVC or SEH personality in the lowering.
- [V] Unwinder of the produced programs (checked on the built test programs): `_Unwind_Backtrace`,
  `_Unwind_RaiseException` and `_Unwind_Resume` come from the shared support library of the system C compiler
  (`libgcc_s.so.1`, in `DT_NEEDED`) in a dynamic program and from the configured Clang's `libunwind.a` in a static
  one. The static support library linked in dynamic mode (`libgcc.a`) does not define them. Dynamic mode links no
  `libunwind.a` any more (2026-12-01, L14).
- [V] The Linux Diagnostics copy (done 2026-12-01) has its own platform layer with Linux names
  (`Platform/Linux`): stack walk with `_Unwind_Backtrace`, modules with `dl_iterate_phdr` (executable, runtime
  shared library and every shared library), names with `dladdr` and, for the functions of the executable (not in
  its dynamic symbol table; executables are not linked with `--export-dynamic`), with the `.symtab` of its file; an
  address without a name is reported as module+offset. No line information. `DbgHelpSymbolizer` is `Symbolizer`.
  Tested dynamic and static (`NativeSharp.Diagnostics.Static`, OutputType `StaticExecutable`) at O0-O3.
- [V] cc1 c31 (done, session 2026-11-30 (3)): the Linux suite reads its own copies of the cc1 fixtures, the
  examples and stage51 (`Linux/tests`), and the copy of c31 passes.
- [I] `Win64/tests/cc1/*/obj` hold artifact caches written on 2026-11-29 by Linux runs of the cc1 scripts before
  they were moved out of the repository (round 5). They are ignored by git; they were left in place because
  `Win64/` is never changed from this work. The owner can delete them.

## Session 2026-12-01: PE, PDB and COFF readers leave `Linux/`

- [V] Removed: `PeExecutableVerifier`, `PdbVerifier`, `CoffArchiveVerifier` and their info headers, the
  `ExternalImportModule` list (`collectExternalImports`, `ExternalImportListBuilder`, the inherited imports of
  library references), the check that a linked PE imports its runtime DLLs, the static TLS check of a runtime DLL,
  the `.pdb` and DLL/import-library publication of `ArtifactPublisher`, and the `KERNEL32.dll` entries that a
  runtime-bound import added to library metadata.
- [V] ELF checks instead: a library reference to a `.so` (and the optional `Runtime`, now a `.so`) must be an x86-64
  ELF shared object (type DYN) whose dynamic symbols include every symbol the metadata publishes; a `.a` must be a
  GNU archive of x86-64 ELF relocatable objects. `nsc --verify-library-artifacts <nsmeta> <lib.a|lib.so>` reports
  the product kind; its runtime DLL and PDB forms are gone. Checked by `linux.library-artifacts`.
- Left on purpose: `platformImports` of the metadata format (records `extern C from` imports; changing it is a
  format change), the `.dll` convention-package layout of `nsc restore` (package layout, library phase), the
  `ObjectFormat::COFF` target descriptions and the COFF reading of the ThinLTO backend through LLVM (target
  catalog and ThinLTO, not product verification), and comments that describe past Windows behavior.

## Session 2026-12-01 (2): precompiled header of the C/C++ sessions, build time

- [V] Owner request: cache the header analysis (precompiled; key: headers, flags, compiler build). Every parse of a
  C/C++ session (`runClangSessionAction`) takes the leading region of its source made only of comments, blank lines,
  `#pragma once` and `#include <...>` (`ClangPrecompiledPreamble::preambleLength`) from a precompiled header in
  `<artifact cache>/cpp-pch`, and parses the source with those bytes blanked (same offsets and lines). Key: the
  preamble text, every Clang argument (driver included), the Clang version and the nsc build identity. Next to the
  header a list of every file and include folder it read, with size and modification time, decides whether it is
  still valid; otherwise it is built again. A preamble that reports a diagnostic or uses `__DATE__`/`__TIME__` is
  never precompiled (marker `<key>.none`), so the session reports what it reported before. The preprocessing
  fingerprint records the key and the preprocessing trace of the preamble in place of the part the parse no longer
  sees, and the source snapshot lists the files of the precompiled header, so the compilation bundle identity stays
  complete. The headers are used only with `--artifact-cache` (the folder is set by `configurePrecompiledModules`).
- [V] Then, from a callgrind profile and wall-clock timers of the edited build: `QualType::getAsString()` printed
  with one shared default policy instead of building language options per call; a per-snapshot cache of type
  spellings in `describeType`; the free function snapshot kept while the AST does not change (as the record
  snapshot already was); header digests of record and enum provenance kept across snapshots (reused only for the
  same bytes); the factory constructors projected with one record index instead of one per factory; the C++
  struct layouts of the MIR grouped in one pass over the members (they were found with one pass per type).
- Measured on `tests/cppheaders/cpplib` at O0, wall time, the previous and the new compiler alternated in the same
  window (3 rounds of: first build, unchanged rebuild, 5 rebuilds after appending a comment to `Main.ns`): edited
  rebuild 3.91-4.53 s (median 3.99) -> 2.91-3.12 s (median 2.94); unchanged 1.19-1.30 s -> 0.56 s; first build
  5.69-5.83 s -> 5.26-5.29 s (it also writes the precompiled headers). The five Clang parses of the session went from
  about 0.2 s to 0.03 s each. The executables are identical to those of the previous compiler at O0-O3.
- [V] `cpp-pch` pruning: the folder of precompiled headers of the C/C++ sessions stays under 512 MiB
  (`NSC_CPP_PCH_MAX_MB` changes it, fractions allowed). Each reuse of an entry marks its `.inputs` list; after a new
  precompiled header is written, the headers its list no longer names leave first, then whole entries, least
  recently used first (list first, so another process rebuilds instead of opening a missing file). Nothing used or
  written in the last 10 minutes is removed, so concurrent nsc processes keep what they use
  (`CppPrecompiledHeaderPruner`). Test `linux.cpp-pch.prune`.
  - [I] The limit is separate from `--artifact-cache-max-mb` (objects and partitions); there is no command-line
    option for it.

## Session 2026-12-01 (3): Windows-shaped leftovers in the compiler

Owner order: remove or replace what still has the shape of Windows in `Linux/` (src, include, CMake, tests, docs).
Choices taken as the most common Linux behavior are in DECISIONS.md L20.
- [V] Compiler fix (found by the libraries work): an `out` parameter was reported as unassigned at an unreachable
  `return` after `while (true)`. Dead code is analyzed in a reachable probe that started from the empty state of
  the unreachable join; the probe now counts every out parameter as assigned
  (`assumeOutParametersAssignedInDeadCode`). Test `linux.diagnostic.out-loop` (a reachable exit after a `break`
  is still reported).
- [V] Removed: every `#if defined(_WIN32)` branch of `src`/`include` (30 files: Win32 file, process, lock, path and
  error-code code, `\\?\` extended paths, `classifyWindowsOutputError`), the unused `ProductContractLock.h`, the
  unused release-freeze contracts (`ReleaseSemantics`, `Win64AbiFreezeManifest`), the unused Windows x64 helpers of
  the language contracts, `TargetInfo::WindowsX64`/`WindowsArm64`, `OperatingSystem::Windows`,
  `ObjectFormat::COFF`, `Architecture::Arm64`, the Windows target machines and the AArch64 backend, and the
  `upperCasePathText` folding.
- [V] Paths are case-sensitive: `foldedPathKey` is `pathKey` (normalized spelling, no folding) and the other path
  keys of the project graph, sources, inputs, metadata repository, implicit projects, debug prefix map and glob
  patterns no longer lower-case; reserved folders (`bin`, `obj`) and extensions compare exactly.
- [V] Identity strings name `x86_64-unknown-linux-gnu` (language, numeric, optimization, runtime ABI and capability
  manifests, the object cache key, the restore lock); the selected CPU level is `selectedCpuFeatureLevel`.
- [V] Generated C headers: `#error` unless `__linux__` and `__x86_64__`, `NS_API` is
  `__attribute__((visibility("default")))` for a shared library, and the ABI line names System V.
- [V] `nsc run` runs the program (`posix_spawn` in its folder, 128 + signal for a signal), `nsc new sharedlib`
  replaces `dll`, the convention package of `nsc restore` is one `.a` or `.so` (`.lib` still read) and one
  `.nsmeta` without a `.dll` runtime, the default package source is `$XDG_DATA_HOME/NativeSharp/packages`
  (`~/.local/share/...`), `NSC_LINKER` names `ld.lld`, the installed layout is `bin/nsc`, and the standard
  package folder is `linux-x64`.
- [V] Cache temporaries carry the process id (it was 0 on Linux, so two nsc processes could share a temporary
  name); inline assembly marks the System V callee-saved registers (it marked the Windows x64 set, with rsi, rdi
  and xmm6-15); diagnostics and help name Linux, libraries and shared libraries instead of DLLs and Windows x64.

- [V] `lib-144` left the expected failures: the Linux copy of the case no longer writes `\` paths (libraries
  work), so its WILL_FAIL encoded Windows behavior. ctest 280/280 (a run that overlapped a concurrent library
  build reran its 93 failures, all missing library files: 95/95), `ctest -C Long` 281/281 (lib-362 855 s).

### Windows-shaped leftovers (open)
- `.lib` is still the name of NativeSharp static archives in the libraries' build scripts and the regression and
  test projects (`NativeSharpCore.lib`); the compiler reads it next to `lib<name>.a`/`.so`. Renaming is a change of
  the libraries repository (its build script and every project's `LibraryReference`).
- Runtime contract names shared with the libraries (`__nativesharp_wait_for_handle_timeout`, `..._event_*`,
  `__nativesharp_clock_query_system_filetime`, the Core operation kinds named after Win32 calls such as
  `ProcessGetCurrentProcessIdRaw`): renaming them changes the Core library sources.
- Language rules kept for the owner: `win64` (`ms_abi`) stays a calling convention of the language; import
  identity compares `extern C from` library names case-insensitively (`upperAsciiText`); module identities are
  case-insensitive (`canonicalModuleIdentity`); `extern C from "<lib>"` keeps its syntax.
- NativeSharp's own aggregate convention inside an image keeps its Win64 shape (L10); the Clang plan validators
  for `regcall`, `intel_ocl_bicc` and `preserve_none` are still named `isRegCallWin64...` (about 300 uses).
- The metadata format keeps its target id 1 (`kLinuxX64Target`) and `platformImports` (format change).
- Comments that describe Windows history in live code (CodeView, PE, SEH, `kernel32`/`user32` scenarios, MSVC
  header notes in the C/C++ sessions) and the bilingual history notes; `selfhost/`, `tools/*.ps1`, `sdk/win64` and
  `lib/NativeSharp.Win32.Compiler` (Windows self-host inputs outside the swept folders).

- [V] Close of the session 2026-12-01 (2): ctest 322/322, `ctest -C Long` 323/323, g10 dynamic and static
  NO_REGRESSION, ThinLTO cc1 O2 70/70 (the work scripts now read only the Linux copies of the stdlib and examples).

## Session 2026-12-02: parity with the compiler suite (owner's third round)

- The Windows tree's compiler suite is copied into `Linux/tests` and registered by `tests/CompilerSuite.cmake`
  (configuration `Parity`, label `parity`); `docs/PARITY.md` has the table by area, the adaptations of Windows
  mechanisms (A0-A14), the tests that do not apply on Linux with their destinations, and the defects found.
- Examples: `linux.examples.projects[.static]` run the 63 non-tutorial examples without Windows APIs at O0-O3.
- Compiler defects fixed (`39e64e1d3`): compiler stack 128 MiB (deep expressions crashed a worker), executable
  report counters, `/proc/self/exe`, package staging names, package shared libraries beside the executable, C header
  of shared libraries, metadata-only shared libraries, `--as-needed` references, `sysv-c` labels, missing output
  folder refused, ReleaseSemantics restored.
- Work tools of the port (generator of CompilerSuite.cmake, notes of the three adaptation passes):
  `/root/nsc-linux-work/parity-port/`.
- [V] Close of the session 2026-12-02: ctest 323/324 and `ctest -C Long` 324/325, the one failure in both being
  `linux.regression.lib-394`, killed for memory beside the new example matrices (exit 137); it passes alone and the
  long data cases now run serially; g10 dynamic and static NO_REGRESSION, ThinLTO cc1 O2 70/70, nsc static with 0 NEEDED. Parity
  measure 3: 886 of 1105 pass (`PARITY.md`).

## Next

Owner decisions of 2026-12-02: new priority before the rest of Next, functional parity with the complete compiler
suite (copies of the Windows tree's test executables and suites in `Linux/tests`, registered in CTest; the 69
platform-independent examples; `docs/PARITY.md` updated every session); then AddressSanitizer, a debugger test,
self-hosting and packaging. lib-169 stays; the view over `stackalloc` returned through a local is recorded in
`LANGUAGE-CHANGES.md` as pending; `win64`/`ms_abi` and case-insensitive `extern C` names stay pending.

Owner instructions of 2026-12-02 (2): goal 95 % of the applicable tests without self-hosting before step 5;
(1) register compiler-suite, performance and the rest of conformance and measure again; (2) fix failures by common
cause, largest first (in-process library metadata, a Linux-built Producer, then stages and driver one cause at a
time); (3) the project_stage52 double free, fixed in Linux/ and noted here if the Windows code has it too; (4) the
7 missing diagnostics are "probably failing on Windows too, to confirm" and do not count as Linux distance; (5) then
AddressSanitizer, debugger, self-hosting, packaging. PARITY.md updated after each point.
Point 3 found: the stage52 double free is a language rule (element ownership of an owned array on `delete[]`),
identical in the Windows tree; recorded in `LANGUAGE-CHANGES.md` 4 for the owner, not changed. Point 2: the in-process
library metadata (13 stage tests) is also identical in both trees (only the driver calls
`configurePrecompiledModules`); recorded as "probably failing on Windows too"; the Windows `Producer.lib` is read by
two scripts only and both pass.

Owner instructions of 2026-12-02 (3): continue parity without stopping, PARITY.md after each point.
Decisions: (a) storing a borrowed alias (a `copy` reference) into an owned array is rejected at compile time with a
diagnostic that suggests an explicit clone (LANGUAGE-CHANGES 4, approved; diagnostic tests; `project_stage52` stays
an expected failure of the examples matrix until the owner updates the example); (b) `Linux/spec` becomes the
Linux specification (triple, System V ABI, ELF/.so/.a products, Linux platform clauses; Windows-only clauses
removed; language rules unchanged, any language difference goes to LANGUAGE-CHANGES), then stage60/61 pass against
it; (c) when `/root/nsc-linux-work/win64-ctest.xml` exists, cross it with the Linux measure and add a "fails on
Windows too" column; until then those count as failures. Order: (1) the Linux-only defects; (2) the ten real
compiler-suite defects; (3) the other Linux-only stage/item/driver failures one cause at a time; (4) at 95 %
(Linux distance only), AddressSanitizer, debugger, self-hosting, packaging.

- [V] Round 5 point 1 (Linux-only defects): executable report lines and `--time` unit lines, `--incremental-link`
  implemented, unexpected `.so` exports, the install verification script, the `layoutBitField` contract guards, and
  the zero-width bit-field under pack (System V placement).
- [V] Round 5 point 2: artifact transactions (TB-BAS-067/083/086/088), C99 inline exports (TF-INTEROP-443), a C
  struct reached by C and C++ references (TF-INTEROP-453), `5ebc9b5c1`. Open: TF-INTEROP-406/425 (a C++
  specialization reached by two references loses its fields and constructors; same code in both trees).
- [V] Decision (b): `Linux/spec` is the Linux specification; stage60/61 pass.
- [V] Measure 5: 1030 of 1225; without self-hosting 1024 of 1146 (89.4 %), about 93 % without the failures in code
  identical in both trees (`PARITY.md`).
- [ ] Next, point 3 (Linux-only stage/item/driver failures, one cause at a time): first `nsc.item375.work-stealing`
  (its O1 program hangs on Linux, a runtime candidate); then the stage list of `tools/parity_report.py --output`;
  TF-INTEROP-406/425 (a C++ specialization reached by two references keeps no fields or constructors: records
  inside a specialization have no ODR hash, so the L-018 rule does not reach them).
- [ ] Decision (a) (owner question, LANGUAGE-CHANGES 4): the alias store is in the library's `TryGetValue`, not
  in the program; the owner chooses between rejecting the store and cloning in the library, or a caller-side
  interprocedural rule.
- [V] Close of the session 2026-12-02 (3): ctest 324/324, `ctest -C Long` 325/325, g10 dynamic and static
  NO_REGRESSION, ThinLTO cc1 O2 70/70, nsc static with 0 NEEDED.
- [V] Close of the session 2026-12-02 (2): ctest 324/324, `ctest -C Long` 325/325, g10 dynamic and static
  NO_REGRESSION, ThinLTO cc1 O2 70/70, nsc static with 0 NEEDED.

Measure 4 (2026-12-02 (2)): 1015 of 1146 applicable tests without self-hosting pass (88.6 %); compiler-suite and
performance registered (`c5db027bd`). Next for the 95 % goal, in order: the Linux-only defects of `PARITY.md` (the
executable report lines and `--incremental-link`, unexpected `.so` exports, the install verification script, the
`layoutBitField` guard), then the 43 compiler-suite failures (22 stop on the suite's own CSV data; ten defects), then
the "probably failing on Windows too" items once the owner confirms the Windows result.

0. Parity with the compiler suite (in progress, see `PARITY.md`): register `tests/compiler-suite` (its own project:
   selected nsc, generated identity header, LLVM C library), `tests/performance` and the rest of
   `tests/conformance`; resolve the open defects of `PARITY.md` (the stage52 double free first, then the
   diagnostics that the Windows tree probably fails too, to confirm there); a Linux producer for the ten
   integration scripts that read the Windows `Producer.lib`; foreign `_Unwind_RaiseException` fixtures for the two
   foreign-exception tests.
   First: the in-process compilation (`ProjectCompilation::compileProjectMethodBodies` without the driver) does not
   import the metadata of library references ("unknown namespace 'NativeSharp.Core'") while nsc builds the same
   project; it fails 12 stage 53-55 tests and `nsc.stage54-2.atomics` (a probe linked like the stage test that
   prints `diagnostics().diagnostics()` shows it).

Owner decisions of 2026-12-01: L8 (system TLS provider as a shared library in dynamic mode, a clear error in static
mode), L7 (complete copies per package), L18 changed (NativeSharp exceptions cross C++ frames), language changes
only by the owner (`LANGUAGE-CHANGES.md`).

Owner decisions of 2026-12-01 (2): L19 (NativeError is errno; System over POSIX with Linux names, getrandom), the
two language changes approved, L18 corrected (the callback rule follows where the type comes from).

Done 2026-12-01 (2): L19 System over POSIX (libraries `b7f976c`), callback boundary by type origin (`a2d6ca233`),
lib-188 (`597ebf6`, `f0c349fd9`), cpp-pch pruning (`2e1b485cd`), Windows leftovers swept in both trees (`5c056ce28`,
libraries `08842ce`), 28 ported regression cases in the baseline.

1. [V] Done 2026-12-01 (4): the thirteen ported cases that did not build (lib-043, 078, 095, 097-large, 100, 102,
   142, 169, 189, 190, 191, 348, 382) are in the baseline; lib-097-large runs with the long time limit. Causes:
   - NS3020 on `Spans.OfRange<byte>(array, ...)`: a closed generic specialization published by Core keeps the
     Unknown escape summary of every generic specialization, and the frame check named the slot of the array local
     instead of its value. A dynamic array passed by value hands over its heap block: `heapArrayValueArgument`
     (EscapeAnalyzer.cpp) skips that case; a variable-length array and the address of a local stay rejected
     (`linux.diagnostic.array-argument-escape`). Fixed lib-095, 097-large, 100, 102, 189, 190, 191, 348.
   - The other diagnostics follow the compiler's current conservative rules (docs 04/07 of the Windows tree's
     `docs/3.0/main-fixes`, the borrowed field view rule, the unknown contract rule); the cases' Linux copies were
     adapted without changing what they test: lib-078, 142, 382 keep each library object in its own method (an
     object destroyed earlier in the same method was exposed to unmodelled library code); lib-043 keeps each token
     view in its own block; lib-169 passes the literal views at each call instead of through locals (TryExchange
     publishes Unknown for its view parameters).
     Owner decision 2026-12-02: lib-169 stays as it is; it relies on the check being syntactic (a view passed
     inline at the call is never judged by a slot).
   - ctest -j8 322/322, `ctest -L regression` 224/224.
   - Open: views (`Span`) held in locals are judged by their slot too; the view root does not see `stackalloc`
     (a span over `stackalloc` returned through a local compiles), so it cannot be used to accept them.
2. Left by the sweep (see the session section): `.lib` names of NativeSharp static archives (libraries build script
   and every project), runtime operation names shared with Core (`__nativesharp_wait_for_handle_timeout`,
   `...filetime`), the cross-process cache lock (`CacheEntryLock` is in-process only), `isRegCallWin64` naming,
   the stdlib `Process.Run` Windows command line rules and priority classes, ConsoleUtils `DrawCells` ignoring failed
   writes and a resize before the first `ReadInput`.
3. Owner decisions pending: the `win64` (`ms_abi`) calling convention keyword, case-insensitive `extern C from`
   library names and module identities (language rules), the view over `stackalloc` returned through a local
   (`LANGUAGE-CHANGES.md` 3).
5. After parity, in this order: AddressSanitizer for Linux (compiler-rt), a debugger test (gdb or lldb over the
   DWARF), self-hosting on Linux, packaging and installation for Linux.
4. 512-bit SIMD carriers are verified in the assembly only; run the probe on a machine with AVX-512 (none here).
