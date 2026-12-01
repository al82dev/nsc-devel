# CL1 - Location of an unresolved call in HIR

## Problem

When the semantic phase left a call without a selected method, HIR reported
"Stage 34 requires a resolved Stage 27 method call" with no file, line or column, so the failing call could not be
found in a large project.

## Correction

`HirCallFrameLowering.cpp` (`initializeOrdinaryCallFrame`) and `HirCallLowering.cpp` set `lastErrorRange_` to the
call's source range before failing, so `ProjectCompilation::compileProjectOopHir` prefixes the error with
`file:line:col`.
