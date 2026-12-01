# PF2 - Shared candidates of C/C++ function demands

## Problem

Compiling a project with C/C++ references that reach the C++ standard library grew the memory of `nsc` without
bound during the `members` phase, until the machine ran out of memory (more than 50 GiB were observed). After the
growth, the compilation also stayed for minutes in the same phase before reaching the method bodies.

## Cause

A C/C++ function demand is recorded per call site, including every operator expression, which is looked up in the
namespaces associated with its operands (T10-016). A project of 170 files produced about 80,000 demands, and an
operator demand reaches overload sets such as `std::operator+` or `std::operator()`, with 50 to 220 candidate groups
each.

1. `selectCppSemanticDemands` ran the lookup of a project and qualified name again for every demand and stored a full
   copy of the candidate groups, each one holding a complete `NamespaceFunctionSymbol`, in every result. Measured: about
   48 groups per result, 400,000 groups after 8,000 of the 80,000 demands, and memory growing by about 250 MB per 1,000
   demands (from 1.3 GB to 13.7 GB in about a minute before the run was stopped).
2. `materializeCppDeferredFunctions` created a deferred candidate per call site and unprojected declaration, each with
   its own copy of the `CppFunctionDeclaration`: 589,433 candidates and 2.7 GB more, kept for the whole compilation.
3. The frontend then checked each deferred candidate by scanning every demand and by querying the file system twice
   per candidate (`std::filesystem::equivalent`), and the call analysis scanned every deferred candidate for each call.

The memory was not retained by Clang sessions, the imported type inventory or the parallel workers: they stayed below
1.4 GB. It came from the per-call-site copies.

## Correction

- `CppSemanticDemandCandidates::candidates` is a `std::shared_ptr<const CppSemanticFunctionGroups>`.
  `selectCppSemanticDemands` looks up each project and qualified name once and every demand that reaches it shares
  that result, including a deferred conflict. The results per demand, their order and their provenance are unchanged.
- `CppDeferredFunctionCandidate::declaration` is a `std::shared_ptr<const CppFunctionDeclaration>`.
  `materializeCppDeferredFunctions` creates one shared copy per inventory declaration.
- `ProjectCompilationSnapshots.cpp`: the check of the deferred candidates indexes the demands by call syntax and
  checks each declaring project file and reference once.
- `ProjectNamespaceFunctionModel::setCppDeferredFunctions` keeps the candidates grouped by call syntax (stable order
  within a call), and `cppDeferredFunctionsFor(syntax)` returns the candidates of one call. `CallAnalyzer` and
  `OperatorExpressionAnalyzer` use it instead of scanning every candidate.
- The projected functions are copied once per distinct symbol from the shared groups.
- `tests/unit/CppClangSessionTests.cpp` follows the new member types.

No candidate, conflict or diagnostic is dropped and no limit was added.

## Evidence

Same project, development build:

| Point | Before | After |
| --- | --- | --- |
| After demand selection | above 13.7 GB and growing | 1.39 GB |
| After deferred materialization | not reached | 1.68 GB (+0.29 GB) |
| Check of deferred candidates | minutes | 0.5 s |
| Peak working set of the whole run | not reached | 1.69 GB |
| Total time to the method bodies | not reached | about 170 s |
