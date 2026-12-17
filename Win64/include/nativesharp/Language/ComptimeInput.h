#pragma once

#include <string>

namespace nativesharp::language
{
struct ComptimeInput final
{
    std::string identity;
    std::string contentDigest;
};
} // namespace nativesharp::language
