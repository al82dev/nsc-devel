# CO1 — C++ lifetime checks applied to imported C types

## Problem

When C++ lifetime analysis is enabled, a project that imports a header with `Language="C"` could not declare a
local of a C union initialized with its zero value:

```csharp
CUnionType value = new CUnionType();
```

The compiler reported:

```
experimental C++ local requires direct automatic construction and cleanup
```

A C struct or union has no constructor and no destructor. `new S()` is its zero value (T19-002), so it has no
construction to bind and no cleanup to run. A C or C++ enum is a scalar. None of these types take C++ lifetime
rules.

## Cause

The record observation (`prepareCppRecordObservation`) records the origin of each imported type:

- `CppRecord` for a C++ record;
- `CUnion` for a C union;
- `CStruct` for a C struct.

Enums are recorded as `CEnum` or `CppEnum`.

The HIR lifetime pass in `ProjectCompilation.cpp` classified values with:

```cpp
const bool cppValue = importedValue && importedValue->origin != CppImportedTypeOrigin::CppEnum;
const bool guardedCppValue = cppValue && !nameLookup_->cppTrivialValueEligible(*valueOrdinal);
```

`cppValue` was therefore true for `CStruct`, `CUnion`, `CEnum` and `Unknown`. `cppTrivialValueEligible` returns
false for any origin other than `CppRecord`, so every C type became a guarded, non-trivial C++ value. The local
then went through the check for direct automatic construction and cleanup of a C++ object, and was rejected.

The same pass had a second check with the same mistake. It handles constructions (`ValueConstruction`,
`ObjectConstruction`, `PlacementConstruction`) of any imported target type that is not a trivial C++ value. A C
aggregate's `new S()` is lowered as the implicit parameterless construction of a NativeSharp struct, with no
constructor member. Once the first check no longer stopped it, this second check would have rejected it as
"experimental C++ lifetime requires direct local or discarded construction".

## Correction

- **`cppValue`** is true only when the origin is `CppRecord`. It no longer means "any imported type except a C++
  enum". This flag gates every rule in the block:
  - the Item 10.1 rule for a non-trivial default constructor;
  - automatic and static locals;
  - by-value parameters of NativeSharp functions (`OwnedParameterCleanup`);
  - the rule against copying or transferring a guarded value.

  These rules apply only to C++ records.
- **The construction check** skips a target type whose origin is not `CppRecord`.

C++ records keep every existing check. A trivial C++ record is still exempt through `cppTrivialValueEligible`. A
non-trivial C++ record still needs direct construction, a cleanup region, a supported constructor, and a unique,
accessible, non-throwing destructor. It still cannot be copied or transferred.

### Paths reviewed and left unchanged

The other uses of `cppTrivialValueEligible` in the frontend, HIR and MIR already gate on `CppRecord`, or accept C
structs and unions explicitly:

- assignment;
- temporaries and array elements;
- constructed results and owned temporaries;
- field construction and destruction;
- object layout;
- MIR layouts;
- the sysv_abi and regcall record checks.

The local-declaration check in `StatementAnalyzer` accepts C structs, unions and enums with a layout as C values.
`new S()` with arguments on a C aggregate is still rejected, because C types have no constructors.

## Not verified

- Nothing was compiled or run. The change was checked only by reading the code.
- It is not verified that the rest of the pipeline lowers this local without another diagnostic. This includes
  the HIR, MIR and backend lowering of the zero value of a C union in a function compiled with lifetime analysis.
  The checks fixed here are the only ones found that applied C++ lifetime rules to C types. The absence of the
  first diagnostic does not prove the whole path works.
- `variableInfersRaiiOwner` (`StatementAnalyzer.cpp`) uses `cppRecordTypeKey`, which is true for any imported type,
  before checking for a non-trivial C++ record. For a C value type it ends in `typeKeyIsOwnable`, which is false
  for a value type. It was left unchanged as harmless, and this was not verified.
- Raw allocation, `stackalloc` and placement construction (`new (p) T(...)`) still reject every imported type,
  including C structs and unions, with "C/C++ object lifetime is not implemented". That rule is separate from
  this defect and was not changed, because it is not known whether those forms are lowered correctly for C types.
- A type with origin `Unknown` used to be treated as a guarded C++ value. It is now treated as a plain value. No
  path was found that leaves a complete imported type with that origin.
