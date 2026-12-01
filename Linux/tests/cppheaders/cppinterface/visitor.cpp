#include "visitor.h"

namespace visitor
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

int walk(Visitor* visitor, int value)
{
    Guard guard;
    return visitor->visit(value);
}

int rethrow_walk(Visitor* visitor, int value)
{
    try
    {
        return visitor->visit(value);
    }
    catch (...)
    {
        ++entered;
        throw;
    }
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
