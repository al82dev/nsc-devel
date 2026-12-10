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

Order. For the thread the image was attached on -- the thread that runs the entry of an executable -- the
objects are registered with the process registry, one by one. With the C runtime those registrations are
forwarded one by one to `atexit`, so a thread-duration object constructed after a static one is destroyed
before it, in reverse order of registration and interleaved with the C++ static destructors, which is what
C++ asks for the objects of the main thread. Any other thread destroys its own objects when it ends, which is
as soon as they can be destroyed.

Fibers. The objects are per thread, so they are not destroyed when a fiber ends and they survive a fiber
switch, which is the contract of the image's static TLS. A fiber-local lifetime is not offered.

## Change

- `src/Runtime/WindowsRuntimeBuilder.cpp`:
  - `buildThreadExitRegistry`, the per-thread twin of `buildAtExitRegistry`, keeps the calling thread's handler
    list in a THREAD-LOCAL global of the image and is driven by a TLS CALLBACK of the image, which is the
    mechanism a C runtime itself uses for `thread_local` destructors and which the loader calls with no C
    runtime startup: process attach and detach, thread attach and detach. The callback records the attach
    thread at process attach, drains the calling thread's list at thread detach, and drains it at process
    detach, which covers a DLL unload and an exit from a thread that is not the attach thread. The callback's
    address is a pointer in `.CRT$XLB`, kept visible and pinned in `llvm.used` when the module has no such
    list yet.
  - `__nativesharp_thread_at_exit` pushes the node on that list with a plain load and store -- the list is
    private to the thread, so no atomics and no allocation are involved and there is no failure to report --
    except on the attach thread, whose node it hands to `__nativesharp_at_exit`.
  - `nsc_run_thread_at_exit` takes the thread's list and runs it, newest registration first, and keeps taking
    until it comes back empty, so a destructor that reaches a per-thread static local for the first time is
    run too; the list is detached before it runs, so nothing runs twice.
  - `buildAtExitRegistry` still calls `nsc_run_thread_at_exit` on the branch that claims the process list.
    What that drain now covers is a thread that ends the process without being the attach thread, and an image
    whose TLS callbacks never ran.
  - `buildEnvironmentExit` builds the thread registry before the process one, so the call above resolves to a
    definition in the same module.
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
  in the first place: the same support the per-thread storage of these locals already needs. If an image has
  TLS data but no callback directory, the attach thread is never recorded, every thread uses its own list, and
  only the thread that ends the process drains its own. Not verified on a linked image.
- A thread killed with `TerminateThread` runs no handler, as nothing else of that thread runs either, and
  neither does a thread that ends while the process is already terminating.
- When a DLL is unloaded, the thread that unloads it destroys its own objects in the process detach callback.
  The objects of threads that are still running are not destroyed: the loader releases their TLS block for the
  unloaded module without calling anything, and nothing in a process may reach another thread's thread-local
  storage. A C runtime has the same hole.
- The objects of the attach thread are registered with the process registry. If that thread ends before the
  process, its objects are destroyed at termination instead of at its own exit; the handler then runs on
  another thread, where the state guard of the thunk reads a state that is not `initialized` and destroys
  nothing. That is a missed destructor, never a wrong one.
