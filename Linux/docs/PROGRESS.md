# Linux compiler: progress

Legend: [V] verified, [I] inferred, [NV] not verified.

## Done

- [V] `Linux/` created as an exact copy of the `Win64/` build inputs at `9ccc3d35c`; `Win64/` unchanged.
- Linux work of `linux-clean` applied in `Linux/` (see ARCHITECTURE.md). One conflict with Windows commits after
  `cb67d3bf8` (`src/Driver/DriverArtifactGeneration.cpp`): the Windows product generation stays in the Windows box
  of the copy, as in `linux-clean`.

## Next

1. Validate the build: runtime probe 91/91 at O0-O3, Core O0-O3, stdlib O0, examples matrix equal to the
   baseline, regression cases.
2. Remove the Windows box from `Linux/`.
3. Libraries for Linux (System, Diagnostics, ConsoleUtils, Math, Net, Transfer).
4. SysV classification of records passed by value (G6).
