# H1 - Several headers in one CppLibraryReference

## Situation

Each `CppLibraryReference` is analyzed by Clang as its own translation unit, made of its single header. A C++
construct that needs declarations from two headers at once could not be formed: for example a class template
defined in one header specialized with a record that only another header defines completely. A C++ source file
that includes both headers in one translation unit compiles it.

## Project format

A reference keeps the `Header` attribute for a single header:

```xml
<CppLibraryReference Header="lib/a.h" Language="C++" Standard="c++17" />
```

or lists one or more `<Header Path="..." />` children, analyzed as one translation unit in declaration order:

```xml
<CppLibraryReference Language="C++" Standard="c++17">
  <Header Path="lib/a.h" />
  <Header Path="lib/b.h" />
  <IncludeDirectory Path="lib" Kind="User" />
</CppLibraryReference>
```

Rules:

- The `Header` attribute and `<Header>` children are exclusive; at least one header is required.
- A header listed twice in the same reference is an error.
- Every header must exist; paths are relative to the project directory, as for the attribute.

## Translation unit

- A single header is analyzed exactly as before: the header file is the main file of the unit.
- A group is analyzed as a virtual main file placed beside the first header that includes each header by its
  absolute path, in declaration order, as a C++ source file listing those includes would.
- `Language`, `Standard`, `VolatileMode`, `Rtti`, `Exceptions`, `<Define>`, `<Undefine>`,
  `Implementation` and `<IncludeDirectory>` apply to the whole unit, so to every header of the group.
  `Library`, `Runtime` and `<Library>` belong to the reference as before.

## Identity and caching

- The session configuration identity already covers the unit's input. For a group it hashes the virtual path and
  its contents, which spell the headers and their order, so a different order or set of headers is a different
  session.
- The compilation input manifest lists every header of a group, so a change to any of them invalidates cached
  results.
- The check that reuses opened sessions compares the session input with the reference's expected input
  (`isCppLibraryReferenceInput`) instead of comparing a file path only.

## Not covered

- `PublicTypes="Header"` publishes the types of one header's directory and requires a single header.
