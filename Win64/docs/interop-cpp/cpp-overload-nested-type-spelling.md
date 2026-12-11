# C++ overload identity through indirection

C++ overloads can distinguish fundamental types that share a NativeSharp carrier,
including when those types appear behind pointers, references, or arrays. The
projection's signature suffix previously examined only the spelling of the entire
parameter, so a renamed fundamental type behind an indirection was missed. Two
constructors could then receive the same projected signature and the lifetime
family would be suppressed.

The projection now follows pointer, reference, and array elements when deciding
whether the existing C++ spelling suffix is needed. The suffix keeps the complete
parameter spelling, including indirection and qualification. C++ spellings and
existing overload-selection rules are otherwise unchanged.

The compiler and affected project must be rebuilt. Runtime overload selection and
the lifetime of converted arguments have not been verified by this change.
