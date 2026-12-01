// A C++ library whose interface has C linkage: `extern "C"` functions and a function pointer type of this C++ header.
#pragma once

typedef int (*linkage_step)(int);

// Calls `step` from a C++ frame that owns an object with a destructor.
extern "C" int linkage_guarded_call(linkage_step step, int value);
// Keeps `step` and calls it later from `linkage_run`, inside a catch-all handler that counts and rethrows.
extern "C" void linkage_store(linkage_step step);
extern "C" int linkage_run(int value);
extern "C" int linkage_guards_released();
extern "C" int linkage_handlers_entered();
