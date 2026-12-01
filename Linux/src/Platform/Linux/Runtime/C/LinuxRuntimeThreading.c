// Threads, atomics and monitors of the linux-x64 runtime.
//
// A thread handle is the pthread_t of the thread as a 64-bit integer; 0 means that creation failed and
// every operation on it is a no-op, as on Win64.
//
// A monitor owns two zero-initialised pointer-sized fields of its object: a lock and a condition. Win64
// keeps an SRWLOCK and a CONDITION_VARIABLE there. Linux keeps a futex word at the start of each field:
// the lock word is 0 (free), 1 (held) or 2 (held with waiters); the condition word is a sequence number
// that every pulse advances.

#define _GNU_SOURCE
#include "LinuxRuntime.h"

#include <errno.h>
#include <limits.h>
#include <linux/futex.h>
#include <pthread.h>
#include <sched.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

// "wait forever" value of the runtime wait functions.
#define NSRT_INFINITE_TIMEOUT 0xFFFFFFFFu

typedef void (*NsrtStaticThreadStart)(void);
typedef void (*NsrtInstanceThreadStart)(void*);

// Runs the ThreadStart delegate stored in a delegate cell: a static target receives no argument, an
// instance or closure target receives its receiver.
int32_t __nativesharp_thread_trampoline(void* cell)
{
    void* const* fields = (void* const*)cell;
    void* code = fields[0];
    void* receiver = fields[1];
    if (receiver != NULL)
    {
        NsrtInstanceThreadStart start = (NsrtInstanceThreadStart)code;
        start(receiver);
    }
    else
    {
        NsrtStaticThreadStart start = (NsrtStaticThreadStart)code;
        start();
    }
    return 0;
}

static void* nsrt_thread_start(void* cell)
{
    void* signalStack = __nsrt_signal_stack_enter();
    __nativesharp_thread_trampoline(cell);
    __nsrt_signal_stack_leave(signalStack);
    return NULL;
}

int64_t __nativesharp_thread_create(void* cell)
{
    pthread_t thread;
    if (pthread_create(&thread, NULL, nsrt_thread_start, cell) != 0)
    {
        return 0;
    }
    return (int64_t)thread;
}

void __nativesharp_thread_join(int64_t handle)
{
    if (handle == 0)
    {
        return;
    }
    pthread_join((pthread_t)handle, NULL);
}

void __nativesharp_thread_detach(int64_t handle)
{
    if (handle == 0)
    {
        return;
    }
    pthread_detach((pthread_t)handle);
}

int32_t __nativesharp_get_current_thread_id(void)
{
    return (int32_t)syscall(SYS_gettid);
}

static void nsrt_sleep_nanoseconds(int64_t nanoseconds)
{
    struct timespec remaining;
    remaining.tv_sec = (time_t)(nanoseconds / 1000000000LL);
    remaining.tv_nsec = (long)(nanoseconds % 1000000000LL);
    while (nanosleep(&remaining, &remaining) != 0)
    {
        if (errno != EINTR)
        {
            return;
        }
    }
}

// A sleep of 0 gives up the rest of the time slice and a sleep of the "wait forever" value never returns.
void __nativesharp_thread_sleep(int32_t milliseconds)
{
    uint32_t duration = (uint32_t)milliseconds;
    if (duration == 0)
    {
        sched_yield();
        return;
    }
    if (duration == NSRT_INFINITE_TIMEOUT)
    {
        for (;;)
        {
            pause();
        }
    }
    nsrt_sleep_nanoseconds((int64_t)duration * 1000000LL);
}

// Sequentially consistent atomics; Increment, Decrement and Add return the new value, Exchange and
// CompareExchange the previous one.
int32_t __nativesharp_atomic_load_int32(void* location)
{
    return __atomic_load_n((int32_t*)location, __ATOMIC_SEQ_CST);
}

int64_t __nativesharp_atomic_load_int64(void* location)
{
    return __atomic_load_n((int64_t*)location, __ATOMIC_SEQ_CST);
}

void __nativesharp_atomic_store_int32(void* location, int32_t value)
{
    __atomic_store_n((int32_t*)location, value, __ATOMIC_SEQ_CST);
}

void __nativesharp_atomic_store_int64(void* location, int64_t value)
{
    __atomic_store_n((int64_t*)location, value, __ATOMIC_SEQ_CST);
}

int32_t __nativesharp_interlocked_increment_int32(void* location)
{
    return __atomic_add_fetch((int32_t*)location, 1, __ATOMIC_SEQ_CST);
}

int64_t __nativesharp_interlocked_increment_int64(void* location)
{
    return __atomic_add_fetch((int64_t*)location, 1, __ATOMIC_SEQ_CST);
}

int32_t __nativesharp_interlocked_decrement_int32(void* location)
{
    return __atomic_sub_fetch((int32_t*)location, 1, __ATOMIC_SEQ_CST);
}

int64_t __nativesharp_interlocked_decrement_int64(void* location)
{
    return __atomic_sub_fetch((int64_t*)location, 1, __ATOMIC_SEQ_CST);
}

int32_t __nativesharp_interlocked_add_int32(void* location, int32_t value)
{
    return __atomic_add_fetch((int32_t*)location, value, __ATOMIC_SEQ_CST);
}

int64_t __nativesharp_interlocked_add_int64(void* location, int64_t value)
{
    return __atomic_add_fetch((int64_t*)location, value, __ATOMIC_SEQ_CST);
}

int32_t __nativesharp_interlocked_exchange_int32(void* location, int32_t value)
{
    return __atomic_exchange_n((int32_t*)location, value, __ATOMIC_SEQ_CST);
}

int64_t __nativesharp_interlocked_exchange_int64(void* location, int64_t value)
{
    return __atomic_exchange_n((int64_t*)location, value, __ATOMIC_SEQ_CST);
}

int32_t __nativesharp_interlocked_compare_exchange_int32(void* location, int32_t value, int32_t comparand)
{
    int32_t expected = comparand;
    __atomic_compare_exchange_n(
        (int32_t*)location, &expected, value, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
    return expected;
}

int64_t __nativesharp_interlocked_compare_exchange_int64(void* location, int64_t value, int64_t comparand)
{
    int64_t expected = comparand;
    __atomic_compare_exchange_n(
        (int64_t*)location, &expected, value, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
    return expected;
}

static long nsrt_futex_wait(uint32_t* word, uint32_t expected, const struct timespec* timeout)
{
    return syscall(SYS_futex, word, FUTEX_WAIT_PRIVATE, expected, timeout, NULL, 0);
}

static void nsrt_futex_wake(uint32_t* word, int count)
{
    syscall(SYS_futex, word, FUTEX_WAKE_PRIVATE, count, NULL, NULL, 0);
}

static uint32_t nsrt_compare_exchange_word(uint32_t* word, uint32_t expected, uint32_t desired)
{
    __atomic_compare_exchange_n(word, &expected, desired, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED);
    return expected;
}

// Acquires a futex lock word. After the first failed attempt the word is set to 2 so the releasing
// thread knows that it must wake a waiter.
static void nsrt_lock_word(uint32_t* word)
{
    uint32_t previous = nsrt_compare_exchange_word(word, 0, 1);
    if (previous == 0)
    {
        return;
    }
    if (previous != 2)
    {
        previous = __atomic_exchange_n(word, 2, __ATOMIC_ACQUIRE);
    }
    while (previous != 0)
    {
        nsrt_futex_wait(word, 2, NULL);
        previous = __atomic_exchange_n(word, 2, __ATOMIC_ACQUIRE);
    }
}

static void nsrt_unlock_word(uint32_t* word)
{
    uint32_t previous = __atomic_exchange_n(word, 0, __ATOMIC_RELEASE);
    if (previous == 2)
    {
        nsrt_futex_wake(word, 1);
    }
}

void __nativesharp_monitor_enter(void* lock)
{
    nsrt_lock_word((uint32_t*)lock);
}

// Releasing a monitor the calling thread does not hold is a usage error, as with an SRWLOCK.
void __nativesharp_monitor_exit(void* lock)
{
    nsrt_unlock_word((uint32_t*)lock);
}

void __nativesharp_monitor_pulse(void* condition)
{
    uint32_t* word = (uint32_t*)condition;
    __atomic_add_fetch(word, 1, __ATOMIC_RELEASE);
    nsrt_futex_wake(word, 1);
}

void __nativesharp_monitor_pulse_all(void* condition)
{
    uint32_t* word = (uint32_t*)condition;
    __atomic_add_fetch(word, 1, __ATOMIC_RELEASE);
    nsrt_futex_wake(word, INT_MAX);
}

// Releases the lock, waits for a pulse or the timeout and acquires the lock again. Returns false when
// the timeout expired; like SleepConditionVariableSRW it may also return true without a pulse.
bool __nativesharp_monitor_wait(void* condition, void* lock, int32_t milliseconds)
{
    uint32_t* conditionWord = (uint32_t*)condition;
    uint32_t sequence = __atomic_load_n(conditionWord, __ATOMIC_ACQUIRE);
    uint32_t duration = (uint32_t)milliseconds;
    struct timespec timeout;
    const struct timespec* timeoutPointer = NULL;
    if (duration != NSRT_INFINITE_TIMEOUT)
    {
        timeout.tv_sec = (time_t)(duration / 1000u);
        timeout.tv_nsec = (long)(duration % 1000u) * 1000000L;
        timeoutPointer = &timeout;
    }
    nsrt_unlock_word((uint32_t*)lock);
    long result = nsrt_futex_wait(conditionWord, sequence, timeoutPointer);
    int waitError = errno;
    nsrt_lock_word((uint32_t*)lock);
    if (result != 0)
    {
        if (waitError == ETIMEDOUT)
        {
            return false;
        }
    }
    return true;
}
