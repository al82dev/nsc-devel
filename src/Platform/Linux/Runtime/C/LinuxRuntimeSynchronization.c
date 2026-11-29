// Mutexes, semaphores and events of the linux-x64 runtime, with the semantics of the Win64 kernel
// objects the NativeSharp API was written against:
//   - a mutex is recursive, belongs to the thread that acquired it, and a release by another thread is
//     ignored;
//   - a semaphore has a maximum count, and a release that would exceed it is ignored;
//   - an event is manual-reset (stays signaled until reset) or auto-reset (one waiter consumes it);
//   - __nativesharp_wait_for_handle_timeout waits on any of them and returns true only when the object
//     was acquired before the timeout.
//
// A handle is the address of an NsrtSyncHandle; 0 means that creation failed and every operation on it
// is a no-op (a wait returns false). The state of a named object lives in POSIX shared memory under
// /dev/shm, so separate processes that use the same name share it. As with Win64 named objects, the
// first creator decides the initial state, the kinds share one namespace (a name already used by
// another kind fails), and the object disappears when its last handle is closed.

#define _GNU_SOURCE
#include "LinuxRuntime.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#define NSRT_INFINITE_TIMEOUT 0xFFFFFFFFu
#define NSRT_SYNC_MAGIC 0x4E535359u
#define NSRT_SYNC_KIND_MUTEX 1
#define NSRT_SYNC_KIND_SEMAPHORE 2
#define NSRT_SYNC_KIND_EVENT 3
#define NSRT_NAMED_OPEN_ATTEMPTS 1000
#define NSRT_SHARED_NAME_PREFIX "/nativesharp-sync."

typedef struct NsrtSyncState
{
    uint32_t magic;
    uint32_t ready;
    int32_t kind;
    int32_t handleCount;
    pthread_mutex_t mutex;
    pthread_cond_t condition;
    int32_t count;
    int32_t maximum;
    int32_t manualReset;
    int32_t signaled;
    int32_t owner;
    int32_t recursion;
} NsrtSyncState;

typedef struct NsrtSyncHandle
{
    NsrtSyncState* state;
    char* sharedName;
} NsrtSyncHandle;

static int32_t nsrt_current_thread(void)
{
    return (int32_t)syscall(SYS_gettid);
}

static bool nsrt_initialize_state(NsrtSyncState* state, int32_t kind, bool shared)
{
    pthread_mutexattr_t mutexAttributes;
    pthread_condattr_t conditionAttributes;
    if (pthread_mutexattr_init(&mutexAttributes) != 0)
    {
        return false;
    }
    if (pthread_condattr_init(&conditionAttributes) != 0)
    {
        pthread_mutexattr_destroy(&mutexAttributes);
        return false;
    }
    pthread_condattr_setclock(&conditionAttributes, CLOCK_MONOTONIC);
    if (shared)
    {
        pthread_mutexattr_setpshared(&mutexAttributes, PTHREAD_PROCESS_SHARED);
        pthread_mutexattr_setrobust(&mutexAttributes, PTHREAD_MUTEX_ROBUST);
        pthread_condattr_setpshared(&conditionAttributes, PTHREAD_PROCESS_SHARED);
    }
    int mutexResult = pthread_mutex_init(&state->mutex, &mutexAttributes);
    int conditionResult = pthread_cond_init(&state->condition, &conditionAttributes);
    pthread_mutexattr_destroy(&mutexAttributes);
    pthread_condattr_destroy(&conditionAttributes);
    if (mutexResult != 0)
    {
        return false;
    }
    if (conditionResult != 0)
    {
        pthread_mutex_destroy(&state->mutex);
        return false;
    }
    state->magic = NSRT_SYNC_MAGIC;
    state->kind = kind;
    state->handleCount = 1;
    return true;
}

// Locks the internal mutex. A process that died while holding the mutex of a shared object leaves it
// in a recoverable state, which is accepted as is.
static void nsrt_lock_state(NsrtSyncState* state)
{
    int result = pthread_mutex_lock(&state->mutex);
    if (result == EOWNERDEAD)
    {
        pthread_mutex_consistent(&state->mutex);
    }
}

static void nsrt_unlock_state(NsrtSyncState* state)
{
    pthread_mutex_unlock(&state->mutex);
}

static int64_t nsrt_new_handle(NsrtSyncState* state, char* sharedName)
{
    NsrtSyncHandle* handle = (NsrtSyncHandle*)malloc(sizeof(NsrtSyncHandle));
    if (handle == NULL)
    {
        return 0;
    }
    handle->state = state;
    handle->sharedName = sharedName;
    return (int64_t)(intptr_t)handle;
}

static int64_t nsrt_create_private(int32_t kind, int32_t count, int32_t maximum, int32_t manualReset,
    int32_t signaled)
{
    NsrtSyncState* state = (NsrtSyncState*)calloc(1, sizeof(NsrtSyncState));
    if (state == NULL)
    {
        return 0;
    }
    if (!nsrt_initialize_state(state, kind, false))
    {
        free(state);
        return 0;
    }
    state->count = count;
    state->maximum = maximum;
    state->manualReset = manualReset;
    state->signaled = signaled;
    state->ready = 1;
    int64_t handle = nsrt_new_handle(state, NULL);
    if (handle == 0)
    {
        pthread_cond_destroy(&state->condition);
        pthread_mutex_destroy(&state->mutex);
        free(state);
    }
    return handle;
}

// Builds the shared memory name: the prefix followed by the object name, with '/' and '\\' (not allowed
// in a POSIX shared memory name) written as '_'.
static char* nsrt_shared_name(const void* name)
{
    int64_t length = nsrt_length(name);
    size_t prefixLength = strlen(NSRT_SHARED_NAME_PREFIX);
    char* result = (char*)malloc(prefixLength + (size_t)length + 1);
    if (result == NULL)
    {
        return NULL;
    }
    memcpy(result, NSRT_SHARED_NAME_PREFIX, prefixLength);
    const char* bytes = nsrt_bytes(name);
    for (int64_t index = 0; index < length; ++index)
    {
        char character = bytes[index];
        if (character == '/')
        {
            character = '_';
        }
        if (character == '\\')
        {
            character = '_';
        }
        result[prefixLength + (size_t)index] = character;
    }
    result[prefixLength + (size_t)length] = 0;
    return result;
}

static NsrtSyncState* nsrt_map_state(int descriptor)
{
    void* mapping = mmap(NULL, sizeof(NsrtSyncState), PROT_READ | PROT_WRITE, MAP_SHARED, descriptor, 0);
    if (mapping == MAP_FAILED)
    {
        return NULL;
    }
    return (NsrtSyncState*)mapping;
}

static NsrtSyncState* nsrt_create_shared_state(const char* sharedName, int32_t kind, int32_t count,
    int32_t maximum, int32_t manualReset, int32_t signaled)
{
    int descriptor = shm_open(sharedName, O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (descriptor < 0)
    {
        return NULL;
    }
    NsrtSyncState* state = NULL;
    if (ftruncate(descriptor, (off_t)sizeof(NsrtSyncState)) == 0)
    {
        state = nsrt_map_state(descriptor);
    }
    close(descriptor);
    if (state == NULL)
    {
        shm_unlink(sharedName);
        return NULL;
    }
    if (!nsrt_initialize_state(state, kind, true))
    {
        munmap(state, sizeof(NsrtSyncState));
        shm_unlink(sharedName);
        return NULL;
    }
    state->count = count;
    state->maximum = maximum;
    state->manualReset = manualReset;
    state->signaled = signaled;
    __atomic_store_n(&state->ready, 1, __ATOMIC_RELEASE);
    return state;
}

// Opens an object another handle created. Waits briefly for its creator to finish the initialisation.
static NsrtSyncState* nsrt_open_shared_state(const char* sharedName, int32_t kind)
{
    int descriptor = shm_open(sharedName, O_RDWR | O_CLOEXEC, 0600);
    if (descriptor < 0)
    {
        return NULL;
    }
    NsrtSyncState* state = NULL;
    for (int attempt = 0; attempt < NSRT_NAMED_OPEN_ATTEMPTS; ++attempt)
    {
        struct stat information;
        if (fstat(descriptor, &information) != 0)
        {
            break;
        }
        if (information.st_size >= (off_t)sizeof(NsrtSyncState))
        {
            state = nsrt_map_state(descriptor);
            break;
        }
        usleep(1000);
    }
    close(descriptor);
    if (state == NULL)
    {
        return NULL;
    }
    for (int attempt = 0; attempt < NSRT_NAMED_OPEN_ATTEMPTS; ++attempt)
    {
        if (__atomic_load_n(&state->ready, __ATOMIC_ACQUIRE) != 0)
        {
            break;
        }
        usleep(1000);
    }
    bool usable = __atomic_load_n(&state->ready, __ATOMIC_ACQUIRE) != 0;
    if (usable)
    {
        usable = state->magic == NSRT_SYNC_MAGIC;
    }
    if (usable)
    {
        usable = state->kind == kind;
    }
    if (usable)
    {
        nsrt_lock_state(state);
        usable = state->handleCount > 0;
        if (usable)
        {
            state->handleCount = state->handleCount + 1;
        }
        nsrt_unlock_state(state);
    }
    if (!usable)
    {
        munmap(state, sizeof(NsrtSyncState));
        return NULL;
    }
    return state;
}

static int64_t nsrt_create_named(const void* name, int32_t kind, int32_t count, int32_t maximum,
    int32_t manualReset, int32_t signaled)
{
    char* sharedName = nsrt_shared_name(name);
    if (sharedName == NULL)
    {
        return 0;
    }
    NsrtSyncState* state = nsrt_create_shared_state(sharedName, kind, count, maximum, manualReset, signaled);
    if (state == NULL)
    {
        if (errno == EEXIST)
        {
            state = nsrt_open_shared_state(sharedName, kind);
        }
    }
    if (state == NULL)
    {
        free(sharedName);
        return 0;
    }
    int64_t handle = nsrt_new_handle(state, sharedName);
    if (handle == 0)
    {
        munmap(state, sizeof(NsrtSyncState));
        free(sharedName);
    }
    return handle;
}

static NsrtSyncState* nsrt_handle_state(int64_t handle)
{
    if (handle == 0)
    {
        return NULL;
    }
    NsrtSyncHandle* syncHandle = (NsrtSyncHandle*)(intptr_t)handle;
    return syncHandle->state;
}

static void nsrt_close_handle(int64_t handle)
{
    if (handle == 0)
    {
        return;
    }
    NsrtSyncHandle* syncHandle = (NsrtSyncHandle*)(intptr_t)handle;
    NsrtSyncState* state = syncHandle->state;
    nsrt_lock_state(state);
    state->handleCount = state->handleCount - 1;
    bool last = state->handleCount == 0;
    nsrt_unlock_state(state);
    if (syncHandle->sharedName != NULL)
    {
        if (last)
        {
            shm_unlink(syncHandle->sharedName);
        }
        munmap(state, sizeof(NsrtSyncState));
        free(syncHandle->sharedName);
    }
    else
    {
        pthread_cond_destroy(&state->condition);
        pthread_mutex_destroy(&state->mutex);
        free(state);
    }
    free(syncHandle);
}

// Computes the absolute CLOCK_MONOTONIC deadline of a relative timeout in milliseconds.
static struct timespec nsrt_deadline(uint32_t milliseconds)
{
    struct timespec deadline;
    clock_gettime(CLOCK_MONOTONIC, &deadline);
    deadline.tv_sec = deadline.tv_sec + (time_t)(milliseconds / 1000u);
    deadline.tv_nsec = deadline.tv_nsec + (long)(milliseconds % 1000u) * 1000000L;
    if (deadline.tv_nsec >= 1000000000L)
    {
        deadline.tv_sec = deadline.tv_sec + 1;
        deadline.tv_nsec = deadline.tv_nsec - 1000000000L;
    }
    return deadline;
}

// True when a waiter can take the object now. Called with the internal mutex held.
static bool nsrt_object_available(const NsrtSyncState* state, int32_t thread)
{
    if (state->kind == NSRT_SYNC_KIND_MUTEX)
    {
        if (state->recursion == 0)
        {
            return true;
        }
        return state->owner == thread;
    }
    if (state->kind == NSRT_SYNC_KIND_SEMAPHORE)
    {
        return state->count > 0;
    }
    return state->signaled != 0;
}

// Takes the object. Called with the internal mutex held, after nsrt_object_available returned true.
static void nsrt_take_object(NsrtSyncState* state, int32_t thread)
{
    if (state->kind == NSRT_SYNC_KIND_MUTEX)
    {
        state->owner = thread;
        state->recursion = state->recursion + 1;
        return;
    }
    if (state->kind == NSRT_SYNC_KIND_SEMAPHORE)
    {
        state->count = state->count - 1;
        return;
    }
    if (state->manualReset == 0)
    {
        state->signaled = 0;
    }
}

static bool nsrt_wait_object(NsrtSyncState* state, uint32_t milliseconds)
{
    int32_t thread = nsrt_current_thread();
    struct timespec deadline = {0, 0};
    if (milliseconds != NSRT_INFINITE_TIMEOUT)
    {
        deadline = nsrt_deadline(milliseconds);
    }
    nsrt_lock_state(state);
    bool acquired = true;
    while (!nsrt_object_available(state, thread))
    {
        int result = 0;
        if (milliseconds == NSRT_INFINITE_TIMEOUT)
        {
            result = pthread_cond_wait(&state->condition, &state->mutex);
        }
        else
        {
            result = pthread_cond_timedwait(&state->condition, &state->mutex, &deadline);
        }
        if (result == EOWNERDEAD)
        {
            pthread_mutex_consistent(&state->mutex);
        }
        if (result == ETIMEDOUT)
        {
            acquired = nsrt_object_available(state, thread);
            break;
        }
    }
    if (acquired)
    {
        nsrt_take_object(state, thread);
    }
    nsrt_unlock_state(state);
    return acquired;
}

int64_t __nativesharp_mutex_create(void)
{
    return nsrt_create_private(NSRT_SYNC_KIND_MUTEX, 0, 0, 0, 0);
}

int64_t __nativesharp_mutex_create_named(void* name)
{
    return nsrt_create_named(name, NSRT_SYNC_KIND_MUTEX, 0, 0, 0, 0);
}

void __nativesharp_mutex_lock(int64_t handle)
{
    NsrtSyncState* state = nsrt_handle_state(handle);
    if (state == NULL)
    {
        return;
    }
    nsrt_wait_object(state, NSRT_INFINITE_TIMEOUT);
}

void __nativesharp_mutex_unlock(int64_t handle)
{
    NsrtSyncState* state = nsrt_handle_state(handle);
    if (state == NULL)
    {
        return;
    }
    int32_t thread = nsrt_current_thread();
    nsrt_lock_state(state);
    bool owned = state->recursion > 0;
    if (owned)
    {
        owned = state->owner == thread;
    }
    if (owned)
    {
        state->recursion = state->recursion - 1;
        if (state->recursion == 0)
        {
            state->owner = 0;
            pthread_cond_broadcast(&state->condition);
        }
    }
    nsrt_unlock_state(state);
}

void __nativesharp_mutex_close(int64_t handle)
{
    nsrt_close_handle(handle);
}

// CreateSemaphore refuses a negative initial count, a maximum below 1 and an initial count above the
// maximum.
static bool nsrt_semaphore_counts_valid(int32_t initialCount, int32_t maximumCount)
{
    if (initialCount < 0)
    {
        return false;
    }
    if (maximumCount < 1)
    {
        return false;
    }
    return initialCount <= maximumCount;
}

int64_t __nativesharp_semaphore_create(int32_t initialCount, int32_t maximumCount)
{
    if (!nsrt_semaphore_counts_valid(initialCount, maximumCount))
    {
        return 0;
    }
    return nsrt_create_private(NSRT_SYNC_KIND_SEMAPHORE, initialCount, maximumCount, 0, 0);
}

int64_t __nativesharp_semaphore_create_named(int32_t initialCount, int32_t maximumCount, void* name)
{
    if (!nsrt_semaphore_counts_valid(initialCount, maximumCount))
    {
        return 0;
    }
    return nsrt_create_named(name, NSRT_SYNC_KIND_SEMAPHORE, initialCount, maximumCount, 0, 0);
}

void __nativesharp_semaphore_release(int64_t handle)
{
    NsrtSyncState* state = nsrt_handle_state(handle);
    if (state == NULL)
    {
        return;
    }
    nsrt_lock_state(state);
    if (state->count < state->maximum)
    {
        state->count = state->count + 1;
        pthread_cond_broadcast(&state->condition);
    }
    nsrt_unlock_state(state);
}

void __nativesharp_semaphore_close(int64_t handle)
{
    nsrt_close_handle(handle);
}

int64_t __nativesharp_event_create(bool manualReset, bool initialState)
{
    return nsrt_create_private(NSRT_SYNC_KIND_EVENT, 0, 0, manualReset ? 1 : 0, initialState ? 1 : 0);
}

int64_t __nativesharp_event_create_named(bool manualReset, bool initialState, void* name)
{
    return nsrt_create_named(name, NSRT_SYNC_KIND_EVENT, 0, 0, manualReset ? 1 : 0, initialState ? 1 : 0);
}

void __nativesharp_event_set(int64_t handle)
{
    NsrtSyncState* state = nsrt_handle_state(handle);
    if (state == NULL)
    {
        return;
    }
    nsrt_lock_state(state);
    state->signaled = 1;
    pthread_cond_broadcast(&state->condition);
    nsrt_unlock_state(state);
}

void __nativesharp_event_reset(int64_t handle)
{
    NsrtSyncState* state = nsrt_handle_state(handle);
    if (state == NULL)
    {
        return;
    }
    nsrt_lock_state(state);
    state->signaled = 0;
    nsrt_unlock_state(state);
}

void __nativesharp_event_close(int64_t handle)
{
    nsrt_close_handle(handle);
}

bool __nativesharp_wait_for_handle_timeout(int64_t handle, int32_t milliseconds)
{
    NsrtSyncState* state = nsrt_handle_state(handle);
    if (state == NULL)
    {
        return false;
    }
    return nsrt_wait_object(state, (uint32_t)milliseconds);
}
