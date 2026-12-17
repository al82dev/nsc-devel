#pragma once

#include "ProjectDescriptor.h"

#include "nativesharp/Compilation/ProjectLoaderStatistics.h"

#include <mutex>
#include <string>
#include <unordered_map>

namespace nativesharp::compilation
{
class ProjectLoaderCache final
{
public:
    mutable std::mutex mutex;
    std::unordered_map<std::string, ProjectDescriptor> descriptors;
    bool trackSources = false;
    std::unordered_map<std::string, std::string> descriptorBytes;
    ProjectLoaderStatistics statistics;
};
} // namespace nativesharp::compilation
