# SE1 — Reporting a C++ definition that cannot be generated

## Situation

A program that calls an inline C++ function or a specialization of a function template gets its definition from
the compiler. The compiler asks the Clang session of the header for the definitions the program's objects leave
undefined (T10-012). Three cases produced no definition and no message:

1. **The instantiation failed.** Sema reported errors while instantiating the definition. The member was marked
   invalid and left out (X2), and Clang's diagnostics were dropped.
2. **Clang's code generator discarded the module.** The code generator returns no module when the session's
   diagnostics engine has recorded an error. The session's engine also counts errors from earlier requests of
   the same session. Examples are a completion or a deduction that the compiler tried and that already received
   its result, such as completing a specialization that the header never defines. One such error was enough to
   discard every later module of the session, whatever it contained.
3. **The definition reaches a specialization with no definition.** A body that calls a specialization of a
   function template that the header declares but never defines cannot link. Such a body is left as a
   declaration (X2), and so is every body that calls it.

In all three cases the symbol stayed undefined, and the linker then reported it without a reason.

## Contract

- **Clean error state.** Code generation in a session starts with a clean error count. Errors recorded before it
  starts belong to earlier requests and no longer decide whether the module is kept. Errors raised while code is
  generated belong to that emission. A fatal error is kept, because it leaves the session unusable.
- **The rule applies to every module built from the session's translation unit:**
  - inline C++ definitions;
  - implicit lifetime members;
  - C translation units;
  - C inline definitions.
- **Recorded failures.** The session records every requested definition that the emission could not produce,
  with the reason:
  - the errors and notes Clang reported while instantiating it;
  - the errors Clang reported when its code generator discarded the module, or a fixed reason when it reported
    none;
  - for a definition left out because of an undefined specialization, the chain of calls down to that
    specialization, named as Clang writes it;
  - for a module that fails the LLVM verifier, the verifier's message.
- **Reporting.** When an executable is built, the compiler checks the symbols its objects still need after every
  session has emitted. If one of those symbols has a recorded failure, compilation stops before linking with one
  message per symbol:

  ```
  C/C++ definition '<declaration>' (symbol '<symbol>') cannot be generated from its C++ header:
    <reason>
  ```
- **Libraries.** A static library or a DLL keeps requesting every member, used or not (T10-012). A member that
  cannot be generated stays out there silently, as before, because no program has asked for it yet.

## Interface

`CppInteropSession::cppInstantiationFailures()` returns the recorded failures. Each failure has three fields:

- `symbol`;
- `declaration`;
- `diagnostics`.
