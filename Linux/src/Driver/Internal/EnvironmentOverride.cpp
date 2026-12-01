#include "EnvironmentOverride.h"

#include "ProjectCommandSupport.h"

#include <cstdlib>
#include <utility>

namespace nativesharp::driver
{
EnvironmentOverride::EnvironmentOverride(std::string name, std::optional<std::string> value) : name_(std::move(name))
{
    if (!value.has_value())
        return;
    active_ = true;
    previous_ = environmentValue(name_.c_str());
    set(*value);
}

EnvironmentOverride::~EnvironmentOverride()
{
    if (!active_)
        return;
    if (previous_.has_value())
        set(*previous_);
    else
        clear();
}

void EnvironmentOverride::set(const std::string &value)
{
    setenv(name_.c_str(), value.c_str(), 1);
}

void EnvironmentOverride::clear()
{
    unsetenv(name_.c_str());
}
} // namespace nativesharp::driver
