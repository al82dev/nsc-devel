#pragma once

namespace nativesharp::language
{
enum class CleanupKind
{
    Drop,
    DeferByReference,
    DeferByValue
};
} // namespace nativesharp::language
