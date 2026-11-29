# VT1 — Value transport of C++ records with a non-literal base

## Situation

Some C++ records can be copied, passed and returned as their bytes: they are trivially copyable, their copy,
assignment and destruction are trivial, and a public default constructor exists (Item 10.1). NativeSharp handles
such a record as a transport value, so a function that takes it by value is imported with that parameter.

The predicate also required the record to have no field or base of a non-literal type. It read Clang's
`hasNonLiteralTypeFieldsOrBases`, which reports a field or base that is either volatile or not a literal type.

Literal types only concern constant evaluation. A base whose constructors are not `constexpr` is not a literal
type. A record with such a base is still trivially copyable, and Clang still passes it as its bytes without a
by-value adapter (X2-05). For example, a standard-library iterator in a C++ mode where those constructors are not
`constexpr`.

NativeSharp therefore rejected the parameter, and the function could not be imported. Clang's plan was a plain
by-value record, so the function had no by-value adapter that NativeSharp could have imported instead. The call was
left without any usable declaration.

## Contract

- **Recorded traits.** The Clang observations of a C++ record keep two separate traits:
  - **`hasNonLiteralOrVolatileFieldsOrBases`** — Clang's combined trait, as before;
  - **`hasVolatileFieldsOrBases`** — true when a field or base, at any depth, has a volatile-qualified type.
    Fields that are arrays of such types count.
- **Transport-value predicate.** The predicate (`cppRecordValueTransportEligible`) excludes a record with a
  volatile field or base. It no longer excludes a record only because a field or base is not a literal type. Its
  other conditions are unchanged.
- **Other uses.** The rules that compare C records across headers and that pass records through C variadic and
  `sysv_abi` calls still use the combined trait.
- **Precompiled metadata.** The record metadata stores both traits in the byte that held the combined one:
  - bit 0 is the combined trait;
  - bit 1 is the volatile trait;
  - bit 2 marks that bit 1 is present.

  Metadata written before this change has no bit 2. It is read with the volatile trait equal to the combined
  trait, which keeps its previous result.
