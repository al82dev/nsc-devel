#include "ElfArchiveWriter.h"

#include "llvm/Object/Archive.h"
#include "llvm/Object/ArchiveWriter.h"
#include "llvm/Support/Error.h"

#include <utility>
#include <vector>

namespace nativesharp::linker
{
bool ElfArchiveWriter::write(
    std::span<const std::filesystem::path> members,
    const std::filesystem::path& outputPath,
    std::string& error)
{
    error.clear();
    // The archive keeps the file name of each member, not the temporary directory it was written to, so the
    // archive does not depend on where the objects were generated. The names outlive the writer call.
    std::vector<std::string> memberNames;
    memberNames.reserve(members.size());
    std::vector<llvm::NewArchiveMember> newMembers;
    newMembers.reserve(members.size());
    for (const std::filesystem::path& member : members)
    {
        const std::string memberPath = member.string();
        memberNames.push_back(member.filename().string());
        llvm::Expected<llvm::NewArchiveMember> loaded = llvm::NewArchiveMember::getFile(memberPath, true);
        if (!loaded)
        {
            error = "cannot read archive member '" + memberPath + "': " + llvm::toString(loaded.takeError());
            return false;
        }
        loaded->MemberName = memberNames.back();
        newMembers.push_back(std::move(*loaded));
    }
    const std::string archivePath = outputPath.string();
    llvm::Error written = llvm::writeArchive(
        archivePath,
        newMembers,
        llvm::SymtabWritingMode::NormalSymtab,
        llvm::object::Archive::K_GNU,
        true,
        false);
    if (written)
    {
        error = "cannot write archive '" + archivePath + "': " + llvm::toString(std::move(written));
        return false;
    }
    return true;
}
}
