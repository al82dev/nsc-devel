# Normalized constants in C++ template uses

C++ class template arguments in syntax analyzed after generic processing may
already be encoded as NativeSharp constant markers. Previously the C++ template
instantiation pass recognized only syntax expressions and treated such markers
as type names. It now decodes Boolean and integral markers and preserves the
unsigned interpretation of values above the signed range. The specialization
cache distinguishes signed and unsigned integral representations.

Validation: the compiler was built in Release O3. A consumer using an imported
class template with an integer argument progressed beyond the previous unknown
type diagnostic. Full behavioral validation remains pending.
