#pragma once

// Linux (S1-10): a case whose whole subject is a Windows mechanism (a Windows target, a Win32 file-system rule, a
// Windows product surface) stays registered, so the registry, the manifest and the inventory keep matching, and
// fails with a message that starts with "N/A on Linux:" and names the Linux destination. docs/PARITY.md counts these
// failures as n/a, not as compiler defects.

#include "nsc_suite/TestContext.h"

#include <string>
#include <string_view>

namespace nsc::suite
{
inline void notApplicableOnLinux(TestContext& context, std::string_view caseId, std::string_view reason)
{
    context.expect(false, "N/A on Linux: " + std::string(caseId) + ": " + std::string(reason));
}
}
