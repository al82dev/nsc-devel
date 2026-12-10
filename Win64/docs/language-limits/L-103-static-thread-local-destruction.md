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

The first implementation of the per-thread registry used fiber local storage, and that was wrong in four
ways, all of them from the same root: the unit of an FLS value is the FIBER and the unit of the objects is the
THREAD.

1. An FLS value follows the fiber, not the thread. Its callback also runs when a fiber is deleted and when the
   slot is freed, while the object, its state and its node live in the image's static TLS, which is per thread
   and shared by every fiber of that thread. Deleting a fiber would therefore destroy objects of a thread that
   is still running, and a thread that ended while running a fiber other than the one that registered got no
   callback for that list, so those registrations were lost.
2. With C runtime startup, `nsc_run_at_exit` is handed to `atexit` before the program runs, so by the LIFO
   order of `atexit` it ran LAST: after the static destructors registered later. The single late drain of the
   thread's objects therefore ran after the statics, which is the opposite of what C++ asks for the objects of
   the main thread.
3. `FlsAlloc` can fail and the result of `FlsSetValue` was ignored, so an instance could stay constructed with
   no destructor registered and nothing said so.
4. The FLS index and its callback are process-wide and outlive the image. In a DLL that is unloaded while
   other threads are running, the slot stays registered with a callback that points into code that is gone.

The second implementation moved the list to the image's thread-local storage and drove it from a TLS callback,
which answers 1, 3 and 4, but it answered 2 the wrong way: it handed the objects of the thread that loaded the
image to the PROCESS registry, one by one, so that `atexit` would interleave them with the static destructors
in reverse order of registration. That is not the contract. [support.start.term] says a call to `exit` destroys
FIRST the objects with thread storage duration associated with the calling thread, and only then the objects
with static storage duration and the functions registered with `atexit`; [basic.start.term] states it as a
happens-before: "the completions of the destructors for all initialized objects with thread storage duration
within that thread strongly happen before the initiation of the destructors of any object with static storage
duration". Interleaving breaks it with a two-line counterexample: a per-thread object constructed, a static
object constructed after it, and termination destroys the static one first. Two more defects came with that
decision: the node of such an object is in the thread's own storage, so a process list that still holds it
after the thread ended holds a pointer into released storage, and the destructor it runs reads the state of
whichever thread runs it; and nothing said that `atexit` can fail, while the per-thread push cannot.

## Rule

A `static thread_local` local of a type that needs destruction is accepted. Per thread, and only for the
thread that constructed an instance:

- the initializer runs once (unchanged: the per-thread state guard already did this);
- the destructor of that thread's instance runs when that thread ends;
- within one thread, instances are destroyed in reverse order of construction;
- a thread that never reaches the declaration constructs nothing and destroys nothing;
- a construction that fails registers nothing: registration is emitted after the initializer, on the path that
  completed it, and the thunk additionally destroys only a state that reads as initialized, which it claims
  before destroying, so neither a failed construction nor a second drain can destroy an instance;
- registration cannot fail: nothing is allocated and no slot is reserved.

A static local that is not thread-local keeps the previous behaviour exactly: one instance, registered with
`__nativesharp_at_exit`, destroyed at normal process termination in reverse order of registration.

Order inside a thread: the list runs newest registration first and POPS ONE NODE AT A TIME, so an object
constructed by a destructor is destroyed before the objects registered before it. Reverse order of
construction holds even for objects that appear while the list is already running.

Order against the objects of the process: every ending drains the calling thread's list BEFORE the first
static destructor, which is the contract quoted above. The drains are at the three points an ending passes
through -- the return from `main` (in the entry, before the result reaches the C runtime or
`__nativesharp_environment_exit`), the top of `__nativesharp_environment_exit` (before the C runtime's
termination hook and before the image's own handlers), and the start of `nsc_run_at_exit` as the last net.
Each is idempotent: the list is empty once it has run. No thread's objects are registered with the process
registry, so no list outlives the storage of the thread that owns it.

A thread that ends on its own destroys its objects in its detach callback, as soon as they can be destroyed.

Fibers. The objects are per thread, so they are not destroyed when a fiber ends and they survive a fiber
switch, which is the contract of the image's static TLS. A fiber-local lifetime is not offered.

## Change

- `src/Runtime/WindowsRuntimeBuilder.cpp`:
  - `buildThreadExitRegistry`, the per-thread twin of `buildAtExitRegistry`, keeps the calling thread's handler
    list in a WIN32 TLS SLOT of the image and is driven by a TLS CALLBACK of the image, which is the
    mechanism a C runtime itself uses for `thread_local` destructors and which the loader calls with no C
    runtime startup: process attach and detach, thread attach and detach. The callback drains the calling
    thread's list at thread detach and at process detach, which covers a DLL unload, whichever thread unloads
    it. The image's own exit handlers are reached from the callback ONLY at process detach: a thread that ends
    in a program that keeps running must leave every static object of the process alive, and the run of the
    process list claims termination once, so running it there would also stop the real end from destroying
    anything. The callback's address is a pointer in `.CRT$XLB`, kept visible and pinned in `llvm.used`: when the
    module already has such a list, the entry is appended to it instead of being left out.
  - `__nativesharp_thread_at_exit` pushes the node on that list with a plain load and store, for EVERY thread:
    the list is private to the thread, so no atomics, no allocation and no slot are involved, and there is no
    failure to report.
  - `__nativesharp_thread_at_exit_run` runs the thread's list, popping one node at a time, which is what makes
    the order hold for an object constructed by a destructor.
  - `buildStart` drains the calling thread's list in the block that follows the return from `main`, for both
    entry shapes: before the result is handed to the C runtime, whose termination runs the static destructors
    and the handlers of `atexit`, and before `__nativesharp_environment_exit` in the entry that ends the
    process itself.
  - `buildEnvironmentExit` drains it at the top of `__nativesharp_environment_exit`, before the C runtime's
    termination hook and before the image's own exit handlers, and builds the thread registry before the
    process one.
  - `buildAtExitRegistry` still drains it on the branch that claims the process list: that is the last net,
    for a list reached from the C runtime's `atexit` without passing through the drains above and for a
    per-thread object that a static destructor reaches for the first time while termination is running.
- `include/nativesharp/Runtime/RuntimeAbiContract.h`: `__nativesharp_thread_at_exit` (`void(ptr)`) and
  `__nativesharp_thread_at_exit_run` (`void()`) are symbols of the runtime ABI and are now contracted, with
  the symbol set at version 7. The first was already defined by the runtime module without being contracted,
  which the ABI verification rejects as an uncontracted symbol; the second is needed by the entry, which is
  built on its own for an image whose runtime comes from the support library. The checked-in bootstrap
  contract and the expectations that freeze the symbol set were updated with it, the manifest fingerprint
  included (recomputed by hand: `41aa8f6784585b20`, with the method verified against the state in which the
  previous literal was written).
- `src/Linker/WindowsRuntimeImports.cpp`: nothing added. The fiber local storage imports of the first
  implementation (`FlsAlloc`, `FlsFree`, `FlsGetValue`, `FlsSetValue`) are gone with it; the registry needs
  only `GetCurrentThreadId`, which the foundation symbols already carried.
- `src/LLVM/Lowering/OopLlvmStaticLocals.cpp`, `emitStaticLocalExitRegistration`: the rejection is gone. A
  per-thread static local marks its exit node thread-local, so each thread links the destructor of its own
  instance into its own list, and registers with `__nativesharp_thread_at_exit` instead of
  `__nativesharp_at_exit`. Everything else (node shape, one registration per initialization, registration
  before the state is published) is unchanged, and the destructor thunk needs no change: it reads the
  thread-local state and storage of the thread it runs on.

## Impact

- Only declarations that were errors become valid. No accepted program changes meaning: the process registry,
  its order and its handlers are untouched, and an image that never declares a per-thread static local needing
  destruction registers nothing.
- The per-thread registry is part of the runtime module family that defines `__nativesharp_at_exit`, so every
  flavour that has the process registry has this one too.

## Limits and pending

- Not compiled, not linked and not run at this stage, by instruction: the lowering and the emitted IR are
  reviewed statically only.
- The TLS callback depends on the image having a TLS directory, which is what gives the image its static TLS
  in the first place: the same support the per-thread storage of these locals already needs. Whether the
  pointer in `.CRT$XLB` reaches the directory of the final image, in every form the link takes, is NOT
  verified: it needs a link to observe. If it does not, the drains of the exit paths still destroy the objects
  of the thread that ends the process, in the right order against the static objects, and what is lost is the
  destruction of a thread that ends while the program runs.
- Corrected after the first run of the suite: the list head was a `thread_local` global, and the MSVC ABI
  reaches one through `_tls_index`, which the TLS support object of the C runtime defines. This runtime is
  linked into images with no C runtime, so NSLink reported `_tls_index` unresolved and NOTHING built against
  the independent runtime library could link -- not only programs using a per-thread static local. The head
  is now a TLS slot taken with `TlsAlloc` on the first registration of the process, with one exchange that
  settles the race (the loser frees its slot with `TlsFree` and keeps the winner's), read and written with
  `TlsGetValue`/`TlsSetValue`. `TlsFree` joins the imported Windows symbols; the other three were already
  imported for the exception slot. Demonstrated by building and running the three fixtures of CL-LANG-016
  outside the suite: each links and reaches its exit code 42.
- Corrected after review: the detach block of the callback was entered for thread detach and for process
  detach alike and ran the image's exit handlers in both, so an ordinary thread exit destroyed every static
  object of a living process and claimed the process list, leaving nothing to destroy at the real end. The
  call is now on a branch taken only at process detach. Demonstrated by reading the emitted control flow;
  not executed.
- A thread killed with `TerminateThread` runs no handler, as nothing else of that thread runs either, and
  neither does a thread that ends while the process is already terminating.
- When a DLL is unloaded, the thread that unloads it destroys its own objects in the process detach callback.
  The objects of threads that are still running are not destroyed: the loader releases their TLS block for the
  unloaded module without calling anything, and nothing in a process may reach another thread's thread-local
  storage. A C runtime has the same hole.
- A static destructor that reaches a per-thread static local for the FIRST time while termination is already
  running registers it after the drains of the exit path have run; it is then destroyed by the last net inside
  `nsc_run_at_exit`, or by the process detach callback, which is after other static destructors. Ordering it
  before them would need the per-thread list to be consulted between every two static destructors, which the
  C runtime's `atexit` does not offer.
- The fingerprint literal of the ABI contract test was stale before this change: it was written for the state
  with 99 symbols and symbol set 4, while the symbol set had since moved to 6. It now matches the contract
  again. Not executed (tests are not run at this stage).
