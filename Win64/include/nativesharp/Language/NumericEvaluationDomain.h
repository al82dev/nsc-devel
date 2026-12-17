#pragma once

namespace nativesharp::language
{
enum class NumericEvaluationDomain
{
    Runtime,
    Constant,
    SimdLane,
    Intrinsic
};
} // namespace nativesharp::language
