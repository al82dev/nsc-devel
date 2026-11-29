# SL1 — Destroying static locals at normal termination

## Situation

A static local that needs destruction has a destructor thunk. The thunk destroys the value only if its
initialization completed (state 2), and claims it so that it runs at most once (NS304-T01-F06).

The thunks were listed in `llvm.global_dtors`. For the Windows target, that table becomes an entry in the C runtime
terminator section `.CRT$XTX`. Only a C runtime termination runs that section, which caused two problems:

- **NativeSharp entry.** An executable started by the NativeSharp entry never ran its static-local destructors.
- **C runtime detection.** The terminator section made the program's own object look like an input that needs the
  C runtime startup (CR1). An executable then required the C runtime libraries only because it had a destructible
  static local. A DLL was rejected.

## Contract

### Registration

- A static local whose type needs destruction registers its destructor thunk with the image's exit handlers.
- It registers when its initialization completes: after the value is constructed and before the guard publishes
  state 2.
  - Every thread that observes the value as initialized therefore also observes its destruction as scheduled.
  - An initialization that fails or panics registers nothing, so only a value that was constructed is destroyed.
- The initialization guard runs this code once, so each static local registers at most once.
- The registration node `{ ptr next; ptr handler }` is a private global of the module, one per static local.
  Registering therefore never allocates and cannot fail.
- `llvm.global_dtors` is no longer emitted for static locals.

### Image exit handlers (runtime support library)

- `__nativesharp_at_exit(ptr node)` registers a handler. It behaves in one of two ways:
  - **A C runtime `atexit` is installed:** the handler goes to that `atexit`.
  - **No `atexit` is installed:** the node is pushed on the image's list with an atomic compare-and-exchange, so
    threads may register concurrently.
- `__nativesharp_at_exit_install(ptr)` installs the C runtime's `atexit` and registers the image's list with it.
- The image's list runs once, last registered first:
  - The first run claims termination. A later run returns at once, so a handler that requests an exit does not
    run the handlers again.
  - A handler that is registered while the list runs is run too. For example, a destructor may reach a static
    local for the first time.

### Termination

- **NativeSharp entry.**
  - When `main` returns, the entry ends the process through `__nativesharp_environment_exit(result)`, as a
    requested exit does.
  - `__nativesharp_environment_exit` runs the image's exit handlers, then calls `ExitProcess`, unless a process
    exit hook is installed (CR2).
- **Entry started through the C runtime.**
  - Before the program runs, `main` installs the C runtime's process exit (CR2) and its `atexit`.
  - Static locals then register with the C runtime, so its single `exit` runs them once, together with the C++
    library's static destructors and in reverse order of registration.
  - The install also registers the image's own list with that `atexit`. That list holds the handlers registered
    before the install, for example a static local first reached from a C++ dynamic initializer. It runs once.
  - Every handler is in exactly one list, so nothing is destroyed twice.
- **Abnormal ending.** A panic, a failed exception-handling initialization, or another abnormal ending still calls
  `ExitProcess` directly, and no exit handler runs.
- **NativeSharp DLL.** A DLL has its own copy of the support library and no unload hook. Its static locals register
  on the DLL's own list, which is not run when the DLL unloads. The DLL is no longer rejected for having them.

## ABI

The runtime ABI contract gains two functions, and the runtime symbol set goes from 5 to 6:

- `__nativesharp_at_exit` — `void(ptr)`;
- `__nativesharp_at_exit_install` — `void(ptr)`.
