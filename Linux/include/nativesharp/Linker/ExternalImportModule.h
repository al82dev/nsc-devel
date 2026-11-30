#pragma once

#include <string>
#include <vector>

namespace nativesharp::linker
{
// The C symbols a project imports from one shared library (`extern C from "<library>" { ... }`).
struct ExternalImportModule final
{
    std::string dllName;
    std::vector<std::string> symbols;
};
}
