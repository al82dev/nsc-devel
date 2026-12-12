# Qualified namespace state lookup

A partially qualified C/C++ namespace constant may be referenced through an
imported namespace. Demand capture previously looked only at lexical prefixes,
and state binding required the namespace to be declared in the NativeSharp
namespace tree or contain an imported function. This omitted namespaces
represented only by imported state.

Demand capture now also considers imported namespace prefixes. Binding falls
back to visible state candidates in the written or imported namespace when the
usual namespace lookup finds no namespace. Alias expansion and ambiguity
handling remain explicit; an existing lexical namespace keeps precedence.

Validation: NSC builds in Release O3. Consumer compilation with this change is
pending; no runtime behavior is claimed.
