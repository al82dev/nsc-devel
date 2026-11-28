# TV1 — Template static data members reached by adapter modules

## Situation

The C++ adapters (member, default-argument and lifetime adapters) are compiled in their own module, from a reparse
of the session's source plus the adapter snippets. That module also needs every definition with vague linkage that
the adapter bodies reach, because no other emitted module defines them. Since X2-05 it offered the inline functions
and the function template specializations, so Clang emitted the ones the bodies used.

Static data members were not offered: that covers a static data member of a class template specialization (an
implicit instantiation) and an inline variable. An adapter whose body reaches one, directly or through an
instantiated function, left it undefined. For example, a cache pointer that a template keeps per specialization
failed at link time with:

```
lld-link: error: undefined symbol: public: static ... Template<...>::member
```

## Change

The adapter module also offers each variable definition that is either:

- an implicit instantiation of a static data member of a class template specialization;
- an inline variable.

As with the inline functions (T15-014), Clang defers each offered definition and emits it only when an emitted body
uses it. It is emitted with the linkage Clang gives it (linkonce/COMDAT), so several modules that emit it agree.

## Not covered

Variables with internal linkage and non-inline namespace variables are not offered. A non-inline variable is
defined by its library; an internal one with a dynamic initializer would add an initializer to the adapter module.
