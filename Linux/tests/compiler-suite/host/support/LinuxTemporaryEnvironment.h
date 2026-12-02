#pragma once

// Linux (S1-12, docs/PARITY.md A10): the Windows cases run from the isolated A: drive and redirect TEMP and TMP to it,
// so the product's staging folder (std::filesystem::temp_directory_path) is on A:. On Linux the case runs from an
// absolute folder and TMPDIR, the variable that temp_directory_path reads first, is redirected to it; the previous
// value, or its absence, is restored when the case ends.

#include <cstdlib>
#include <filesystem>
#include <optional>
#include <stdexcept>
#include <string>

namespace nsc::suite::linux_support
{
class TemporaryDirectoryEnvironment
{
public:
    TemporaryDirectoryEnvironment()
        : root_(std::filesystem::current_path())
    {
        const char* previous = std::getenv("TMPDIR");
        if (previous != nullptr)
        {
            oldTmpdir_ = std::string(previous);
        }
        if (!root_.is_absolute())
        {
            throw std::runtime_error("the case requires an absolute working folder");
        }
        if (::setenv("TMPDIR", root_.c_str(), 1) != 0)
        {
            throw std::runtime_error("cannot redirect TMPDIR to the working folder");
        }
    }

    TemporaryDirectoryEnvironment(const TemporaryDirectoryEnvironment&) = delete;
    TemporaryDirectoryEnvironment& operator=(const TemporaryDirectoryEnvironment&) = delete;

    ~TemporaryDirectoryEnvironment()
    {
        if (oldTmpdir_)
        {
            ::setenv("TMPDIR", oldTmpdir_->c_str(), 1);
        }
        else
        {
            ::unsetenv("TMPDIR");
        }
    }

    [[nodiscard]] const std::filesystem::path& root() const noexcept
    {
        return root_;
    }

private:
    std::optional<std::string> oldTmpdir_;
    std::filesystem::path root_;
};

// True when the path is the root folder or below it (the Linux form of "remains on A:").
inline bool isWithin(const std::filesystem::path& path, const std::filesystem::path& root)
{
    const std::filesystem::path relative = path.lexically_normal().lexically_relative(root.lexically_normal());
    return !relative.empty() && *relative.begin() != "..";
}
}
