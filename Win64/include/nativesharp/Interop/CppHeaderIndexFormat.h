#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <type_traits>

namespace nativesharp::interop
{
inline constexpr char kCppHeaderIndexMagic[8] = {'N', 'S', 'C', 'P', 'P', 'I', 'D', 'X'};
// AB0 I3 (T150): 2, the dependency table stores symbolic paths (CppPathTokens).
// AB0 T228: 3, the declarations' source locations and source provenance paths are symbolic too (T226), and the
//     session metadata ends with the writer's prefix roots, which resolve them when the reader has no table (T227).
// L-095 / N-3: 4, includes record nested type aliases and virtual-base static fields.
// L11: 5, includes `isExplicit` on C++ constructors for implicit converting constructor resolution.
inline constexpr std::uint32_t kCppHeaderIndexVersion = 7;
inline constexpr std::size_t kCppHeaderIndexSectionCount = 11;
inline constexpr std::uint32_t kCppHeaderIndexInvalidString = 0xFFFFFFFFU;
inline constexpr std::uint32_t kCppHeaderIndexInvalidIndex = 0xFFFFFFFFU;

enum class CppHeaderIndexSection : std::uint32_t
{
    StringPool = 0,
    DependencyTable = 1,
    NameHashIndex = 2,
    NamespaceTable = 3,
    TypeAliasTable = 4,
    EnumTable = 5,
    RecordSummaryTable = 6,
    RecordDetailBlob = 7,
    FunctionTable = 8,
    GlobalAndMacroTable = 9,
    TemplateSummaryTable = 10
};

// Header flags
inline constexpr std::uint32_t kCppIndexHeaderFlagHasPreprocessingFingerprint = 1U << 0;
inline constexpr std::uint32_t kCppIndexHeaderFlagHasMsVolatileSemantics = 1U << 1;
inline constexpr std::uint32_t kCppIndexHeaderFlagMsVolatileSemanticsValue = 1U << 2;
inline constexpr std::uint32_t kCppIndexHeaderFlagHasVariableTemplates = 1U << 3;
inline constexpr std::uint32_t kCppIndexHeaderFlagHasTemplatesOrInline = 1U << 4;
inline constexpr std::uint32_t kCppIndexHeaderFlagIsCxx = 1U << 5;
inline constexpr std::uint32_t kCppIndexHeaderFlagHasTopLevelDeclCount = 1U << 6;

// Dependency flags
inline constexpr std::uint32_t kCppIndexDepFlagHasMtime = 1U << 0;
inline constexpr std::uint32_t kCppIndexDepFlagVirtualBuffer = 1U << 1;

// NameHashIndex target kinds
enum class CppIndexNameKind : std::uint32_t
{
    Empty = 0,
    Record = 1,
    Enum = 2,
    TypeAlias = 3,
    Namespace = 4,
    Function = 5,
    Global = 6,
    Macro = 7,
    Template = 8,
    Enumerator = 9
};

// NameHashIndex flags
inline constexpr std::uint32_t kCppIndexNameFlagQualified = 1U << 0;
inline constexpr std::uint32_t kCppIndexNameFlagDotted = 1U << 1;
inline constexpr std::uint32_t kCppIndexNameFlagUnqualified = 1U << 2;
inline constexpr std::uint32_t kCppIndexNameFlagTypeName = 1U << 3;

// NamespaceEntry flags
inline constexpr std::uint32_t kCppIndexNsFlagInline = 1U << 0;
inline constexpr std::uint32_t kCppIndexNsFlagAnonymous = 1U << 1;
inline constexpr std::uint32_t kCppIndexNsFlagInsideAnonymous = 1U << 2;
inline constexpr std::uint32_t kCppIndexNsFlagHasLocation = 1U << 3;

// TypeAliasEntry flags
inline constexpr std::uint32_t kCppIndexAliasFlagInsideAnonymousNs = 1U << 0;
inline constexpr std::uint32_t kCppIndexAliasFlagHasLocation = 1U << 1;
inline constexpr std::uint32_t kCppIndexAliasFlagHasAbiPlan = 1U << 2;

// EnumSummaryEntry flags
inline constexpr std::uint32_t kCppIndexEnumFlagComplete = 1U << 0;
inline constexpr std::uint32_t kCppIndexEnumFlagScoped = 1U << 1;
inline constexpr std::uint32_t kCppIndexEnumFlagIsCxx = 1U << 2;
inline constexpr std::uint32_t kCppIndexEnumFlagHasSizeBits = 1U << 3;
inline constexpr std::uint32_t kCppIndexEnumFlagHasAlignBits = 1U << 4;
inline constexpr std::uint32_t kCppIndexEnumFlagHasUnderlyingType = 1U << 5;

// RecordSummaryEntry flags
inline constexpr std::uint32_t kCppIndexRecFlagComplete = 1U << 0;
inline constexpr std::uint32_t kCppIndexRecFlagIsCxx = 1U << 1;
inline constexpr std::uint32_t kCppIndexRecFlagAnonymousContext = 1U << 2;
inline constexpr std::uint32_t kCppIndexRecFlagSpecializationContext = 1U << 3;
inline constexpr std::uint32_t kCppIndexRecFlagHasSizeBits = 1U << 4;
inline constexpr std::uint32_t kCppIndexRecFlagHasAlignBits = 1U << 5;
inline constexpr std::uint32_t kCppIndexRecFlagHasOdrHash = 1U << 6;
inline constexpr std::uint32_t kCppIndexRecFlagHasVirtualBases = 1U << 7;
inline constexpr std::uint32_t kCppIndexRecFlagHasCtorTemplates = 1U << 8;
inline constexpr std::uint32_t kCppIndexRecFlagIsAnonymousCInternal = 1U << 9;
inline constexpr std::uint32_t kCppIndexRecFlagHasValueOps = 1U << 10;
inline constexpr std::uint32_t kCppIndexRecFlagHasImplicitLifetime = 1U << 11;
inline constexpr std::uint32_t kCppIndexRecFlagHasMemberTemplates = 1U << 12;

// FunctionSummaryEntry flags
inline constexpr std::uint32_t kCppIndexFnFlagVariadic = 1U << 0;
inline constexpr std::uint32_t kCppIndexFnFlagExternalLinkage = 1U << 1;
inline constexpr std::uint32_t kCppIndexFnFlagNonThrowing = 1U << 2;
inline constexpr std::uint32_t kCppIndexFnFlagDllImport = 1U << 3;
inline constexpr std::uint32_t kCppIndexFnFlagCStaticInline = 1U << 4;
inline constexpr std::uint32_t kCppIndexFnFlagCppInternalDef = 1U << 5;
inline constexpr std::uint32_t kCppIndexFnFlagTemplateSpec = 1U << 6;
inline constexpr std::uint32_t kCppIndexFnFlagDeleted = 1U << 7;
inline constexpr std::uint32_t kCppIndexFnFlagHasAbiPlan = 1U << 8;

// GlobalEntry flags
inline constexpr std::uint32_t kCppIndexGlobalFlagExternalLinkage = 1U << 0;
inline constexpr std::uint32_t kCppIndexGlobalFlagThreadLocal = 1U << 1;
inline constexpr std::uint32_t kCppIndexGlobalFlagCppTlsOnDemand = 1U << 2;
inline constexpr std::uint32_t kCppIndexGlobalFlagDllImport = 1U << 3;
inline constexpr std::uint32_t kCppIndexGlobalFlagMacro = 1U << 4;
inline constexpr std::uint32_t kCppIndexGlobalFlagHasConstantValue = 1U << 5;

// TemplateSummaryEntry flags
inline constexpr std::uint32_t kCppIndexTemplateFlagFunction = 1U << 0;

struct alignas(8) CppHeaderIndexSectionDescriptor
{
    std::uint64_t offset = 0;
    std::uint64_t size = 0;
    std::uint64_t count = 0;
};

struct alignas(8) CppHeaderIndexHeader
{
    char magic[8] = {};
    std::uint32_t version = 0;
    std::uint32_t flags = 0;
    std::uint8_t compilerBuildHash[32] = {};
    std::uint8_t clangVersionHash[32] = {};
    std::uint8_t configHash[32] = {};
    std::uint8_t preprocessingFingerprint[32] = {};
    std::uint64_t totalFileSize = 0;
    std::uint64_t topLevelDeclarationCount = 0;
    CppHeaderIndexSectionDescriptor sections[kCppHeaderIndexSectionCount] = {};
};

struct alignas(8) CppHeaderDependencyEntry
{
    std::uint64_t fileSize = 0;
    std::int64_t mtimeUtc100ns = 0;
    std::uint32_t pathStrOffset = kCppHeaderIndexInvalidString;
    std::uint32_t flags = 0;
    std::uint8_t sha256[32] = {};
    std::uint64_t reserved = 0;
};

struct alignas(8) CppHeaderNameHashBucket
{
    std::uint64_t nameHash = 0;
    std::uint32_t nameStrOffset = kCppHeaderIndexInvalidString;
    std::uint32_t targetKind = 0;
    std::uint32_t targetIndex = kCppHeaderIndexInvalidIndex;
    std::uint32_t flags = 0;
};

struct alignas(8) CppHeaderNamespaceEntry
{
    std::uint32_t qualifiedNameStrOffset = kCppHeaderIndexInvalidString;
    std::uint32_t clangUsrStrOffset = kCppHeaderIndexInvalidString;
    std::uint32_t locationFileStrOffset = kCppHeaderIndexInvalidString;
    std::uint32_t locationLine = 0;
    std::uint32_t locationColumn = 0;
    std::uint32_t flags = 0;
    std::uint64_t reserved = 0;
};

struct alignas(8) CppHeaderTypeAliasSectionHeader
{
    std::uint64_t entriesOffset = 0;
    std::uint64_t entryCount = 0;
    std::uint64_t detailBlobOffset = 0;
    std::uint64_t detailBlobSize = 0;
};

struct alignas(8) CppHeaderTypeAliasEntry
{
    std::uint32_t nameStrOffset = kCppHeaderIndexInvalidString;
    std::uint32_t qualifiedNameStrOffset = kCppHeaderIndexInvalidString;
    std::uint32_t dottedNameStrOffset = kCppHeaderIndexInvalidString;
    std::uint32_t clangUsrStrOffset = kCppHeaderIndexInvalidString;
    std::uint32_t locationFileStrOffset = kCppHeaderIndexInvalidString;
    std::uint32_t locationLine = 0;
    std::uint32_t locationColumn = 0;
    std::uint32_t flags = 0;
    std::uint64_t detailOffset = 0;
    std::uint64_t detailSize = 0;
};

struct alignas(8) CppHeaderEnumSectionHeader
{
    std::uint64_t summaryTableOffset = 0;
    std::uint64_t summaryCount = 0;
    std::uint64_t enumeratorBucketOffset = 0;
    std::uint64_t enumeratorBucketCount = 0;
    std::uint64_t detailBlobOffset = 0;
    std::uint64_t detailBlobSize = 0;
};

struct alignas(8) CppHeaderEnumSummaryEntry
{
    std::uint32_t nameStrOffset = kCppHeaderIndexInvalidString;
    std::uint32_t qualifiedNameStrOffset = kCppHeaderIndexInvalidString;
    std::uint32_t clangUsrStrOffset = kCppHeaderIndexInvalidString;
    std::uint32_t enumeratorCount = 0;
    std::uint32_t flags = 0;
    std::uint32_t access = 0;
    std::uint64_t sizeBits = 0;
    std::uint64_t alignmentBits = 0;
    std::uint64_t detailOffset = 0;
    std::uint64_t detailSize = 0;
};

struct alignas(8) CppHeaderEnumeratorHashBucket
{
    std::uint64_t nameHash = 0;
    std::uint32_t nameStrOffset = kCppHeaderIndexInvalidString;
    std::uint32_t enumIndex = kCppHeaderIndexInvalidIndex;
    std::uint32_t enumeratorIndex = 0;
    std::uint32_t flags = 0;
};

struct alignas(8) CppHeaderRecordSummaryEntry
{
    std::uint32_t nameStrOffset = kCppHeaderIndexInvalidString;
    std::uint32_t qualifiedNameStrOffset = kCppHeaderIndexInvalidString;
    std::uint32_t clangUsrStrOffset = kCppHeaderIndexInvalidString;
    std::uint32_t odrHash = 0;
    std::uint32_t flags = 0;
    std::uint32_t kindAndAccess = 0;
    std::uint64_t sizeBits = 0;
    std::uint64_t alignmentBits = 0;
    std::uint64_t detailOffset = 0;
    std::uint64_t detailSize = 0;
    std::uint32_t fieldCount = 0;
    std::uint32_t methodCount = 0;
};

struct alignas(8) CppHeaderFunctionSectionHeader
{
    std::uint64_t bucketOffset = 0;
    std::uint64_t bucketCount = 0;
    std::uint64_t overloadListOffset = 0;
    std::uint64_t overloadListCount = 0;
    std::uint64_t summaryOffset = 0;
    std::uint64_t summaryCount = 0;
    std::uint64_t detailBlobOffset = 0;
    std::uint64_t detailBlobSize = 0;
};

struct alignas(8) CppHeaderFunctionHashBucket
{
    std::uint64_t nameHash = 0;
    std::uint32_t nameStrOffset = kCppHeaderIndexInvalidString;
    std::uint32_t groupStart = kCppHeaderIndexInvalidIndex;
    std::uint32_t groupCount = 0;
    std::uint32_t flags = 0;
};

struct alignas(8) CppHeaderFunctionSummaryEntry
{
    std::uint32_t nameStrOffset = kCppHeaderIndexInvalidString;
    std::uint32_t qualifiedNameStrOffset = kCppHeaderIndexInvalidString;
    std::uint32_t externalSymbolStrOffset = kCppHeaderIndexInvalidString;
    std::uint32_t clangUsrStrOffset = kCppHeaderIndexInvalidString;
    std::uint32_t flags = 0;
    std::uint32_t parameterCount = 0;
    std::uint64_t detailOffset = 0;
    std::uint64_t detailSize = 0;
};

struct alignas(8) CppHeaderGlobalSectionHeader
{
    std::uint64_t globalEntriesOffset = 0;
    std::uint64_t globalCount = 0;
    std::uint64_t globalDetailBlobOffset = 0;
    std::uint64_t globalDetailBlobSize = 0;
    std::uint64_t macroBlobOffset = 0;
    std::uint64_t macroBlobSize = 0;
    std::uint64_t metadataBlobOffset = 0;
    std::uint64_t metadataBlobSize = 0;
};

struct alignas(8) CppHeaderGlobalEntry
{
    std::uint32_t nameStrOffset = kCppHeaderIndexInvalidString;
    std::uint32_t qualifiedNameStrOffset = kCppHeaderIndexInvalidString;
    std::uint32_t externalSymbolStrOffset = kCppHeaderIndexInvalidString;
    std::uint32_t clangUsrStrOffset = kCppHeaderIndexInvalidString;
    std::uint32_t flags = 0;
    std::uint32_t reserved = 0;
    std::uint64_t detailOffset = 0;
    std::uint64_t detailSize = 0;
    std::uint64_t reserved2 = 0;
};

struct alignas(8) CppHeaderTemplateSummaryEntry
{
    std::uint32_t qualifiedNameStrOffset = kCppHeaderIndexInvalidString;
    std::uint32_t flags = 0;
    std::uint64_t reserved = 0;
};

static_assert(sizeof(CppHeaderIndexSectionDescriptor) == 24 && alignof(CppHeaderIndexSectionDescriptor) == 8);
static_assert(sizeof(CppHeaderIndexHeader) == 424 && alignof(CppHeaderIndexHeader) == 8);
static_assert(sizeof(CppHeaderDependencyEntry) == 64 && alignof(CppHeaderDependencyEntry) == 8);
static_assert(sizeof(CppHeaderNameHashBucket) == 24 && alignof(CppHeaderNameHashBucket) == 8);
static_assert(sizeof(CppHeaderNamespaceEntry) == 32 && alignof(CppHeaderNamespaceEntry) == 8);
static_assert(sizeof(CppHeaderTypeAliasSectionHeader) == 32 && alignof(CppHeaderTypeAliasSectionHeader) == 8);
static_assert(sizeof(CppHeaderTypeAliasEntry) == 48 && alignof(CppHeaderTypeAliasEntry) == 8);
static_assert(sizeof(CppHeaderEnumSectionHeader) == 48 && alignof(CppHeaderEnumSectionHeader) == 8);
static_assert(sizeof(CppHeaderEnumSummaryEntry) == 56 && alignof(CppHeaderEnumSummaryEntry) == 8);
static_assert(sizeof(CppHeaderEnumeratorHashBucket) == 24 && alignof(CppHeaderEnumeratorHashBucket) == 8);
static_assert(sizeof(CppHeaderRecordSummaryEntry) == 64 && alignof(CppHeaderRecordSummaryEntry) == 8);
static_assert(sizeof(CppHeaderFunctionSectionHeader) == 64 && alignof(CppHeaderFunctionSectionHeader) == 8);
static_assert(sizeof(CppHeaderFunctionHashBucket) == 24 && alignof(CppHeaderFunctionHashBucket) == 8);
static_assert(sizeof(CppHeaderFunctionSummaryEntry) == 40 && alignof(CppHeaderFunctionSummaryEntry) == 8);
static_assert(sizeof(CppHeaderGlobalSectionHeader) == 64 && alignof(CppHeaderGlobalSectionHeader) == 8);
static_assert(sizeof(CppHeaderGlobalEntry) == 48 && alignof(CppHeaderGlobalEntry) == 8);
static_assert(sizeof(CppHeaderTemplateSummaryEntry) == 16 && alignof(CppHeaderTemplateSummaryEntry) == 8);

static_assert(std::is_trivially_copyable_v<CppHeaderIndexHeader> && std::is_standard_layout_v<CppHeaderIndexHeader>);
static_assert(std::is_trivially_copyable_v<CppHeaderDependencyEntry> &&
              std::is_standard_layout_v<CppHeaderDependencyEntry>);
static_assert(std::is_trivially_copyable_v<CppHeaderNameHashBucket> &&
              std::is_standard_layout_v<CppHeaderNameHashBucket>);
static_assert(std::is_trivially_copyable_v<CppHeaderNamespaceEntry> &&
              std::is_standard_layout_v<CppHeaderNamespaceEntry>);
static_assert(std::is_trivially_copyable_v<CppHeaderTypeAliasEntry> &&
              std::is_standard_layout_v<CppHeaderTypeAliasEntry>);
static_assert(std::is_trivially_copyable_v<CppHeaderEnumSummaryEntry> &&
              std::is_standard_layout_v<CppHeaderEnumSummaryEntry>);
static_assert(std::is_trivially_copyable_v<CppHeaderEnumeratorHashBucket> &&
              std::is_standard_layout_v<CppHeaderEnumeratorHashBucket>);
static_assert(std::is_trivially_copyable_v<CppHeaderRecordSummaryEntry> &&
              std::is_standard_layout_v<CppHeaderRecordSummaryEntry>);
static_assert(std::is_trivially_copyable_v<CppHeaderFunctionHashBucket> &&
              std::is_standard_layout_v<CppHeaderFunctionHashBucket>);
static_assert(std::is_trivially_copyable_v<CppHeaderFunctionSummaryEntry> &&
              std::is_standard_layout_v<CppHeaderFunctionSummaryEntry>);
static_assert(std::is_trivially_copyable_v<CppHeaderGlobalEntry> && std::is_standard_layout_v<CppHeaderGlobalEntry>);
static_assert(std::is_trivially_copyable_v<CppHeaderTemplateSummaryEntry> &&
              std::is_standard_layout_v<CppHeaderTemplateSummaryEntry>);

inline constexpr std::uint64_t cppHeaderIndexFnv1a64(std::string_view text) noexcept
{
    std::uint64_t hash = 14695981039346656037ULL;
    for (const unsigned char ch : text)
    {
        hash ^= static_cast<std::uint64_t>(ch);
        hash *= 1099511628211ULL;
    }
    return hash == 0 ? 1ULL : hash;
}

inline constexpr std::uint64_t cppHeaderIndexAlign8(std::uint64_t value) noexcept
{
    return (value + 7ULL) & ~7ULL;
}
} // namespace nativesharp::interop
