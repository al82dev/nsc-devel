#pragma once

// Helpers for the copied compiler tests that check Windows mechanisms (PE executables, kernel32 runtime imports,
// execution under Wine) and were adapted to their Linux equivalents (docs/PARITY.md, "Adaptations").
//
// - The Linux runtime (LinuxRuntimeBuilder) is C compiled to LLVM IR, so its definitions carry attributes
//   (`define noundef i64 @__nativesharp_mutex_create() local_unnamed_addr #3`); the IR helpers below look for a
//   function by name on a `define`, `declare` or `call` line instead of matching one exact spelling.
// - Executables built by nsc are native Linux programs; runNative runs them directly where the Windows tree ran
//   them under Wine.

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>

#include <sys/wait.h>

namespace nativesharp::tests::linux_parity
{
// True when some line of `text` starts with `keyword` and names the global `@name(`.
inline bool irLineNames(std::string_view text, std::string_view keyword, std::string_view name)
{
    const std::string needle = "@" + std::string(name) + "(";
    std::size_t lineStart = 0;
    while (lineStart < text.size())
    {
        std::size_t lineEnd = text.find('\n', lineStart);
        if (lineEnd == std::string_view::npos)
        {
            lineEnd = text.size();
        }
        const std::string_view line = text.substr(lineStart, lineEnd - lineStart);
        if (line.starts_with(keyword))
        {
            if (line.find(needle) != std::string_view::npos)
            {
                return true;
            }
        }
        lineStart = lineEnd + 1;
    }
    return false;
}

// The module defines the function `name`.
inline bool irDefines(std::string_view text, std::string_view name)
{
    return irLineNames(text, "define ", name);
}

// The module declares the external function `name` (an import of the C library, for example).
inline bool irDeclares(std::string_view text, std::string_view name)
{
    return irLineNames(text, "declare ", name);
}

// Some instruction of the module calls (or invokes) the function `name`.
inline bool irCalls(std::string_view text, std::string_view name)
{
    const std::string needle = "@" + std::string(name) + "(";
    std::size_t position = text.find(needle);
    while (position != std::string_view::npos)
    {
        const std::size_t lineStart = text.rfind('\n', position);
        const std::size_t begin = lineStart == std::string_view::npos ? 0 : lineStart + 1;
        const std::string_view prefix = text.substr(begin, position - begin);
        if (prefix.find("call ") != std::string_view::npos)
        {
            return true;
        }
        if (prefix.find("invoke ") != std::string_view::npos)
        {
            return true;
        }
        position = text.find(needle, position + needle.size());
    }
    return false;
}

// Result of one native run of a built program.
struct NativeRun final
{
    bool started = false;
    int exitCode = -1;
    // The program was ended by a signal (a crash: SIGSEGV, SIGABRT...); exitCode is then 128 + the signal number, as
    // a shell reports it.
    bool crashed = false;
    std::string output;
};

// Runs `executable` in `workingDirectory` with `arguments` (already quoted for the shell), standard output and
// standard error going to `logPath`, and reads the log back.
inline NativeRun runNative(
    const std::filesystem::path& workingDirectory,
    const std::filesystem::path& executable,
    const std::filesystem::path& logPath,
    std::string_view arguments = {})
{
    NativeRun run;
    // `exec` replaces the shell by the program, so a program ended by a signal is reported as such (WIFSIGNALED)
    // and every exit status, 128 and above included, is the program's own.
    std::string command = "cd '" + workingDirectory.string() + "' && exec '" + executable.string() + "'";
    if (!arguments.empty())
    {
        command += " ";
        command += arguments;
    }
    command += " >'" + logPath.string() + "' 2>&1";
    const int raw = std::system(command.c_str());
    if (raw == -1)
    {
        return run;
    }
    run.started = true;
    if (WIFEXITED(raw))
    {
        run.exitCode = WEXITSTATUS(raw);
    }
    else if (WIFSIGNALED(raw))
    {
        run.exitCode = 128 + WTERMSIG(raw);
        run.crashed = true;
    }
    std::ifstream logStream(logPath, std::ios::binary);
    std::ostringstream logText;
    logText << logStream.rdbuf();
    run.output = logText.str();
    return run;
}
}
