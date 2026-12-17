#pragma once

namespace nativesharp::language
{
enum class AssertionKind
{
    Assert,
    Unreachable,
    Assume,
    Panic
};
} // namespace nativesharp::language
