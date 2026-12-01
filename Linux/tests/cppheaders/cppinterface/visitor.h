// A C++ library that calls an abstract C++ interface, which a NativeSharp class implements.
#pragma once

namespace visitor
{
struct Visitor
{
    virtual int visit(int value) = 0;
};

// Calls `visitor->visit` from a C++ frame that owns an object with a destructor.
int walk(Visitor* visitor, int value);
// Calls `visitor->visit` inside a catch-all handler that counts what it sees and rethrows it.
int rethrow_walk(Visitor* visitor, int value);
int guards_released();
int handlers_entered();
}
