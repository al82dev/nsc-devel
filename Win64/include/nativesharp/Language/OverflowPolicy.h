#pragma once

namespace nativesharp::language
{
enum class OverflowPolicy
{
    Checked,
    Wrapping,
    Saturating,
    Unchecked
};
} // namespace nativesharp::language
