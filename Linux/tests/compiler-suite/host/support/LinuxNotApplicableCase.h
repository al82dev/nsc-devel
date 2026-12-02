#pragma once

// Linux (S1-12): the body of a registered case whose whole subject is a Windows mechanism (LinuxNotApplicable.h).

#include "nsc_suite/LinuxNotApplicable.h"
#include "nsc_suite/TestRegistry.h"

#include <functional>
#include <string>
#include <string_view>

namespace nsc::suite::linux_support
{
inline void reportNotApplicable(TestContext& context, const std::string& caseId, const std::string& reason)
{
    notApplicableOnLinux(context, caseId, reason);
}

inline TestFunction notApplicableCase(std::string caseId, std::string reason)
{
    return std::bind(reportNotApplicable, std::placeholders::_1, std::move(caseId), std::move(reason));
}
}
