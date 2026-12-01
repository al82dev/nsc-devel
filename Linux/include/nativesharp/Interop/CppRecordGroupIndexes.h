#pragma once

#include "nativesharp/Interop/CppSemanticRecord.h"

#include <cstddef>
#include <optional>
#include <string>
#include <unordered_map>

namespace nativesharp::interop
{
// The record groups of each project by identity key, built once for a run of projections over the same groups
// (CppRecordGroups must not change while the indexes are in use). A project whose groups repeat an identity has no
// index.
class CppRecordGroupIndexes final
{
public:
    explicit CppRecordGroupIndexes(const CppRecordGroups& groups) noexcept;

    const std::unordered_map<std::string, const CppRecordGroup*>* forProject(std::size_t projectOrdinal);

private:
    const CppRecordGroups& groups_;
    std::unordered_map<std::size_t, std::optional<std::unordered_map<std::string, const CppRecordGroup*>>> indexes_;
};
}
