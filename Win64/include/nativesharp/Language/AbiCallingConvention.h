#pragma once

namespace nativesharp::language
{
enum class AbiCallingConvention
{
    Native,
    Cdecl,
    StdCall,
    VectorCall,
    Win64
};
} // namespace nativesharp::language
