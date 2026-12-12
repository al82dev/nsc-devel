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

A public base specialization can be lazy in Clang. Before collecting inherited members, request completion of a non-dependent base when semantic analysis is available; incomplete bases remain excluded. Release O3 build succeeded; consumer compilation is pending.
