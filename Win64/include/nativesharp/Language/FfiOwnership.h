#pragma once

namespace nativesharp::language
{
enum class FfiOwnership
{
    Borrowed,
    Owned,
    Transferred
};
} // namespace nativesharp::language
