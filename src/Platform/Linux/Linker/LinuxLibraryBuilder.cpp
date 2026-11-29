#include "nativesharp/Platform/Linux/Linker/LinuxLibraryBuilder.h"

#include "Internal/ElfArchiveWriter.h"

#include "nativesharp/Platform/Linux/LLVM/ElfObjectVerifier.h"
#include "nativesharp/Platform/Linux/Linker/ElfArchiveVerifier.h"

#include <system_error>

namespace nativesharp::linker
{
bool LinuxLibraryBuilder::buildStaticObjects(
    std::span<const std::filesystem::path> programObjects,
    const std::filesystem::path& outputPath,
    std::string& error)
{
    archiveInfo_ = {};
    error.clear();
    if (programObjects.empty())
    {
        error = "static library has no program objects";
        return false;
    }
    for (const std::filesystem::path& object : programObjects)
    {
        llvm_backend::ElfObjectVerifier objectVerifier;
        if (!objectVerifier.verify(object))
        {
            error = "program code unit '" + object.string() + "' is not a linux-x64 object: " +
                objectVerifier.error();
            return false;
        }
    }
    if (!ElfArchiveWriter::write(programObjects, outputPath, error))
    {
        return false;
    }
    ElfArchiveVerifier archiveVerifier;
    if (!archiveVerifier.verify(outputPath))
    {
        error = "static library verification failed: " + archiveVerifier.error();
        std::error_code removeError;
        std::filesystem::remove(outputPath, removeError);
        return false;
    }
    archiveInfo_ = archiveVerifier.info();
    return true;
}

const ElfArchiveInfo& LinuxLibraryBuilder::archiveInfo() const noexcept
{
    return archiveInfo_;
}
}
