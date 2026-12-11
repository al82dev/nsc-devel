# Imported C++ static record storage

A public static data member may have a complete C++ record type with a nontrivial
destructor or copy constructor. Its storage belongs to the C++ producer. Rejecting
the declaration solely because that type is not trivially copyable prevents a
consumer from borrowing the object for an imported C++ reference parameter.

The static-member projection accepts a complete, layout-matched nontrivial record
when it is a single non-thread-local field. It retains the existing symbol, DLL
import, accessibility, and type metadata. This does not make bitwise copies or
transfer ownership to the consumer. Thread-local fields and array elements retain
the existing trivial-record restriction.

Validation: the compiler and the affected project must be rebuilt. Runtime
behavior is not verified in this change.
