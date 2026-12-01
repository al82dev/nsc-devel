# MC1 - C/C++ constants in array dimensions and const fields

## Problem

An object-like macro (or another imported integer constant) could not size a fixed array or initialize a const field:

```
Vec2[MAX_ITEMS] points;            // unknown identifier / variable-length array dimension
Vec2[MAX_ITEMS] m_points;          // the field was not a fixed array, so every index failed
const int count = MAX_ITEMS;       // const field initializer must be a compile-time constant
```

## Cause

- Array dimensions are read before C/C++ names are bound. C2-04 already let Clang evaluate a dimension that calls a
  function-like macro, but a dimension that only names a constant was left as an identifier, and it only ran for
  projects that import function-like macros.
- The const-field evaluator (`evaluateStage37Identifier`) only knew const members of a type. A name bound to a
  namespace state was even read as a member ordinal.

## Correction

- `src/Frontend/ProjectCompilation.cpp`, `evaluateMacroArrayDimensions`: a dimension that is a single name the
  program does not declare itself (no field, local, parameter, method or global of that name in any unit) is
  evaluated by Clang as an integer constant expression of the header, and becomes that literal. A name Clang does not
  accept stays as written. The evaluation runs for every unit of a project with C/C++ references, and its results are
  cached per session and spelling.
- `src/Frontend/Bodies/Support/IntegralConstantArithmetic.cpp`: a name bound to C/C++ constants (macros, enumerators,
  C++ constants) gives their value when every candidate has the same type and value. A name bound to a namespace state
  no longer reaches the member path.
- `ProjectMethodBodyModel::namespaceFunctionModel()` exposes the model the evaluator reads.
- `src/Frontend/MIR/MirConstantEvaluator.cpp`: the MIR constant evaluator also reads a C/C++ constant through its
  namespace state (`NamespaceStateValue`), from the static field that carries the state's value. Without it the
  semantic check accepted `const int count = MAX_ITEMS;` and code generation then failed with "Stage 37 const
  initializer validated semantically but could not be materialized as a native constant".
- `src/Frontend/MIR/MirBuildCoordinator.cpp`: the namespace state fields are built before the const fields of types
  are materialized, and are then moved back after the type fields, so the order of the static fields is unchanged.
