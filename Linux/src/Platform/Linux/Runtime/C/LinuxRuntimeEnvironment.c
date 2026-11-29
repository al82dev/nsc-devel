// Clock, environment, process information, system information and diagnostics of the linux-x64
// runtime. Values keep the units of the Win64 runtime: FILETIME values count 100-nanosecond
// intervals, the performance counter has its own frequency and tick counts are milliseconds.

#define _GNU_SOURCE
#include "LinuxRuntime.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/sysinfo.h>
#include <time.h>
#include <unistd.h>
#include <unwind.h>

// Difference between the FILETIME epoch (1601-01-01) and the Unix epoch, in 100-nanosecond units.
#define NSRT_FILETIME_UNIX_EPOCH 116444736000000000LL

// Windows priority classes, as returned and accepted by the Win64 runtime.
#define NSRT_IDLE_PRIORITY_CLASS 0x40
#define NSRT_BELOW_NORMAL_PRIORITY_CLASS 0x4000
#define NSRT_NORMAL_PRIORITY_CLASS 0x20
#define NSRT_ABOVE_NORMAL_PRIORITY_CLASS 0x8000
#define NSRT_HIGH_PRIORITY_CLASS 0x80
#define NSRT_REALTIME_PRIORITY_CLASS 0x100

// PROCESSOR_ARCHITECTURE_AMD64.
#define NSRT_PROCESSOR_ARCHITECTURE_AMD64 9

int64_t nsrt_clock_nanoseconds(int clockId)
{
    struct timespec now;
    if (clock_gettime(clockId, &now) != 0)
    {
        return 0;
    }
    return (int64_t)now.tv_sec * 1000000000LL + (int64_t)now.tv_nsec;
}

// The performance counter counts nanoseconds of the monotonic clock; its frequency is 10^9.
int64_t __nativesharp_clock_query_counter(void)
{
    return nsrt_clock_nanoseconds(CLOCK_MONOTONIC);
}

int64_t __nativesharp_clock_query_frequency(void)
{
    return 1000000000LL;
}

int64_t __nativesharp_clock_query_system_filetime(void)
{
    return nsrt_clock_nanoseconds(CLOCK_REALTIME) / 100 + NSRT_FILETIME_UNIX_EPOCH;
}

// Milliseconds since boot, including suspended time, like GetTickCount64.
int64_t __nativesharp_environment_tick_count64(void)
{
    return nsrt_clock_nanoseconds(CLOCK_BOOTTIME) / 1000000LL;
}

int32_t __nativesharp_environment_processor_count(void)
{
    long count = sysconf(_SC_NPROCESSORS_ONLN);
    if (count < 1)
    {
        return 1;
    }
    return (int32_t)count;
}

// A missing variable, like a failure, gives an empty string.
void* __nativesharp_environment_get_variable(void* name)
{
    char* nameText = nsrt_new_cstring(name);
    if (nameText == NULL)
    {
        return nsrt_new_empty_value();
    }
    const char* value = getenv(nameText);
    free(nameText);
    if (value == NULL)
    {
        return nsrt_new_empty_value();
    }
    return nsrt_new_string_from_cstring(value);
}

void __nativesharp_environment_set_variable(void* name, void* value)
{
    char* nameText = nsrt_new_cstring(name);
    char* valueText = nsrt_new_cstring(value);
    if (nameText != NULL)
    {
        if (valueText != NULL)
        {
            setenv(nameText, valueText, 1);
        }
    }
    free(nameText);
    free(valueText);
}

void* __nativesharp_environment_current_directory(void)
{
    char* directory = getcwd(NULL, 0);
    if (directory == NULL)
    {
        return nsrt_new_empty_value();
    }
    void* result = nsrt_new_string_from_cstring(directory);
    free(directory);
    return result;
}

int64_t __nativesharp_process_get_current_process_id(void)
{
    return (int64_t)getpid();
}

// Resident set size in bytes, the Linux counterpart of the working set.
int64_t __nativesharp_process_get_working_set_size(void)
{
    FILE* statm = fopen("/proc/self/statm", "re");
    if (statm == NULL)
    {
        return 0;
    }
    long long totalPages = 0;
    long long residentPages = 0;
    int fields = fscanf(statm, "%lld %lld", &totalPages, &residentPages);
    fclose(statm);
    if (fields != 2)
    {
        return 0;
    }
    return (int64_t)residentPages * (int64_t)sysconf(_SC_PAGESIZE);
}

static int64_t nsrt_timeval_filetime_units(struct timeval value)
{
    return (int64_t)value.tv_sec * 10000000LL + (int64_t)value.tv_usec * 10LL;
}

int64_t __nativesharp_process_get_kernel_time(void)
{
    struct rusage usage;
    if (getrusage(RUSAGE_SELF, &usage) != 0)
    {
        return 0;
    }
    return nsrt_timeval_filetime_units(usage.ru_stime);
}

int64_t __nativesharp_process_get_user_time(void)
{
    struct rusage usage;
    if (getrusage(RUSAGE_SELF, &usage) != 0)
    {
        return 0;
    }
    return nsrt_timeval_filetime_units(usage.ru_utime);
}

// Priority classes map to nice values and back. Raising the priority needs privileges on Linux;
// a refused change is ignored, like the discarded result of SetPriorityClass.
int64_t __nativesharp_process_get_priority_class(void)
{
    int niceValue = getpriority(PRIO_PROCESS, 0);
    if (niceValue >= 15)
    {
        return NSRT_IDLE_PRIORITY_CLASS;
    }
    if (niceValue >= 5)
    {
        return NSRT_BELOW_NORMAL_PRIORITY_CLASS;
    }
    if (niceValue >= -2)
    {
        return NSRT_NORMAL_PRIORITY_CLASS;
    }
    if (niceValue >= -7)
    {
        return NSRT_ABOVE_NORMAL_PRIORITY_CLASS;
    }
    if (niceValue >= -15)
    {
        return NSRT_HIGH_PRIORITY_CLASS;
    }
    return NSRT_REALTIME_PRIORITY_CLASS;
}

void __nativesharp_process_set_priority_class(int32_t priorityClass)
{
    int niceValue = 0;
    switch (priorityClass)
    {
    case NSRT_IDLE_PRIORITY_CLASS:
        niceValue = 19;
        break;
    case NSRT_BELOW_NORMAL_PRIORITY_CLASS:
        niceValue = 10;
        break;
    case NSRT_NORMAL_PRIORITY_CLASS:
        niceValue = 0;
        break;
    case NSRT_ABOVE_NORMAL_PRIORITY_CLASS:
        niceValue = -5;
        break;
    case NSRT_HIGH_PRIORITY_CLASS:
        niceValue = -10;
        break;
    case NSRT_REALTIME_PRIORITY_CLASS:
        niceValue = -20;
        break;
    default:
        return;
    }
    setpriority(PRIO_PROCESS, 0, niceValue);
}

int64_t __nativesharp_system_info_get_page_size(void)
{
    return (int64_t)sysconf(_SC_PAGESIZE);
}

int64_t __nativesharp_system_info_get_processor_architecture(void)
{
    return NSRT_PROCESSOR_ARCHITECTURE_AMD64;
}

// Linux maps memory with page granularity.
int64_t __nativesharp_system_info_get_allocation_granularity(void)
{
    return (int64_t)sysconf(_SC_PAGESIZE);
}

int64_t __nativesharp_system_info_get_total_physical_memory_bytes(void)
{
    struct sysinfo information;
    if (sysinfo(&information) != 0)
    {
        return 0;
    }
    return (int64_t)information.totalram * (int64_t)information.mem_unit;
}

// MemAvailable of /proc/meminfo, the estimate of memory available without swapping; free memory when
// the kernel does not report it.
int64_t __nativesharp_system_info_get_available_physical_memory_bytes(void)
{
    FILE* meminfo = fopen("/proc/meminfo", "re");
    if (meminfo != NULL)
    {
        char line[256];
        while (fgets(line, sizeof line, meminfo) != NULL)
        {
            long long kilobytes = 0;
            if (sscanf(line, "MemAvailable: %lld kB", &kilobytes) == 1)
            {
                fclose(meminfo);
                return (int64_t)kilobytes * 1024LL;
            }
        }
        fclose(meminfo);
    }
    struct sysinfo information;
    if (sysinfo(&information) != 0)
    {
        return 0;
    }
    return (int64_t)information.freeram * (int64_t)information.mem_unit;
}

int64_t __nativesharp_system_info_get_memory_load_percent(void)
{
    int64_t total = __nativesharp_system_info_get_total_physical_memory_bytes();
    if (total <= 0)
    {
        return 0;
    }
    int64_t available = __nativesharp_system_info_get_available_physical_memory_bytes();
    int64_t used = total - available;
    if (used < 0)
    {
        used = 0;
    }
    return used * 100 / total;
}

bool nsrt_tracer_attached(void)
{
    FILE* status = fopen("/proc/self/status", "re");
    if (status == NULL)
    {
        return false;
    }
    char line[256];
    bool attached = false;
    while (fgets(line, sizeof line, status) != NULL)
    {
        long tracer = 0;
        if (sscanf(line, "TracerPid: %ld", &tracer) == 1)
        {
            attached = tracer != 0;
            break;
        }
    }
    fclose(status);
    return attached;
}

int64_t __nativesharp_debug_is_debugger_present(void)
{
    if (nsrt_tracer_attached())
    {
        return 1;
    }
    return 0;
}

#define NSRT_MAXIMUM_CAPTURED_FRAMES 62

static _Unwind_Reason_Code nsrt_count_frame(struct _Unwind_Context* context, void* state)
{
    (void)context;
    int64_t* count = (int64_t*)state;
    *count = *count + 1;
    if (*count >= NSRT_MAXIMUM_CAPTURED_FRAMES)
    {
        return _URC_END_OF_STACK;
    }
    return _URC_NO_REASON;
}

// Number of frames of the calling stack, at most 62, like RtlCaptureStackBackTrace(0, 62, ...).
int64_t __nativesharp_debug_capture_stack_frame_count(void)
{
    int64_t count = 0;
    _Unwind_Backtrace(nsrt_count_frame, &count);
    return count;
}

// OutputDebugStringA only reaches an attached debugger. Linux debuggers have no such channel, so the
// message goes to standard error while a tracer is attached and is dropped otherwise.
void __nativesharp_debug_output_string(void* message)
{
    if (!nsrt_tracer_attached())
    {
        return;
    }
    if (message == NULL)
    {
        return;
    }
    nsrt_write_all(STDERR_FILENO, nsrt_bytes(message), (size_t)nsrt_length(message));
}
