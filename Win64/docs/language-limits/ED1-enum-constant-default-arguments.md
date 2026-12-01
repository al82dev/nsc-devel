# ED1 — Enum constants as default argument values

## Problem

A parameter of an enum type could not declare a constant of that enum as its default value:

```
public enum Mode { Inherit, Defaults }

public void Reset(Mode mode = Mode.Inherit) { ... }
```

The member model accepts only literals (and signed numeric literals) as default values, so the declaration was
rejected with "default parameter value must be a literal constant". The lowering of an omitted argument, the
library metadata and the regenerated public surface also handled literals only.

## Correction

- **Member model** (`validateDefaultParameter`): a default written as a qualified member access (`Mode.Inherit`,
  `Outer.Mode.Inherit`) whose qualifier the name lookup binds to exactly one type, and that type is an enum, is an
  enum-constant default. The qualifier is resolved by the same expression type-name binding as any type name
  written in the declaration's scope (usings, enclosing types, visibility). The enum must be exactly the parameter
  type ("default value of enum 'E' cannot convert to parameter type ..." otherwise) and must declare the constant
  ("enum 'E' has no constant 'X'" otherwise). No conversion is applied: an enum constant is not a default of an
  integer parameter nor of another enum. Members are collected in type order, so the check reads the enum's
  declaration (its source members, or the enumerators of an imported C++ enum) when its constants are not collected
  yet. Every other default keeps the existing literal rules and range checks.
- **Lowering** (`lowerDefaultArgument`): the omitted argument is the static value node of that enum constant, the
  same node a written `E.Member` lowers to, typed as the enum.
- **Library metadata**: a new default kind, `EnumConstant` (7), carries the constant's name; the enum is the
  parameter type. The reader accepts the new kind.
- **Public surface regenerated from metadata**: the default is spelled as the parameter's type followed by the
  constant's name (`NS.Outer.Mode.Inherit`), which the consumer validates and lowers with the rules above.

Overloads, constructors and namespace functions use the same lowering of an omitted argument. Namespace functions
have no member-model validation of their defaults (unchanged); a default there that names no constant of the
parameter's enum is reported when a call omits it.

## Verified

Built with the development compiler and run: defaults naming a constant of a namespace enum and of a nested enum
are passed when the call omits them (exit 0); a default naming a constant of another enum is reported at the
declaration. Not verified: a library that publishes such a default and a consumer that uses it.
