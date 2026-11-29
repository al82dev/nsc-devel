// C view of the runtime ABI contract (include/nativesharp/Runtime/RuntimeAbiContract.h) for the
// linux-x64 runtime. Every function of the contract except __nativesharp_start, which the entry module
// defines, is declared here with the C type whose LLVM type is the contracted one: bool is i1, int32_t
// is i32, int64_t is i64 and void* is ptr. LinuxRuntimeBuilder verifies the compiled runtime against the
// contract, so a mismatch is reported when nsc builds the runtime module.

#ifndef NATIVESHARP_LINUX_RUNTIME_CONTRACT_H
#define NATIVESHARP_LINUX_RUNTIME_CONTRACT_H

#include <stdbool.h>
#include <stdint.h>

void* __nativesharp_alloc(int64_t size);
void __nativesharp_at_exit(void* registration);
void __nativesharp_at_exit_install(void* atExit);
int32_t __nativesharp_atomic_load_int32(void* location);
int64_t __nativesharp_atomic_load_int64(void* location);
void __nativesharp_atomic_store_int32(void* location, int32_t value);
void __nativesharp_atomic_store_int64(void* location, int64_t value);
int64_t __nativesharp_clock_query_counter(void);
int64_t __nativesharp_clock_query_frequency(void);
int64_t __nativesharp_clock_query_system_filetime(void);
void* __nativesharp_console_readline(void* status);
void __nativesharp_console_write(void* text, int32_t mode);
int64_t __nativesharp_debug_capture_stack_frame_count(void);
int64_t __nativesharp_debug_is_debugger_present(void);
void __nativesharp_debug_output_string(void* message);
void __nativesharp_directory_create(void* path);
void __nativesharp_directory_delete(void* path);
bool __nativesharp_directory_exists(void* path);
int32_t __nativesharp_directory_get_directories(void* path, void* destination);
int32_t __nativesharp_directory_get_directory_count(void* path);
int32_t __nativesharp_directory_get_file_count(void* path);
int32_t __nativesharp_directory_get_files(void* path, void* destination);
int32_t __nativesharp_eh_filter(void* exceptionPointers, void* frame);
int32_t __nativesharp_eh_init(void);
void* __nativesharp_environment_current_directory(void);
void __nativesharp_environment_exit(int32_t exitCode);
int32_t __nativesharp_environment_get_command_line_arg_count(void);
int32_t __nativesharp_environment_get_command_line_args(void* destination);
void* __nativesharp_environment_get_variable(void* name);
int32_t __nativesharp_environment_processor_count(void);
void __nativesharp_environment_set_variable(void* name, void* value);
int64_t __nativesharp_environment_tick_count64(void);
void __nativesharp_event_close(int64_t handle);
int64_t __nativesharp_event_create(bool manualReset, bool initialState);
int64_t __nativesharp_event_create_named(bool manualReset, bool initialState, void* name);
void __nativesharp_event_reset(int64_t handle);
void __nativesharp_event_set(int64_t handle);
void __nativesharp_exception_clear(void);
void* __nativesharp_exception_current(void);
void __nativesharp_file_append_all_text(void* path, void* content);
bool __nativesharp_file_copy(void* source, void* destination, bool overwrite);
void __nativesharp_file_delete(void* path);
bool __nativesharp_file_exists(void* path);
int64_t __nativesharp_file_get_size(void* path);
void* __nativesharp_file_read_all_bytes(void* path);
void* __nativesharp_file_read_all_text(void* path);
int32_t __nativesharp_file_read_bytes(void* path, void* destination);
bool __nativesharp_file_write_all_bytes(void* path, void* data, int32_t count);
void __nativesharp_file_write_all_text(void* path, void* content);
void __nativesharp_free(void* memory);
int32_t __nativesharp_get_current_thread_id(void);
int32_t __nativesharp_interlocked_add_int32(void* location, int32_t value);
int64_t __nativesharp_interlocked_add_int64(void* location, int64_t value);
int32_t __nativesharp_interlocked_compare_exchange_int32(void* location, int32_t value, int32_t comparand);
int64_t __nativesharp_interlocked_compare_exchange_int64(void* location, int64_t value, int64_t comparand);
int32_t __nativesharp_interlocked_decrement_int32(void* location);
int64_t __nativesharp_interlocked_decrement_int64(void* location);
int32_t __nativesharp_interlocked_exchange_int32(void* location, int32_t value);
int64_t __nativesharp_interlocked_exchange_int64(void* location, int64_t value);
int32_t __nativesharp_interlocked_increment_int32(void* location);
int64_t __nativesharp_interlocked_increment_int64(void* location);
void __nativesharp_monitor_enter(void* lock);
void __nativesharp_monitor_exit(void* lock);
void __nativesharp_monitor_pulse(void* condition);
void __nativesharp_monitor_pulse_all(void* condition);
bool __nativesharp_monitor_wait(void* condition, void* lock, int32_t milliseconds);
bool __nativesharp_move_file(void* source, void* destination);
void __nativesharp_mutex_close(int64_t handle);
int64_t __nativesharp_mutex_create(void);
int64_t __nativesharp_mutex_create_named(void* name);
void __nativesharp_mutex_lock(int64_t handle);
void __nativesharp_mutex_unlock(int64_t handle);
int32_t __nativesharp_panic_eh_filter(void* exceptionPointers, void* frame);
void* __nativesharp_path_get_full_path(void* path);
void __nativesharp_process_exit_install(void* hook);
int64_t __nativesharp_process_get_current_process_id(void);
int64_t __nativesharp_process_get_kernel_time(void);
int64_t __nativesharp_process_get_priority_class(void);
int64_t __nativesharp_process_get_user_time(void);
int64_t __nativesharp_process_get_working_set_size(void);
int32_t __nativesharp_process_run(void* executable, void* commandLine, void* outputPath);
void __nativesharp_process_set_priority_class(int32_t priorityClass);
void __nativesharp_semaphore_close(int64_t handle);
int64_t __nativesharp_semaphore_create(int32_t initialCount, int32_t maximumCount);
int64_t __nativesharp_semaphore_create_named(int32_t initialCount, int32_t maximumCount, void* name);
void __nativesharp_semaphore_release(int64_t handle);
int64_t __nativesharp_system_info_get_allocation_granularity(void);
int64_t __nativesharp_system_info_get_available_physical_memory_bytes(void);
int64_t __nativesharp_system_info_get_memory_load_percent(void);
int64_t __nativesharp_system_info_get_page_size(void);
int64_t __nativesharp_system_info_get_processor_architecture(void);
int64_t __nativesharp_system_info_get_total_physical_memory_bytes(void);
int64_t __nativesharp_thread_create(void* cell);
void __nativesharp_thread_detach(int64_t handle);
void __nativesharp_thread_join(int64_t handle);
void __nativesharp_thread_sleep(int32_t milliseconds);
int32_t __nativesharp_thread_trampoline(void* cell);
void __nativesharp_throw(void* exception);
void __nativesharp_trap(int32_t code);
bool __nativesharp_wait_for_handle_timeout(int64_t handle, int32_t milliseconds);

#endif
