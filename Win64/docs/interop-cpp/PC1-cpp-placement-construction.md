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
- `delete p` on a pointer whose storage is borrowed is rejected for an imported type. C++'s `delete` destroys
  the object AND releases its storage through the record's own `operator delete`; for storage the object never
  allocated that would free memory it does not own. The diagnostic points at `destroy`. The question is asked
  of the operand's storage provenance, not of a name, so it follows the pointer through the forms that carry
  that provenance (below);
- the allocator form `new (allocator) T(args)` stays rejected for an imported type. That form OWNS the
  storage it allocated, and the obligation to return it to that allocator is carried by the object's class
  descriptor sidecar. An imported object has no descriptor and no header of this compiler's making, so there
  is nowhere to record which allocator must release it;
- a construction that fails leaves nothing registered and nothing destroyed: the storage is the caller's and
  this path never took responsibility for it. A constructor that throws propagates as any other imported call
  does.

A NativeSharp target keeps its previous behaviour in every respect, including the zero-initialization of the
storage before the constructor runs and the class descriptor written into the object header.

## How the provenance of the storage travels

The rejection of `delete` is only as good as the provenance it reads. What carries it today:

- a local declared with an initializer takes the initializer's provenance
  (`finishVariableAnalysis`, `pendingStorageOwnership`), so `T* q = p;` keeps it;
- reading a local carries the local's provenance into the expression
  (`analyzeLocalIdentifier`), which is what makes the previous point work and what the
  `delete` check reads;
- `move(p)` keeps it (`MoveExpressions.cpp`);
- a conversion keeps it (`ConversionExpressions.cpp`), so a cast or an upcast of the pointer does not lose it;
- a conditional reports borrowed when either branch does, by the same rule that already keeps the borrow of
  either branch (added here);
- for a POINTER local the answer is FLOW-SENSITIVE, because the provenance of the storage is a property of
  the value and not of the variable. A fact in the ownership-flow state (`OwnershipFlowStorageFacts::
  borrowedStorage`) says that the local's current value may point at borrowed storage. A declaration that
  gives a pointer local such a value seeds it; an assignment sets it when the source is borrowed and CLEARS it
  when the source has any other provenance; the join of two branches takes the OR of them, so one path that
  leaves borrowed storage in the pointer keeps `delete` refused. Reading the local reports the fact, so every
  expression built from it carries it.

So `p = new T(args); delete p;` after the same local held a placement pointer is accepted again, which a
conservative MAY mark on the symbol refused, and `if (c) p = new (buf) T(); delete p;` stays refused. The
symbol keeps the MAY ownership it always had, which is what a declaration copied from the local reads and what
every other kind of local (a class reference, a `scope` local) uses unchanged: the flow fact narrows the answer
only for pointer locals.

A field of `this` is covered inside the body that stores into it: an assignment that leaves such a field
pointing at an object in borrowed storage is remembered for that body, and `delete this.field` is refused
there, with its own diagnostic. A field is reachable from every method of the type and the body model answers
nothing about what another method stores in it, so the record only grows and says nothing beyond the body
being analyzed: a field written in one method and deleted in another is not covered, and closing that needs a
whole-program provenance, which is not implemented.

What carries nothing, and is therefore accepted as it was: the result of a call, an element of an array, a
parameter, and a pointer rebuilt from an integer. The provenance of those is not a property of the expression and
the compiler would have to prove it across stores it cannot see. Rejecting `delete` there would refuse the
documented heap form too (a `T*` field or a factory result created with `new T(args)`, which HN1 supports and
whose `delete` is correct), so the boundary is where C++ itself offers nothing: `delete` on a pointer whose
origin the program does not state is the programmer's claim, in NativeSharp as in C++.

## Change

- `src/Frontend/Bodies/ExpressionCore/ConstructionAndLifetimeExpressions.cpp`:
  - `completePlacementImportedTarget` (new): the conditions above for an imported target, each with its own
    diagnostic, in place of the single blanket rejection;
  - `analyzeExpressionKindPlacementConstructionExpression`: the rejection is gone; an imported target is
    checked by that function and then follows the ordinary construction site. The allocator form is rejected
    for an imported target, after allocator selection has been determined;
  - `analyzeExpressionKindDeleteExpression`: `delete p` is rejected when the OPERAND's storage ownership is
    borrowed and its pointee is an imported type. Reading the operand instead of recognizing a local by name
    is what makes the rejection follow aliases, moves, conversions and conditionals.
  - `completePlacementImportedTarget` also refuses a record that needs destruction and has no imported
    destructor member: `destroy` ends such an object by calling that destructor, so without it the object
    could be constructed and never destroyed, and the failure would appear far away as a lowering that finds
    no destructor. The two questions are asked in the only order that works: whether the object NEEDS
    destroying is Clang's answer about the record (`cppValueTraits->trivialDestructor`), and whether this
    compilation CAN destroy it is the member model's. Asking `typeRequiresValueDrop` first would answer no for
    exactly the record being refused, because that query is true of a type that HAS a destructor member -- it
    is kept as a second trigger, for the NativeSharp side of the question (a record whose fields own storage),
    and for a record restored from a precompiled surface, whose value traits are absent and whose destructor
    that surface publishes when it has one.
- `src/Frontend/Bodies/ExpressionCore/OperatorAndConditionalExpressions.cpp`: a conditional expression keeps
  the borrowed storage provenance of either branch, beside the borrow of either branch it already kept.
- `src/Frontend/Bodies/AssignmentAnalyzer.cpp`, `validateAssignmentTargetStorage`: an assignment to a pointer
  local joins the source's borrowed storage provenance into the local, where that function already joins the
  pointer's one-past-end and C alias properties.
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

## The route, checked statically

- Constructor. The construction site selects among the type's imported constructors; the MIR placement node
  carries the selected member and the LLVM lowering calls it with the storage first and the arguments after.
  That is the same call the construction of a C++ value in its destination emits
  (`lowerValueConstruction`, the ordinary branch), so the ABI assumption is not a new one.
- Destructor. `destroy p` lowers to the in-place drop, which calls the record's imported destructor and
  releases no storage (`emitValueDropAddress`); a record whose destructor is trivial drops to nothing, as in
  C++. A record that needs destruction and has no imported destructor is now refused at the construction.
- Layout and alignment. Both come from the imported value layout of the target type, the same query the value
  construction uses, and the object occupies exactly that size and alignment. What is CHECKED is the declared
  type of the destination: the operand must be a `T*`, which carries the type's alignment as a contract. That
  it is a real address with that much room and that alignment is the caller's claim, as it is for C++'s
  placement new: a `T*` obtained by casting an arbitrary address asserts the contract rather than proving it,
  and this analysis does not inspect the address.
- Construction failure. The constructor call is a potentially throwing call, as everywhere else. Nothing is
  registered to destroy a half-constructed object and nothing releases the storage: the storage is the
  caller's and a constructor that throws leaves no object, which is what C++ does for placement.
- Virtual bases. A record with virtual bases has its constructor and destructor imported as the virtual-base
  lifetime adapters (X3-03): the interop layer sets `virtualBaseRecordUsr` on the record's lifetime family, so
  the member the placement path calls is already that adapter, which passes the Microsoft most-derived flag.
  No special case here.
- `destroy` against storage release. `destroy` is the in-place drop; `delete` destroys and releases. The
  placement expression publishes borrowed storage, cleanup never releases the storage of a
  placement-constructed local, and `delete` on borrowed storage of an imported type is refused.

## What else the provenance touches

Nothing else decides differently. Every other reader of an expression's or a local's storage ownership compares
it against `Owned` (the automatic release of a local's storage in cleanup, the argument classification of a
call, the storage release of a coroutine frame), so a pointer that now reports `Borrowed` where it reported
nothing changes none of them. The two readers that test for `None` are the classification of an async yield
result and its branch evidence, and both also require a numeric or boolean type or a specific node kind, which
a pointer is not. The visible effect is the model dump, which prints the storage ownership of each local: a
pointer local that copies a placement pointer now prints `borrowed`.

## Limits and pending

- Not compiled, not linked and not run at this stage, by instruction: the chain was reviewed statically from
  the analysis through the MIR to the existing placement lowering.
- An object initializer on an imported placement target is not a case: the extra children a construction node
  can carry are the IMPLICIT field initializers of the target, collected only when the construction selected
  the implicit default constructor (`collectImplicitOrdinaryConstructionFields`), and for an imported record
  that selection means its default constructor is trivial, which by C++'s own rules makes the default
  constructor of every field trivial too, so nothing is collected.
- An abstract record, and a constructor that is deleted or inaccessible, are not checked here and are not
  plumbed: `CppImportedTypeDeclaration` does not carry abstractness, and carrying it would mean a new flag in
  the cached header index format. The exposure is the same as for `new T(args)` and it is a diagnosed interop
  error when Clang refuses to generate the constructor adapter, not a silent miscompile. The decision is to
  leave it there rather than change a cache format for a better message.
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
