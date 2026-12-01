# DR1 — A field whose record cannot be imported defers its record

## Problem

Importing a C++ header failed for the whole project with

```
nsc: error: C field record dependency is unavailable: Module::Outer+Inner+Storage
```

A public class `Outer` declares a private class `Inner`, which declares a private `struct Storage` and an anonymous
union `{ unsigned index; Storage storage; }`. The trivial unnamed records of a C++ record are imported as
C carriers (T19-004), so the union became a C record whose field `storage` needs `Storage`. A record nested
in a private record is not imported (T19-005 requires every enclosing level to be public), and the dependency walk
of C records turned the missing dependency into a fatal error.

## Correction

In `selectExperimentalCppRecordTypesForCompilation`, a C record whose field type is not among the importable
records gets `deferredImportError` ("C field record dependency is unavailable: ...") instead of failing the
compilation. The record keeps its name and fails only where a program uses it, as any deferred record. A group
already deferred is not walked again. A dependency of a record that was not selected keeps the fatal error.

## Verified

Built with the development compiler and run: a program using a C++ library whose public class has that shape
(construction, indexer, a call through a pointer to an abstract class, member reads) compiles and runs (exit 0).
