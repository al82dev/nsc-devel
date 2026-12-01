# SF1 - Silent failure after a failed C/C++ template or macro deduction

## Problem

A project compilation ended with exit code 1 and printed no diagnostic. The last line of the output was the syntax
progress (`[n/N] Compiling ...`), which only means that the sources were read.

## Cause

`ProjectCompilation::compileProjectMethodBodies` analyzes the bodies once, records the calls that need Clang to deduce
C++ template arguments or to expand a C/C++ function-like macro (T13-005, T19-003), deduces them and analyzes the
bodies again. The diagnostics of the first analysis are provisional: they are discarded and replaced by the second
analysis or, when the deduction fails, by the rejections of the deduction.

The deduction ran while the provisional diagnostics were still in the engine. In the observed run the first
analysis reported 100 errors, the default error limit of `DiagnosticEngine`, so every later report was suppressed.
The deduction then failed and its 10 rejections ("Clang cannot expand the C/C++ function-like macro ... with the
argument types of this call") were suppressed too. The recovery code discarded the provisional diagnostics and kept
the rejections, which were empty, so the phase returned `false` with no error diagnostic and no message. The driver
prints only a non-empty message or error diagnostics, so nothing was printed.

The failure is independent of the memory growth corrected by PF2: with the memory fixed, the run reproduced the
same silent exit after the `method-bodies` phase.

## Correction

- `src/Frontend/ProjectCompilation.cpp`, `compileProjectMethodBodies`: the provisional diagnostics are removed before
  the deduction, so its rejections are reported against the diagnostics that are kept and cannot be suppressed by the
  provisional ones. The final diagnostics are the same as before whenever the limit was not reached.
- Every compilation phase records its name when it starts (`ProjectPhaseTimer`, `ProjectCompilation::startedPhase_`).
  `ProjectCompilation::describeUnreportedFailure` describes a failure that left no message and no error diagnostic:
  `internal error: the compilation failed during phase '<phase>' without reporting a diagnostic`.
- The driver calls it wherever a project compilation fails (`DriverArtifactGeneration.cpp`,
  `DriverLibraryCommands.cpp`, `DriverProjectActions.cpp`, `DriverImplicitProject.cpp`), so a future failure of this
  kind names its phase instead of ending silently. Dump actions still print their output first.

## Evidence

Before: exit code 1, no output after the syntax progress. With only the phase report: `nsc: error: internal error:
the compilation failed during phase 'method-bodies' without reporting a diagnostic`. With the correction: exit code 1
with the 10 rejections, each with its source location and a note giving the reason.
