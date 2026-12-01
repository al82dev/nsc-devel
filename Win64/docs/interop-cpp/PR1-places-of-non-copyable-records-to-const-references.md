# PR1 - Places of non-copyable C++ records bound to `const T&`

## Problem

A local or field of a C++ record whose copy is not trivial (a user-provided copy constructor, copy assignment or
destructor) could not be passed, without `in`, to a C++ `const T&` parameter:

```
Transform transform = body->getTransform();
body->setTransform(transform);   // void setTransform(const Transform&)
```

The call was left without a selected method and HIR stopped with "Stage 34 requires a resolved Stage 27 method
call". The same call worked when the record was trivially copyable (L-020), and when the argument was a temporary.

## Cause

L-020 lets a place bind a `const T&` without `in` only when NativeSharp may copy the record bitwise, because the
call materializes a copy. For any other record the candidate converted the argument to the parameter's pointer type,
which a record value never converts to, so no candidate was viable.

## Correction

A place of such a record now binds the `const T&` by its address, as C++ binds the lvalue: the callee receives the
object itself, no copy is made, and the callee only reads it. This is what a written `in` already does, so the
keyword is no longer required at an imported `const T&` boundary.

- `ProjectMethodBodyModel::cppConstReferencePlace` (`ConversionAndPassKindChecks.cpp`) decides it: an addressable,
  non-volatile, non-atomic argument written without a keyword, for a C++ `const T&` whose referent is a C++ record
  that is not eligible for bitwise transport.
- `CallAnalyzer.cpp`: method and namespace-function candidates convert such an argument to the referent type. When
  the conversion is an identity, the argument ordinal is recorded in `placeReferenceArgumentOrdinals`; any other
  conversion keeps the materialized temporary. The rank penalty that prefers `T&&` for a prvalue does not apply.
- `MethodCallBinding` and `NamespaceFunctionCallBinding` carry the argument syntaxes in
  `placeReferenceArgumentSyntaxes`.
- `HirCallFrameLowering.cpp`: ordinary, bound and namespace calls lower such an argument in address context and
  pass an `AddressValue` of the parameter type instead of a `TemporaryAddress`.
