# TR1 - Tracing the C++ definitions NSC asks Clang to emit

## Purpose

A crash inside Clang while NSC emits C++ definitions ended the process with no message. The last phase named by
`--verbose` was `llvm-object-generation`, and the failing step could not be found without a debugger.

## Correction

- `src/Driver/DriverArtifactGeneration.cpp`: the steps after LLVM object generation are measured phases
  (`cpp-implicit-lifetime-objects`, `c-static-inline-objects`, `c-implementation-objects`, `cpp-inline-objects`,
  `complete-code-generation`), so `--verbose` and `--time` name the step that fails.
- With the environment variable `NSC_TRACE_CPP_EMIT=1`, each step is written to stderr and flushed at once, with the
  prefix `-- NSC cpp-emit:`. This includes the header of each session, every requested definition before Sema
  instantiates it and before the code generator receives it, every deferred definition, the generation of the
  translation unit, and every Clang module before LLVM compiles it. The last line before a crash names the
  definition being processed.
