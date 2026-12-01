// A C++ library that calls the callbacks it is given, now or later, from frames that own objects with destructors.
#pragma once

namespace relay
{
using Step = int (*)(int);

// A record of the C++ header that keeps a callback for a later call.
struct Holder
{
    Step step;
    int value;
};

// Calls `step` from a C++ frame that owns an object with a destructor.
int guarded_call(Step step, int value);
// Calls `step` inside a catch-all handler that counts what it sees and rethrows it.
int rethrow_call(Step step, int value);
// Calls the callback that `holder` keeps, from a C++ frame that owns an object with a destructor.
int run_holder(Holder& holder);
// The destructors of those frames that ran, and the catch-all handlers entered, so far.
int guards_released();
int handlers_entered();
}
