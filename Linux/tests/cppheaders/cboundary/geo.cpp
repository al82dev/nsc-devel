#include "geo.h"

#include <stdexcept>

namespace geo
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

Shape::~Shape() {}
int Shape::sides() const { return 0; }
Square::Square(int value) : length(value) {}
int Square::area() const { return length * length; }
int Square::sides() const { return 4; }
Counter::Counter() : current(0) {}
int Counter::next() { return ++current; }
int twice(int value) { return value * 2; }
int area_of(const Shape& shape) { return shape.area(); }

int total_area(const std::vector<int>& lengths)
{
    int total = 0;
    for (int length : lengths)
    {
        total += length * length;
    }
    return total;
}

std::string greet(const std::string& who) { return "hello " + who; }

int checked(int value)
{
    if (value < 0)
    {
        throw std::invalid_argument("negative value");
    }
    return value;
}

int guarded_call(int (*step)(int), int value)
{
    Guard guard;
    return step(value);
}

int guards_released() { return released; }

int rethrow_call(int (*step)(int), int value)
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

int handlers_entered() { return entered; }
}

extern "C" int c_guarded_call(int (*step)(int), int value)
{
    return step(value);
}
