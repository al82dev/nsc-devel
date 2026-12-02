# Functional parity with the compiler suite

The owner's priority of 2026-12-02: measure the Linux compiler against the complete compiler suite of the Windows
tree. The suite is copied into `Linux/tests` and registered in CTest by `tests/CompilerSuite.cmake`; this table is
updated every session.

## How it runs

    cmake --build <build folder> --target pruebas      # the test executables (not part of the default build)
    ctest --test-dir <build folder> -C Parity -L parity -j10 --output-junit parity.xml
    python3 tools/parity_report.py --junit parity.xml --status tests/baselines/parity-status.tsv

- Every copied test belongs to the `Parity` configuration and has the label `parity`; the default `ctest` run and
  `ctest -C Long` are unchanged.
- `tests/CompilerSuite.cmake` is the Linux copy of the Windows tree's CTest block for individual test executables
  (`Win64/CMakeLists.txt`, the branch with `NSC_TEST_INFRASTRUCTURE_V2` off): the executables `nsc_stage*`,
  `nsc_item*`, `nsc_language_*` and the rest, the Python integration scripts and the CMake verification scripts.
  Below it come the manifest cases (`tests/cases` through `tests/harness`, as the Windows tree's v2 harness
  registers them), the language contracts (`tests/language`) and the bug triage reproducers (`tests/bug_triage`).
- Copied folders: `tests/unit`, `integration`, `cases`, `compiler-suite`, `interop_contract`, `language`,
  `conformance`, `performance`, `bug_triage`, `selfhost`, `harness`, `fixtures`, `support`; the CMake
  verification scripts in `Linux/cmake` and the tools they run in `Linux/tools`; the example projects they build
  in `tests/examples`. Nothing of the suite reads the Windows tree.
- `tests/baselines/parity-status.tsv` lists the tests that are not in the run: Windows mechanisms that were not
  copied (n/a, with their Linux destination) and copied tests whose executable does not build yet (counted as
  failures).

## Table

Measure 5 (2026-12-02 (3), after round 5 points 1 and 2 and the Linux specification; build
`/root/nsc-build-linux-compiler`, `-j10`; the binary-current guards are not counted):

| Area | Tests | Pass | Fail | Not run | n/a on Linux |
|---|---:|---:|---:|---:|---:|
| language service | 8 | 7 | 1 | 0 | 0 |
| language (T00-T45 contracts and fixtures) | 165 | 162 | 1 | 0 | 2 |
| bug triage | 12 | 12 | 0 | 0 | 0 |
| integration scripts | 176 | 166 | 7 | 0 | 3 |
| manifest cases (tests/cases) | 1 | 0 | 1 | 0 | 0 |
| compiler-suite | 118 | 78 | 40 | 0 | 0 |
| self-hosting | 63 | 6 | 57 | 0 | 0 |
| cc1 fixtures | 73 | 72 | 1 | 0 | 0 |
| SDK | 64 | 45 | 1 | 15 | 3 |
| stages | 150 | 131 | 19 | 0 | 0 |
| items | 92 | 84 | 6 | 0 | 2 |
| compiler | 124 | 105 | 5 | 14 | 0 |
| driver, diagnostics and debug | 45 | 35 | 0 | 5 | 5 |
| frontend, IR and backend units | 134 | 127 | 6 | 0 | 1 |
| **total** | **1225** | **1030** | **145** | **34** | **16** |

- Without self-hosting: 1024 of 1146 applicable tests pass, 89.4 % (measure 4: 1015, 88.6 %). About 50 of the
  failures are in code identical in both trees ("probably failing on Windows too" below, the 22 controllers stopped
  by the suite's own CSV data); without them the Linux distance is near 93 %. They count as failures until
  `/root/nsc-linux-work/win64-ctest.xml` exists and is crossed with this measure (owner decision (c)).
- `nsc.item375.work-stealing` times out: its O1 program hangs on Linux (measures 3, 4 and 5); a Linux runtime
  candidate for point 3.
- Measure 4: without self-hosting 1015 of 1146 applicable tests pass, 88.6 % (goal before step 5: 95 %).
  Several failures are counted although the owner asked not to count them as Linux distance until confirmed on
  Windows: the in-process library metadata (stage tests), the missing diagnostics and the other items marked
  "probably failing on Windows too" below.
- Measure 3: 886 of 1105.
- Measure 1 (the copy as it came): 507 pass, 551 fail (95 of them did not build), 47 not run, of 1105.
- "n/a on Linux": Windows mechanisms that were not copied, listed with their Linux destination in
  `tests/baselines/parity-status.tsv`.
- Self-hosting (57 failures): the NativeSharp compiler written in NativeSharp, built and compared by these tests, is
  the later step "self-hosting on Linux".
- Stages (48 failures): 12 stage 53-55 tests compile their packaged example in process, and in process the library
  references' metadata is not imported ("unknown namespace 'NativeSharp.Core'"), while nsc builds the same project;
  under investigation. The other stage failures are listed by `tools/parity_report.py --output`.
- Not run: tests that skip themselves (exit 77) for a missing optional input (an AddressSanitizer runtime, a
  reference corpus), as on Windows.

## Not run yet

- `compiler-suite` and `performance` are registered since measure 4 (`c5db027bd`); `conformance` has only the T00
  contract, which `nsc.language.t00.*` reads.
- `selfhost`: the self-hosting tests (`nsc.selfhost.*`) build the NativeSharp compiler written in NativeSharp, which
  is the later step "self-hosting on Linux"; they are registered and fail until then.

## Examples (owner's point 2)

`linux.examples.projects` and `linux.examples.projects.static` (`tests/scripts/examples_projects.py`, baseline
`tests/baselines/examples-projects.txt`) run the 63 examples of the Windows tree's `examples/` that are not tutorials
and do not call Windows APIs, at O0-O3: 60 project folders and 3 single files, copied to `tests/examples`. The two
that call Windows APIs were not copied: `project_demo_ventana` (a window through user32/gdi32) and
`project_stage56_c1` (kernel32 imports). The 23 tutorials stay in `linux.examples`.

- A program is built and run; its exit code, line count and output digest are the baseline.
- 27 examples are compiler fixtures without `Main` (the stage projects the stage tests compile); their LLVM is
  generated and verified at each level instead (`--verify-project-oop-llvm`).
- Expected failures in the baseline: `hello.ns` uses `extern C` outside a class, which the language rejects;
  `project_foreach_negative_test` is a negative example.
- Exit codes that are not 0 by design: `return_42.ns` and the `project_repro_*` programs return their checked value;
  `project_stage53_5` expects the 7 arguments its stage test passes; `project_stage53_3` checks Windows path rules
  (`C:\Users\...`) and exits 1 on Linux paths; `project_stage53_1` is recorded as timing-dependent (its Stopwatch
  check measures a loop the optimizer removes). `project_stage52` aborts (see the defects).

## Adaptations of copied tests

Only Windows mechanisms are adapted; a test that fails is a compiler defect until shown otherwise.

- A0, C runtime names: `tests/support/LinuxPortability.h` is included first in every test executable and gives
  `_putenv_s`, `_dupenv_s`, `_dup2` and `_getpid` their POSIX meaning; the sources are unchanged.
- A1, object format and target: COFF object checks become ELF object checks (`CoffObjectVerifier` →
  `ElfObjectVerifier`, machine 0x8664 → 62, EM_X86_64) and `LlvmTargetMachine::createWindowsX64` →
  `createDefaultX64` (the x86-64 Linux target). 54 files of `tests/unit` (those that used
  `CoffObjectVerifier` or `createWindowsX64`).
- A2, linker: NSLink is optional for the harness link cases (`tests/harness/nsc_test/command.py`); Linux products are
  linked by the LLD inside nsc.
- A3, runtime: there is no separate runtime archive or import library directory on Linux (the runtime is embedded);
  the variables that named them are empty.
- A4, tools: AddressSanitizer runtime `libclang_rt.asan.so` of the Clang tree instead of the Windows DLL; NSLink named
  `nslink`; no reference examples checkout (the tests that need it are skipped by their own condition).
- A5, libraries: the NativeSharp libraries are the Linux tree of the libraries checkout (`NSC_LIBRARIES_SOURCE_ROOT`
  is set to it for every test); the forwarding projects of `Linux/lib` point at `Linux/stdlib` of that checkout.
- A6, binary fixture: `tests/integration/operator_in_legacy_escape_fixture/Producer.lib` (a Windows COFF archive) is
  not copied; the two scripts that name it (`operator_in_legacy_escape.py`, `operator_in_provenance_vistas.py`) only
  need its metadata and pass; the other scripts build their producers themselves.
- A7, builder runs: the language contracts and bug triage reproducers, which the Windows tree runs from its builder
  tool, run through `tests/scripts/real_program.py` (PIE and static, O0-O3, exit 42).
- A8, exit status: `std::system` returns the exit code on Windows and the wait status on Linux; the copied sources
  that do not decode it call `nsc_linux::system` (`LinuxPortability.h`), which returns the exit code, or 128 plus
  the signal (129 files of `tests/unit`).
- A9, renamed target helpers: the language and target helpers that the sweep of 2026-12-01 renamed keep their meaning
  under their Linux names (`computeWindowsX64AggregateLayout` → `computeAggregateLayout`, `...VariantLayout`,
  `canonicalWindowsModuleIdentity` → `canonicalModuleIdentity`, `TargetInfo/TargetDataLayout::WindowsX64` →
  `DefaultX64`; 9 files). `<algorithm>` is included first (the Windows C++ library reaches it through other headers)
  and `tests/support/linux-include/process.h` stands in for the Windows header.
- A10, harness: the manifest harness and many integration scripts required the Windows tree's isolated `A:` drive;
  on Linux they require an existing absolute folder (`tests/harness/nsc_test`, the integration scripts that the
  notes list). Gates that refused to run off Windows were removed where the subject is not Windows; `.exe` names,
  `ctypes.WinDLL`, Windows import libraries and Windows EH IR shapes (`cleanuppad`/`catchswitch` → `landingpad`/
  `cleanup`/`resume`, with the same cleanup calls) were replaced by their Linux forms. No assertion about compiler
  behavior was removed. Per-script notes: `/root/nsc-linux-work/parity-port/notes-i1.md`, `notes-i2.md`.
- A11, target strings in manifest cases: `0x8664` → `x86-64 (62)`, `x86_64-pc-windows-msvc` →
  `x86_64-unknown-linux-gnu`, `flavor: Windows COFF/PE` → `flavor: ELF`, `PE executable emission` → `executable
  emission`; the `nsc.emit-exe` source imports `getpid` from libc instead of `GetCurrentProcessId` from kernel32.
- A12, relocation: the example projects moved one folder deeper (`tests/examples`); the paths of the tests that read
  them and the forwarding project of `project_stage56_c8` follow. The book examples are copied to
  `tests/book_examples`.
- A13, Windows-target APIs in 31 test executables: PE → `ElfExecutableVerifier`, COFF archives →
  `ElfArchiveVerifier`/`TargetArchiveVerifier`, DLL → shared library (`--emit-project-oop-so`), the Windows runtime
  IR checks → the Linux runtime's real calls (pthread, futex, `shm_open`, `_Unwind_RaiseException`, `write`),
  programs that ran under Wine run natively; MSVC volatile, Windows ARM64, PDB, SEH funclets and the Win64-only
  helpers are removed from the copies with a `// Linux:` comment each. Registrations: `restored` part of
  `CompilerSuite.cmake`; helpers in `tests/support/LinuxParity.h`; per-file notes in
  `/root/nsc-linux-work/parity-port/notes-c1*.md`. The runtime ABI fingerprint of `nsc.item400` is the Linux
  contract's (`4235113313b990cd`, after the C convention label became `sysv-c`).
- A14, environment: every suite test gets `NS_LIB_ROOT` and `NSC_CORE_LIBRARY_ROOT` (the stdlib of the
  `linux.stdlib.O0` setup, as the Windows harness sets its installed library root) and, unless it names its own,
  `NSC_TEST_CORE_BINARY` (that stdlib's Core).
- A15, compiler-suite: the per-case adaptations S1-1 to S1-24 of `tests/compiler-suite` are listed in
  `/root/nsc-linux-work/parity-port/notes-s1.md`. S1-24 (2026-12-02): the overflow sequence of TF-TGT-140/144
  overflowed only under the MSVC rule that a change of allocation size opens a new unit; System V packs its one-bit
  fields into two bytes, so on Linux the same unit sizes are used with full widths, which overflow the sequential
  extent.

## Compiler defects found by the suite

Fixed in this round (the copied test passes):

- The compiler ran its frontend and lowering on the 8 MiB stack of Linux threads; a 20000-term expression ended it
  with SIGSEGV in a compilation worker. nsc now runs on a 128 MiB stack, the default of its worker threads too
  (`src/nsc/Internal/CompilerThreadStack.cpp`), as the Windows compiler links with `/STACK:128MB`
  (`nsc.compiler.llvm-lowering-boundaries`).
- The executable report lacked the artifact cache and ThinLTO counters that the other products print, and named every
  executable static (`nsc.integration.async-future-factory-binary`).
- `compilerExecutablePath()` returned nothing on Linux, so installed packages beside nsc were never found; it reads
  `/proc/self/exe` (`nsc.integration.standard-package-resolution`).
- Package restore and generated-project staging used fixed names instead of the process id; two restores of a
  project shared their staging folder (`nsc.sdk.package-restore-changed-source`).
- The shared libraries of referenced packages were not copied beside the executable that needs them
  (`nsc.sdk.package-mixed-runtime`).
- `--emit-project-oop-so` wrote no C header; it writes `lib<name>.h` and reports `host-header:` (stage48_1/3/4).
- A shared library whose public surface is only metadata (enums, generic types, interfaces) was refused; its version
  script now has only `local: *;` (`nsc.stage46.native-libraries`).
- Every referenced shared library became a `DT_NEEDED` entry even when unused; references are linked `--as-needed`,
  as the Windows compiler imports only the DLLs a program uses (`nsc.stage46.native-libraries`).
- The runtime ABI manifest and the library ABI report named the C convention `win64-c` on Linux; they say `sysv-c`
  (NativeSharp's own convention keeps the name `native-win64`, L10) (`nsc.item400.runtime-abi-contract`).
- `LinuxExecutableBuilder` created a missing output folder; it refuses it, as the Windows builder does
  (`nsc.windows-linker`).

Open, same code as the Windows tree: **probably failing on Windows too, to confirm (owner)**; they are not counted as
Linux distance until the owner confirms the Windows result:

- `public borrowed R Get() { return f; }` over an owned field is accepted (L-044 `ownedThisField` rule), the tests
  expect "borrowed return requires a borrowed value" (`nsc.compiler.owner-reassignment-borrow-boundaries`,
  `nsc.compiler.callable-iteration-and-place-boundaries`).
- The bit-field address diagnostic wording differs from the test's (`nsc.compiler.library-antecedent-boundaries`).
- A named constant as a default parameter value and a conditional over two sibling classes are accepted
  (`nsc.compiler.generic-member-and-macro-boundaries`, `nsc.compiler.assignment-and-call-boundaries`).
- A borrowed view of an owner field stays alive while the field is overwritten through a computed receiver
  (`nsc.integration.operator-computed-receiver-vistas`).
- NS3020 on a heap array pointer stored in static storage after a pointer cast (`nsc.sdk.shared-control-storage`).
- The test's parser of the API surface reads 10 fields where `LibraryApiDiff.cpp` writes 11
  (`nsc.integration.binary-shared-view-tuple`).
- Two manifest cases expect output that the current compiler no longer produces in either tree
  (`nsc.dump-llvm-phi`: no `phi i32` at O0; `nsc.stage35-recovery.mir-dump`: a `raii` local is not deleted
  explicitly since `9f6dff63d`).
- Four checks of `nsc.project-oop-lowering` (a delete with three frees, the async poll throw rewrite, two compound
  property/indexer orders) and `nsc.stage54-2.atomics` compiled in process without its library metadata.

- The in-process compilation (`ProjectCompilation::compileProjectMethodBodies` without the driver) does not import
  the metadata of library references: only the driver calls `configurePrecompiledModules`, in both trees. 13 stage
  tests (stage51, 52-1, 52-3, 53-x, 54-x, 55-x) check their packaged example that way.
- `tests/examples/project_stage52` aborts with "double free detected" in the destructor of a
  `Dictionary<int, string>` after `TryGetValue(1, outSlot)` and `delete[] outSlot`: either the `TValue : copy` store
  into the slot shares the string with the dictionary or the example deletes a value it does not own. No Windows test
  runs this program (its tests only lower it), so it is probably latent there too; the examples baseline records the
  abort (exit 134) until it is resolved.

Not implemented on Linux yet: AddressSanitizer (`--sanitize-address`, owner step 4): the ASan tests fail or are
not built.

Found by the fourth pass (compiler-suite and the remaining stage/item/driver adaptations), open:

- Linux-only, all fixed: a referenced `.so` was copied beside the executable under its file name, not its soname
  (`c3edf658e`). Fixed in round 5, point 1:
  - The executable report prints `debug-information:`, `link-time-optimization:` and `incremental-link:`, and the
    per-unit lines of `--time` (item390, item391).
  - `--incremental-link` is implemented (item392): `LinuxExecutableBuilder` keys the link on the compiler build
    (its LLD links in process), the link options, the files of the system toolchain and the contents of every
    object and library, writes the key to `<output>.nslinc`, and keeps a verified executable of the same key
    without linking it again (`incremental-link: hit`); a restored compilation bundle is also a reuse. The seed of
    a missing executable no longer fails (libstdc++ reports a missing file through the error code).
  - `--verify-library-artifacts` on a `.so` reports unexpected exports besides missing ones, as the Windows tree
    does for the DLL export table (stage48_2).
  - `Linux/CMakeLists.txt` runs `install(SCRIPT cmake/VerifyInstalledNativeSharp.cmake)`, which names `bin/nsc`;
    `cmake --install --prefix` verifies the installed layout and writes its manifest (stage63).
  - The `layoutBitField` guards accept every allocation unit whose size in bits fits in 64 bits, as the contract
    says (TF-TGT-157).
  - Not in the list before: a zero-width bit-field under `#pragma pack` was aligned to the pack; Clang and GCC
    align it to its declared type on x86-64 System V and pack caps only the recorded alignment (TF-TGT-150, which
    was listed as "probably failing on Windows too"; the Windows tree lays it out by the MSVC rules).
- Round 5, point 2 (the compiler-suite defects the owner listed as real):
  - Fixed, artifact transactions (TB-BAS-067/083/086/088): Linux copied with `std::filesystem::copy_file`, which
    reports EINVAL for a directory on either side and loses the cause, and removed leftover siblings with
    `std::filesystem::remove`, which also deletes an empty directory that only occupies the name. Copies now use
    open/read/write/fsync (as CopyFileW and FlushFileBuffers in the Windows tree), errors carry the contract's
    category and the errno (`artifact staging copy failed for '<path>': permission-denied (errno 21)`), a seed of a
    source that is not a file fails with that error, and leftovers are removed with `unlink`, never a directory.
  - Fixed, C99 inline definitions (TF-INTEROP-443): an `inline`/`__inline` function of a C header without `extern`
    is not an external definition, and Clang emits its body only as available_externally, which it skips at -O0;
    the export of that body asks for that emission (the Windows tree gets the body through the MSVC inline rules).
  - Fixed, a C struct reached by a C and a C++ reference (TF-INTEROP-453): the C++ session names the typedef at
    global scope (`c:@T@LIM_FILE`, the C session `c:lim_file.h@T@LIM_FILE`), and Clang's ODR hashes of a C and a
    C++ record always differ, so the group was a conflict before the existing L-047 reconciliation could run. ODR
    hashes are compared within one language and the global typedef USR is accepted; same code in both trees.
  - Open, same code in both trees: a C++ class template specialization reached by two references
    (TF-INTEROP-406, `vec2<float>` with an anonymous union, and TF-INTEROP-425, `tvec3<float>` with constructors)
    is imported without its fields and constructors. Records inside a specialization get no ODR hash, so the L-018
    rule that keeps the value layout of one definition seen by several sessions does not reach them; 406 then
    returns the record as one integer instead of an SSE eightbyte (exit garbage) and 425 reports "struct has only
    an implicit parameterless constructor". A single reference builds and runs both.
- Probably failing on Windows too (same code), to confirm: the vectorcall HVA thunk reads a 4-byte-aligned slot with
  an aligned 16-byte load (item345 at O1+); t40 `out` of a class local, stage37 `global_dtors` vs
  `__nativesharp_at_exit`, item341 vs stage56.c1 (contradictory copied tests), stage50_3 inferred owner, freeze30 two
  dumps.
- The suite's own data, identical in both trees: `suite-case-allocation.csv` rows 1417-1419 lack their authority
  field (stops 22 controllers); TF-FRONT-537..544 and TF-LLVM-169..176 are registered but not in the inventory; the
  frozen runtime manifest has 99 symbols, both trees publish 102.
- `Linux/spec` is the Linux specification (owner decision of 2026-12-02 (3)): the language specification names
  `x86_64-unknown-linux-gnu`, System V x86-64, ELF executables (PIE or static), `.so` and `.a` (NS-TARGET-001),
  Itanium table EH (NS-EH-001) and System V aggregate passing (NS-ABI-001); the compiler contract replaces the
  Windows subsystem clause NSC-LINK-001 with the Linux link mode (PIE by default, `-static`/`StaticExecutable`,
  `-pie`) and names the Linux installation; the debug artifact contract describes DWARF in ELF instead of
  CodeView/PDB, case-sensitive prefix maps and `llvm-dwarfdump`/GDB/LLDB evidence. The conformance maps name the
  Linux files (`LinuxRuntimeBuilder.cpp`, `HirModelFacade.cpp`, `MirFunctionLowerer.cpp`; the Windows tree's map
  names `ProjectOopHirModel.cpp`/`ProjectOopMirModel.cpp`, which neither tree has). No language rule changed.
  stage60 and stage61 pass.
