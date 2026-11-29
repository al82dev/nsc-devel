# CR2 — Process termination when an executable starts through the C runtime

## Situation

An executable that starts through the C runtime (T15) has `mainCRTStartup` as its entry. That entry:

1. initializes the C runtime and runs the C and C++ initializers;
2. calls the NativeSharp `main`;
3. passes its result to the C runtime's `exit`.

`exit` runs the exit handlers, the C++ global destructors and the terminators, then ends the process.

A requested exit (`Environment.Exit`) called `ExitProcess` directly. That ended the process without the C runtime's
termination: registered exit handlers and C++ global destructors did not run, and buffered C output could be lost.

## Contract

- The runtime support library defines `__nativesharp_process_exit_install(ptr)`. It records the image's process
  exit hook in a variable private to the support library, which starts empty.
- `__nativesharp_environment_exit(code)` calls the hook when one is installed. Otherwise it calls `ExitProcess(code)`
  as before.
- When the C runtime calls the `main` of an entry started through it, the first thing that `main` does is install
  its hook. The program runs after that.
- The hook:
  - **First requested exit:** marks termination as started and calls the C runtime's `exit(code)`. `exit` runs the
    exit handlers, the destructors and the terminators once, then ends the process.
  - **Termination already started:** calls `ExitProcess(code)` directly. This covers a request made from an exit
    handler or a destructor, and a request made after `main` returned. `exit` is never re-entered and no handler
    runs twice.
- When the program's `main` returns, termination is marked as started before control goes back to the C runtime.
  The C runtime then calls `exit` with the result.
- A panic, a failed exception-handling initialization and other abnormal endings still call `ExitProcess`, like an
  abnormal C termination: the exit handlers and destructors do not run.
- An executable with the NativeSharp entry never installs a hook, and neither does a NativeSharp DLL, which has its
  own copy of the support library. Their requested exits behave as before.

## Initialization

- The C runtime is initialized once, by its own startup.
- NativeSharp's exception-handling state and program arguments are prepared once, by `main`, exactly as by the
  NativeSharp entry.
- Neither side initializes or releases the other's components.

## ABI

The new symbol `__nativesharp_process_exit_install`, with type `void(ptr)`, is part of the runtime ABI contract.
The runtime symbol set version goes from 4 to 5.
