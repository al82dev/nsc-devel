/* A C library that keeps the callback it is given and calls it later. */
#pragma once

typedef int (*cstep_fn)(int);

void cstep_store(cstep_fn step);
int cstep_run(int value);
