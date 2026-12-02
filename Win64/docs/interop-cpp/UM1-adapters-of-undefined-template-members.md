# UM1 - Library adapters of class template members that have no definition

## Problem

A NativeSharp library that references a C++ header emits a member adapter (`__nsc_cpp_call_*`, T12-004) for
every member of every record, because a consumer may call any of them (T10-012). A header can declare a member
of a class template without defining it anywhere:

```
template <class T> struct Sweep {
    void processAll(Callback* callback);   // declared, never defined
    void update();
};
```

The adapter of `Sweep<unsigned>::processAll` calls a function no library defines. The adapters share an object
of the library, so any program that pulled that object for another adapter failed to link:

```
undefined symbol: public: void __cdecl Sweep<unsigned int>::processAll(struct Callback *)
>>> referenced by Library.lib(member-21.obj):(__nsc_cpp_call_a4fb22b4329acd28)
```

## Correction

`emitCppMemberThunkIR` takes `allMembers`, which is true when the driver requests every member's adapter (a
library, `appendCppInlineObjects` with `referencedOnly == false`).

In that mode, a request whose member is described by `undefinedTemplateMember` is left out
(`src/Interop/Cpp/ClangSession.cpp`). Such a member:
- is an implicit instantiation;
- is not defined, deleted, defaulted or pure virtual;
- has a pattern (`getInstantiatedFromMemberFunction`) with no definition in the translation unit.

An executable still requests only the adapters its calls reach, so a call to such a member keeps the
behaviour of C++ and links only if some library provides an explicit instantiation.
