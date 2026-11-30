# IN1 — Type names through inline namespaces

## Problem

A local declaration that names a C++ class declared in an inline namespace failed to parse:

```cpp
namespace Lib
{
    inline namespace V1
    {
        class Factory { public: explicit Factory(Device* device); /* ... */ };
    }
}
```

```
Lib.Factory factory = new Lib.Factory(device);
```

```
error: expected ';', found 'factory'
```

C++ accepts `Lib::Factory` because an inline namespace adds no name of its own. Types outside inline
namespaces (`Lib.Matrix`) parse fine.

## Cause

A record or enum keeps every namespace in its identity, inline ones included
(`namespaceSegments = {Lib, V1}`). The parser only treats a qualified name as a type when it knows it.
`cppParserProjectInventories` spells each imported type from that identity, so the parser knows
`Lib.V1.Factory` but not `Lib.Factory`. `Lib.Factory factory` was then read as an expression followed by a
stray name.

The inline path is already handled elsewhere:

- functions get the other spelling in `alternateQualifiedNames` (T10-002);
- typedefs are named with `getQualifiedNameAsString`, which drops redundant inline segments;
- the names reached through a namespace alias skip inline segments (T19-005).

Records and enums had no shorter spelling.

## Correction

`typeAliasesSnapshot` calls a new `addInlineNamespaceTypeNames` before `addNamespaceAliasTypeNames`. For each
named record or enum declared at namespace scope inside an inline namespace, it compares:

- the full path (`fullNamespacePath`, inline segments included), with
- Clang's qualified name, which drops exactly the inline segments that are redundant for that name.

Clang applies the same rule as C++ qualified lookup (`NamespaceDecl::isRedundantInlineQualifierFor`). When the
two differ, the shorter name becomes a `CppTypeAliasDeclaration` of the type. It is the same kind of alias a
namespace alias produces, with the identity `<usr>@nsc-name:<name>`. That alias:

- enters the parser inventory as `Lib.Factory`;
- resolves through the existing alias path to the record or enum whose identity is still `Lib.V1.Factory`.

Left out:

- a name that is ambiguous without the inline segment: Clang keeps the segment, so both spellings are equal;
- a name an alias already has, such as a typedef with the same qualified name;
- class templates and their specializations, as in T19-005;
- types nested in records, because `fullNamespacePath` gives no path inside a record.

The identity of the type, its layout and its imported members are unchanged. Only a second spelling is added.

## Not verified

- Nothing was compiled or run.
- That every alias consumer accepts an alias to a non-trivial C++ class, as it does for namespace aliases, was
  not checked case by case.
- If the target type itself is not imported, the declaration now gets past the parser and the failure moves to
  name lookup or member analysis. Its message was not checked.
- An expression that starts with the short name (`Lib.Factory.Create(...)`) binds its receiver through
  `resolveExpressionTypeCandidates`, which already resolves imported C/C++ type aliases (T19-005) for the MSVC
  target. This was read in the code, not run.
- Spellings that drop only some of several nested inline namespaces are not added. Only Clang's spelling is.
- A qualified name the parser does not know (`A.B value;`) still reports `expected ';'` rather than an unknown
  type. The parser's fallback for unknown types accepts only a single identifier.
