# QN1 - Qualified name of a class template specialization that is only declared

## Problem

A project whose C++ references include the standard library in more than one session failed before compiling any
body:

```
nsc: error: record group has inconsistent qualified names
```

The diagnostic named neither the records nor where they came from.

## Cause

A class template specialization at namespace scope is imported as a record named after its template and a hash of its
canonical type (T13-004). Its identity and its Clang USR are therefore the same in every session that sees it, and the
sessions' records are grouped by that identity. `compareCppRecordDefinitions` then requires every entry of a group to
have the same qualified name.

`cppSpecializationQualifiedName` spelled the qualified name from the specialization's injected class name, which
exists only when the specialization is defined. A session that only declares an explicit specialization
(`template <> struct S<char>;`, as standard headers forward-declare some) has no injected class name, and the function
fell back to `getQualifiedNameAsString()`, which omits the template arguments. One session gave `ns::S`, another
`ns::S<char>`: the same type, with the same identity and USR, represented two ways.

## Correction

- `src/Interop/Cpp/ClangSession.cpp`, `cppSpecializationQualifiedName`: without an injected class name, the qualified
  name is the template's qualified name followed by the specialization's arguments printed against the template's
  parameters, which is how Clang spells a specialization that encloses a member. A declared and a defined
  specialization now have the same qualified name, so the group holds one forward declaration and one definition.
- `src/Interop/Cpp/CppSemanticRecord.cpp`, `compareCppRecordDefinitions`: the comparison is unchanged, and a real
  conflict now names the group identity and both entries: qualified name, language, reference, source location and
  USR.

## Verified

A project with several C++ references that include the standard library, where one only forward-declares
`std::char_traits<char>` and another defines it, failed with the improved diagnostic before the correction
(`'std::char_traits'` from a forward declaration and `'std::char_traits<char>'` from the definition, same USR) and no
longer reports it after the correction.
