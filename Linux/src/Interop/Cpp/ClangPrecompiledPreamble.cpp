#include "ClangPrecompiledPreamble.h"
#include "ClangPreambleGenerationAction.h"
#include "ClangPreambleInputs.h"
#include "ClangSessionSupport.h"
#include "CppPrecompiledHeaderPruner.h"

#include "nativesharp/Basic/Version.h"
#include "nativesharp/Interop/CppPrecompiledHeaderDirectory.h"

#include <clang/Basic/FileManager.h>
#include <clang/Basic/Version.h>
#include <clang/Frontend/ASTUnit.h>
#include <clang/Lex/Preprocessor.h>
#include <clang/Lex/PreprocessorOptions.h>
#include <clang/Serialization/PCHContainerOperations.h>
#include <clang/Tooling/Tooling.h>
#include <llvm/ADT/StringExtras.h>
#include <llvm/Support/SHA256.h>

#include <atomic>
#include <chrono>
#include <fstream>
#include <memory>
#include <mutex>
#include <sstream>
#include <system_error>
#include <unistd.h>

namespace nativesharp::interop::detail
{
namespace
{
constexpr std::string_view kListHeader = "nsc-cpp-pch 1";
// Entries used or written this recently may be in use by another nsc process and are never pruned.
constexpr std::chrono::seconds kPruneGrace{600};

std::mutex& preparationMutex()
{
    static std::mutex mutex;
    return mutex;
}

bool isBlank(char character)
{
    if (character == ' ')
    {
        return true;
    }
    if (character == '\t')
    {
        return true;
    }
    return character == '\r';
}

std::string_view trimmed(std::string_view text)
{
    std::size_t first = 0;
    while (first < text.size() && isBlank(text[first]))
    {
        ++first;
    }
    std::size_t last = text.size();
    while (last > first && isBlank(text[last - 1]))
    {
        --last;
    }
    return text.substr(first, last - first);
}

// Whether the rest of a directive line is empty or a line comment.
bool endsDirective(std::string_view rest)
{
    rest = trimmed(rest);
    if (rest.empty())
    {
        return true;
    }
    return rest.starts_with("//");
}

// Whether `line` (already trimmed, starting with '#') is `#pragma once` or `#include <...>`; `include` tells which.
bool isPreambleDirective(std::string_view line, bool& include)
{
    std::string_view rest = trimmed(line.substr(1));
    if (rest.starts_with("pragma"))
    {
        rest = rest.substr(6);
        if (rest.empty())
        {
            return false;
        }
        if (!isBlank(rest.front()))
        {
            return false;
        }
        rest = trimmed(rest);
        if (!rest.starts_with("once"))
        {
            return false;
        }
        include = false;
        return endsDirective(rest.substr(4));
    }
    if (!rest.starts_with("include"))
    {
        return false;
    }
    rest = trimmed(rest.substr(7));
    if (!rest.starts_with("<"))
    {
        return false;
    }
    const std::size_t close = rest.find('>');
    if (close == std::string_view::npos)
    {
        return false;
    }
    include = true;
    return endsDirective(rest.substr(close + 1));
}

std::int64_t modificationTime(const std::filesystem::path& path, bool& found)
{
    std::error_code error;
    const auto time = std::filesystem::last_write_time(path, error);
    found = !error;
    if (error)
    {
        return 0;
    }
    return static_cast<std::int64_t>(time.time_since_epoch().count());
}

std::string uniqueSuffix()
{
    static std::atomic<unsigned> counter{0};
    const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
    return std::to_string(::getpid()) + "-" + std::to_string(counter.fetch_add(1)) + "-" + std::to_string(now);
}

bool writeFileAtomically(const std::filesystem::path& path, std::string_view contents)
{
    const std::filesystem::path temporary = path.string() + ".tmp-" + uniqueSuffix();
    {
        std::ofstream stream(temporary, std::ios::binary | std::ios::trunc);
        if (!stream)
        {
            return false;
        }
        stream.write(contents.data(), static_cast<std::streamsize>(contents.size()));
        if (!stream)
        {
            return false;
        }
    }
    std::error_code error;
    std::filesystem::rename(temporary, path, error);
    if (error)
    {
        std::filesystem::remove(temporary, error);
        return false;
    }
    return true;
}

// The key of a precompiled header (its file name stem) from its path `<key>.<suffix>.pch`.
std::string keyOf(const std::filesystem::path& precompiledHeader)
{
    const std::string name = precompiledHeader.filename().string();
    return name.substr(0, name.find('.'));
}

std::string headerLanguage(const std::vector<std::string>& arguments)
{
    std::string language = "c++-header";
    for (std::size_t index = 0; index + 1 < arguments.size(); ++index)
    {
        if (arguments[index] != "-x")
        {
            continue;
        }
        if (arguments[index + 1] == "c")
        {
            language = "c-header";
        }
        else
        {
            language = "c++-header";
        }
    }
    return language;
}

std::string_view precompiledHeaderOf(const clang::ASTUnit& unit)
{
    return unit.getPreprocessor().getPreprocessorOpts().ImplicitPCHInclude;
}
}

std::size_t ClangPrecompiledPreamble::preambleLength(std::string_view source)
{
    std::size_t position = 0;
    std::size_t length = 0;
    bool insideComment = false;
    while (position < source.size())
    {
        std::size_t end = source.find('\n', position);
        if (end == std::string_view::npos)
        {
            end = source.size();
        }
        std::string_view line = trimmed(source.substr(position, end - position));
        const std::size_t next = end < source.size() ? end + 1 : end;
        position = next;
        if (!line.empty())
        {
            if (line.back() == '\\')
            {
                break;
            }
        }
        if (insideComment)
        {
            const std::size_t close = line.find("*/");
            if (close == std::string_view::npos)
            {
                continue;
            }
            insideComment = false;
            line = trimmed(line.substr(close + 2));
            if (!line.empty())
            {
                break;
            }
            continue;
        }
        if (line.empty())
        {
            continue;
        }
        if (line.starts_with("//"))
        {
            continue;
        }
        if (line.starts_with("/*"))
        {
            const std::size_t close = line.find("*/", 2);
            if (close == std::string_view::npos)
            {
                insideComment = true;
                continue;
            }
            if (!trimmed(line.substr(close + 2)).empty())
            {
                break;
            }
            continue;
        }
        if (!line.starts_with("#"))
        {
            break;
        }
        bool include = false;
        if (!isPreambleDirective(line, include))
        {
            break;
        }
        if (include)
        {
            length = next;
        }
    }
    return length;
}

bool ClangPrecompiledPreamble::prepare(std::string_view preamble, const std::vector<std::string>& arguments,
                                       llvm::IntrusiveRefCntPtr<llvm::vfs::FileSystem> filesystem)
{
    precompiledHeaderPath_.clear();
    identity_.clear();
    const std::filesystem::path directory = cppPrecompiledHeaderDirectory();
    if (directory.empty())
    {
        return false;
    }
    if (preamble.empty())
    {
        return false;
    }
    llvm::SHA256 hash;
    const std::string material[] = {std::string(kListHeader), std::string(kCompilerBuildId),
                                    clang::getClangFullVersion(), std::string(preamble)};
    for (const std::string& field : material)
    {
        hash.update(std::to_string(field.size()) + ":");
        hash.update(field);
    }
    for (const std::string& argument : arguments)
    {
        hash.update(std::to_string(argument.size()) + ":");
        hash.update(argument);
    }
    const std::string key = llvm::toHex(hash.final(), true);
    std::lock_guard lock(preparationMutex());
    if (load(directory, key))
    {
        CppPrecompiledHeaderPruner::touch(directory, key);
        return true;
    }
    std::error_code error;
    if (std::filesystem::exists(directory / (key + ".none"), error))
    {
        return false;
    }
    if (!build(directory, key, preamble, arguments, std::move(filesystem)))
    {
        return false;
    }
    if (!load(directory, key))
    {
        return false;
    }
    // A new precompiled header may take the folder over its limit; the least recently used entries leave.
    const CppPrecompiledHeaderPruner pruner(directory, cppPrecompiledHeaderMaximumBytes(), kPruneGrace);
    pruner.prune();
    return true;
}

bool ClangPrecompiledPreamble::load(const std::filesystem::path& directory, const std::string& key)
{
    std::ifstream list(directory / (key + ".inputs"));
    if (!list)
    {
        return false;
    }
    std::string line;
    if (!std::getline(list, line))
    {
        return false;
    }
    if (line != kListHeader)
    {
        return false;
    }
    std::string precompiledHeader;
    std::string trace;
    while (std::getline(list, line))
    {
        std::istringstream fields(line);
        std::string kind;
        fields >> kind;
        if (kind == "pch")
        {
            fields >> precompiledHeader;
            continue;
        }
        if (kind == "trace")
        {
            fields >> trace;
            continue;
        }
        std::int64_t recordedSize = 0;
        std::int64_t recordedTime = 0;
        if (kind == "file")
        {
            fields >> recordedSize;
        }
        fields >> recordedTime;
        std::string path;
        std::getline(fields, path);
        if (!path.empty())
        {
            path.erase(0, 1);
        }
        bool found = false;
        const std::int64_t time = modificationTime(path, found);
        if (!found)
        {
            return false;
        }
        if (time != recordedTime)
        {
            return false;
        }
        if (kind != "file")
        {
            continue;
        }
        std::error_code error;
        const auto size = std::filesystem::file_size(path, error);
        if (error)
        {
            return false;
        }
        if (static_cast<std::int64_t>(size) != recordedSize)
        {
            return false;
        }
    }
    if (precompiledHeader.empty())
    {
        return false;
    }
    if (trace.empty())
    {
        return false;
    }
    std::error_code error;
    if (!std::filesystem::is_regular_file(directory / precompiledHeader, error))
    {
        return false;
    }
    precompiledHeaderPath_ = (directory / precompiledHeader).string();
    identity_ = key + ":" + trace;
    return true;
}

bool ClangPrecompiledPreamble::build(const std::filesystem::path& directory, const std::string& key,
                                     std::string_view preamble, const std::vector<std::string>& arguments,
                                     llvm::IntrusiveRefCntPtr<llvm::vfs::FileSystem> filesystem)
{
    std::error_code error;
    std::filesystem::create_directories(directory, error);
    if (error)
    {
        return false;
    }
    // The preamble header is written once: its modification time is an input of the precompiled header.
    const std::filesystem::path header = directory / (key + ".h");
    if (!std::filesystem::is_regular_file(header, error))
    {
        if (!writeFileAtomically(header, preamble))
        {
            return false;
        }
    }
    const std::string fileName = key + "." + uniqueSuffix() + ".pch";
    const std::filesystem::path output = directory / fileName;
    std::vector<std::string> command = arguments;
    command.push_back("-x");
    command.push_back(headerLanguage(arguments));
    command.push_back(header.string());
    auto trace = std::make_shared<PreprocessingTrace>();
    ClangPreambleInputs inputs;
    std::vector<CppSessionDiagnostic> diagnostics;
    DiagnosticCollector collector(diagnostics);
    auto files = llvm::makeIntrusiveRefCnt<clang::FileManager>(clang::FileSystemOptions(), std::move(filesystem));
    clang::tooling::ToolInvocation invocation(
        std::move(command), std::make_unique<ClangPreambleGenerationAction>(output.string(), trace, inputs),
        files.get(), std::make_shared<clang::PCHContainerOperations>());
    invocation.setDiagnosticConsumer(&collector);
    const bool ran = invocation.run();
    bool quiet = true;
    for (const CppSessionDiagnostic& diagnostic : diagnostics)
    {
        if (diagnostic.severity >= CppSessionDiagnosticSeverity::Warning)
        {
            quiet = false;
        }
    }
    // A preamble that reports a diagnostic, or whose trace is not stable, is parsed with its source every time, so
    // the session reports exactly what it reported before.
    if (ran)
    {
        if (!quiet ||
            trace->hasUnstableBuiltin)
        {
            writeFileAtomically(directory / (key + ".none"), "");
        }
    }
    if (!ran ||
        !quiet ||
        trace->hasUnstableBuiltin ||
        !std::filesystem::is_regular_file(output, error))
    {
        std::filesystem::remove(output, error);
        return false;
    }
    std::ostringstream list;
    list << kListHeader << '\n' << "pch " << fileName << '\n'
         << "trace " << llvm::toHex(trace->hash.final(), true) << '\n';
    for (const std::filesystem::path& file : inputs.files)
    {
        bool found = false;
        const std::int64_t time = modificationTime(file, found);
        const auto size = std::filesystem::file_size(file, error);
        if (!found ||
            error)
        {
            std::filesystem::remove(output, error);
            return false;
        }
        list << "file " << size << ' ' << time << ' ' << file.string() << '\n';
    }
    for (const std::filesystem::path& folder : inputs.directories)
    {
        // The folder of the preamble header is this cache folder, which changes with every precompiled header.
        if (folder == header.parent_path().lexically_normal())
        {
            continue;
        }
        bool found = false;
        const std::int64_t time = modificationTime(folder, found);
        if (!found)
        {
            continue;
        }
        list << "dir " << time << ' ' << folder.string() << '\n';
    }
    return writeFileAtomically(directory / (key + ".inputs"), list.str());
}

const std::string& ClangPrecompiledPreamble::precompiledHeaderPath() const noexcept
{
    return precompiledHeaderPath_;
}

const std::string& ClangPrecompiledPreamble::identity() const noexcept
{
    return identity_;
}

std::optional<std::vector<std::filesystem::path>> ClangPrecompiledPreamble::inputFiles(const clang::ASTUnit& unit)
{
    const std::filesystem::path precompiledHeader(std::string(precompiledHeaderOf(unit)));
    if (precompiledHeader.empty())
    {
        return std::nullopt;
    }
    const std::string key = keyOf(precompiledHeader);
    std::ifstream list(precompiledHeader.parent_path() / (key + ".inputs"));
    if (!list)
    {
        return std::nullopt;
    }
    const std::filesystem::path header = precompiledHeader.parent_path() / (key + ".h");
    std::vector<std::filesystem::path> files;
    std::string line;
    while (std::getline(list, line))
    {
        if (!line.starts_with("file "))
        {
            continue;
        }
        std::istringstream fields(line);
        std::string kind;
        std::int64_t size = 0;
        std::int64_t time = 0;
        fields >> kind >> size >> time;
        std::string path;
        std::getline(fields, path);
        if (!path.empty())
        {
            path.erase(0, 1);
        }
        if (std::filesystem::path(path) == header)
        {
            continue;
        }
        files.emplace_back(path);
    }
    return files;
}

bool ClangPrecompiledPreamble::isPreambleHeader(const clang::ASTUnit& unit, const std::filesystem::path& file)
{
    const std::filesystem::path precompiledHeader(std::string(precompiledHeaderOf(unit)));
    if (precompiledHeader.empty())
    {
        return false;
    }
    return file == precompiledHeader.parent_path() / (keyOf(precompiledHeader) + ".h");
}
}
