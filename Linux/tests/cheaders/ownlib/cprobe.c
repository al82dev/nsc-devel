#include "cprobe.h"

#include <errno.h>

_Thread_local int cprobe_counter = 0;
static CprobeCombine registered = NULL;

CprobePoint cprobe_add(CprobePoint left, CprobePoint right)
{
    CprobePoint result = { left.x + right.x, left.y + right.y };
    return result;
}

CprobeBox cprobe_grow(CprobeBox box, int amount)
{
    box.low.x -= amount;
    box.low.y -= amount;
    box.high.x += amount;
    box.high.y += amount;
    box.weight *= 2.0;
    return box;
}

void cprobe_scale(CprobePoint* point, int factor)
{
    point->x *= factor;
    point->y *= factor;
}

int cprobe_value_int(CprobeValue value)
{
    return value.asInt;
}

int cprobe_color_code(CprobeColor color)
{
    return (int)color + 1;
}

int cprobe_sum(int count, ...)
{
    va_list arguments;
    va_start(arguments, count);
    int total = 0;
    for (int index = 0; index < count; ++index)
    {
        total += va_arg(arguments, int);
    }
    va_end(arguments);
    return total;
}

int cprobe_fold(const int* values, int count, CprobeCombine combine)
{
    int total = values[0];
    for (int index = 1; index < count; ++index)
    {
        total = combine(total, values[index]);
    }
    return total;
}

void cprobe_register(CprobeCombine combine)
{
    registered = combine;
}

int cprobe_call_registered(int left, int right)
{
    if (registered == NULL)
    {
        return -1;
    }
    return registered(left, right);
}

int cprobe_fail_with(int code)
{
    errno = code;
    return -1;
}

int cprobe_bump(void)
{
    cprobe_counter += 1;
    return cprobe_counter;
}

size_t cprobe_wide_length(const wchar_t* text)
{
    size_t length = 0;
    while (text[length] != 0)
    {
        ++length;
    }
    return length;
}
