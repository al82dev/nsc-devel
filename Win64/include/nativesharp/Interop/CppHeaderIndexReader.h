#pragma once

#include "nativesharp/Basic/Sha256.h"
#include "nativesharp/Interop/CppHeaderIndexFormat.h"
#include "nativesharp/Interop/CppHeaderIndexWriter.h"
#include "nativesharp/Interop/CppInteropSession.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace nativesharp::interop
{
class CppPathTokens;
struct CppHeaderIndexValidation
{
    std::optional<basic::Sha256Digest> expectedCompilerBuildHash;
    std::optional<basic::Sha256Digest> expectedClangVersionHash;
    std::optional<basic::Sha256Digest> expectedConfigHash;
};

struct CppHeaderNameHit
{
    CppIndexNameKind kind = CppIndexNameKind::Empty;
    std::uint32_t targetIndex = kCppHeaderIndexInvalidIndex;
    std::uint32_t flags = 0;
};

struct CppHeaderRecordSummaryView
{
    std::string_view name;
    std::string_view qualifiedName;
    std::optional<std::string_view> clangUsr;
    CppRecordKind kind = CppRecordKind::Struct;
    CppAccess access = CppAccess::None;
    bool complete = false;
    bool isCxx = true;
    std::optional<std::uint64_t> sizeBits;
    std::optional<std::uint64_t> alignmentBits;
    std::optional<std::uint32_t> odrHash;
    std::uint32_t fieldCount = 0;
    std::uint32_t methodCount = 0;
    std::uint32_t flags = 0;
};

struct CppHeaderRecordDetail
{
    CppRecordDeclaration record;
    CppHeaderIndexRecordExtra extra;
};

struct CppHeaderIndexSessionMetadata
{
    std::optional<std::size_t> topLevelDeclarationCount;
    std::optional<bool> microsoftVolatileSemantics;
    std::optional<basic::Sha256Digest> preprocessingFingerprint;
    bool hasVariableTemplates = false;
    std::vector<CppSessionDiagnostic> diagnostics;
    std::vector<std::string> memberTemplateNames;
    std::vector<std::string> recordsWithMemberTemplates;
    std::vector<std::pair<std::string, std::string>> identifierMacroExpansions;
    std::vector<std::pair<std::string, std::string>> macroProvenances;
    std::vector<std::pair<std::string, std::string>> functionTemplateProvenances;
    // AB0 T227: (name, root) of the prefixes the writer made source paths symbolic against (format 3).
    std::vector<std::pair<std::string, std::string>> sourcePathRoots;
};

class CppHeaderIndexReader
{
public:
    CppHeaderIndexReader() noexcept = default;
    ~CppHeaderIndexReader() noexcept;

    CppHeaderIndexReader(const CppHeaderIndexReader&) = delete;
    CppHeaderIndexReader& operator=(const CppHeaderIndexReader&) = delete;

    CppHeaderIndexReader(CppHeaderIndexReader&& other) noexcept;
    CppHeaderIndexReader& operator=(CppHeaderIndexReader&& other) noexcept;

    bool open(const std::filesystem::path& path,
              const CppHeaderIndexValidation& validation,
              std::string& error);

    bool openFromBytes(std::vector<std::uint8_t> bytes,
                       const CppHeaderIndexValidation& validation,
                       std::string& error);

    void close() noexcept;
    bool isOpen() const noexcept { return data_ != nullptr && size_ >= sizeof(CppHeaderIndexHeader); }

    const CppHeaderIndexHeader* header() const noexcept;
    bool hasTemplatesOrInlineCode() const noexcept;

    // Verifies every entry in DependencyTable: fast stat (size + mtime) first; SHA-256 fallback only if mtime differs.
    // AB0 I3 (T151): a symbolic dependency (`<name>/rest`, T150) is resolved against `tokens`, the reading
    //     machine's table; without a table, or with a name the table does not have, the entry is not fresh.
    bool verifyDependenciesFresh(std::string& reason, const CppPathTokens* tokens = nullptr) const;

    // The dependencies as stored: symbolic paths stay symbolic, which keeps dependencyTableDigest the same on
    // every machine. With `tokens` (AB0 I3, T151) they are resolved to this machine's paths where possible.
    std::vector<CppSourceFileContent> readDependencies(const CppPathTokens* tokens = nullptr) const;
    // AB0 S3 (T055): SHA-256 over the dependency table (path, size and SHA-256 of every dependency, in order).
    // It changes whenever a header the index was built from changes, which the cache key does not; the
    // .nscppinc identity and the .pch file name carry it.
    basic::Sha256Digest dependencyTableDigest() const;
    std::vector<std::filesystem::path> readSourceFiles() const;

    // O(1) open-addressing lookup in NameHashIndex (returns all matching entries for `name`).
    std::vector<CppHeaderNameHit> lookupName(std::string_view name) const;

    // O(1) open-addressing lookup in EnumeratorHashIndex (returns (enumIndex, enumeratorIndex) pairs).
    std::vector<std::pair<std::uint32_t, std::uint32_t>> lookupEnumerator(std::string_view name) const;

    // Record summary & lazy per-record detail access.
    std::size_t recordCount() const noexcept;
    std::optional<CppHeaderRecordSummaryView> readRecordSummary(std::size_t index) const;
    bool readRecordDetail(std::size_t index, CppHeaderRecordDetail& out) const;
    // Resolves a unique record by qualifiedName, unqualified name, or Clang USR.
    std::optional<std::size_t> findUniqueRecordIndex(std::string_view nameOrUsr) const;

    // Lazy O(1) function lookup by unqualified, qualified, or alternate qualified name.
    std::vector<CppFunctionDeclaration> lookupFunctionsByName(std::string_view name) const;
    std::size_t functionCount() const noexcept;
    bool readFunctionDetail(std::size_t index, CppFunctionDeclaration& out) const;

    // Full snapshot readers for IndexedCppSession.
    std::vector<CppNamespaceDeclaration> readAllNamespaces() const;
    std::vector<CppTypeAliasDeclaration> readAllTypeAliases() const;
    std::vector<CppEnumDeclaration> readAllEnums() const;
    std::vector<CppRecordDeclaration> readAllRecords() const;
    std::vector<CppFunctionDeclaration> readAllFreeFunctions() const;
    std::vector<CppGlobalDeclaration> readAllGlobals() const;
    std::vector<CppMacroName> readAllMacros() const;
    std::vector<CppTemplateName> readAllTemplates() const;
    bool readSessionMetadata(CppHeaderIndexSessionMetadata& out) const;

    // Safe zero-copy string pool access (returns std::nullopt on invalid/out-of-bounds offset).
    std::optional<std::string_view> stringAt(std::uint32_t offset) const noexcept;

    // AB0 T227: the reading machine's prefixes. A symbolic source path (`<name>/rest`, T226) is joined to the
    // root of `<name>` in this table first; without the name here, to the writer's root stored in the index.
    // Set before the reader is shared: the reads below are const and not synchronized with this call.
    void setPathTokens(const CppPathTokens& tokens);

    // AB0 T227: the source path at `offset` (a declaration's location or source provenance), symbolic ones
    // resolved as setPathTokens says; nullopt for an invalid offset or a `<name>` neither table has.
    std::optional<std::filesystem::path> sourcePathAt(std::uint32_t offset) const;

private:
    bool validateImage(const CppHeaderIndexValidation& validation, std::string& error);
    // AB0 T227: reads the writer's prefix roots from the session metadata into writerPathRoots_.
    void loadWriterPathRoots();
    const std::uint8_t* sectionBytes(CppHeaderIndexSection section, std::size_t& outSize) const noexcept;

    void* fileHandle_ = nullptr;
    void* mappingHandle_ = nullptr;
    const std::uint8_t* mappedView_ = nullptr;
    std::vector<std::uint8_t> fallbackBuffer_;
    const std::uint8_t* data_ = nullptr;
    std::size_t size_ = 0;

    // Cached validated section pointers for O(1) access without repeated header decoding.
    const char* stringPool_ = nullptr;
    std::size_t stringPoolSize_ = 0;

    // AB0 T227: (name, root in generic spelling) of the reading machine and of the writer.
    std::vector<std::pair<std::string, std::string>> localPathRoots_;
    std::vector<std::pair<std::string, std::string>> writerPathRoots_;
};
}
