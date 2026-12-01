# BM1 — Method declarations without a body

## Problem

A method of a concrete class or struct could not be declared without a body:

```
class Stream
{
    public void Sync(bool force);
}
```

The parser reported "non-abstract class methods require a body in Stage 35". The `partial` route accepted the syntax,
but HIR rejected every concrete callable without a body ("Stage 35 concrete OOP callable has no body"), whether or
not anything used it. So a declaration whose definition is elsewhere, or that has no definition and is never used,
could not be kept.

## Semantics

- A method written with `;` instead of a body is a **declaration**. It stays a concrete method: it is not abstract,
  it does not make its type abstract, and it keeps its signature, result type, accessibility, parameters, default
  values, generic parameters and constraints.
- **Definition.** Another declaration of the same method in the same type (the same signature, in any part of the
  type) supplies the body. Both are one method: the first declaration is kept with its parameters and default values,
  and receives the body of the other. Both must agree on result type, static, accessibility, virtual, override and
  sealed modifiers, effects, error type and parameter names; default values belong to the first declaration only.
  Two bodies are reported as "method '...' has more than one definition". A declaration with a different signature is
  another overload, as before.
- **Never used.** A declaration without a definition has no code: it is not lowered, no symbol is emitted or
  referenced, and it is not published in library metadata. The program compiles.
- **Used.** Any use of a declaration without a definition is an error at the use: a call, a delegate or function
  pointer that names it, a contract the lowering calls through (dispose, result), or an interface member it would
  implement ("method '...' is declared without a definition and cannot be used" / "... cannot implement an interface
  member").
- **Virtual dispatch.** A `virtual`, `override` or `sealed` method fills a slot of its type's virtual table, so its
  declaration needs a definition even when nothing calls it; without one it is reported at the declaration.

Unchanged: `abstract` methods, interface members (a `;` there is still an abstract member), `partial` methods,
constructors, operators and accessors keep their own rules. A method marked `export` or `extern` still requires a
body.

## Implementation

- Parser (`parseMethodBody`): a class or struct method without `export`/`extern` accepts `;` and is marked
  `method-declaration`.
- Member model: `isMethodDeclarationMerge` / `mergeMethodDeclaration` merge a declaration with another declaration of
  the same method; `isUndefinedMethodDeclaration` identifies one left without a body;
  `validateUndefinedMethodDeclarations` reports virtual, override and sealed ones.
- HIR: an undefined declaration is skipped like an abstract method; after HIR is built, `undefinedMethodUse` walks
  every function body and the interface table plans and reports the first use.
- Library metadata: undefined declarations are not published.

## Verified

Built with the development compiler and run: an unused declaration compiles, a declaration followed by its
definition is one method and is called (exit 0), and a call to a declaration without a definition is reported at
the call. Not verified: definitions in another part of a partial type, interface slots, virtual declarations and
library publication.
