# VR1 - Five reported limits checked against the code before assuming a defect

Investigation. Nothing was changed by this document. Each item below was reported as a possible limitation;
each already has a route in the compiler, so none is a confirmed defect. What is recorded here is the route
and the boundary where it ends, so that a later report can say which side of the boundary it is on.

## C++ results returned by reference

Route exists. A method whose result is an lvalue reference is imported with that shape: the member adapter
generation distinguishes a reference result from a record result
(`referenceResult` in `buildCppMemberThunkTextLocked`, `src/Interop/Cpp/ClangSession.cpp`), and the frontend
has rules for using one: fields read through a reference result (RR1), a reference result of a namespace
function used as a receiver (RN1), the base upcast of a reference operand of an operator (OU1) and a const
reference to a copyable record as a place (MR1).

Boundary: what each of those documents states; a reference result is a borrow, so the borrow checker's rules
about keeping it alive across a possibly mutating call apply to it as to any other borrow.

## Indexers

Route exists, and it is not a special case: an imported `T& operator[](I)` and `T operator[](I) const` are
mapped to NativeSharp's indexer getter `get_Item` (item 11.1,
`src/Interop/Cpp/CppSemanticFunction.cpp`), so `value[key]` on an imported record is an ordinary indexer
call. Call analysis covers the reference parameter forms (`operator[](const K&)`, `operator[](K&&)`), a
string literal argument to a member indexer (SI1) and an integer key conversion such as
`std::map<nuint, int>` (L-1, `src/Frontend/Bodies/CallAnalyzer.cpp`).

Boundary: a setter. `operator[]` returning a reference is a getter in this mapping; writing through it is the
reference-result question above, not an indexer setter.

## Interface inheritance

Route exists. A NativeSharp class implementing an abstract C++ interface holds a generated adapter deriving
from it (X3-01/X3-04), member lookup searches the C++ bases of that interface
(`src/Frontend/Bodies/MemberAccessAnalyzer.cpp`), `using` declarations of base members are imported (UD1),
and the conversion to a base interface adds Clang's base offset from the imported upcast table
(`cppPointerUpcasts`, `src/LLVM/Lowering/OopLlvmExpressionMachine.cpp`).

Boundary: deletion through such a pointer, which is AO1, not inheritance.

## `std::vector` specializations, and template specializations in general

Route exists. A class template specialization declared at namespace scope is imported as a record whose
NativeSharp name is the template name plus a hash of its canonical C++ type, so every session that sees the
same specialization binds the same name (T13-004, `cppSpecializationName` in
`src/Interop/Cpp/ClangSession.cpp`). A specialization's fields, members and static members are imported as
for any other record, including a specialization used as a field of a mirrored NativeSharp struct (L-109) and
the static members an adapter module reaches (TV1).

Boundary, stated by that function: a PARTIAL specialization is not a type and is not imported as one; neither
is a specialization that is not at namespace scope (one declared inside a class), nor one whose canonical
spelling names an anonymous or lambda type. A specialization that Clang cannot name is reported as "a
specialization that cannot be imported as a NativeSharp type" rather than silently skipped.

## A lambda where the API wants `std::function`

Partly a route, partly a restriction that must stay.

The restriction that stays: a lambda that captures state does NOT fit a C function pointer, and the
diagnostic says why -- a C function pointer has no environment channel -- and what to do instead: pass the
state through the API's user data pointer (`src/Frontend/Bodies/LambdaDelegateBinder.cpp`). This is not a
missing feature and must not be removed as a blanket fix: removing it would either drop the captures or
smuggle them through a hidden global, and both are worse than the error.

What exists: a lambda without captures is converted through its generated thunk, as a delegate assignment is,
so it has the shape of a plain function pointer, and `std::function` is constructible from one. Constructor
template deduction for imported records is implemented and has its own findings recorded (T6a, T6b, T6c).

Not verified: constructing an imported `std::function` specialization from a NativeSharp lambda end to end.
The pieces above are each in place, but the combination was not observed, and `std::function`'s own
constructor is a template constrained on the callable type, which is where the deduction findings apply. A
capturing lambda into `std::function` would additionally need the closure's environment to reach the C++
object, which is the same channel the restriction above is about.

## Evidence

Static reading of the files named in each section. Nothing was compiled or run.
