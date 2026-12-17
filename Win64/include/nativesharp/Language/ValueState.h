#pragma once

namespace nativesharp::language
{
enum class ValueState
{
    Initialized,
    Moved,
    PartiallyMoved
};
} // namespace nativesharp::language
