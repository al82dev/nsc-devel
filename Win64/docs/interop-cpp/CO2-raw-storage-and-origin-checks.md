# CO2 — Raw storage of C types, and the remaining origin checks

This continues CO1 (`CO1-c-types-outside-cpp-lifetime.md`). It covers the points that CO1 left open.

## Problem

1. **Raw storage.** `stackalloc T[n]` and the raw `new T` rejected every imported type, with
   "C/C++ object lifetime is not implemented for raw allocation". This included complete C structs and unions, and
   enums with an integer base. These types have no lifetime: raw storage of them needs no construction and no
   destruction, as `malloc` or a local array of them does not in C.
2. **Unknown origin.** CO1 made the C++ lifetime pass apply only to the `CppRecord` origin, so a record with origin
   `Unknown` lost the C++ rules. The record observation leaves the origin `Unknown` when the references of a project
   disagree on it, for example when one reference sees the record as a C++ record and another as a C struct, or
   when the record group is a conflict. Such a record may be a C++ record with a constructor and a destructor.
3. **`variableInfersRaiiOwner`.** It tested `cppRecordTypeKey`, which is true for every imported type, before
   asking whether the type was a non-trivial C++ record. The C case ended harmlessly, because `typeKeyIsOwnable` is
   false for a value type, but the rule depended on that.

## Cause

- `validateRawAllocationElement` rejected any type with `cppImportedTypeIndex`, whatever its origin.
- CO1 replaced "any origin except C++ enum" with "C++ record only". The unknown origin had no rule of its own.
- `cppRecordTypeKey` means "an imported type", not "a C++ record".

## Correction

- **Raw storage.** `validateRawAllocationElement` now accepts the same imported types that a local declaration
  accepts as C values (`StatementAnalyzer`): a complete C struct or union with a layout and no deferred import
  error, or a C or C++ enum with its integer base. C++ records of any kind stay rejected. The other checks still
  apply: element size, trivial lifetime of the fields, an integral count, and the stack limit.

  The lowering needs only the element layout. In HIR (stack-allocation sizing) and in MIR (`lowerRawStorage`) it
  comes from `ProjectObjectLayoutModel::valueLayoutForTypeKey`, which returns the imported object layout for an
  imported type. This is the same rule that gives the stride of `p[i]` for a pointer to a C struct.
- **Unknown origin.** `cppLifetimeOrigin` is true for `CppRecord` and `Unknown`. Both the local, parameter and value
  rules and the construction check of the C++ lifetime pass use it. A record whose references disagree keeps the
  C++ rules, as before CO1. C structs, C unions and enums are still exempt.
- **`variableInfersRaiiOwner`** requires the `CppRecord` origin explicitly before treating a local initialized
  by a call as the owner of a constructed C++ record.

## Reviewed and left unchanged

- **Placement construction** (`new (p) T(...)`) still rejects imported types. The MIR lowering of a placement
  construction of a struct takes `structLayoutForType`, and `ProjectObjectLayoutModel` builds that layout only for
  NativeSharp structs, not for imported ones. Its field-initializer stage has also not been reviewed for an
  imported C aggregate. Accepting it in the analysis would move the failure to MIR.
- **Lowering of `S v = new S();` for a C union with lifetime analysis on.** The local-declaration rule
  (`StatementAnalyzer`), the owned temporaries and constructed results (`HirExceptionAndCleanup`), the
  default-constructed field rules (`HirFunctionLowerer`), and the MIR field destruction all gate on `CppRecord`, or
  accept C structs and unions as values. The cleanup region of a local is set only for an RAII local, which a C
  value type never is. No other condition was found that applies a C++ lifetime rule to a C type.

## Not verified

- Nothing was compiled or run. The change was checked only by reading the code.
- That `stackalloc` and raw `new` of a C struct, union or enum compile and run correctly through the backend.
- That the C union local lowers end to end with lifetime analysis on. This review found no other condition that
  applies a C++ rule, but that does not prove the path works.
- A record with origin `Unknown` and a layout gets the C++ rules. When it is really a C struct seen differently by
  two references, it is now rejected under those rules as before CO1. Whether such a group can have a layout was
  not checked.
