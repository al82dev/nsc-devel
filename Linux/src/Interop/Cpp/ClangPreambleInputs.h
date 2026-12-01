#pragma once

#include <filesystem>
#include <string>
#include <vector>

namespace nativesharp::interop::detail
{
// What the generation of a precompiled preamble read: the files Clang loaded and the folders whose contents
// decide how its includes resolve (the search folders and the folder of each loaded file).
struct ClangPreambleInputs
{
    std::vector<std::filesystem::path> files;
    std::vector<std::filesystem::path> directories;
};
}
