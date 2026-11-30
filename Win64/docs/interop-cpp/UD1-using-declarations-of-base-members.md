# UD1 — Base members exposed by a using-declaration

## Problem

A protected base member that the derived class makes public with a using-declaration was not a member of the
derived class:

```cpp
template <class T> class Base { protected: T* get() const noexcept; };
template <class T> class Handle : public Base<T> { public: using Base<T>::get; };
```

```
handle.get()   // receiver/type 'Handle<X>' has no compatible member named 'get'
```

## Cause

Inherited methods (T12-004) were taken only from public members of public bases. A using-declaration gives the
member the access of the using-declaration, so `get` is public in `Handle`. It was still skipped because its own
access in `Base` is protected.

## Correction

- While walking the bases of each record, the names of that record's public using-declarations are collected.
  A protected base method with one of those names is imported as an inherited method with public access.
- Every member adapter now names the member through the record it is for (`&Handle<X>::get`) instead of through
  the declaring class. The pointer-to-member type is still the declaring class's (`R (Base<X>::*)() const`).
  Access is checked through the naming class, so the exposed member compiles in the adapter. For a record's own
  members the two classes are the same.

Private base members cannot be named by a derived class's using-declaration and stay out.
