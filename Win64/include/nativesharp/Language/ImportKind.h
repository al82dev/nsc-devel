#pragma once

namespace nativesharp::language
{
enum class ImportKind
{
    Module,
    Symbol,
    Trait,
    Extensions,
    RestrictedGlob
};
} // namespace nativesharp::language
