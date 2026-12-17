#pragma once

namespace nativesharp::language
{
enum class DebugAvailability
{
    NotYetDeclared,
    Live,
    Ended,
    OptimizedOut
};
} // namespace nativesharp::language
