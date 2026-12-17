#pragma once

namespace nativesharp::language
{
enum class CaptureMode
{
    Copy,
    Move,
    Reference,
    MutableReference
};
} // namespace nativesharp::language
