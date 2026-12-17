#pragma once

namespace nativesharp::language
{
enum class PollOutcome
{
    Pending,
    ReadyValue,
    ReadyError
};
} // namespace nativesharp::language
