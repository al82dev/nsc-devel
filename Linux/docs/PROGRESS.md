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
- Build note: a static host build needs `-DZLIB_LIBRARY=/usr/lib/x86_64-linux-gnu/libz.a` and
  `-Dzstd_LIBRARY=/usr/lib/x86_64-linux-gnu/libzstd.a`.

## Next

1. Remove the Windows box from `Linux/`.
2. Libraries for Linux (System, Diagnostics, ConsoleUtils, Math, Net, Transfer).
3. SysV classification of records passed by value (G6).
