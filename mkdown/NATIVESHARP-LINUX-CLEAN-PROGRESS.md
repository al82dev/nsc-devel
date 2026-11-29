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

## Next

2. Architecture, step 3: archive, executable, library and runtime interfaces; move the rest of the Windows box.
3. Linux box: target layer, runtime, ELF verification, linker and static toolchain, GNU archives, driver,
   landing pads and panics, ThinLTO, temporary names, project paths (from `nativesharp-linux`).
4. Libraries: per-platform items in `.nsproj`; Memory, Jobs, Logging, Path; then System, Diagnostics,
   ConsoleUtils, Math, Net, Transfer.
5. G6: System V classification of records by value.
6. G7: script that finds platform `#if` in common code; Windows box identical to the base; architecture document.

## Blocked

(none)
