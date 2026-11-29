// Exception state and unwinding of the linux-x64 runtime.
//
// The exception being thrown or handled is kept per thread, like the TLS slot of the Win64 runtime.
// __nativesharp_throw publishes the exception object and raises it through the Itanium unwinder
// (_Unwind_RaiseException) as a foreign exception class of its own; the object travels in the
// exception header, so a handler in another module of the process reads the same object.
//
// Generated code reaches its handlers through landing pads (ElfExceptionLowering in nsc): every catch
// clause names the filter function the Win64 code passes to its catchpad. __nsrt_personality_v0 reads the
// language-specific data area of each frame and calls those filters with null arguments during the search
// phase, so a handler is chosen before any frame unwinds, as with the SEH filters of Win64; the cleanup
// phase runs the cleanups of the frames below it and lands at the chosen handler. Only
// NativeSharp exceptions match a catch clause; any other exception runs the cleanups and continues.
//
// A panic (__nsrt_raise_exception with the NativeSharp panic code, which generated code calls where Win64
// calls RaiseException) is an exception class of its own that only __nativesharp_panic_eh_filter catches.
// When no frame catches it, every cleanup still runs (forced unwinding) and the process ends with exit
// code 142, as when the Win64 entry catches a panic.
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
// "NSHP" "NSPN": the exception class of panics.
#define NSRT_PANIC_EXCEPTION_CLASS 0x4E5348504E53504EULL
// The exception code of a NativeSharp panic on Win64, passed unchanged by generated code.
#define NSRT_PANIC_EXCEPTION_CODE 0xE04E5302u
// Exit code of a process that a panic ends, as on Win64.
#define NSRT_PANIC_EXIT_CODE 142

// Pointer encodings of the DWARF exception tables.
#define NSRT_DW_EH_PE_OMIT 0xffu
#define NSRT_DW_EH_PE_ABSPTR 0x00u
#define NSRT_DW_EH_PE_ULEB128 0x01u
#define NSRT_DW_EH_PE_UDATA2 0x02u
#define NSRT_DW_EH_PE_UDATA4 0x03u
#define NSRT_DW_EH_PE_UDATA8 0x04u
#define NSRT_DW_EH_PE_SLEB128 0x09u
#define NSRT_DW_EH_PE_SDATA2 0x0au
#define NSRT_DW_EH_PE_SDATA4 0x0bu
#define NSRT_DW_EH_PE_SDATA8 0x0cu
#define NSRT_DW_EH_PE_PCREL 0x10u
#define NSRT_DW_EH_PE_INDIRECT 0x80u

// The unwinder's copy of a NativeSharp exception or panic. The search phase records the handler it chose, so the
// cleanup phase lands there without evaluating the filters again (cleanups that run in between may throw
// and catch other exceptions).
typedef struct NsrtUnwindException
{
    struct _Unwind_Exception header;
    void* exception;
    uintptr_t handlerSelector;
    uintptr_t handlerAddress;
} NsrtUnwindException;

// A catch filter of generated code: int32_t filter(EXCEPTION_POINTERS*, void* frame) on Win64. On Linux it
// is called with null arguments and reads the current exception.
typedef int32_t (*NsrtCatchFilter)(void*, void*);

// The landing pad of the instruction that raised or propagated the exception in one frame.
typedef struct NsrtLandingPad
{
    uintptr_t address;
    uintptr_t selector;
    bool handler;
    bool cleanup;
} NsrtLandingPad;

_Unwind_Reason_Code __nsrt_personality_v0(
    int version,
    _Unwind_Action actions,
    uint64_t exceptionClass,
    struct _Unwind_Exception* exceptionObject,
    struct _Unwind_Context* context);
void __nsrt_end_catch(void* exceptionObject);
_Noreturn void __nsrt_raise_exception(uint32_t code, uint32_t flags, uint32_t argumentCount, const void* arguments);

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

// Accepts the NativeSharp exception in flight. The personality calls catch filters only for NativeSharp
// exceptions, so this filter matches whenever a current exception is published.
int32_t __nativesharp_eh_filter(void* exceptionPointers, void* frame)
{
    (void)exceptionPointers;
    (void)frame;
    if (nsrt_current_exception == NULL)
    {
        return 0;
    }
    return 1;
}

// Panics are not raised as exceptions on this target, so the panic filter matches nothing.
int32_t __nativesharp_panic_eh_filter(void* exceptionPointers, void* frame)
{
    (void)exceptionPointers;
    (void)frame;
    return 0;
}

// Ends the handling of a caught exception: the unwinder's copy of the exception is released. The
// NativeSharp object stays published until the handler clears it.
void __nsrt_end_catch(void* exceptionObject)
{
    if (exceptionObject == NULL)
    {
        return;
    }
    _Unwind_DeleteException((struct _Unwind_Exception*)exceptionObject);
}

static uintptr_t nsrt_read_uleb128(const uint8_t** data)
{
    uintptr_t result = 0;
    unsigned shift = 0;
    uint8_t byte = 0;
    do
    {
        byte = **data;
        *data = *data + 1;
        result |= (uintptr_t)(byte & 0x7fu) << shift;
        shift = shift + 7;
    } while ((byte & 0x80u) != 0);
    return result;
}

static intptr_t nsrt_read_sleb128(const uint8_t** data)
{
    uintptr_t result = 0;
    unsigned shift = 0;
    uint8_t byte = 0;
    do
    {
        byte = **data;
        *data = *data + 1;
        result |= (uintptr_t)(byte & 0x7fu) << shift;
        shift = shift + 7;
    } while ((byte & 0x80u) != 0);
    if ((byte & 0x40u) != 0)
    {
        if (shift < sizeof(result) * 8)
        {
            result |= ~(uintptr_t)0 << shift;
        }
    }
    return (intptr_t)result;
}

// Size in bytes of a fixed-size encoded value, 0 for the variable-length encodings.
static size_t nsrt_encoded_size(uint8_t encoding)
{
    switch (encoding & 0x0fu)
    {
    case NSRT_DW_EH_PE_ABSPTR:
    case NSRT_DW_EH_PE_UDATA8:
    case NSRT_DW_EH_PE_SDATA8:
        return 8;
    case NSRT_DW_EH_PE_UDATA4:
    case NSRT_DW_EH_PE_SDATA4:
        return 4;
    case NSRT_DW_EH_PE_UDATA2:
    case NSRT_DW_EH_PE_SDATA2:
        return 2;
    default:
        return 0;
    }
}

static uintptr_t nsrt_read_encoded(const uint8_t** data, uint8_t encoding)
{
    const uint8_t* start = *data;
    uintptr_t result = 0;
    switch (encoding & 0x0fu)
    {
    case NSRT_DW_EH_PE_ABSPTR:
    case NSRT_DW_EH_PE_UDATA8:
    {
        uint64_t value = 0;
        memcpy(&value, *data, sizeof value);
        result = (uintptr_t)value;
        break;
    }
    case NSRT_DW_EH_PE_SDATA8:
    {
        int64_t value = 0;
        memcpy(&value, *data, sizeof value);
        result = (uintptr_t)value;
        break;
    }
    case NSRT_DW_EH_PE_UDATA4:
    {
        uint32_t value = 0;
        memcpy(&value, *data, sizeof value);
        result = (uintptr_t)value;
        break;
    }
    case NSRT_DW_EH_PE_SDATA4:
    {
        int32_t value = 0;
        memcpy(&value, *data, sizeof value);
        result = (uintptr_t)(intptr_t)value;
        break;
    }
    case NSRT_DW_EH_PE_UDATA2:
    {
        uint16_t value = 0;
        memcpy(&value, *data, sizeof value);
        result = (uintptr_t)value;
        break;
    }
    case NSRT_DW_EH_PE_SDATA2:
    {
        int16_t value = 0;
        memcpy(&value, *data, sizeof value);
        result = (uintptr_t)(intptr_t)value;
        break;
    }
    case NSRT_DW_EH_PE_ULEB128:
        result = nsrt_read_uleb128(data);
        break;
    case NSRT_DW_EH_PE_SLEB128:
        result = (uintptr_t)nsrt_read_sleb128(data);
        break;
    default:
        abort();
    }
    *data = *data + nsrt_encoded_size(encoding);
    if (result == 0)
    {
        return 0;
    }
    switch (encoding & 0x70u)
    {
    case 0:
        break;
    case NSRT_DW_EH_PE_PCREL:
        result = result + (uintptr_t)start;
        break;
    default:
        abort();
    }
    if ((encoding & NSRT_DW_EH_PE_INDIRECT) != 0)
    {
        result = *(const uintptr_t*)result;
    }
    return result;
}

// A catch clause matches a NativeSharp exception when its filter accepts it; a null filter catches every
// NativeSharp exception. A panic matches only the panic filter. Other exception classes never match.
static bool nsrt_catch_matches(uintptr_t filter, uint64_t exceptionClass)
{
    if (exceptionClass == NSRT_PANIC_EXCEPTION_CLASS)
    {
        return filter == (uintptr_t)__nativesharp_panic_eh_filter;
    }
    if (exceptionClass != NSRT_EXCEPTION_CLASS)
    {
        return false;
    }
    if (filter == 0)
    {
        return true;
    }
    NsrtCatchFilter function = (NsrtCatchFilter)filter;
    return function(NULL, NULL) != 0;
}

// Reads the action chain of one call site: the first catch clause that matches decides the handler, a zero
// entry marks a cleanup.
static void nsrt_read_actions(
    const uint8_t* actionTable,
    uintptr_t action,
    const uint8_t* typeTable,
    uint8_t typeEncoding,
    uint64_t exceptionClass,
    bool searchHandlers,
    NsrtLandingPad* pad)
{
    const uint8_t* record = actionTable + action - 1;
    for (;;)
    {
        intptr_t filterIndex = nsrt_read_sleb128(&record);
        const uint8_t* nextRecord = record;
        intptr_t nextOffset = nsrt_read_sleb128(&record);
        if (filterIndex == 0)
        {
            pad->cleanup = true;
        }
        else if (filterIndex > 0)
        {
            if (searchHandlers)
            {
                if (typeTable != NULL)
                {
                    const uint8_t* entry = typeTable - (size_t)filterIndex * nsrt_encoded_size(typeEncoding);
                    uintptr_t filter = nsrt_read_encoded(&entry, typeEncoding);
                    if (nsrt_catch_matches(filter, exceptionClass))
                    {
                        pad->handler = true;
                        pad->selector = (uintptr_t)filterIndex;
                        return;
                    }
                }
            }
        }
        if (nextOffset == 0)
        {
            return;
        }
        record = nextRecord + nextOffset;
    }
}

// Finds the landing pad of the current call site in the language-specific data area of a frame.
static bool nsrt_find_landing_pad(
    struct _Unwind_Context* context,
    uint64_t exceptionClass,
    bool searchHandlers,
    NsrtLandingPad* pad)
{
    const uint8_t* data = (const uint8_t*)_Unwind_GetLanguageSpecificData(context);
    if (data == NULL)
    {
        return false;
    }
    int beforeInstruction = 0;
    uintptr_t ip = _Unwind_GetIPInfo(context, &beforeInstruction);
    if (beforeInstruction == 0)
    {
        ip = ip - 1;
    }
    uintptr_t functionStart = _Unwind_GetRegionStart(context);
    uintptr_t landingPadBase = functionStart;
    uint8_t landingPadBaseEncoding = *data;
    data = data + 1;
    if (landingPadBaseEncoding != NSRT_DW_EH_PE_OMIT)
    {
        landingPadBase = nsrt_read_encoded(&data, landingPadBaseEncoding);
    }
    uint8_t typeEncoding = *data;
    data = data + 1;
    const uint8_t* typeTable = NULL;
    if (typeEncoding != NSRT_DW_EH_PE_OMIT)
    {
        uintptr_t typeTableOffset = nsrt_read_uleb128(&data);
        typeTable = data + typeTableOffset;
    }
    uint8_t callSiteEncoding = *data;
    data = data + 1;
    uintptr_t callSiteTableLength = nsrt_read_uleb128(&data);
    const uint8_t* callSiteEnd = data + callSiteTableLength;
    const uint8_t* actionTable = callSiteEnd;
    while (data < callSiteEnd)
    {
        uintptr_t start = nsrt_read_encoded(&data, callSiteEncoding);
        uintptr_t length = nsrt_read_encoded(&data, callSiteEncoding);
        uintptr_t landingPad = nsrt_read_encoded(&data, callSiteEncoding);
        uintptr_t action = nsrt_read_uleb128(&data);
        if (ip < functionStart + start)
        {
            return false;
        }
        if (ip >= functionStart + start + length)
        {
            continue;
        }
        if (landingPad == 0)
        {
            return false;
        }
        pad->address = landingPadBase + landingPad;
        if (action == 0)
        {
            pad->cleanup = true;
            return true;
        }
        nsrt_read_actions(actionTable, action, typeTable, typeEncoding, exceptionClass, searchHandlers, pad);
        return true;
    }
    return false;
}

_Unwind_Reason_Code __nsrt_personality_v0(
    int version,
    _Unwind_Action actions,
    uint64_t exceptionClass,
    struct _Unwind_Exception* exceptionObject,
    struct _Unwind_Context* context)
{
    if (version != 1)
    {
        return _URC_FATAL_PHASE1_ERROR;
    }
    NsrtLandingPad pad = {0, 0, false, false};
    if ((actions & _UA_SEARCH_PHASE) != 0)
    {
        if (!nsrt_find_landing_pad(context, exceptionClass, true, &pad))
        {
            return _URC_CONTINUE_UNWIND;
        }
        if (!pad.handler)
        {
            return _URC_CONTINUE_UNWIND;
        }
        // Only NativeSharp exceptions and panics match a handler, so the object is an NsrtUnwindException.
        NsrtUnwindException* raised = (NsrtUnwindException*)exceptionObject;
        raised->handlerSelector = pad.selector;
        raised->handlerAddress = pad.address;
        return _URC_HANDLER_FOUND;
    }
    uintptr_t selector = 0;
    uintptr_t address = 0;
    if ((actions & _UA_HANDLER_FRAME) != 0)
    {
        NsrtUnwindException* raised = (NsrtUnwindException*)exceptionObject;
        selector = raised->handlerSelector;
        address = raised->handlerAddress;
    }
    else
    {
        // Frames other than the handler's only run their cleanups.
        if (!nsrt_find_landing_pad(context, exceptionClass, false, &pad))
        {
            return _URC_CONTINUE_UNWIND;
        }
        if (!pad.cleanup)
        {
            return _URC_CONTINUE_UNWIND;
        }
        address = pad.address;
    }
    _Unwind_SetGR(context, __builtin_eh_return_data_regno(0), (uintptr_t)exceptionObject);
    _Unwind_SetGR(context, __builtin_eh_return_data_regno(1), selector);
    _Unwind_SetIP(context, address);
    return _URC_INSTALL_CONTEXT;
}

// Stop function of the forced unwinding of an unhandled panic: every frame runs its cleanups, and the
// process ends when the unwinder reaches the end of the stack.
static _Unwind_Reason_Code nsrt_panic_stop(
    int version,
    _Unwind_Action actions,
    uint64_t exceptionClass,
    struct _Unwind_Exception* exceptionObject,
    struct _Unwind_Context* context,
    void* parameter)
{
    (void)version;
    (void)exceptionClass;
    (void)exceptionObject;
    (void)context;
    (void)parameter;
    if ((actions & _UA_END_OF_STACK) != 0)
    {
        nsrt_terminate(NSRT_PANIC_EXIT_CODE);
    }
    return _URC_NO_REASON;
}

// Raises a panic. Generated code passes the arguments of the Win64 RaiseException call; only the NativeSharp
// panic code is raised by NativeSharp code.
_Noreturn void __nsrt_raise_exception(uint32_t code, uint32_t flags, uint32_t argumentCount, const void* arguments)
{
    (void)flags;
    (void)argumentCount;
    (void)arguments;
    if (code != NSRT_PANIC_EXCEPTION_CODE)
    {
        static const char message[] = "Unsupported exception code raised by NativeSharp code.\n";
        nsrt_write_all(STDERR_FILENO, message, sizeof message - 1);
        abort();
    }
    NsrtUnwindException* raised = (NsrtUnwindException*)calloc(1, sizeof(NsrtUnwindException));
    if (raised == NULL)
    {
        nsrt_terminate(NSRT_PANIC_EXIT_CODE);
    }
    raised->header.exception_class = NSRT_PANIC_EXCEPTION_CLASS;
    raised->header.exception_cleanup = nsrt_release_unwind_exception;
    _Unwind_RaiseException(&raised->header);
    // No frame catches the panic.
    _Unwind_ForcedUnwind(&raised->header, nsrt_panic_stop, NULL);
    nsrt_terminate(NSRT_PANIC_EXIT_CODE);
}
