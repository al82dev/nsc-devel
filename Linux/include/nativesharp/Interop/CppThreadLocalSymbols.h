#pragma once

#include <string>
#include <string_view>

namespace nativesharp::interop
{
// The Itanium encoding of a C++ variable's name from its symbol: a mangled symbol without its `_Z` prefix, or a
// plain identifier as its length and spelling.
inline std::string cppItaniumVariableEncoding(std::string_view symbol)
{
    if (symbol.starts_with("_Z")) return std::string(symbol.substr(2));
    return std::to_string(symbol.size()) + std::string(symbol);
}

// The TLS wrapper function of a C++ thread_local (`_ZTW`), which each user of the variable defines.
inline std::string cppThreadWrapperSymbol(std::string_view symbol)
{
    return "_ZTW" + cppItaniumVariableEncoding(symbol);
}

// The TLS initialization function of a C++ thread_local (`_ZTH`), defined by the library that defines the variable
// when the variable needs dynamic initialization.
inline std::string cppThreadInitSymbol(std::string_view symbol)
{
    return "_ZTH" + cppItaniumVariableEncoding(symbol);
}
}
