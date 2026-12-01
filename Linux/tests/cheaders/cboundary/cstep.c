#include "cstep.h"

static cstep_fn kept;

void cstep_store(cstep_fn step)
{
    kept = step;
}

int cstep_run(int value)
{
    return kept(value);
}
