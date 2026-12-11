# RTTI in C++ interface adapters

C++ interface adapters must use the RTTI setting of their reference. Previously their Clang arguments
forced RTTI off, causing headers containing `typeid` to fail even when the reference enabled RTTI.

The individual and batch adapter generators now use the session arguments unchanged. Their snippet PCH
is built with the same options, and its configuration identity distinguishes RTTI modes. The cache name
is changed so files produced by the old forced setting are not reused. Clang PCH validation remains enabled.
A reference explicitly requesting `Rtti="false"` still passes `-fno-rtti` through the session arguments.

Validation: source inspection only. Build, linking, runtime behavior, and both PCH paths remain unverified.
