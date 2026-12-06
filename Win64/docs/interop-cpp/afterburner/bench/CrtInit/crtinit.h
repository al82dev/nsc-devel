#pragma once

// AB0 I2 (T133): the C interface of crtinit.lib. crtinit_value() returns what the constructor of a global object
// wrote, so it is CRTINIT_EXPECTED only when the C runtime startup ran the C++ dynamic initializers.

#define CRTINIT_EXPECTED 1234567

#ifdef __cplusplus
extern "C"
{
#endif

int crtinit_value(void);

#ifdef __cplusplus
}
#endif
