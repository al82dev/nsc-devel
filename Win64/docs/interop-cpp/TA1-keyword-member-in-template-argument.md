# TA1 — Keyword-named namespace members as C++ template arguments

## Situation

Before parsing, a use of an imported C++ class template written in NativeSharp (`ns.Template<Args>`) is rewritten to
the name of its Clang specialization. The template name already accepted a NativeSharp keyword after a dot (X2): in
`ns.string` or `ns.set`, the keyword names a member of a C++ namespace, not the builtin type or an accessor.

The template arguments did not. A qualified argument stopped at the first keyword, so in

```
ns.Container<ns.string> values = new ns.Container<ns.string>();
```

the argument was read as `ns` alone, the use was not rewritten, and the parser saw a relational expression and
reported `expected ';'` at the local's name.

## Change

A qualified template argument accepts after each dot the same tokens as the template name: an identifier or the
keywords `string`, `set` and `get`. `ns.string` is one argument, resolved like any other qualified C++ type name.

## Not covered

Variable template specializations written as values keep their own spelling rules.
