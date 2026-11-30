/* A C shared library used by a NativeSharp program: plain functions, a record by value and a callback. */
#include <stdint.h>

typedef struct { double x; double y; } Point;
typedef int32_t (*Combine)(int32_t left, int32_t right);

int32_t cm_add(int32_t left, int32_t right)
{
    return left + right;
}

double cm_length2(Point point)
{
    return point.x * point.x + point.y * point.y;
}

Point cm_scale(Point point, double factor)
{
    Point result = { point.x * factor, point.y * factor };
    return result;
}

int32_t cm_fold(const int32_t* values, int32_t count, Combine combine)
{
    int32_t total = values[0];
    for (int32_t index = 1; index < count; ++index)
    {
        total = combine(total, values[index]);
    }
    return total;
}
