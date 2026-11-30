# TA1 — Assignment selected from an operator= template

## Problem

Assigning a prvalue to a C++ object whose move assignment is a template was rejected:

```cpp
template <class T> class Owner
{
public:
    template <class U = T, int = 0> Owner& operator=(Owner&& other) noexcept;
    Owner& operator=(const Owner&) = delete;
};
```

```
owner = make();
error: C++ type 'Owner<X>' has no accessible assignment from an rvalue (its selected operator= is deleted or not
public)
```

## Cause

`collectMemberOperators` asks Sema which assignment C++ selects from an rvalue and from a const lvalue
(X2-05). It publishes that operator only when it is among the methods it walks: the record's declared methods,
and the instantiated (defined) specializations of its member templates. A selected `operator=` template
specialization is neither until the program uses it, so `__nsc_cpp_assign_move` was never published.

## Correction

A selected move or copy assignment that is a template specialization is added to the record's operators and
published like a declared one. Its adapter is requested through the member template specializations that the
adapter emitter already walks, and Clang instantiates the body when it compiles the adapter.
