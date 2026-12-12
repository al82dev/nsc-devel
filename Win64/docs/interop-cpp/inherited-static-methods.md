# Inherited C++ static methods

C++ static methods declared in an accessible public base were excluded from
the imported method set of a derived record. Static methods now participate in
the same name hiding and access checks as inherited methods. Their original
symbol is retained unless a default argument or a nontrivial value parameter
requires an adapter. Static members do not require a unique base subobject. Protected static methods
re-exposed by a using declaration are not projected yet: their adapter must
name an accessible owner.

Base traversal resolves a C++ base declaration to its definition before
enumerating inherited methods, when a definition is available.

NSC was built in Release O3. Compilation of a consumer using the new route is
pending; runtime behavior has not been verified.

An inherited static method retains the qualified name of its declaring base. Static member projection accepts that name for members already captured as inherited; non-inherited members still require the owning record name. The callable still requires its original symbol or its generated default-argument adapter. Release O3 build succeeded; consumer compilation pending.

A decorated C++ static method symbol may be reached through both a base and a derived record. Member-model validation accepts that shared symbol after checking the mapped signature, reference semantics, qualifiers and import contract; duplicate member signatures on the same owner remain errors. Release O3 build succeeded; consumer compilation pending.
