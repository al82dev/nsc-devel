# NativeSharp Debug Artifact Contract 1.0

**Status:** normative candidate for NativeSharp 1.0 debug support<br>
**Supported target:** x86_64-unknown-linux-gnu  
**Artifact format:** standard DWARF in ELF objects, executables and shared libraries  
**Private sidecar formats:** not supported and not required

This document defines the compiler-facing contract between `nsc`, the ELF linker and a native
debugger (GDB or LLDB). The words **must**, **must not**, **shall** and **shall not** are normative.

## NSC-DEBUG-001 — Independent optimization and debug selections

Optimization and debug information are independent selections. `-O0` through `-O3` shall not
implicitly enable or disable debug information.

The compiler shall accept these case-sensitive debug options:

- `-g0`: emit no DWARF debug information;
- `-gline-tables-only`: emit source files, procedures and line tables;
- `-g`: emit the full supported NativeSharp debug profile.

If more than one debug option is present, the last one wins. The default remains `-g0` for
compatibility. A debug option used by an action that cannot emit an object, library or executable
shall be diagnosed as a command-line error unless that action explicitly documents inspection of
the selected profile.

## NSC-DEBUG-002 — Standard Linux artifacts

Every enabled debug profile shall keep its DWARF sections (`.debug_info`, `.debug_abbrev`, `.debug_line`,
`.debug_str` and the others the profile needs) in the ELF executable or shared library that the linker produces;
there is no separate program database. The compilation directory recorded in the compile unit shall be the
remapped path (NSC-DEBUG-005), not a build-machine absolute path.

ELF objects shall retain the standard DWARF sections and the relocations the linker needs to place procedures and
ranges after final layout. NativeSharp shall not require a proprietary `.nsdbg` sidecar or a private debugger
protocol to recover source mappings. The object is the producer/linker handoff and shall be independently
inspectable (`llvm-dwarfdump`) before linking.

## NSC-DEBUG-003 — Minimum usable profile

The first conforming debug slice shall provide, for user-authored code:

- one compile unit with producer and language identity;
- normalized source file identity;
- procedure records with separate display and linkage names;
- instruction locations sufficient for file-and-line stepping;
- standard frame and unwind information (`.eh_frame`) emitted by the x86-64 System V backend.

Compiler-generated prologues, epilogues and helper instructions must not systematically appear as
user source statements. The required behavior is correct stack walking through the call frame information.

## NSC-DEBUG-004 — Full NativeSharp profile

The full `-g` profile shall extend the minimum profile with lexical scopes, parameters, initial
locals, NativeSharp types, variable locations and location ranges. It shall describe values that
move or disappear under optimization without inventing stale locations.

The profile shall cover ordinary methods, constructors, lambdas, callbacks, C exception-boundary
wrappers, static initializers, destruction helpers, virtual/interface dispatch paths and landing pads.
Generated procedures shall remain distinguishable from user-authored procedures.

Internal synthesized procedures that own executable behavior, including static initialization,
destruction entries, typed-catch filters and closure-context destruction, shall be marked
artificial but shall not be classified as thunks. ABI adaptation boundaries, including C exports
and callback exception guards, shall be marked both artificial and thunk. This distinction must
survive in the subprogram metadata (`DIFlagArtificial`, `DIFlagThunk`); DWARF publishes `DW_AT_artificial`.

An interface or virtual method table that already stores the concrete implementation entry point
shall not gain a wrapper merely to manufacture a debug frame. Its user-authored implementation is
a normal procedure, and inline table lookup remains attributed to the source call site. Only a
real ABI receiver/signature adjustment may introduce an artificial thunk between those frames.

Landing pads and cleanup continuations that are physical ranges inside a user procedure shall
remain part of that logical procedure; they shall not be published as invented user procedures.
Synthesized typed-catch filters remain artificial procedures because they own executable behavior.
At O0, any exception-handling lowering that promotes locals shall retain a stoppable source anchor
for each nonempty catch body, and catch/finally/throw locations shall not be attributed wholesale
to the enclosing `try` statement.

NativeSharp enums shall be emitted as enumerations with their declared underlying integer type and
enumerators. Structs and unions shall use their authoritative physical size, alignment, field
offsets and accessibility. Class references shall point to a named class type that describes the
object layout, base class and instance fields; interfaces remain opaque references unless an
authoritative object layout exists. Native arrays and strings shall expose their physical
length-prefixed header and inline data tail. Managed delegates shall expose the four-pointer ABI-1
cell (`Code`, `Receiver`, `ContextDestroy`, `CellFree`). Closed generic display names shall use a
stable source-level spelling rather than the internal materialization hash. A captured value shall
be described at its capture-cell value address when that address is materialized; an optimized-away
capture shall not receive an invented location.

Under optimization, a value that is materialized shall use the location or constant reported by
the backend for only its valid machine-code ranges. Multiple register or stack ranges, range gaps,
and aggregate fragments are valid and shall be retained. A value eliminated by optimization shall
remain identifiable as optimized away without a fabricated range. Inline sites and their nested
variables shall remain attached to the source call site. Loading a captured value shall update its
location to the loaded SSA value so an inlined or standalone closure does not incorrectly report a
used capture as optimized away.

## NSC-DEBUG-005 — Source identity and reproducibility

Source records shall use normalized paths and content checksums when the LLVM/DWARF producer
supports them. A documented path-remapping mechanism shall allow reproducible artifacts without
publishing private checkout roots.

NativeSharp source records shall carry a SHA-256 checksum of the exact source bytes loaded by the
compiler. Paths shall be encoded as UTF-8, lexically normalized and use `/` separators; a backslash is part
of a file name.

`-fdebug-prefix-map=<absolute-source-prefix>=<replacement-prefix>` remaps only the path published
in debug information; it shall not change which file is opened. The source prefix is matched on a
path-component boundary with case-sensitive comparison, as Linux paths are. Multiple options are allowed:
the longest matching prefix wins, and the last option wins ties. The replacement must be nonempty
and is normalized before the unmatched suffix is appended. With no matching option, the normalized
absolute source path is published.

Given equal source bytes, compiler identity, options, target and remapping inputs, debug artifact
generation shall be deterministic to the extent supported by the selected standard linker. Any
linker-controlled nondeterminism shall be measured and documented rather than hidden by a private
post-processing format.

## NSC-DEBUG-006 — Executable evidence

Debug support is conforming only when automated evidence verifies all applicable layers:

1. LLVM IR contains valid compile-unit, file, subprogram and location metadata;
2. emitted ELF objects contain the DWARF debug sections;
3. the linked executable or shared library keeps those sections;
4. `llvm-dwarfdump` reports the expected compile unit, subprogram, source file and line information;
5. O0 and O2 fixtures preserve executable behavior while retaining their declared debug profile.

Stepping in GDB or LLDB is a release acceptance check, not a substitute for the automated artifact
checks.
