// A C++ library used by a NativeSharp program through this header (Itanium ABI, system C++ standard library).
#pragma once

#include <string>
#include <vector>

namespace geo
{
class Shape
{
public:
    virtual ~Shape();
    virtual int area() const = 0;
    virtual int sides() const;
};

class Square : public Shape
{
public:
    explicit Square(int length);
    int area() const override;
    int sides() const override;

private:
    int length;
};

class Counter
{
public:
    Counter();
    int next();

private:
    int current;
};

int twice(int value);
int area_of(const Shape& shape);
int total_area(const std::vector<int>& lengths);
std::string greet(const std::string& who);
int checked(int value);
// Calls `step` from a C++ frame that owns an object with a destructor; returns the number of those destructors that
// ran so far.
int guarded_call(int (*step)(int), int value);
int guards_released();
// Calls `step` inside a catch-all handler that counts what it sees and rethrows it.
int rethrow_call(int (*step)(int), int value);
int handlers_entered();
}

// A C boundary in a C++ library: `step` is called from a function with C linkage.
extern "C" int c_guarded_call(int (*step)(int), int value);
