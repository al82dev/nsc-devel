#include "linkage.h"

namespace
{
int released = 0;
int entered = 0;
linkage_step kept = nullptr;

struct Guard
{
    ~Guard()
    {
        ++released;
    }
};
}

extern "C" int linkage_guarded_call(linkage_step step, int value)
{
    Guard guard;
    return step(value);
}

extern "C" void linkage_store(linkage_step step)
{
    kept = step;
}

extern "C" int linkage_run(int value)
{
    try
    {
        return kept(value);
    }
    catch (...)
    {
        ++entered;
        throw;
    }
}

extern "C" int linkage_guards_released()
{
    return released;
}

extern "C" int linkage_handlers_entered()
{
    return entered;
}
