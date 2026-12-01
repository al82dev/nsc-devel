#include "relay.h"

namespace relay
{
namespace
{
int released = 0;
int entered = 0;

struct Guard
{
    ~Guard()
    {
        ++released;
    }
};
}

int guarded_call(Step step, int value)
{
    Guard guard;
    return step(value);
}

int rethrow_call(Step step, int value)
{
    try
    {
        return step(value);
    }
    catch (...)
    {
        ++entered;
        throw;
    }
}

int run_holder(Holder& holder)
{
    Guard guard;
    return holder.step(holder.value);
}

int guards_released()
{
    return released;
}

int handlers_entered()
{
    return entered;
}
}
