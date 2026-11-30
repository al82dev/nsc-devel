// Internal declarations shared by the C sources of the linux-x64 runtime.
//
// The runtime of a linux-x64 program implements the target-neutral `__nativesharp_*` surface of
// RuntimeAbiContract.h over the static C library. These sources are compiled to LLVM IR when nsc is built
// and the IR is embedded in nsc; LinuxRuntimeBuilder hands it to the driver as an LLVM module.
//
// Layout facts shared with the code nsc generates:
//   - a string or a one-dimensional array is { int64_t length; element data[length] };
//     the data starts at byte offset 8 and a string is never null terminated;
//   - an array of references stores element i at byte offset 8 + 8 * i;
//   - a delegate cell is { void* code; void* receiver }.
//
// Helper functions use the `nsrt_` prefix. Names that start with `__nativesharp_` are reserved for
// the contracted surface: the contract verifier rejects any other definition with that prefix.

#ifndef NATIVESHARP_LINUX_RUNTIME_H
#define NATIVESHARP_LINUX_RUNTIME_H

#include "LinuxRuntimeContract.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// Program entry helpers called by the entry module that LinuxRuntimeBuilder generates.
int32_t __nsrt_entry_main(void* mainFunction, int32_t passArguments);
_Noreturn void __nsrt_entry_start(void* mainFunction, int32_t passArguments);
// Hardware faults (LinuxRuntimeSignals.c): handlers installed by the program entry, alternate signal stacks.
void __nsrt_install_fault_handlers(void);
void* __nsrt_signal_stack_enter(void);
void __nsrt_signal_stack_leave(void* memory);
// Run-time binding of imports (LinuxRuntimeLibraries.c): the library handle, or null; the symbol, or null.
void* __nsrt_library_open(const char* name);
void* __nsrt_library_symbol(void* library, const char* name);

// Exit code used when the runtime cannot initialise or publish its own state. Same value as the
// Win64 runtime.
#define NSRT_RUNTIME_FAILURE_EXIT_CODE 253

// Strings and arrays.
int64_t nsrt_length(const void* value);
const char* nsrt_bytes(const void* value);
void* nsrt_new_string(const char* bytes, int64_t length);
void* nsrt_new_empty_value(void);
void* nsrt_new_string_from_cstring(const char* text);
char* nsrt_new_cstring(const void* value);
void nsrt_store_reference(void* array, int64_t index, void* element);

// Process state captured before the NativeSharp entry runs.
int nsrt_argument_count(void);
char** nsrt_argument_values(void);

// Writes all bytes to a descriptor, retrying after interruptions and partial writes.
bool nsrt_write_all(int descriptor, const char* bytes, size_t count);

// Ends the process the way ExitProcess does on Win64: C streams are flushed, exit handlers do not run.
_Noreturn void nsrt_terminate(int exitCode);

// Clock helpers.
int64_t nsrt_clock_nanoseconds(int clockId);

// Debugger detection, shared by diagnostics.
bool nsrt_tracer_attached(void);

#endif
