#pragma once

#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace nativesharp::driver
{
struct BuildOptions final
{
    std::optional<std::filesystem::path> project;
    std::optional<std::string> configuration;
    std::optional<std::string> optimization;
    std::optional<std::string> debug;
    std::optional<std::string> linker;
    // `-flto`, `-flto=full`, `-flto=thin` or `-flto=none` on the command line, as none/full/thin.
    // `-flto`, `-flto=full`, `-flto=thin` o `-flto=none` en la linea de comandos, como none/full/thin.
    std::optional<std::string> linkTimeOptimization;
    std::optional<std::filesystem::path> libraryReferenceRoot;
    std::vector<std::string> cppInteropOptions;
    bool cppClangRootSeen = false;
    bool cppSystemIncludeSeen = false;
    std::optional<std::size_t> compilerJobs;
    bool noRestore = false;
    bool precompiledOnly = false;
    bool dependencyReport = false;
    bool progress = false;
    // EN: Freeze DEC-13: forwarded as --validate-system-imports to the nested compilation.
    // ES: Congelamiento DEC-13: se reenvia como --validate-system-imports a la compilacion anidada.
    bool validateSystemImports = false;
    bool genei = false;
    std::optional<std::string> geneiAppId;
    std::optional<std::string> progressFormat;
    std::vector<std::string> programArguments;
};
} // namespace nativesharp::driver
