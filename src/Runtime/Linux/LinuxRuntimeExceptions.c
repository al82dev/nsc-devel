// Exception state of the linux-x64 runtime.
//
// The exception being thrown or handled is kept per thread, like the TLS slot of the Win64 runtime.
// __nativesharp_throw publishes the exception object and raises it through the Itanium unwinder
// (_Unwind_RaiseException) as a foreign exception class of its own; the object travels in the
// exception header, so a handler in another module of the process reads the same object.
//
// The SEH filters of the Win64 contract (__nativesharp_eh_filter, __nativesharp_panic_eh_filter) have no
// role in landing-pad unwinding; on this target they decline every exception record.
//
// An exception that no frame handles ends the process with SIGABRT after a message on standard error,
// the behaviour of an uncaught exception in other Linux programs.

#define _GNU_SOURCE
#include "LinuxRuntime.h"

#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <unwind.h>

// "NSHP" "NSEX": the exception class of NativeSharp exceptions in the Itanium unwinding ABI.
#define NSRT_EXCEPTION_CLASS 0x4E5348504E534558ULL

typedef struct NsrtUnwindException
{
    struct _Unwind_Exception header;
    void* exception;
} NsrtUnwindException;

static _Thread_local void* nsrt_current_exception = NULL;

int32_t __nativesharp_eh_init(void)
{
    return 1;
}

void* __nativesharp_exception_current(void)
{
    return nsrt_current_exception;
}

void __nativesharp_exception_clear(void)
{
    nsrt_current_exception = NULL;
}

static void nsrt_release_unwind_exception(_Unwind_Reason_Code reason, struct _Unwind_Exception* header)
{
    (void)reason;
    free(header);
}

_Noreturn static void nsrt_unhandled_exception(void)
{
    static const char message[] = "Unhandled NativeSharp exception.\n";
    nsrt_write_all(STDERR_FILENO, message, sizeof message - 1);
    abort();
}

void __nativesharp_throw(void* exception)
{
    nsrt_current_exception = exception;
    NsrtUnwindException* raised = (NsrtUnwindException*)calloc(1, sizeof(NsrtUnwindException));
    if (raised == NULL)
    {
        nsrt_terminate(NSRT_RUNTIME_FAILURE_EXIT_CODE);
    }
    raised->header.exception_class = NSRT_EXCEPTION_CLASS;
    raised->header.exception_cleanup = nsrt_release_unwind_exception;
    raised->exception = exception;
    _Unwind_RaiseException(&raised->header);
    // _Unwind_RaiseException returns only when no frame handles the exception.
    free(raised);
    nsrt_unhandled_exception();
}

int32_t __nativesharp_eh_filter(void* exceptionPointers, void* frame)
{
    (void)exceptionPointers;
    (void)frame;
    return 0;
}

int32_t __nativesharp_panic_eh_filter(void* exceptionPointers, void* frame)
{
    (void)exceptionPointers;
    (void)frame;
    return 0;
}
