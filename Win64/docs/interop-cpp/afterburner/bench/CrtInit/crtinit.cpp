// AB0 I2 (T133): a static C++ library whose global object has a constructor. clang-cl puts a pointer to its
// dynamic initializer in `.CRT$XCU`, which only the C runtime startup (mainCRTStartup) calls; nsc therefore links
// the executable with the C runtime startup (CR1, selectCrtStartup). Not compiled during the tandas: the probe
// scripts\probe-crtinit.ps1 builds it in the final phase.

#include "crtinit.h"

namespace
{
int constructedValue = 0;

class Initializer
{
public:
    Initializer()
    {
        constructedValue = CRTINIT_EXPECTED;
    }
};

Initializer initializer;
}

extern "C" int crtinit_value(void)
{
    return constructedValue;
}
