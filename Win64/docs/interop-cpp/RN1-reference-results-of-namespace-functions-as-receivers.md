# RN1 - Reference results of namespace functions as receivers

## Problem

A method called on the result of a C++ namespace function that returns a reference failed in HIR when the record
has a non-trivial copy:

```
State& Current();            // C++, namespace function
Current().Reset(true);       // NativeSharp
```

The error was "experimental C++ local cannot copy or transfer a C++ value (temporary-address of 'type:State' under
instance-call)".

## Cause

`ProjectOopHirModel::isNaturallyAddressable` recognized a reference-returning call only through a method call
binding. A namespace function has its own binding, so the call was not treated as storage, the receiver was
materialized as a temporary copy, and a record that may not be copied bitwise rejected that copy. Even for a
copyable record the method would have changed the copy instead of the object.

## Correction

`src/Frontend/HIR/HirExpressionMachine.cpp`: a call expression without a method call binding is looked up as a
namespace function call; when the selected function returns a reference, the call is storage. The receiver is then
lowered in address context and the method receives the object the function returned.
