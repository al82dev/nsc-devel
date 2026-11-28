# CR3 — Automatic C runtime startup for executables

## Situation

T15 starts an executable through the C runtime only with `--crt-startup`, and the user has to supply the C runtime
libraries with `--link-lib`. An executable whose linked inputs need the C runtime startup was rejected by T16-003.
These inputs are C or C++ objects or static library members with initializers or terminators (CR1). The rejection
happened when the inspection recognized them. Otherwise the link failed with undefined C runtime startup symbols.

The need can be detected reliably. Those sections are only ever processed by the C runtime startup and
termination, and the same inspection already tells which inputs the link takes.

## Rule

For a project executable whose link takes at least one input with a C runtime startup section (CR1):

1. The executable starts through the C runtime: the entry is `mainCRTStartup`, which calls NativeSharp's `main`
   (T15). Termination follows CR2.
2. The C runtime startup libraries of the target are added to the link, once each.

   C and C++ sessions for an MSVC target are compiled for the DLL runtime (MR1), and their references link the
   DLL runtime's import libraries (RT1). So the startup libraries are the DLL runtime's:

   | Library | Directory | What it is |
   |---|---|---|
   | `msvcrt.lib` | `lib/x64` of the MSVC toolset | the runtime's static startup part |
   | `vcruntime.lib` | `lib/x64` of the MSVC toolset | |
   | `ucrt.lib` | `lib/ucrt/x64` of the Windows SDK | |
   | `kernel32.lib` | `lib/um/x64` of the Windows SDK | |

   The toolset is the one whose `vcruntime.h` is in a referenced system include directory. The SDK is the one whose
   `corecrt.h` is.
3. The executable is linked with lld-link, which links the MSVC C runtime.

## Errors

- The C runtime startup libraries cannot be identified, because no reference names the toolset or the SDK. The
  error names the input that needs the startup and suggests `--crt-startup` with the libraries.
- A startup library is missing. The error names the input that needs the startup and the missing library.
- A linker other than lld-link is selected, on the command line or through `NSC_LINKER`. The error names the input
  that needs the startup and the selected linker.

## Programs that do not need it

An executable whose linked inputs have no such section keeps:

- the NativeSharp entry;
- its linker selection;
- its link libraries;
- its termination.

## Explicit selection

`--crt-startup` still selects the C runtime startup for any executable. When the references identify the toolset
and the SDK, it now also adds the startup libraries. Otherwise the user still names them with `--link-lib`.

## DLLs

A NativeSharp DLL does not start the C runtime. Inputs with C runtime startup sections are still rejected there
(T16-003, with the CR1 rule).
