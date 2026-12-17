#pragma once

namespace nativesharp::language
{
enum class NumericConversionUse
{
    Assignment,
    Overload,
    ConstGeneric,
    EnumUnderlying,
    SimdSplat
};
} // namespace nativesharp::language
