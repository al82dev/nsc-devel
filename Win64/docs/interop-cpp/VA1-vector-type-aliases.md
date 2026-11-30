# VA1 — Aliases of Clang vector types

## Problem

A C/C++ typedef of a 128-, 256- or 512-bit Clang vector could not be used as a type in NativeSharp code:

```cpp
namespace math { typedef __m128 vec4; vec4 __vectorcall make_vec4(float x, float y, float z, float w); }
```

```csharp
math.vec4 v = math.make_vec4(0.0f, 1.0f, -5.0f, 0.0f);
// error: C/C++ type alias cannot yet be represented without losing type information: 'math.vec4'
```

The function itself was imported:
- **The rule (T19-036):** a vector parameter or result maps to its `NativeSharp.Core.Numerics` carrier
  (`Float32x4`, `Int32x4`, `Float64x2`, …) when Clang's plan passes it as one direct vector.
- **The consequence:** a value returned by such a function could only be stored in a local declared with `var`
  or with the carrier's own name. It could not use the alias that the header provides for it.

## Cause

`ProjectNameLookup::expandCppTypeAlias` rewrites an alias to what NativeSharp can name: a builtin, a pointer chain, an
array, a function pointer, an imported record or enum. A vector (`CppTypeKind::FixedVector`) matched none of those
forms and fell to the final rejection. The carrier table that maps a vector's lanes to its NativeSharp type was
local to the function projection (`cppVectorValueType`), so the alias expansion had no way to name the carrier.

## Correction

- **Shared carrier table.** The table of carriers moves with its comments into `CppType.h` as
  `interop::cppVectorCarrier(const CppType&)`: the carrier for a lane type and count, or null.
  `cppVectorValueType` uses it. Its checks are unchanged:
  - total width;
  - qualifiers;
  - calling convention;
  - visibility of the carrier;
  - Clang's ABI plan.
- **Alias expansion.** `expandCppTypeAlias` rewrites an unqualified alias of a 128-, 256- or 512-bit vector that
  has a carrier to the carrier's fully qualified name. Pointer modifiers written at the use site
  (`math.vec4*`) are kept. The name is then resolved from the use site like any written type. Without a reference
  to NativeSharp.Core it is reported as an unknown type.

The alias names the same NativeSharp type that the imported functions use. A value can therefore flow between a
local of the alias type and the vector parameters and results of those functions, without conversion.

## Not verified

- Nothing was compiled or run. The change was checked only by reading the code.
- A function's vector position still needs Clang's ABI plan to agree. The alias does not add an ABI path of its
  own, so a vector passed under a convention that the projection does not map is still rejected at the call.
- **Not changed:** a const or volatile vector alias, an alias of a pointer to a vector, and a record field of vector
  type (a C++ record whose fields are vectors) are not changed by this batch.
- A carrier's own layout (size and alignment of the NativeSharp struct) is taken as matching the vector, as T19-036
  already does. It was not rechecked here.
