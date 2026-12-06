// AB0 I2 (T133): a static C++ library whose global object has a constructor. clang-cl puts a pointer to its
// dynamic initializer in `.CRT$XCU`, which only the C runtime startup (mainCRTStartup) calls; nsc therefore links
// the executable with the C runtime startup (CR1, selectCrtStartup). Not compiled during the tandas: the probe
// scripts\probe-crtinit.ps1 builds it in the final phase.

// getenv without the MSVC deprecation warning: the probe stops on any clang-cl output on stderr.
#define _CRT_SECURE_NO_WARNINGS

#include "crtinit.h"

#include <cstdlib>

namespace
{
int constructedValue = 0;

class Initializer
{
public:
    // T184 (final phase): a constant store was folded by clang-cl /O2 into constant initialization (no `.CRT$XCU`,
    // crtinit_value returned the constant), so the probe never needed the C runtime startup. The value now depends
    // on a call made at run time, which keeps the dynamic initializer.
    Initializer()
    {
        constructedValue = CRTINIT_EXPECTED + (std::getenv("NSC_CRTINIT_NEVER_SET") != nullptr ? 1 : 0);
    }
};

Initializer initializer;
}

extern "C" int crtinit_value(void)
{
    return constructedValue;
}
