#pragma once

// Linux (S1-7): the POSIX form of the process helpers of the suite (IsolatedProcessTestSupport.h,
// ExternalProgramTestSupport.h). On Windows they start the child with CreateProcessW and an inherited, temporarily
// overridden environment; here the child receives its own environment block (the parent's environment with the
// overrides applied) through execve, so the parent's environment is never changed. The exit code is the child's
// exit status, or 128 plus the signal that ended it (as nsc_linux::system reports it, docs/PARITY.md A8).

#include <cerrno>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;

namespace nsc::suite::linux_process_support
{
struct ProcessResult
{
    bool started = false;
    std::uint32_t exitCode = 0;
    std::string output;
    std::string error;
};

inline std::string narrowAscii(std::wstring_view value)
{
    std::string result;
    result.reserve(value.size());
    for (const wchar_t character : value)
    {
        result.push_back(static_cast<char>(character));
    }
    return result;
}

inline std::filesystem::path currentExecutable()
{
    std::error_code error;
    std::filesystem::path path = std::filesystem::read_symlink("/proc/self/exe", error);
    if (error)
    {
        return {};
    }
    return path;
}

// The parent's environment with every override applied (an override replaces the variable of the same name).
inline std::vector<std::string> environmentWith(const std::vector<std::pair<std::string, std::string>>& overrides)
{
    std::vector<std::string> result;
    for (char** entry = environ; entry != nullptr && *entry != nullptr; ++entry)
    {
        const std::string_view text(*entry);
        const std::size_t equals = text.find('=');
        const std::string_view name = text.substr(0, equals);
        bool replaced = false;
        for (const std::pair<std::string, std::string>& item : overrides)
        {
            if (item.first == name)
            {
                replaced = true;
                break;
            }
        }
        if (!replaced)
        {
            result.emplace_back(text);
        }
    }
    for (const std::pair<std::string, std::string>& item : overrides)
    {
        result.push_back(item.first + "=" + item.second);
    }
    return result;
}

inline void closeIfOpen(int& descriptor)
{
    if (descriptor >= 0)
    {
        ::close(descriptor);
        descriptor = -1;
    }
}

// Runs the executable with the arguments, writes the input to its stdin and captures stdout and stderr together.
// There is no deadline, as on Windows: the controller owns cancellation.
inline ProcessResult runProcess(const std::filesystem::path& executable, const std::vector<std::string>& arguments,
    std::string_view input, const std::filesystem::path& workingDirectory,
    const std::vector<std::pair<std::string, std::string>>& environment)
{
    ProcessResult result;
    // A child that exits before reading its input makes the write fail with EPIPE (ERROR_BROKEN_PIPE on Windows)
    // instead of ending the test host; the child gets the default disposition back before execve.
    ::signal(SIGPIPE, SIG_IGN);
    int outputPipe[2] = {-1, -1};
    int inputPipe[2] = {-1, -1};
    if (::pipe2(outputPipe, O_CLOEXEC) != 0 || ::pipe2(inputPipe, O_CLOEXEC) != 0)
    {
        result.error = std::string("pipe failed: ") + std::strerror(errno);
        closeIfOpen(outputPipe[0]);
        closeIfOpen(outputPipe[1]);
        closeIfOpen(inputPipe[0]);
        closeIfOpen(inputPipe[1]);
        return result;
    }

    const std::string program = executable.string();
    std::vector<std::string> argumentStorage;
    argumentStorage.push_back(program);
    argumentStorage.insert(argumentStorage.end(), arguments.begin(), arguments.end());
    std::vector<char*> argumentVector;
    for (std::string& argument : argumentStorage)
    {
        argumentVector.push_back(argument.data());
    }
    argumentVector.push_back(nullptr);
    std::vector<std::string> environmentStorage = environmentWith(environment);
    std::vector<char*> environmentVector;
    for (std::string& entry : environmentStorage)
    {
        environmentVector.push_back(entry.data());
    }
    environmentVector.push_back(nullptr);
    const std::string directory = workingDirectory.string();

    const pid_t child = ::fork();
    if (child < 0)
    {
        result.error = std::string("fork failed: ") + std::strerror(errno);
        closeIfOpen(outputPipe[0]);
        closeIfOpen(outputPipe[1]);
        closeIfOpen(inputPipe[0]);
        closeIfOpen(inputPipe[1]);
        return result;
    }
    if (child == 0)
    {
        ::signal(SIGPIPE, SIG_DFL);
        ::dup2(inputPipe[0], STDIN_FILENO);
        ::dup2(outputPipe[1], STDOUT_FILENO);
        ::dup2(outputPipe[1], STDERR_FILENO);
        if (!directory.empty() && ::chdir(directory.c_str()) != 0)
        {
            ::_exit(127);
        }
        ::execve(program.c_str(), argumentVector.data(), environmentVector.data());
        ::_exit(127);
    }
    result.started = true;
    closeIfOpen(inputPipe[0]);
    closeIfOpen(outputPipe[1]);

    // Feed stdin and drain stdout/stderr together so neither side can block the other.
    std::size_t offset = 0;
    if (input.empty())
    {
        closeIfOpen(inputPipe[1]);
    }
    else
    {
        ::fcntl(inputPipe[1], F_SETFL, ::fcntl(inputPipe[1], F_GETFL) | O_NONBLOCK);
    }
    char buffer[4096];
    while (outputPipe[0] >= 0)
    {
        pollfd descriptors[2] = {};
        nfds_t count = 0;
        descriptors[count].fd = outputPipe[0];
        descriptors[count].events = POLLIN;
        ++count;
        if (inputPipe[1] >= 0)
        {
            descriptors[count].fd = inputPipe[1];
            descriptors[count].events = POLLOUT;
            ++count;
        }
        if (::poll(descriptors, count, -1) < 0)
        {
            if (errno == EINTR)
            {
                continue;
            }
            result.error = std::string("poll failed: ") + std::strerror(errno);
            break;
        }
        if (count == 2 && (descriptors[1].revents & (POLLOUT | POLLERR | POLLHUP)) != 0)
        {
            const ssize_t written = ::write(inputPipe[1], input.data() + offset, input.size() - offset);
            if (written > 0)
            {
                offset += static_cast<std::size_t>(written);
            }
            if (written < 0 && errno != EAGAIN && errno != EINTR)
            {
                if (errno != EPIPE)
                {
                    result.error = std::string("stdin write failed: ") + std::strerror(errno);
                }
                closeIfOpen(inputPipe[1]);
            }
            else if (offset >= input.size())
            {
                closeIfOpen(inputPipe[1]);
            }
        }
        if ((descriptors[0].revents & (POLLIN | POLLHUP | POLLERR)) != 0)
        {
            const ssize_t read = ::read(outputPipe[0], buffer, sizeof(buffer));
            if (read > 0)
            {
                result.output.append(buffer, static_cast<std::size_t>(read));
            }
            else if (read == 0 || (errno != EINTR && errno != EAGAIN))
            {
                closeIfOpen(outputPipe[0]);
            }
        }
    }
    closeIfOpen(inputPipe[1]);
    closeIfOpen(outputPipe[0]);

    int status = 0;
    while (::waitpid(child, &status, 0) < 0)
    {
        if (errno != EINTR)
        {
            result.error = std::string("waitpid failed: ") + std::strerror(errno);
            return result;
        }
    }
    if (WIFEXITED(status))
    {
        result.exitCode = static_cast<std::uint32_t>(WEXITSTATUS(status));
    }
    else if (WIFSIGNALED(status))
    {
        result.exitCode = static_cast<std::uint32_t>(128 + WTERMSIG(status));
    }
    return result;
}
}
