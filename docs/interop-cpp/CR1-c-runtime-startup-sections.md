# CR1 — Detecting inputs that need the C runtime startup

## Situation

An MSVC-style object asks the C runtime startup to call its initializers by placing a pointer in a `.CRT$X??`
section. The linker sorts those sections by name, and the startup walks the ranges between the runtime's boundary
markers. The C++ dynamic initializers use different priorities:

- `XCU`, for the program's code;
- `XCL`, for the standard library's own objects;
- others, for other priorities.

The C initializers, the dynamic TLS initializers and the terminators have groups of their own.

T16-003 found the first input that the link takes with an initializer. It then rejected it in a NativeSharp
DLL, and in an executable not started through the C runtime. But it recognized only `.CRT$XCU` and `.CRT$XIU`.
An input with initializers at another priority (`.CRT$XCL`, `.CRT$XIC`) was not recognized. The link then either
failed with unrelated undefined C runtime startup symbols, or produced a program whose initializers never ran.

## Rule

A section needs the C runtime startup when:

- its name starts with `.CRT$X`;
- its group letter is one of the following:

  | Letter | Group |
  |---|---|
  | `I` | C initializers |
  | `C` | C++ dynamic initializers |
  | `D` | dynamic TLS initializers |
  | `P` | pre-terminators |
  | `T` | terminators |

- its suffix is not exactly `A` or `Z`.

`A` and `Z` are the boundary markers that the runtime's startup library itself defines; they hold no entry.

`.CRT$XL*` (TLS callbacks) does not count, because the loader calls those callbacks without any C runtime startup.

The inputs that the link takes are still found as T16-003 finds them:

- every object;
- an archive member only when it defines a symbol that the linked inputs still need, as the linker would select it.

## Scope

The rule is about section names only. It applies to any object or static library, whichever compiler produced
it. A program whose linked inputs have no such section is unaffected.
