# CO3 — Record origin decided by definitions, and the C value paths through the backend

This closes the three uncertainties that CO2 (`CO2-raw-storage-and-origin-checks.md`) left open. The first two are
settled by tracing the code. The third was a defect, and is corrected here.

## 1. Raw storage of C types through MIR and the backend

**`stackalloc T[n]`**
- **HIR:** sizing uses `valueLayoutForTypeKey`.
- **MIR:** `lowerRawStorage` stores the element size and alignment from `elementLayout` in `immediate` and
  `alignment`. `elementLayout` is `valueLayoutForTypeKey`, which returns the imported object layout of an imported
  type.
- **LLVM:** `stackAllocationFromParts` emits an `i8` array alloca of `count * immediate` bytes at `alignment`, with
  the count and stack-limit guards, and zeroes it. It never asks for an LLVM type of the element.

**Raw `new T`**
- **MIR:** the same `lowerRawStorage`.
- **LLVM:** calls the allocator with `immediate` bytes. There is no construction.

The result is the pointer `T*`, the same pointer type that C functions already take and return for these
records. Nothing on either path depends on the origin of the element type once the frontend accepts it.

## 2. A C union local `S v = new S();` with lifetime analysis on

**Frontend**
- `StatementAnalyzer` accepts the local as a C value: a C union with a layout.
- `new S()` without arguments is accepted as the zero value of a C aggregate (T19-002).
- The C++ lifetime pass of `ProjectCompilation` exempts it (CO1).
- **HIR**, which gates on `CppRecord`:
  - `HirExceptionAndCleanup` gives owners and drop flags only to constructions of non-trivial C++ records, so this
    local gets no cleanup region and no automatic destruction;
  - `HirFunctionLowerer` handles default-constructed fields only for C++ records;
  - an RAII owner is inferred only for a reference or owned type (CO2).

**MIR**
- `MirNodeMachine::lowerGroup22`, `ValueConstruction`: `cZeroValue` holds for a `CStruct` or `CUnion` target with
  no constructor member and no arguments.
- Its size and alignment come from the imported layout, and it is lowered as `ValueConstruct` with
  `zeroInitialize`.

**LLVM**
- `lowerValueConstruction` reserves an `i8` array carrier of the imported size, zeroes it, and calls no
  constructor, because `calleeName` is empty.
- The paths that construct in place, in an owner slot or in a field, gate on `CppRecord`, so this value is copied
  into the local as a C value.

None of these steps depends on the lifetime-analysis flags. Those flags change only the frontend checks that CO1
corrected.

## 3. Origin `Unknown` for a record seen as C and as C++ — defect

### Problem

`prepareCppRecordObservation` derived the origin from every entry of a record group, forward declarations
included. A record defined in a C reference and only forward-declared (`struct S;`) in a C++ reference got
`CStruct` from the definition and `CppRecord` from the declaration. Its origin became `Unknown`, although
`OneDefinition` gave it a layout.

Since CO2, `Unknown` takes the C++ lifetime rules, so such a C struct would be rejected as a C++ value. The
opposite case, a C++ definition with a C forward declaration, also became `Unknown` and lost its C++ value traits
path.

The catalogue snapshot of a precompiled library (`CppCRecordSnapshot`) failed the same group with "C record
observations disagree on target or kind", for the same reason. `equivalentCRecordsHaveValueLayout` also refused
any group that contained a C++ entry, even a forward declaration, so two equal C definitions lost their value
layout when a C++ reference only declared the record.

### Cause

A forward declaration was treated as an observation of the record's language. It has no members, no layout and no
special members. The language of the session that sees it says nothing about whether the record is a C or a C++
record.

### Correction

- **`prepareCppRecordObservation`:** the complete entries decide the origin. Forward declarations are tracked
  apart, and they decide only for a group with no definition. Definitions in different languages still produce a
  conflict, and so the origin `Unknown`.
- **Catalogue snapshot:** the same rule now decides `isCpp`, so a C definition with a C++ forward declaration is
  published as a C record, and a C++ definition with a C forward declaration as a C++ record.
- **`equivalentCRecordsHaveValueLayout`:** forward declarations are skipped before the language and kind checks.

### What remains `Unknown`, and why it is safe

`Unknown` now comes only from definitions in both languages, or from a conflicting group. Such a group gets no
object layout:

- `OneDefinition` has only one definition;
- the same-source rule requires every definition to be C;
- `equivalentCRecordsHaveValueLayout` requires every definition to be C;
- the one-definition rule for C++ (L-018) requires every definition to be C++.

Without a layout, the record cannot be a value:
- `StatementAnalyzer` rejects it as a by-value local;
- `ProjectObjectLayoutModel` gives it no value layout;
- with lifetime analysis on, the C++ rules of CO2 reject it.

It stays usable through pointers, as before.

## 4. Other uses of the same local

These uses were traced in the same way.

- **Passing the local by value to a C function.** The call analysis treats an argument as a C++ temporary or
  rvalue only for a parameter marked `cppConstReference`, `cppRvalueReference` or `cppByValueRecord`. The session
  sets the last only for a non-trivial C++ record (`cppNonTrivialRecordValue`), and a C function has neither of the
  other two. `variableInfersRaiiOwner` and `tryCppCallOperator` use `cppRecordTypeKey`, but only reach C++ behavior
  through C++ record checks (CO2), or through operators that C does not declare.

  In HIR, `HirExceptionAndCleanup` materializes or addresses an argument only when it is the construction of a
  non-trivial C++ record or a constructed call. It states that a C record or union by value travels as its bytes.
  With lifetime analysis on, the rule against copying or transferring a value no longer applies to C types (CO1).
- **Taking the local by `ref` or `in`.** The argument is the local's address (`LocalAddress`), which the C++
  lifetime pass always allowed and which no longer applies to C types anyway. The C++ in-place construction paths
  of the LLVM lowering are gated on `CppRecord`.

No condition was found on these paths that treats a C struct or union as a C++ object.

## Not verified

- Nothing was compiled or run. Sections 1 and 2 are a static trace of the code, and section 3 is checked only by
  reading it.
- The catalogue of a precompiled library built before this change still records the old result for these groups.
  It must be rebuilt for the corrected origin to reach its consumers.
