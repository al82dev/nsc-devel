#pragma once

namespace nativesharp::language
{
enum class ComptimeCapability
{
    ReadDeclaredFile,
    ReadDeclaredEnvironment,
    Clock,
    Random,
    Ffi
};
} // namespace nativesharp::language
