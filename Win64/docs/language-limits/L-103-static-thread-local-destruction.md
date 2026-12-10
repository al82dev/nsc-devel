# L-103 - Destruction of a `static thread_local` local whose type needs destruction

## Problem

A `static thread_local` local of a type that needs destruction was rejected:

    L-103 a static thread_local local whose type needs destruction is not supported yet

Initialization was already correct: `collectStaticLocalStorage` marks the storage, the state and the owner
globals of a per-thread static local as thread-local, so the compare-and-exchange guard runs the initializer
once per thread and each thread gets its own instance.

Destruction was the missing half. The image has one exit registry, `__nativesharp_at_exit`, whose list runs
once at normal process termination. A per-thread object cannot be destroyed from there: by the time that list
runs, the threads that owned those instances are gone and their thread-local storage with them, so the
registry would either destroy nothing or read storage that no longer belongs to it. Rather than destroy the
wrong instance, the lowering refused the declaration.

## Rule

A `static thread_local` local of a type that needs destruction is accepted. Per thread, and only for the
thread that constructed an instance:

- the initializer runs once (unchanged: the per-thread state guard already did this);
- the destructor of that thread's instance runs when that thread ends, before the process exit handlers of
  the thread that ends the process;
- within one thread, instances are destroyed in reverse order of construction;
- a thread that never reaches the declaration constructs nothing and destroys nothing;
- a construction that fails registers nothing: registration is emitted after the initializer, on the path
  that completed it, and the thunk additionally destroys only a state that reads as initialized, which it
  claims before destroying, so neither a failed construction nor a second drain can destroy an instance.

A static local that is not thread-local keeps the previous behaviour exactly: one instance, registered with
`__nativesharp_at_exit`, destroyed at normal process termination in reverse order of registration.

Ordering between the two registries, for the thread that ends the process: its own per-thread instances are
destroyed first, then the process-duration ones. A thread that ends on its own destroys its instances at that
moment, which is as soon as they can be destroyed and matches what a C++ implementation does for
`thread_local`.

## Change

- `src/Runtime/WindowsRuntimeBuilder.cpp`:
  - new `buildThreadExitRegistry`, the per-thread twin of `buildAtExitRegistry`. Fiber local storage is the
    only Win32 slot of its kind that calls back on thread exit (`TlsAlloc` has none; fiber local storage is
    also what a C runtime uses for its own `thread_local` destructors), so the slot holds the head of the
    calling thread's handler list and its callback runs that list. One slot serves the whole image: handlers
    are chained through the nodes, as in the process registry, and the node shape is the same
    `{ next, handler }`. The slot is allocated lazily on the first registration by any thread and published
    with a compare-and-exchange; the loser of the race frees the slot it had allocated, so the image never
    holds two. The list is per thread, so pushing a node needs no atomics at all. The drain detaches a list
    from the slot before running it and then keeps taking the slot until it comes back empty, so a destructor
    that reaches a per-thread static local for the first time and registers one more handler is run, and no
    list is run twice. It defines `__nativesharp_thread_at_exit` (registration), the slot callback and
    `nsc_run_thread_at_exit`.
  - `buildAtExitRegistry` calls `nsc_run_thread_at_exit` on the branch that claims the process list, before
    running it. The thread that ends the process never gets a thread exit callback, so this is the only place
    that can destroy its per-thread instances.
  - `buildEnvironmentExit` builds the thread registry before the process one, so the call above resolves to a
    definition in the same module.
- `src/Linker/WindowsRuntimeImports.cpp`: `FlsAlloc`, `FlsFree`, `FlsGetValue` and `FlsSetValue` added to the
  KERNEL32 foundation symbols, beside `TlsAlloc`/`TlsSetValue`. They are imports of the image, not reserved
  names: nothing was added to the reserved C ABI export names, so a library that imports them itself keeps
  working.
- `src/LLVM/Lowering/OopLlvmStaticLocals.cpp`, `emitStaticLocalExitRegistration`: the rejection is gone. A
  per-thread static local marks its exit node thread-local, so each thread links the destructor of its own
  instance into its own list, and registers with `__nativesharp_thread_at_exit` instead of
  `__nativesharp_at_exit`. Everything else (node shape, one registration per initialization, registration
  before the state is published) is unchanged, and the destructor thunk needs no change: it reads the
  thread-local state and storage of the thread it runs on.

## Impact

- Only declarations that were errors become valid. No accepted program changes meaning: the process registry,
  its order and its handlers are untouched, and an image that never declares a per-thread static local
  needing destruction allocates no slot and calls no fiber local storage function.
- The per-thread registry is part of the runtime module family that defines `__nativesharp_at_exit`, so every
  flavour that has the process registry has this one too.

## Limits and pending

- Not compiled, not linked and not run at this stage, by instruction: the lowering and the emitted IR are
  reviewed statically only.
- If the process is out of fiber local storage slots, registration does nothing and that instance is never
  destroyed. Leaking is the conservative outcome; the alternatives are destroying an object the program still
  holds, or ending the process from inside a constructor.
- A thread ended with `TerminateThread` runs no handler, as nothing else of that thread runs either.
- Not verified: a NativeSharp DLL unloaded while other threads of the process are still alive. The slot and
  its callback live in the image that was unloaded, and nothing frees the slot at unload, because the runtime
  has no unload hook yet. An image that stays loaded for the life of the process, which is the case for an
  executable and for a DLL that is not freed, is not affected.
