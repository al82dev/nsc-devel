// Probe of the linux-x64 runtime surface. It is linked with the runtime IR that nsc embeds (dumped with
// --dump-runtime-llvm and compiled at a chosen optimization level), whose entry module calls Main, and
// calls the contracted functions directly with values laid out as NativeSharp lays them out. It prints
// one line per check and exits with the number of failed checks.

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../../src/Platform/Linux/Runtime/C/LinuxRuntimeContract.h"

// Defined by the runtime for the entry module.
int32_t __nsrt_entry_main(void* mainFunction, int32_t passArguments);

static int failures = 0;

static void check(bool condition, const char* name)
{
    printf("%s %s\n", condition ? "PASS" : "FAIL", name);
    if (!condition)
    {
        failures = failures + 1;
    }
}

static void* text(const char* value)
{
    int64_t length = (int64_t)strlen(value);
    char* result = (char*)__nativesharp_alloc(8 + length);
    memcpy(result, &length, 8);
    memcpy(result + 8, value, (size_t)length);
    return result;
}

static bool equals(const void* value, const char* expected)
{
    if (value == NULL)
    {
        return false;
    }
    int64_t length = 0;
    memcpy(&length, value, 8);
    if (length != (int64_t)strlen(expected))
    {
        return false;
    }
    return memcmp((const char*)value + 8, expected, (size_t)length) == 0;
}

static void* reference_array(int64_t count)
{
    char* result = (char*)calloc(1, (size_t)(8 + 8 * count));
    memcpy(result, &count, 8);
    return result;
}

static void* element(void* array, int64_t index)
{
    void* value = NULL;
    memcpy(&value, (char*)array + 8 + 8 * index, 8);
    return value;
}

static int64_t sharedCounter = 0;
static int64_t monitorLock = 0;
static int64_t monitorCondition = 0;
static int monitorReady = 0;

static void count_many(void)
{
    for (int index = 0; index < 100000; ++index)
    {
        __nativesharp_interlocked_increment_int64(&sharedCounter);
    }
}

static void signal_ready(void* receiver)
{
    (void)receiver;
    __nativesharp_monitor_enter(&monitorLock);
    monitorReady = 1;
    __nativesharp_monitor_pulse_all(&monitorCondition);
    __nativesharp_monitor_exit(&monitorLock);
}

static int64_t eventHandle = 0;
static int eventObserved = 0;

static void wait_event(void)
{
    if (__nativesharp_wait_for_handle_timeout(eventHandle, 5000))
    {
        __nativesharp_interlocked_increment_int32(&eventObserved);
    }
}

static int32_t entryArgumentCount = -1;
static void* entryFirstArgument = NULL;

static int32_t entry_with_arguments(void* arguments)
{
    int64_t count = 0;
    memcpy(&count, arguments, 8);
    entryArgumentCount = (int32_t)count;
    if (count > 0)
    {
        entryFirstArgument = element(arguments, 0);
    }
    return 7;
}

static void probe_strings_and_console(void)
{
    __nativesharp_console_write(text("console line"), 1);
    __nativesharp_console_write(NULL, 1);
    check(equals(__nativesharp_environment_get_variable(text("NSRT_PROBE_MISSING_VARIABLE")), ""),
        "missing environment variable is empty");
    __nativesharp_environment_set_variable(text("NSRT_PROBE_VARIABLE"), text("value=1"));
    check(equals(__nativesharp_environment_get_variable(text("NSRT_PROBE_VARIABLE")), "value=1"),
        "environment variable round trip");
    check(__nativesharp_environment_processor_count() >= 1, "processor count");
    check(__nativesharp_clock_query_frequency() == 1000000000LL, "counter frequency");
    int64_t first = __nativesharp_clock_query_counter();
    __nativesharp_thread_sleep(20);
    int64_t second = __nativesharp_clock_query_counter();
    check(second - first >= 20000000LL, "sleep advances the counter");
    check(__nativesharp_clock_query_system_filetime() > 130000000000000000LL, "system filetime");
    check(__nativesharp_environment_tick_count64() > 0, "tick count");
}

static void probe_files(const char* root)
{
    char path[4096];
    snprintf(path, sizeof path, "%s/probe", root);
    void* directory = text(path);
    __nativesharp_directory_create(directory);
    check(__nativesharp_directory_exists(directory), "directory create");
    check(!__nativesharp_file_exists(directory), "a directory is not a file");
    snprintf(path, sizeof path, "%s/probe/b.txt", root);
    void* fileB = text(path);
    __nativesharp_file_write_all_text(fileB, text("hello"));
    __nativesharp_file_append_all_text(fileB, text(" world"));
    check(equals(__nativesharp_file_read_all_text(fileB), "hello world"), "write, append and read text");
    check(__nativesharp_file_get_size(fileB) == 11, "file size");
    check(__nativesharp_file_get_size(directory) == -1, "size of a directory fails");
    void* bytes = text("0123456789");
    snprintf(path, sizeof path, "%s/probe/A.bin", root);
    void* fileA = text(path);
    check(__nativesharp_file_write_all_bytes(fileA, bytes, 4), "write bytes");
    check(equals(__nativesharp_file_read_all_bytes(fileA), "0123"), "read bytes");
    void* small = text("xx");
    check(__nativesharp_file_read_bytes(fileB, small) == 2, "read bytes into a buffer");
    check(equals(small, "he"), "buffer contents");
    snprintf(path, sizeof path, "%s/probe/c.txt", root);
    void* fileC = text(path);
    check(__nativesharp_file_copy(fileB, fileC, false), "copy");
    check(!__nativesharp_file_copy(fileB, fileC, false), "copy without overwrite fails");
    check(__nativesharp_file_copy(fileA, fileC, true), "copy with overwrite");
    check(equals(__nativesharp_file_read_all_text(fileC), "0123"), "copied contents");
    snprintf(path, sizeof path, "%s/probe/sub", root);
    __nativesharp_directory_create(text(path));
    check(__nativesharp_directory_get_file_count(directory) == 3, "file count");
    check(__nativesharp_directory_get_directory_count(directory) == 1, "directory count");
    void* names = reference_array(3);
    check(__nativesharp_directory_get_files(directory, names) == 3, "list files");
    check(equals(element(names, 0), "A.bin"), "first name in order");
    check(equals(element(names, 1), "b.txt"), "second name in order");
    check(equals(element(names, 2), "c.txt"), "third name in order");
    void* two = reference_array(2);
    check(__nativesharp_directory_get_files(directory, two) == 2, "list stops at the capacity");
    void* directories = reference_array(4);
    check(__nativesharp_directory_get_directories(directory, directories) == 1, "list directories");
    check(equals(element(directories, 0), "sub"), "directory name");
    snprintf(path, sizeof path, "%s/probe/d.txt", root);
    void* fileD = text(path);
    check(!__nativesharp_move_file(fileC, fileB), "move onto an existing file fails");
    check(__nativesharp_move_file(fileC, fileD), "move");
    check(!__nativesharp_file_exists(fileC), "moved source is gone");
    __nativesharp_file_delete(fileD);
    check(!__nativesharp_file_exists(fileD), "delete");
    check(equals(__nativesharp_file_read_all_text(fileD), ""), "reading a missing file gives empty text");
    check(__nativesharp_file_get_size(fileD) == -1, "size of a missing file");
    __nativesharp_directory_delete(directory);
    check(__nativesharp_directory_exists(directory), "a non-empty directory is not deleted");
    check(equals(__nativesharp_path_get_full_path(text("/a/./b/../c//d/")), "/a/c/d/"), "full path");
    check(equals(__nativesharp_path_get_full_path(text("/..")), "/"), "full path above the root");
    check(equals(__nativesharp_path_get_full_path(text("")), ""), "empty full path");
    void* current = __nativesharp_environment_current_directory();
    check(!equals(current, ""), "current directory");
}

static void probe_process(const char* root)
{
    char path[4096];
    snprintf(path, sizeof path, "%s/process.txt", root);
    int32_t exitCode = __nativesharp_process_run(
        text("/bin/sh"), text("sh -c \"echo out; echo err 1>&2; exit 3\""), text(path));
    check(exitCode == 3, "process exit code");
    check(equals(__nativesharp_file_read_all_text(text(path)), "out\nerr\n"), "process output");
    check(__nativesharp_process_run(text("/nonexistent/program"), text("program"), text(path)) == -1,
        "missing program");
    check(__nativesharp_process_run(text(""), text("echo \"a b\" c\\\\\\\"d"), text(path)) == 0,
        "program found in PATH");
    check(equals(__nativesharp_file_read_all_text(text(path)), "a b c\\\"d\n"), "command line splitting");
    check(__nativesharp_process_get_current_process_id() == (int64_t)getpid(), "process id");
    check(__nativesharp_process_get_working_set_size() > 0, "working set");
    check(__nativesharp_system_info_get_page_size() == 4096, "page size");
    check(__nativesharp_system_info_get_processor_architecture() == 9, "processor architecture");
    check(__nativesharp_system_info_get_total_physical_memory_bytes() > 0, "total memory");
    int64_t load = __nativesharp_system_info_get_memory_load_percent();
    check(load >= 0 && load <= 100, "memory load");
    check(__nativesharp_process_get_priority_class() == 0x20, "normal priority class");
    check(__nativesharp_debug_capture_stack_frame_count() >= 2, "stack frame count");
    check(__nativesharp_debug_is_debugger_present() == 0, "no debugger");
}

static void probe_threads(void)
{
    void* cell[2] = {(void*)count_many, NULL};
    int64_t first = __nativesharp_thread_create(cell);
    int64_t second = __nativesharp_thread_create(cell);
    check(first != 0, "thread create");
    __nativesharp_thread_join(first);
    __nativesharp_thread_join(second);
    check(__nativesharp_atomic_load_int64(&sharedCounter) == 200000, "interlocked increments from two threads");
    int32_t value = 5;
    check(__nativesharp_interlocked_add_int32(&value, 3) == 8, "add returns the new value");
    check(__nativesharp_interlocked_exchange_int32(&value, 1) == 8, "exchange returns the old value");
    check(__nativesharp_interlocked_compare_exchange_int32(&value, 9, 1) == 1, "compare exchange");
    check(value == 9, "compare exchange stores");
    check(__nativesharp_interlocked_decrement_int32(&value) == 8, "decrement returns the new value");

    void* instanceCell[2] = {(void*)signal_ready, (void*)&monitorReady};
    __nativesharp_monitor_enter(&monitorLock);
    int64_t signaller = __nativesharp_thread_create(instanceCell);
    while (monitorReady == 0)
    {
        __nativesharp_monitor_wait(&monitorCondition, &monitorLock, 0xFFFFFFFF);
    }
    check(!__nativesharp_monitor_wait(&monitorCondition, &monitorLock, 50), "monitor wait times out");
    __nativesharp_monitor_exit(&monitorLock);
    __nativesharp_thread_join(signaller);
    check(monitorReady == 1, "monitor pulse");
    check(__nativesharp_get_current_thread_id() == (int32_t)getpid(), "main thread id");
}

static void probe_synchronization(void)
{
    int64_t mutex = __nativesharp_mutex_create();
    __nativesharp_mutex_lock(mutex);
    __nativesharp_mutex_lock(mutex);
    __nativesharp_mutex_unlock(mutex);
    check(__nativesharp_wait_for_handle_timeout(mutex, 0), "recursive mutex");
    __nativesharp_mutex_unlock(mutex);
    __nativesharp_mutex_unlock(mutex);
    __nativesharp_mutex_unlock(mutex);
    __nativesharp_mutex_close(mutex);
    int64_t semaphore = __nativesharp_semaphore_create(1, 2);
    check(__nativesharp_wait_for_handle_timeout(semaphore, 0), "semaphore initial count");
    check(!__nativesharp_wait_for_handle_timeout(semaphore, 30), "semaphore exhausted");
    __nativesharp_semaphore_release(semaphore);
    __nativesharp_semaphore_release(semaphore);
    __nativesharp_semaphore_release(semaphore);
    check(__nativesharp_wait_for_handle_timeout(semaphore, 0), "semaphore released");
    check(__nativesharp_wait_for_handle_timeout(semaphore, 0), "semaphore maximum");
    check(!__nativesharp_wait_for_handle_timeout(semaphore, 0), "release beyond the maximum ignored");
    __nativesharp_semaphore_close(semaphore);
    check(__nativesharp_semaphore_create(3, 2) == 0, "invalid semaphore counts");
    eventHandle = __nativesharp_event_create(true, false);
    void* cell[2] = {(void*)wait_event, NULL};
    int64_t first = __nativesharp_thread_create(cell);
    int64_t second = __nativesharp_thread_create(cell);
    __nativesharp_thread_sleep(30);
    __nativesharp_event_set(eventHandle);
    __nativesharp_thread_join(first);
    __nativesharp_thread_join(second);
    check(eventObserved == 2, "manual-reset event releases every waiter");
    __nativesharp_event_reset(eventHandle);
    check(!__nativesharp_wait_for_handle_timeout(eventHandle, 0), "event reset");
    __nativesharp_event_close(eventHandle);
    int64_t automatic = __nativesharp_event_create(false, true);
    check(__nativesharp_wait_for_handle_timeout(automatic, 0), "auto-reset event signaled");
    check(!__nativesharp_wait_for_handle_timeout(automatic, 0), "auto-reset event consumed");
    __nativesharp_event_close(automatic);
    char name[64];
    snprintf(name, sizeof name, "probe-%d", (int)getpid());
    int64_t named = __nativesharp_event_create_named(true, true, text(name));
    int64_t again = __nativesharp_event_create_named(false, false, text(name));
    check(named != 0, "named event");
    check(__nativesharp_wait_for_handle_timeout(again, 0), "named event keeps the first state");
    check(__nativesharp_mutex_create_named(text(name)) == 0, "a name of another kind fails");
    __nativesharp_event_close(again);
    __nativesharp_event_close(named);
}

// Standard input of the probe is "first line\r\nlast" (see run-linux-runtime-probe.sh).
static void probe_console_input(void)
{
    int32_t status = 99;
    void* line = __nativesharp_console_readline(&status);
    check(status == 0, "first line status");
    check(equals(line, "first line"), "carriage return removed");
    line = __nativesharp_console_readline(&status);
    check(status == 0, "last line status");
    check(equals(line, "last"), "line without terminator");
    line = __nativesharp_console_readline(&status);
    check(status == -1, "end of input");
    check(line == NULL, "no line at the end of input");
}

static void probe_entry(void)
{
    check(__nativesharp_environment_get_command_line_arg_count() == 3, "argument count");
    void* arguments = reference_array(3);
    check(__nativesharp_environment_get_command_line_args(arguments) == 3, "arguments");
    check(equals(element(arguments, 2), "second"), "argument value");
    int32_t result = __nsrt_entry_main((void*)entry_with_arguments, 1);
    check(result == 7, "entry result");
    check(entryArgumentCount == 2, "entry argument count");
    check(entryFirstArgument != NULL, "entry first argument");
    check(__nativesharp_exception_current() == NULL, "no current exception");
}

// Entry method of the probe program. The runtime module defines `main`, which runs this method through
// the same entry path as a NativeSharp program; the command line is read through the runtime.
int32_t Main(void)
{
    void* arguments = reference_array(3);
    if (__nativesharp_environment_get_command_line_args(arguments) != 3)
    {
        fprintf(stderr, "usage: probe <scratch directory> second\n");
        return 100;
    }
    char* scratch = (char*)element(arguments, 1) + 8;
    int64_t scratchLength = 0;
    memcpy(&scratchLength, element(arguments, 1), 8);
    char root[4096];
    snprintf(root, sizeof root, "%.*s", (int)scratchLength, scratch);
    probe_strings_and_console();
    probe_files(root);
    probe_process(root);
    probe_threads();
    probe_synchronization();
    probe_entry();
    probe_console_input();
    printf("failures: %d\n", failures);
    return failures;
}
