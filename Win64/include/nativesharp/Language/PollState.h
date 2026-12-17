#pragma once

namespace nativesharp::language
{
enum class PollState
{
    Created,
    Pending,
    Ready,
    Cancelled,
    Consumed
};
} // namespace nativesharp::language
