#pragma once

// Linux spellings of the C runtime environment and process calls that the copied compiler tests use with their
// Windows names. Every test executable of tests/CompilerSuite.cmake is compiled with this header included first, so
// the copied sources stay as they are (docs/PARITY.md, "Adaptations").

// The Windows C++ library reaches <algorithm> through other standard headers; the copied sources rely on that.
#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <sys/wait.h>
#include <unistd.h>

// Sets or removes an environment variable; an empty value removes it, as the Windows call does.
inline int _putenv_s(const char* name, const char* value)
{
    if (value == nullptr)
    {
        return EINVAL;
    }
    if (value[0] == '\0')
    {
        return unsetenv(name) == 0 ? 0 : errno;
    }
    return setenv(name, value, 1) == 0 ? 0 : errno;
}

// A heap copy of an environment variable, released with free; null and a size of 0 when it is not set.
inline int _dupenv_s(char** buffer, std::size_t* size, const char* name)
{
    if (buffer == nullptr)
    {
        return EINVAL;
    }
    *buffer = nullptr;
    if (size != nullptr)
    {
        *size = 0;
    }
    const char* value = std::getenv(name);
    if (value == nullptr)
    {
        return 0;
    }
    const std::size_t length = std::strlen(value) + 1;
    char* copy = static_cast<char*>(std::malloc(length));
    if (copy == nullptr)
    {
        return ENOMEM;
    }
    std::memcpy(copy, value, length);
    *buffer = copy;
    if (size != nullptr)
    {
        *size = length;
    }
    return 0;
}

inline int _dup2(int from, int to)
{
    return dup2(from, to);
}

inline int _getpid()
{
    return static_cast<int>(getpid());
}

namespace nsc_linux
{
// std::system as the Windows C runtime returns it: the exit code of the command, not its wait status. A command ended
// by a signal returns 128 plus the signal number, as the shell reports it.
inline int system(const char* command)
{
    const int raw = std::system(command);
    if (raw == -1)
    {
        return -1;
    }
    if (command == nullptr)
    {
        return raw;
    }
    if (WIFEXITED(raw))
    {
        return WEXITSTATUS(raw);
    }
    if (WIFSIGNALED(raw))
    {
        return 128 + WTERMSIG(raw);
    }
    return raw;
}
}
