# MR1 - A copyable record place binds a method's `const T&`

## Problem

```
Vec3 velocity = new Vec3(0f, -10f, 0f);
body->setVelocity(velocity);       // virtual C++ method taking const Vec3&
```

passed the semantic analysis but failed in HIR with "Stage 34 requires a resolved Stage 27 method call". Writing
`in velocity` worked.

## Cause

L-020 lets a place of a C++ record that NativeSharp may copy bitwise (trivially copyable and destructible) bind a
`const T&` without `in`: the callee only reads it, so the bitwise copy materialized for the call is observably the
same object. The rule was implemented for namespace functions (`evaluateNamespaceFunctionCandidateArgument`), but
the argument evaluation of methods (`evaluateCallCandidateArgument`) still required `in` for any record place. The
method candidate was not viable, and a later resolution path left the expression with an unresolved call binding.

## Correction

`src/Frontend/Bodies/CallAnalyzer.cpp`, `evaluateCallCandidateArgument`: the referent of a `const T&` parameter that is
eligible for value transport (`cppTransportValueEligible`) also converts as a value, as for a namespace function. A
record with a non-trivial copy still binds with `in` (X2-04).

## Verified

A virtual method of an imported C++ class taking `const T&` of a trivially copyable record was called with a local of
that record, without `in`; the program built and ran.
