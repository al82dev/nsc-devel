# Binary C++ member operator templates

A binary expression may select an operator template declared on the left
operand as well as an operator template found by namespace lookup. NSC now
requests both deductions independently for the same syntax and refreshes
operator candidates when a member specialization is instantiated. A failed
member deduction remains an unavailable candidate rather than a standalone
call diagnostic.

NSC built in Release O3. Consumer compilation, overload ordering and runtime
behavior remain to be checked.
