# OP1 — Why a C/C++ operator was not used

## Problem

An operator expression on imported C++ values reported only the built-in failure:

```
Lib.Matrix m = a * b;
error: binary operator requires compatible numeric operands in Stage 34
```

The header declares `Matrix Matrix::operator*(Matrix) const`, but the message does not say whether that
operator was missing, rejected, or never looked up. A call to a C/C++ function that cannot be imported says why
("C/C++ function 'f' cannot be imported: ..."). An operator did not.

## Cause

An operator expression is demanded like a call to `operator<op>` (T10-016). When the provider cannot project
one of the declarations it selects, the declaration and its reason are kept as a deferred candidate of that
expression, just as for a call. `CallAnalyzer` reports these reasons for calls. The operator analyzers never
read them. With no projected `op_<Operator>`, `analyzeOverloadedBinary` finds no candidate and falls through to
the built-in arithmetic, and its message is all that remains.

## Correction

`ProjectMethodBodyModel::cppOperatorImportNotes` builds notes for an operator expression:

- each deferred candidate of that expression whose declaration is an operator gives
  `C/C++ operator '<name>(<parameter types>)' cannot be imported: <reason>`, followed by where it is declared;
- when there is none, each operand of an imported C/C++ type gives
  `no C/C++ operator for this expression was imported for the operand type '<type>'`. This separates a
  declaration that was never found from one that was rejected.

The notes are attached to two existing errors:

- the binary error in `analyzeArithmeticBinary`;
- the compound assignment error in `finishNumericCompoundAssignment` (`a *= b`). That error keeps no notes
  for `string +=`.

The error messages and when they are reported are unchanged. Only notes are added.

## Not verified

- Nothing was compiled or run.
- That every rejected operator declaration reaches the deferred list was not traced through each rejection
  path of the provider. A rejection before the demand stage produces the second note instead.
- Comparison and unary operators keep their current messages; only these errors were changed.

## Addendum

When C/C++ operator candidates exist but none is viable (`no viable Stage 38 overload of 'op_<Operator>'`), the
deferred candidates of the expression are reported as notes after that error. The note that no operator was
imported is left out in that case, because some were.
