# PC1 - Placement construction of an imported C/C++ type

## Problem

`new (storage) T(args)` with `T` an imported C or C++ type was rejected before anything was resolved:

    C/C++ placement construction requires its object lifetime to be implemented

The rejection was a blanket one: it fired for every imported type, complete or not, with or without
constructors, whatever the destination was.

The capability it refused, however, is already the one the compiler uses everywhere else for imported
objects. The constructor NativeSharp calls for an imported record is the adapter Clang generates for it
(T19-006), whose body is `::new (static_cast<void*>(self), tag{}) T(args)` and whose first parameter is the
storage the object is built in. Constructing a C++ value in its destination (X2-05), `new T(args)` on the heap
(HN1) and each element of `new T[n]` (X2-06) all go through that same adapter. Placement construction differs
in one respect only: where the storage comes from -- a `T*` the caller supplies instead of a local, a field or
an allocation the compiler made.

Destruction was likewise already available. `destroy p` (item 319) accepts a pointer to a concrete class or
struct, an imported record included, and lowers to an in-place drop that calls the record's imported
destructor and releases no storage.

## Rule

`new (storage) T(args)` is accepted for an imported type when:

- the type is complete: it has an imported object layout, is not incomplete and carries no deferred import
  error. Without that layout there is no size and no alignment, so there is no storage contract to check and
  no constructor to call;
- the type is a C++ record, or a C struct or union;
- the destination has the exact type `T*`, as for any other placement construction;
- for a C struct or union, which has no constructors, there are no arguments: the placement is that type's
  zero value, exactly as `new S()` and `default(S)` are. With arguments it stays rejected, with the same
  diagnostic `new S(...)` already gives;
- `trailing:` placement is not combined with an imported type: the extent of the flexible tail is computed
  from this compiler's own layout, while the tail of an imported record is laid out by Clang.

The constructor is selected among the type's imported constructors by the ordinary construction site, with
the same overload rules, conversions and default arguments as any other type. A record whose constructor is
not accessible, not viable or ambiguous is reported by the construction model as it already is for
`new T(args)`.

Storage and lifetime:

- the object's lifetime is owned by the expression; the storage is BORROWED and nothing in this path releases
  it. This is the ownership the placement expression already published, and it is why a local initialized by a
  placement construction is skipped by the automatic storage release of lexical cleanup;
- the lifetime ends with `destroy p`, which destroys the object at its address and releases nothing;
- `delete p` on a pointer whose storage is borrowed is now rejected for an imported type. C++'s `delete`
  destroys the object AND releases its storage through the record's own `operator delete`; for storage the
  object never allocated that would free memory it does not own. The diagnostic points at `destroy`;
- the allocator form `new (allocator) T(args)` stays rejected for an imported type. That form OWNS the
  storage it allocated, and the obligation to return it to that allocator is carried by the object's class
  descriptor sidecar. An imported object has no descriptor and no header of this compiler's making, so there
  is nowhere to record which allocator must release it;
- a construction that fails leaves nothing registered and nothing destroyed: the storage is the caller's and
  this path never took responsibility for it. A constructor that throws propagates as any other imported call
  does.

A NativeSharp target keeps its previous behaviour in every respect, including the zero-initialization of the
storage before the constructor runs and the class descriptor written into the object header.

## Change

- `src/Frontend/Bodies/ExpressionCore/ConstructionAndLifetimeExpressions.cpp`:
  - `completePlacementImportedTarget` (new): the conditions above for an imported target, each with its own
    diagnostic, in place of the single blanket rejection;
  - `analyzeExpressionKindPlacementConstructionExpression`: the rejection is gone; an imported target is
    checked by that function and then follows the ordinary construction site. The allocator form is rejected
    for an imported target, after allocator selection has been determined;
  - `analyzeExpressionKindDeleteExpression`: `delete p` is rejected when `p` is a local whose storage
    ownership is borrowed and whose pointee is an imported type.
- `include/nativesharp/Frontend/ProjectMethodBodyModel.h`: declaration of `completePlacementImportedTarget`.
- `src/Frontend/MIR/Internal/MirNodeMachine.cpp`, `PlacementConstruction`:
  - the size and alignment of an imported target come from the imported value layout of the target type, the
    same query the construction of that type's value uses; the struct layout model describes NativeSharp
    structs only, and the placement node's own type key is the pointer `T*`, not the value;
  - the storage is zero-initialized for a NativeSharp target, as before, and for an imported target only when
    no constructor was selected (the zero value of a C struct or union). A C++ constructor initializes the
    object itself, so zeroing first would be a write C++ never makes.

Nothing was added to the HIR: the placement frame already carries the target ordinal, the selected
constructor member and the borrowed storage ownership for any type.

## Impact

- Only declarations that were errors become valid. Every other construction form of an imported type (value
  in a destination, heap, array) and every placement construction of a NativeSharp type are untouched.
- `delete p` of an imported object in borrowed storage changes from accepted (and freeing storage it does not
  own) to rejected. This is reachable today only through a pointer whose storage ownership is borrowed, which
  until now could not be produced by a placement construction of an imported type.

## Limits and pending

- Not compiled, not linked and not run at this stage, by instruction: the chain was reviewed statically from
  the analysis through the MIR to the existing placement lowering.
- Not verified: that the construction model resolves imported constructors for a site of placement kind
  exactly as it does for a value or heap site. Site kind does not take part in candidate collection or
  ranking as far as the code shows, and the HIR requires a resolved binding either way, but this has not been
  observed running.
- Not verified: a record whose constructor adapter Clang cannot generate (an abstract record, a constructor
  that is deleted or inaccessible). The exposure is the same as for `new T(args)`, where the failure is an
  interop session error rather than a miscompile, but the placement form has not been observed failing.
- A record with virtual bases has its own constructor and destructor adapters (X3-03). Whether the selected
  constructor for such a record resolves to that adapter in the placement path has not been verified.
- `destroy p` of an imported object is pre-existing behaviour and was not changed. For a record whose
  destructor is trivial it is a no-op, as in C++.
