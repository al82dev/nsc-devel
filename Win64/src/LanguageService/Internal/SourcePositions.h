#pragma once

#include "nativesharp/LanguageService/ProtocolTypes.h"

#include <unordered_map>

namespace nativesharp::language_service
{
// Scoped to one immutable source manager. Short lines need no extra storage.
class SourcePositions final
{
public:
    explicit SourcePositions(const source::SourceManager& sources) : sources_(sources)
    {
    }

    const source::SourceFile* file(FileId id) const
    {
        return sources_.getFile(id);
    }

    std::optional<TextPosition> position(const source::SourceFile& file, std::uint32_t offset);

private:
    struct Checkpoint
    {
        std::uint32_t offset;
        std::uint32_t character;
    };

    const source::SourceManager& sources_;
    std::unordered_map<std::uint64_t, std::vector<Checkpoint>> checkpoints_;
};

std::optional<LanguageDiagnostic> makeLanguageDiagnostic(const diagnostics::Diagnostic& diagnostic,
                                                         SourcePositions& positions);
} // namespace nativesharp::language_service
