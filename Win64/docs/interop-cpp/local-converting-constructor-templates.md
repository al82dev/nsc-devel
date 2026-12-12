# C++ constructor template deduction in local initialization

When a local of an imported C++ record cannot be initialized from an
expression by the currently available conversions, NSC now requests deduction
of its constructor templates using the initializer's type. The normal
constructor import and conversion checks decide whether a usable implicit
conversion exists.

This covers the case where no existing conversion succeeds. Competing existing
and template conversions have not been addressed. NSC built in Release O3;
consumer compilation and runtime behavior remain unverified.
