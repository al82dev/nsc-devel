// Hardware faults of a NativeSharp program on Linux.
//
// A fault (an invalid access, a bus error) ends the process with its signal, as in any other Linux program. The
// runtime only adds a message when the fault is a stack overflow: the handler runs on an alternate signal stack
// (the thread stack is exhausted), compares the faulting address with the stack pointer of the interrupted code,
// writes the message, restores the default action and returns, so the faulting instruction runs again and the
// default action ends the process (and dumps core when the system is configured to).
//
// The handler is installed by the program entry only: a NativeSharp shared library loaded into another program
// leaves that program's signal handling alone. Threads started by the runtime get an alternate stack of their own.

#define _GNU_SOURCE
#include "LinuxRuntime.h"

#include <signal.h>
#include <stdint.h>
#include <string.h>
#include <sys/mman.h>
#include <ucontext.h>
#include <unistd.h>

// Bytes of an alternate signal stack, and the distance below the stack pointer that still counts as the stack.
#define NSRT_SIGNAL_STACK_BYTES 65536
#define NSRT_STACK_PROXIMITY 65536

static const char nsrt_stack_overflow_message[] = "Stack overflow.\n";

static void nsrt_restore_default(int signal_number)
{
    struct sigaction action;
    memset(&action, 0, sizeof action);
    action.sa_handler = SIG_DFL;
    sigemptyset(&action.sa_mask);
    sigaction(signal_number, &action, NULL);
}

static void nsrt_fault_handler(int signal_number, siginfo_t* information, void* context)
{
    ucontext_t* interrupted = (ucontext_t*)context;
    uintptr_t fault = (uintptr_t)information->si_addr;
    uintptr_t stack = (uintptr_t)interrupted->uc_mcontext.gregs[REG_RSP];
    if (signal_number == SIGSEGV)
    {
        if (fault < stack + NSRT_STACK_PROXIMITY)
        {
            if (fault + NSRT_STACK_PROXIMITY > stack)
            {
                ssize_t written = write(STDERR_FILENO, nsrt_stack_overflow_message,
                                        sizeof nsrt_stack_overflow_message - 1);
                (void)written;
            }
        }
    }
    nsrt_restore_default(signal_number);
}

// Gives the calling thread an alternate signal stack; the mapping is returned so the thread can release it.
void* __nsrt_signal_stack_enter(void)
{
    void* memory = mmap(NULL, NSRT_SIGNAL_STACK_BYTES, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (memory == MAP_FAILED)
    {
        return NULL;
    }
    stack_t alternate;
    memset(&alternate, 0, sizeof alternate);
    alternate.ss_sp = memory;
    alternate.ss_size = NSRT_SIGNAL_STACK_BYTES;
    if (sigaltstack(&alternate, NULL) != 0)
    {
        munmap(memory, NSRT_SIGNAL_STACK_BYTES);
        return NULL;
    }
    return memory;
}

void __nsrt_signal_stack_leave(void* memory)
{
    if (memory == NULL)
    {
        return;
    }
    stack_t disabled;
    memset(&disabled, 0, sizeof disabled);
    disabled.ss_flags = SS_DISABLE;
    sigaltstack(&disabled, NULL);
    munmap(memory, NSRT_SIGNAL_STACK_BYTES);
}

void __nsrt_install_fault_handlers(void)
{
    if (__nsrt_signal_stack_enter() == NULL)
    {
        return;
    }
    struct sigaction action;
    memset(&action, 0, sizeof action);
    action.sa_sigaction = nsrt_fault_handler;
    action.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigemptyset(&action.sa_mask);
    sigaction(SIGSEGV, &action, NULL);
    sigaction(SIGBUS, &action, NULL);
}
