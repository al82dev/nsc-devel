#pragma once

// The Windows C runtime header of process functions. On Linux the copied tests use only _getpid from it, which
// LinuxPortability.h defines (this folder is on the include path of the copied test executables).
#include <unistd.h>
