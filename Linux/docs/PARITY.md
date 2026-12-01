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

Measure 1 (2026-12-02, `linux-compiler` after the copy; build `/root/nsc-build-linux-compiler`, `-j10`):

| Area | Tests | Pass | Fail | Not run | n/a on Linux |
|---|---:|---:|---:|---:|---:|
| language service | 8 | 3 | 5 | 0 | 0 |
| language (T00-T45 contracts and fixtures) | 165 | 64 | 101 | 0 | 0 |
| bug triage | 12 | 3 | 9 | 0 | 0 |
| integration scripts | 176 | 74 | 102 | 0 | 0 |
| manifest cases (tests/cases) | 1 | 0 | 1 | 0 | 0 |
| self-hosting | 63 | 4 | 59 | 0 | 0 |
| cc1 fixtures | 73 | 20 | 53 | 0 | 0 |
| SDK | 64 | 24 | 16 | 24 | 0 |
| stages | 150 | 74 | 76 | 0 | 0 |
| items | 92 | 43 | 49 | 0 | 0 |
| compiler | 124 | 94 | 12 | 18 | 0 |
| driver, diagnostics and debug | 45 | 30 | 10 | 5 | 0 |
| frontend, IR and backend units | 132 | 74 | 58 | 0 | 0 |
| **total** | **1105** | **507** | **551** | **47** | **0** |

"Fail" includes the 95 copied tests whose executable does not build yet. The binary-current guards (one per test
executable, 459) are infrastructure and are not counted.

## Not run yet

- `compiler-suite` (the `nsc_component_tests` project of `tests/compiler-suite`): copied, not registered yet (it is
  a project of its own, configured with the selected nsc, its generated identity header and the LLVM C library).
- `performance` (corpus baselines of `tools/nsc_performance_baseline.py`) and `conformance` beyond the T00 contract
  that `nsc.language.t00.*` reads: copied, not registered yet.
- `selfhost`: the self-hosting tests (`nsc.selfhost.*`) build the NativeSharp compiler written in NativeSharp, which
  is the later step "self-hosting on Linux"; they are registered and fail until then.

## Adaptations of copied tests

Only Windows mechanisms are adapted; a test that fails is a compiler defect until shown otherwise.

- A0, C runtime names: `tests/support/LinuxPortability.h` is included first in every test executable and gives
  `_putenv_s`, `_dupenv_s`, `_dup2` and `_getpid` their POSIX meaning; the sources are unchanged.
- A1, object format and target: COFF object checks become ELF object checks (`CoffObjectVerifier` →
  `ElfObjectVerifier`, machine 0x8664 → 62, EM_X86_64) and `LlvmTargetMachine::createWindowsX64` →
  `createDefaultX64` (the x86-64 Linux target). Files: - `tests/unit/GenericInliningTests.cpp` - `tests/unit/ForceInlineModifierTests.cpp` - `tests/unit/Stage45LlvmWin64EhBasicTests.cpp` - `tests/unit/Item389NativeSanitizerTests.cpp` - `tests/unit/Stage54_4MonitorTests.cpp` - `tests/unit/MainArgumentsEntryFixture.cpp` - `tests/unit/CppClangSessionTests.cpp` - `tests/unit/LlvmOptimizationTests.cpp` - `tests/unit/Stage42DelegatesEventsTests.cpp` - `tests/unit/Stage41ArraysStringsCoreTests.cpp` - `tests/unit/NativeSharpT05OperatorTraitTests.cpp` - `tests/unit/LlvmCodeGenerationTests.cpp` - `tests/unit/IntegratedAssemblyMirTests.cpp` - `tests/unit/MacroAOopTests.cpp` - `tests/unit/Stage45NativeExceptionRuntimeTests.cpp` - `tests/unit/Stage38PropertiesIndexersOperatorsTests.cpp` - `tests/unit/Stage44GenericsMonomorphizationTests.cpp` - `tests/unit/NoInlineModifierTests.cpp` - `tests/unit/Stage35RecoveryTests.cpp` - `tests/unit/Stage51CompleteStringTests.cpp` - `tests/unit/Stage53_2EnvironmentTests.cpp` - `tests/unit/Stage52_3ForeachTests.cpp` - `tests/unit/Stage39RttiCastsTests.cpp` - `tests/unit/PreStage56UtilitiesTests.cpp` - `tests/unit/Stage52_4OwnedCleanupRuntimeTests.cpp` - `tests/unit/Stage36RecoveryTests.cpp` - `tests/unit/Stage37StaticInitializationTests.cpp` - `tests/unit/Stage53_1TimeTests.cpp` - `tests/unit/Stage53_3FilesystemPathsTests.cpp` - `tests/unit/Item363CpuFeatureSelectionTests.cpp` - `tests/unit/Stage45TypedCatchRttiTests.cpp` - `tests/unit/Stage54_1ThreadsTests.cpp` - `tests/unit/Stage53_2bEnvironmentVariablesTests.cpp` - `tests/unit/Stage55_1ProcessTests.cpp` - `tests/unit/Stage40StructValueAbiTests.cpp` - `tests/unit/ProjectOopLoweringTests.cpp` - `tests/unit/Stage52_2VarKeywordTests.cpp` - `tests/unit/Stage54_3MutexTests.cpp` - `tests/unit/ProjectOopAddressSanitizerTests.cpp` - `tests/unit/Stage53_4FilesystemPathsCierreTests.cpp` - `tests/unit/Stage53_5CommandLineArgsTests.cpp` - `tests/unit/Stage55_3DiagnosticsTests.cpp` - `tests/unit/WindowsRuntimeTests.cpp` - `tests/unit/Stage51EnumOopSupportTests.cpp` - `tests/unit/Stage43LambdasClosuresTests.cpp` - `tests/unit/Stage45LlvmCleanupFuncletTests.cpp` - `tests/unit/Stage54_5SyncPrimitivesTests.cpp` - `tests/unit/Stage55_2HardwareTests.cpp` - `tests/unit/Stage52_1GenericCollectionsAdditionsTests.cpp` - `tests/unit/Stage53_3bFilesystemPathsContentTests.cpp` - `tests/unit/Stage52GenericCollectionsCompilerFixesTests.cpp` - `tests/unit/Stage53_6DirectoryEnumerationTests.cpp` - `tests/unit/Stage54_2AtomicsTests.cpp` - `tests/unit/StructInterfaceInliningTests.cpp` 
- A2, linker: NSLink is optional for the harness link cases (`tests/harness/nsc_test/command.py`); Linux products are
  linked by the LLD inside nsc.
- A3, runtime: there is no separate runtime archive or import library directory on Linux (the runtime is embedded);
  the variables that named them are empty.
- A4, tools: AddressSanitizer runtime `libclang_rt.asan.so` of the Clang tree instead of the Windows DLL; NSLink named
  `nslink`; no reference examples checkout (the tests that need it are skipped by their own condition).
- A5, libraries: the NativeSharp libraries are the Linux tree of the libraries checkout (`NSC_LIBRARIES_SOURCE_ROOT`
  is set to it for every test); the forwarding projects of `Linux/lib` point at `Linux/stdlib` of that checkout.
- A6, binary fixture: `tests/integration/operator_in_legacy_escape_fixture/Producer.lib` (a Windows COFF archive) is
  not copied; the ten integration scripts that read it fail until a Linux producer is built by the test.
- A7, builder runs: the language contracts and bug triage reproducers, which the Windows tree runs from its builder
  tool, run through `tests/scripts/real_program.py` (PIE and static, O0-O3, exit 42).
