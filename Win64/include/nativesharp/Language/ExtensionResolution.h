#pragma once

namespace nativesharp::language
{
enum class ExtensionResolution
{
    InstanceMember,
    UniqueExtension,
    Missing,
    Ambiguous
};
} // namespace nativesharp::language
