#include "CompilerThreadStack.h"

#include <cstddef>
#include <pthread.h>

namespace nsc_internal
{
namespace
{
constexpr std::size_t kCompilerStackBytes = std::size_t{128} * 1024 * 1024;

struct CompilerThreadCall
{
    int (*entry)(int, char**) = nullptr;
    int argc = 0;
    char** argv = nullptr;
    int result = 0;
};

void* runCompilerThread(void* argument)
{
    CompilerThreadCall* call = static_cast<CompilerThreadCall*>(argument);
    call->result = call->entry(call->argc, call->argv);
    return nullptr;
}

// The attributes of a thread with the compiler stack; false when the size cannot be set.
bool compilerThreadAttributes(pthread_attr_t& attributes)
{
    if (pthread_attr_init(&attributes) != 0)
    {
        return false;
    }
    if (pthread_attr_setstacksize(&attributes, kCompilerStackBytes) != 0)
    {
        pthread_attr_destroy(&attributes);
        return false;
    }
    return true;
}
}

int runOnCompilerStack(int (*entry)(int, char**), int argc, char** argv)
{
    pthread_attr_t attributes;
    if (!compilerThreadAttributes(attributes))
    {
        return entry(argc, argv);
    }
    // The compilation workers are std::thread objects, created with the default attributes.
    pthread_setattr_default_np(&attributes);
    CompilerThreadCall call;
    call.entry = entry;
    call.argc = argc;
    call.argv = argv;
    pthread_t thread;
    const int created = pthread_create(&thread, &attributes, runCompilerThread, &call);
    pthread_attr_destroy(&attributes);
    if (created != 0)
    {
        return entry(argc, argv);
    }
    pthread_join(thread, nullptr);
    return call.result;
}
}
