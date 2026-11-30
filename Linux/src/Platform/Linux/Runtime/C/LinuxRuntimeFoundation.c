// Foundation of the linux-x64 runtime: heap, process termination, console, command line and the
// helpers the program entry calls. See LinuxRuntime.h for the layout conventions.

#define _GNU_SOURCE
#include "LinuxRuntime.h"

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int nsrt_saved_argument_count = 0;
static char** nsrt_saved_argument_values = NULL;

// The exit handlers of the image: the destructors that run at normal termination, last registered first. A
// registration is a node { next; handler } that the caller owns for the life of the process (the compiler gives
// each static local its own), so registering never allocates and never fails.
// - __nativesharp_at_exit_install hands over the C library's atexit: every later registration goes to the C
//   library's own list, and the image's list is registered there too, for the handlers registered before it.
// - Without it the node is pushed on the image's list with an atomic exchange, so threads may register concurrently.
// - nsrt_run_at_exit runs that list once: the first call claims termination and the later ones return at once. A
//   handler registered while the list runs (a static local first reached by a destructor) runs too.
// The C library runs the list when the entry returns or exit is called (see nsrt_capture_process_state); a
// requested exit runs it before ending the process. A trap runs no handler.
typedef struct NsrtAtExitNode
{
    struct NsrtAtExitNode* next;
    void (*handler)(void);
} NsrtAtExitNode;

typedef int (*NsrtAtExitForward)(void (*handler)(void));
typedef void (*NsrtProcessExitHook)(int32_t exitCode);

static NsrtAtExitNode* nsrt_at_exit_head = NULL;
static NsrtAtExitForward nsrt_at_exit_forward = NULL;
static unsigned char nsrt_at_exit_started = 0;
static NsrtProcessExitHook nsrt_process_exit_hook = NULL;

static void nsrt_run_at_exit(void)
{
    if (__atomic_exchange_n(&nsrt_at_exit_started, 1, __ATOMIC_SEQ_CST) != 0)
    {
        return;
    }
    NsrtAtExitNode* entry = __atomic_exchange_n(&nsrt_at_exit_head, NULL, __ATOMIC_SEQ_CST);
    while (entry != NULL)
    {
        NsrtAtExitNode* next = entry->next;
        entry->handler();
        entry = next;
        if (entry == NULL)
        {
            entry = __atomic_exchange_n(&nsrt_at_exit_head, NULL, __ATOMIC_SEQ_CST);
        }
    }
}

void __nativesharp_at_exit_install(void* atExit)
{
    NsrtAtExitForward forward = (NsrtAtExitForward)atExit;
    __atomic_store_n(&nsrt_at_exit_forward, forward, __ATOMIC_SEQ_CST);
    forward(nsrt_run_at_exit);
}

void __nativesharp_at_exit(void* registration)
{
    NsrtAtExitNode* node = (NsrtAtExitNode*)registration;
    NsrtAtExitForward forward = __atomic_load_n(&nsrt_at_exit_forward, __ATOMIC_SEQ_CST);
    if (forward != NULL)
    {
        forward(node->handler);
        return;
    }
    NsrtAtExitNode* current = __atomic_load_n(&nsrt_at_exit_head, __ATOMIC_SEQ_CST);
    do
    {
        node->next = current;
    }
    while (!__atomic_compare_exchange_n(
        &nsrt_at_exit_head, &current, node, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST));
}

// The process exit hook of the image. An entry that hands termination to the C library installs its normal
// termination here, so a requested exit runs the C library's exit handlers once.
void __nativesharp_process_exit_install(void* hook)
{
    __atomic_store_n(&nsrt_process_exit_hook, (NsrtProcessExitHook)hook, __ATOMIC_SEQ_CST);
}

// The C library calls the functions of .init_array with (argc, argv, envp), also in static executables.
// Capturing them here keeps the command line available to every runtime function without a
// dependency on the entry module, the same way GetCommandLineW is available on Win64.
//
// Win64 WriteFile reports a broken pipe as a failed write. Linux would end the process with SIGPIPE
// instead, so the signal is ignored; the child processes started by the runtime get the default
// disposition back.
__attribute__((constructor)) static void nsrt_capture_process_state(int count, char** values, char** environment)
{
    (void)environment;
    nsrt_saved_argument_count = count;
    nsrt_saved_argument_values = values;
    signal(SIGPIPE, SIG_IGN);
    atexit(nsrt_run_at_exit);
}

int nsrt_argument_count(void)
{
    return nsrt_saved_argument_count;
}

char** nsrt_argument_values(void)
{
    return nsrt_saved_argument_values;
}

_Noreturn void nsrt_terminate(int exitCode)
{
    fflush(NULL);
    _exit(exitCode);
}

bool nsrt_write_all(int descriptor, const char* bytes, size_t count)
{
    size_t written = 0;
    while (written < count)
    {
        ssize_t result = write(descriptor, bytes + written, count - written);
        if (result < 0)
        {
            if (errno == EINTR)
            {
                continue;
            }
            return false;
        }
        written += (size_t)result;
    }
    return true;
}

int64_t nsrt_length(const void* value)
{
    if (value == NULL)
    {
        return 0;
    }
    return *(const int64_t*)value;
}

const char* nsrt_bytes(const void* value)
{
    return (const char*)value + 8;
}

void* nsrt_new_string(const char* bytes, int64_t length)
{
    if (length < 0)
    {
        length = 0;
    }
    // One byte more than the payload, like the Win64 runtime: it is never read and keeps the
    // allocation non-empty.
    char* result = (char*)__nativesharp_alloc(8 + length + 1);
    if (result == NULL)
    {
        return NULL;
    }
    *(int64_t*)result = length;
    if (length > 0)
    {
        memcpy(result + 8, bytes, (size_t)length);
    }
    result[8 + length] = 0;
    return result;
}

void* nsrt_new_empty_value(void)
{
    int64_t* result = (int64_t*)__nativesharp_alloc(8);
    if (result != NULL)
    {
        *result = 0;
    }
    return result;
}

void* nsrt_new_string_from_cstring(const char* text)
{
    return nsrt_new_string(text, (int64_t)strlen(text));
}

char* nsrt_new_cstring(const void* value)
{
    int64_t length = nsrt_length(value);
    char* result = (char*)malloc((size_t)length + 1);
    if (result == NULL)
    {
        return NULL;
    }
    if (length > 0)
    {
        memcpy(result, nsrt_bytes(value), (size_t)length);
    }
    result[length] = 0;
    return result;
}

void nsrt_store_reference(void* array, int64_t index, void* element)
{
    char* slot = (char*)array + 8 + 8 * index;
    memcpy(slot, &element, sizeof element);
}

void* __nativesharp_alloc(int64_t size)
{
    return malloc((size_t)size);
}

void __nativesharp_free(void* memory)
{
    free(memory);
}

// A trap ends the process with 128 + the trap code, the convention of the Win64 runtime.
void __nativesharp_trap(int32_t code)
{
    nsrt_terminate(code + 128);
}

void __nativesharp_environment_exit(int32_t exitCode)
{
    NsrtProcessExitHook hook = __atomic_load_n(&nsrt_process_exit_hook, __ATOMIC_SEQ_CST);
    if (hook != NULL)
    {
        hook(exitCode);
    }
    nsrt_run_at_exit();
    nsrt_terminate(exitCode);
}

// mode bit 0: append a line terminator; mode bit 1: write to standard error instead of standard
// output. A null string writes only the line terminator. Linux uses "\n" as line terminator.
void __nativesharp_console_write(void* text, int32_t mode)
{
    int descriptor = STDOUT_FILENO;
    if ((mode & 2) != 0)
    {
        descriptor = STDERR_FILENO;
    }
    if (text != NULL)
    {
        nsrt_write_all(descriptor, nsrt_bytes(text), (size_t)nsrt_length(text));
    }
    if ((mode & 1) != 0)
    {
        nsrt_write_all(descriptor, "\n", 1);
    }
}

// Reads one line from standard input, one byte per read so that no input past the line is consumed.
// status receives 0 for a line, -1 for end of input without data and -3 for a read or allocation
// failure; the result is null unless status is 0. A trailing carriage return is removed.
void* __nativesharp_console_readline(void* status)
{
    int32_t* statusValue = (int32_t*)status;
    int64_t capacity = 256;
    int64_t count = 0;
    char* buffer = (char*)__nativesharp_alloc(capacity + 8);
    if (buffer == NULL)
    {
        *statusValue = -3;
        return NULL;
    }
    for (;;)
    {
        if (count == capacity)
        {
            int64_t newCapacity = capacity * 2;
            char* grown = (char*)realloc(buffer, (size_t)(newCapacity + 8));
            if (grown == NULL)
            {
                __nativesharp_free(buffer);
                *statusValue = -3;
                return NULL;
            }
            buffer = grown;
            capacity = newCapacity;
        }
        ssize_t result = read(STDIN_FILENO, buffer + 8 + count, 1);
        if (result < 0)
        {
            if (errno == EINTR)
            {
                continue;
            }
            __nativesharp_free(buffer);
            *statusValue = -3;
            return NULL;
        }
        if (result == 0)
        {
            if (count == 0)
            {
                __nativesharp_free(buffer);
                *statusValue = -1;
                return NULL;
            }
            break;
        }
        if (buffer[8 + count] == '\n')
        {
            break;
        }
        count = count + 1;
    }
    if (count > 0)
    {
        if (buffer[8 + count - 1] == '\r')
        {
            count = count - 1;
        }
    }
    *(int64_t*)buffer = count;
    *statusValue = 0;
    return buffer;
}

// The count includes the program name, like CommandLineToArgvW.
int32_t __nativesharp_environment_get_command_line_arg_count(void)
{
    if (nsrt_saved_argument_values == NULL)
    {
        return 0;
    }
    return nsrt_saved_argument_count;
}

// Fills the caller's string array with as many arguments as fit (program name first) and returns how
// many were written. An allocation failure stops at the element that failed.
int32_t __nativesharp_environment_get_command_line_args(void* destination)
{
    int64_t capacity = nsrt_length(destination);
    int64_t available = __nativesharp_environment_get_command_line_arg_count();
    int64_t writeCount = available;
    if (capacity < writeCount)
    {
        writeCount = capacity;
    }
    for (int64_t index = 0; index < writeCount; ++index)
    {
        void* element = nsrt_new_string_from_cstring(nsrt_saved_argument_values[index]);
        if (element == NULL)
        {
            return (int32_t)index;
        }
        nsrt_store_reference(destination, index, element);
    }
    return (int32_t)writeCount;
}

typedef int32_t (*NsrtMainWithoutArguments)(void);
typedef int32_t (*NsrtMainWithArguments)(void*);

static void nsrt_release_main_arguments(void* allocation, void** saved, int64_t count)
{
    for (int64_t index = 0; index < count; ++index)
    {
        __nativesharp_free(saved[index]);
    }
    __nativesharp_free(allocation);
}

// Runs the NativeSharp entry method. With arguments it receives a string array without the program
// name, laid out exactly as the Win64 entry does: one block holds { count; items[count] } followed by
// a copy of the item pointers, the program name slot is reused for the user argument count, and every
// string is released after the entry returns.
int32_t __nsrt_entry_main(void* mainFunction, int32_t passArguments)
{
    if (__nativesharp_eh_init() == 0)
    {
        nsrt_terminate(NSRT_RUNTIME_FAILURE_EXIT_CODE);
    }
    __nsrt_install_fault_handlers();
    if (passArguments == 0)
    {
        NsrtMainWithoutArguments entry = (NsrtMainWithoutArguments)mainFunction;
        return entry();
    }
    int32_t count32 = __nativesharp_environment_get_command_line_arg_count();
    if (count32 <= 0)
    {
        nsrt_terminate(NSRT_RUNTIME_FAILURE_EXIT_CODE);
    }
    int64_t count = count32;
    char* allocation = (char*)__nativesharp_alloc(count * 16 + 8);
    if (allocation == NULL)
    {
        nsrt_terminate(NSRT_RUNTIME_FAILURE_EXIT_CODE);
    }
    *(int64_t*)allocation = count;
    void** items = (void**)(allocation + 8);
    void** saved = (void**)(allocation + 8 + count * 8);
    int32_t filled = __nativesharp_environment_get_command_line_args(allocation);
    if (filled != count32)
    {
        nsrt_release_main_arguments(allocation, items, filled);
        nsrt_terminate(NSRT_RUNTIME_FAILURE_EXIT_CODE);
    }
    for (int64_t index = 0; index < count; ++index)
    {
        saved[index] = items[index];
    }
    int64_t userCount = count - 1;
    memcpy(items, &userCount, sizeof userCount);
    NsrtMainWithArguments entry = (NsrtMainWithArguments)mainFunction;
    int32_t result = entry(items);
    nsrt_release_main_arguments(allocation, saved, count);
    return result;
}

// Entry used when the program starts at __nativesharp_start instead of main: the process ends with
// the result of the entry method.
_Noreturn void __nsrt_entry_start(void* mainFunction, int32_t passArguments)
{
    int32_t result = __nsrt_entry_main(mainFunction, passArguments);
    exit(result);
}
