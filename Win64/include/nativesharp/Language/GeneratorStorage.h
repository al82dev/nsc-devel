#pragma once

namespace nativesharp::language
{
enum class GeneratorStorage
{
    Stack,
    CallerProvided,
    Arena,
    ExplicitHeap
};
} // namespace nativesharp::language
