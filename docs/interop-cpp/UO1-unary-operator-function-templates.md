# UO1 — Unary operator function templates of C++ records

## Situation

A unary operator on a C++ record (`-v`, `+v`, `~v`) resolves through the `op_UnaryNegation`, `op_UnaryPlus` and
`op_OnesComplement` overloads that are imported. A library can declare its unary operators only as function
templates of the record's namespace (`template<class T> vec<T> operator-(vec<T> const&)`). Their specialization for
the operand's type exists only once something deduces it.

X2 already records a deduction request for binary operators when no overload resolves. Clang deduces the
specialization, the session imports it, and the bodies are analyzed again. Unary operators had no such request, so
the expression failed with:

```
no viable Stage 38 overload of 'op_UnaryNegation' accepts the operand/argument types
```

This happened even though the library defines the operator.

## Change

When the operand of `-`, `+` or `~` is an imported C++ record and either:

- no overload is a candidate, or
- no candidate accepts the operand,

the operand type is recorded as a deduction request for `operator<op>` of the record's namespace, with one argument.
This is the same argument-dependent lookup used for a binary operator. An lvalue operand is recorded as such.

After the deduction, the bodies are analyzed again and the deduced specialization takes part in the normal overload
resolution. When nothing deduces, the expression keeps its own diagnostic.

## Not covered

- `++`/`--` keep their own update rules.
- `!` keeps the condition conversion of its operand.
