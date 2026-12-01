# PF1 - Index of enum globals for function demands

## Problem

The record observation that runs at the start of the `names` phase spent minutes of CPU on projects whose C/C++
references declare many globals and whose sources contain many calls. Memory stayed flat; the time grew with the
product of both sizes.

## Cause

`observeCppRecords` looks for the enum-typed globals that a function demand can name. For every demand, every
visible project and every lookup namespace it scanned the whole global inventory of every session and compared the
qualified name of each entry. With tens of thousands of demands (one per call site) and tens of thousands of globals,
the loop performed billions of string comparisons.

## Correction

`src/Interop/Cpp/CppSemanticRecord.cpp`, `observeCppRecords`: the globals that can match are indexed once by qualified
name, in inventory order: only those with external or C linkage whose type is a named, non-anonymous enum. Each
demand looks up the index by the qualified name it builds and applies the original checks to the entries found. The
order in which matching globals are visited is unchanged, so the observed enum types and their order are the same.

## Evidence

Measured on a project with about 80,000 function demands and 37,000 inventory entries: the loop went from several
minutes to 0.6 s, and the whole `names` phase finished in about 66 to 94 s.
