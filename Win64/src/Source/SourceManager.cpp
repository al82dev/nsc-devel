#include "nativesharp/Source/SourceManager.h"
#include "nativesharp/Source/SourceAccessRecording.h"

#include <fstream>
#include <iterator>
#include <limits>

namespace nativesharp::source
{
std::optional<FileId> SourceManager::loadFile(const std::filesystem::path& path, std::string& errorMessage)
{
    std::optional<std::string> buffer = readFileBuffer(path, errorMessage);
    if (!buffer.has_value())
    {
        return std::nullopt;
    }
    return addBuffer(path, std::move(*buffer));
}

std::optional<std::string> SourceManager::readFileBuffer(const std::filesystem::path& path, std::string& errorMessage)
{
    std::ifstream stream(path, std::ios::binary);
    if (!stream)
    {
        errorMessage = "cannot open source file '" + path.string() + "'";
        return std::nullopt;
    }

    constexpr std::uintmax_t kMaximumSourceBytes = 64U * 1024U * 1024U;
    std::error_code sizeError;
    const std::uintmax_t sourceBytes = std::filesystem::file_size(path, sizeError);
    if (sizeError || sourceBytes > kMaximumSourceBytes)
    {
        errorMessage = sizeError ? "cannot determine source file size for '" + path.string() + "'"
                                 : "source file exceeds the 64 MiB safety limit";
        return std::nullopt;
    }
    std::string buffer(static_cast<std::size_t>(sourceBytes), '\0');
    stream.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));

    if ((!stream && !buffer.empty()) || stream.gcount() != static_cast<std::streamsize>(buffer.size()) ||
        stream.peek() != std::char_traits<char>::eof())
    {
        errorMessage = "cannot read source file '" + path.string() + "'";
        return std::nullopt;
    }

    if (buffer.size() > std::numeric_limits<std::uint32_t>::max())
    {
        errorMessage = "source file is larger than the stage 10 32-bit source-offset limit";
        return std::nullopt;
    }

    return buffer;
}

FileId SourceManager::addBuffer(std::filesystem::path path, std::string buffer)
{
    const FileId id(static_cast<std::uint32_t>(files_.size() + 1));
    files_.emplace_back(id, std::move(path), std::move(buffer));
    return id;
}

const SourceFile* SourceManager::getFile(FileId id) const noexcept
{
    if (!id.isValid() || id.value() > files_.size())
    {
        return nullptr;
    }

    // Every position, path and text goes through here, so a recording sees each file a code unit
    // reads (optimization part 2, item 51). Toda posicion, ruta y texto pasa por aqui, asi que una
    // grabacion ve cada archivo que lee una unidad de codigo (parte 2, punto 51).
    SourceAccessRecording::noteAccess(id);
    return &files_[id.value() - 1];
}

SourcePosition SourceManager::getPosition(SourceLocation location) const noexcept
{
    const SourceFile* file = getFile(location.fileId());
    if (file == nullptr)
    {
        return {};
    }

    return file->positionForOffset(location.offset());
}

std::string_view SourceManager::getText(SourceRange range) const noexcept
{
    if (!range.isValid())
    {
        return {};
    }

    const SourceFile* file = getFile(range.begin().fileId());
    if (file == nullptr || range.end().offset() > file->size())
    {
        return {};
    }

    return file->buffer().substr(range.begin().offset(), range.end().offset() - range.begin().offset());
}

std::string_view SourceManager::getLineText(SourceLocation location) const noexcept
{
    const SourceFile* file = getFile(location.fileId());
    if (file == nullptr)
    {
        return {};
    }

    return file->lineText(getPosition(location).line);
}

std::string_view SourceManager::getPath(SourceLocation location) const noexcept
{
    const SourceFile* file = getFile(location.fileId());
    if (file == nullptr)
    {
        return {};
    }

    return file->displayPath();
}
} // namespace nativesharp::source
