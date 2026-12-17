#pragma once

namespace nativesharp::language
{
enum class FrameStorage
{
    CallerStack,
    CallerArena,
    ExplicitHeap
};
} // namespace nativesharp::language
