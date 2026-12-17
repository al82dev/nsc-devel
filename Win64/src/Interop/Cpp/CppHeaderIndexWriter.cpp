#include "nativesharp/Interop/CppHeaderIndexWriter.h"
#include "nativesharp/Interop/CppHeaderCacheKey.h"
#include "nativesharp/Basic/Sha256.h"
#include "nativesharp/Basic/TransparentStringHash.h"
#include "CppPathTokens.h"

#include <algorithm>
#include <atomic>
#include <bit>
#include <cstring>
#include <fstream>
#include <unordered_map>
#include <unordered_set>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <process.h>
#else
#include <unistd.h>
#endif

namespace nativesharp::interop
{
namespace
{
std::atomic<std::uint64_t> gTempFileOrdinal{0};

std::uint64_t currentProcessId() noexcept
{
#ifdef _WIN32
    return static_cast<std::uint64_t>(_getpid());
#else
    return static_cast<std::uint64_t>(getpid());
#endif
}

std::string pathToUtf8Generic(const std::filesystem::path& path)
{
    if (path.empty())
    {
        return {};
    }
    const auto encoded = path.generic_u8string();
    return std::string(reinterpret_cast<const char*>(encoded.data()), encoded.size());
}

std::string toDottedCppName(std::string_view qualifiedName)
{
    std::string dotted;
    dotted.reserve(qualifiedName.size());
    for (std::size_t i = 0; i < qualifiedName.size(); ++i)
    {
        if (qualifiedName[i] == ':' && i + 1 < qualifiedName.size() && qualifiedName[i + 1] == ':')
        {
            if (!dotted.empty() && dotted.back() != '.')
            {
                dotted.push_back('.');
            }
            ++i;
            continue;
        }
        dotted.push_back(qualifiedName[i]);
    }
    return dotted;
}

bool queryFileMtimeUtc100ns(const std::filesystem::path& path, std::int64_t& mtimeOut) noexcept
{
    mtimeOut = 0;
#ifdef _WIN32
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data))
    {
        return false;
    }
    const std::uint64_t ticks = (static_cast<std::uint64_t>(data.ftLastWriteTime.dwHighDateTime) << 32) |
                                static_cast<std::uint64_t>(data.ftLastWriteTime.dwLowDateTime);
    mtimeOut = static_cast<std::int64_t>(ticks);
    return true;
#else
    std::error_code ec;
    const auto ftime = std::filesystem::last_write_time(path, ec);
    if (ec)
    {
        return false;
    }
    mtimeOut = static_cast<std::int64_t>(ftime.time_since_epoch().count());
    return true;
#endif
}

std::size_t nextHashTableCapacity(std::size_t entryCount) noexcept
{
    if (entryCount == 0)
    {
        return 0;
    }
    std::size_t target = entryCount * 2;
    if (target < 16)
    {
        target = 16;
    }
    std::size_t cap = 16;
    while (cap < target)
    {
        cap <<= 1;
    }
    return cap;
}

class StringPoolBuilder
{
public:
    StringPoolBuilder()
    {
        // Offset 0 is always the empty string "".
        data_.push_back('\0');
        offsets_.emplace(std::string{}, 0U);
    }

    std::uint32_t intern(std::string_view text)
    {
        if (text.empty())
        {
            return 0U;
        }
        if (const auto it = offsets_.find(text); it != offsets_.end())
        {
            return it->second;
        }
        const auto offset = static_cast<std::uint32_t>(data_.size());
        data_.insert(data_.end(), text.begin(), text.end());
        data_.push_back('\0');
        offsets_.emplace(std::string(text), offset);
        return offset;
    }

    std::uint32_t internOptional(const std::optional<std::string>& text)
    {
        return text ? intern(*text) : kCppHeaderIndexInvalidString;
    }

    std::uint32_t internPath(const std::filesystem::path& path)
    {
        return intern(pathToUtf8Generic(path));
    }

    // AB0 T226: the prefixes source locations and provenance paths are written against (CppPathTokens), and
    // their roots as the reader will join them back (generic spelling, as internPath writes a path).
    void setSourcePathTokens(const CppPathTokens* tokens)
    {
        sourceTokens_ = tokens;
        sourceRoots_.clear();
        if (tokens == nullptr)
        {
            return;
        }
        for (const auto& [name, root] : tokens->roots())
        {
            sourceRoots_.emplace_back(name, pathToUtf8Generic(root));
        }
    }

    const std::vector<std::pair<std::string, std::string>>& sourceRoots() const noexcept
    {
        return sourceRoots_;
    }

    // AB0 T226: a declaration's source path, `<name>/rest` when it is under a prefix and joining the rest to the
    // writer's root gives back exactly the path internPath would write; otherwise that path, as before. Read
    // through the writer's roots (CppHeaderIndexReader::sourcePathAt), every path comes back unchanged.
    std::uint32_t internSourcePath(const std::filesystem::path& path)
    {
        std::string generic = pathToUtf8Generic(path);
        if (sourceTokens_ == nullptr || generic.empty())
        {
            return intern(generic);
        }
        const std::string symbolic = sourceTokens_->toSymbolic(path, true);
        const std::size_t close = symbolic.find('>');
        if (symbolic.empty() || symbolic.front() != '<' || close == std::string::npos)
        {
            return intern(generic);
        }
        const std::string_view name = std::string_view(symbolic).substr(1, close - 1);
        std::string_view rest = std::string_view(symbolic).substr(close + 1);
        if (!rest.empty() && rest.front() == '/')
        {
            rest.remove_prefix(1);
        }
        for (const auto& [rootName, root] : sourceRoots_)
        {
            if (rootName != name)
            {
                continue;
            }
            std::string joined = root;
            if (!rest.empty())
            {
                if (joined.empty() || joined.back() != '/')
                {
                    joined.push_back('/');
                }
                joined.append(rest);
            }
            return intern(joined == generic ? std::string_view(symbolic) : std::string_view(generic));
        }
        return intern(generic);
    }

    const std::vector<char>& bytes() const noexcept
    {
        return data_;
    }

private:
    const CppPathTokens* sourceTokens_ = nullptr;
    std::vector<std::pair<std::string, std::string>> sourceRoots_;
    std::vector<char> data_;
    std::unordered_map<std::string, std::uint32_t, basic::TransparentStringHash, std::equal_to<>> offsets_;
};

class BlobWriter
{
public:
    explicit BlobWriter(StringPoolBuilder& strings) : strings_(strings)
    {
    }

    std::vector<std::uint8_t>& buffer() noexcept
    {
        return buf_;
    }

    const std::vector<std::uint8_t>& buffer() const noexcept
    {
        return buf_;
    }

    std::uint64_t size() const noexcept
    {
        return buf_.size();
    }

    void align8()
    {
        while ((buf_.size() & 7U) != 0U)
        {
            buf_.push_back(0);
        }
    }

    void writeU8(std::uint8_t v)
    {
        buf_.push_back(v);
    }

    void writeU16(std::uint16_t v)
    {
        buf_.push_back(static_cast<std::uint8_t>(v & 0xFFU));
        buf_.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFFU));
    }

    void writeU32(std::uint32_t v)
    {
        for (unsigned i = 0; i < 4; ++i)
        {
            buf_.push_back(static_cast<std::uint8_t>((v >> (i * 8)) & 0xFFU));
        }
    }

    void writeU64(std::uint64_t v)
    {
        for (unsigned i = 0; i < 8; ++i)
        {
            buf_.push_back(static_cast<std::uint8_t>((v >> (i * 8)) & 0xFFU));
        }
    }

    void writeRaw(const void* data, std::size_t size)
    {
        if (size == 0)
        {
            return;
        }
        const auto* ptr = static_cast<const std::uint8_t*>(data);
        buf_.insert(buf_.end(), ptr, ptr + size);
    }

    void writeStr(std::string_view text)
    {
        writeU32(strings_.intern(text));
    }

    void writeOptStr(const std::optional<std::string>& text)
    {
        writeU32(strings_.internOptional(text));
    }

    void writeStrVec(const std::vector<std::string>& items)
    {
        writeU32(static_cast<std::uint32_t>(items.size()));
        for (const auto& item : items)
        {
            writeStr(item);
        }
    }

    void writeOptSourcePoint(const std::optional<CppSourcePoint>& point)
    {
        if (!point)
        {
            writeU8(0);
            return;
        }
        writeU8(1);
        // AB0 T226: symbolic under a prefix.
        writeU32(strings_.internSourcePath(point->file));
        writeU32(point->line);
        writeU32(point->column);
    }

    void writeRecordTypeIdentity(const CppRecordTypeIdentity& id)
    {
        writeStr(id.name);
        writeStrVec(id.namespaceSegments);
        writeStrVec(id.containingRecords);
        const std::uint8_t flags = (id.anonymousContext ? 1U : 0U) | (id.specializationContext ? 2U : 0U);
        writeU8(flags);
        writeOptStr(id.clangUsr);
    }

    void writeEnumTypeIdentity(const CppEnumTypeIdentity& id)
    {
        writeStr(id.name);
        writeStr(id.qualifiedName);
        writeU8(id.anonymousContext ? 1U : 0U);
        writeOptStr(id.clangUsr);
        writeStrVec(id.containingRecords);
    }

    void writeFunctionType(const CppFunctionType& fn)
    {
        writeCppType(fn.returnType);
        writeU32(static_cast<std::uint32_t>(fn.parameterTypes.size()));
        for (const auto& p : fn.parameterTypes)
        {
            writeCppType(p);
        }
        writeStr(fn.callingConvention);
        const std::uint8_t flags = (fn.hasPrototype ? 1U : 0U) | (fn.variadic ? 2U : 0U);
        writeU8(flags);
    }

    void writeCppType(const CppType& type)
    {
        writeU8(static_cast<std::uint8_t>(type.kind));
        std::uint16_t flags = 0;
        if (type.isConst)
        {
            flags |= (1U << 0);
        }
        if (type.isVolatile)
        {
            flags |= (1U << 1);
        }
        if (type.isRestrict)
        {
            flags |= (1U << 2);
        }
        if (type.isIncompleteArray)
        {
            flags |= (1U << 3);
        }
        if (type.ieeeBinary64)
        {
            flags |= (1U << 4);
        }
        if (type.memberPointer)
        {
            flags |= (1U << 5);
        }
        if (type.wideCharacter)
        {
            flags |= (1U << 6);
        }
        if (type.sizeBits)
        {
            flags |= (1U << 7);
        }
        if (type.alignmentBits)
        {
            flags |= (1U << 8);
        }
        if (type.arrayCount)
        {
            flags |= (1U << 9);
        }
        if (type.recordIdentity)
        {
            flags |= (1U << 10);
        }
        if (type.enumIdentity)
        {
            flags |= (1U << 11);
        }
        if (type.enumUnderlying)
        {
            flags |= (1U << 12);
        }
        if (type.element)
        {
            flags |= (1U << 13);
        }
        if (type.function)
        {
            flags |= (1U << 14);
        }
        if (type.bitIntWidth)
        {
            flags |= (1U << 15);
        }
        writeU16(flags);
        const std::uint8_t extraFlags = type.transparentUnionMembers ? 1U : 0U;
        writeU8(extraFlags);
        writeStr(type.spelling);
        writeStr(type.canonicalSpelling);
        writeStr(type.unqualifiedCanonicalSpelling);
        if (type.sizeBits)
        {
            writeU64(*type.sizeBits);
        }
        if (type.alignmentBits)
        {
            writeU64(*type.alignmentBits);
        }
        if (type.arrayCount)
        {
            writeU64(*type.arrayCount);
        }
        if (type.bitIntWidth)
        {
            writeU32(*type.bitIntWidth);
        }
        if (type.recordIdentity)
        {
            writeRecordTypeIdentity(*type.recordIdentity);
        }
        if (type.enumIdentity)
        {
            writeEnumTypeIdentity(*type.enumIdentity);
        }
        if (type.enumUnderlying)
        {
            writeCppType(*type.enumUnderlying);
        }
        if (type.element)
        {
            writeCppType(*type.element);
        }
        if (type.function)
        {
            writeFunctionType(*type.function);
        }
        if (type.transparentUnionMembers)
        {
            writeU32(static_cast<std::uint32_t>(type.transparentUnionMembers->size()));
            for (const auto& member : *type.transparentUnionMembers)
            {
                writeCppType(member);
            }
        }
    }

    void writeAbiType(const abi_plan::Type& type)
    {
        writeU8(static_cast<std::uint8_t>(type.kind));
        writeU8(type.packed ? 1U : 0U);
        writeU64(type.widthOrCount);
        writeU32(static_cast<std::uint32_t>(type.elements.size()));
        for (const auto& el : type.elements)
        {
            writeAbiType(el);
        }
    }

    void writeAbiLogicalValue(const abi_plan::LogicalValue& lv)
    {
        writeU8(static_cast<std::uint8_t>(lv.passing));
        std::uint8_t flags = 0;
        if (lv.coercion)
        {
            flags |= (1U << 0);
        }
        if (lv.flatten)
        {
            flags |= (1U << 1);
        }
        if (lv.byValue)
        {
            flags |= (1U << 2);
        }
        if (lv.signExtend)
        {
            flags |= (1U << 3);
        }
        if (lv.zeroExtend)
        {
            flags |= (1U << 4);
        }
        writeU8(flags);
        writeU64(lv.offset);
        writeU64(lv.alignment);
        writeU64(lv.firstPhysical);
        writeU64(lv.physicalCount);
        if (lv.coercion)
        {
            writeAbiType(*lv.coercion);
        }
        writeU32(static_cast<std::uint32_t>(lv.expandedOffsets.size()));
        for (const auto off : lv.expandedOffsets)
        {
            writeU64(off);
        }
    }

    void writeAbiPhysicalParameter(const abi_plan::PhysicalParameter& pp)
    {
        writeAbiType(pp.type);
        std::uint8_t flags = 0;
        if (pp.pointee)
        {
            flags |= (1U << 0);
        }
        if (pp.structureReturn)
        {
            flags |= (1U << 1);
        }
        if (pp.byValue)
        {
            flags |= (1U << 2);
        }
        if (pp.signExtend)
        {
            flags |= (1U << 3);
        }
        if (pp.zeroExtend)
        {
            flags |= (1U << 4);
        }
        if (pp.inRegister)
        {
            flags |= (1U << 5);
        }
        if (pp.noAlias)
        {
            flags |= (1U << 6);
        }
        writeU8(flags);
        writeU64(pp.alignment);
        if (pp.pointee)
        {
            writeAbiType(*pp.pointee);
        }
    }

    void writeAbiPlan(const abi_plan::Plan& plan)
    {
        writeStr(plan.symbol);
        writeStr(plan.targetTriple);
        writeStr(plan.dataLayout);
        writeU32(static_cast<std::uint32_t>(plan.callingConvention));
        const std::uint8_t flags =
            (plan.variadic ? 1U : 0U) | (plan.returnSignExtend ? 2U : 0U) | (plan.returnZeroExtend ? 4U : 0U);
        writeU8(flags);
        writeAbiType(plan.physicalReturn);
        writeAbiLogicalValue(plan.logicalReturn);
        writeU32(static_cast<std::uint32_t>(plan.logicalParameters.size()));
        for (const auto& lp : plan.logicalParameters)
        {
            writeAbiLogicalValue(lp);
        }
        writeU32(static_cast<std::uint32_t>(plan.physicalParameters.size()));
        for (const auto& pp : plan.physicalParameters)
        {
            writeAbiPhysicalParameter(pp);
        }
        writeU32(static_cast<std::uint32_t>(plan.objectSizeAfter.size()));
        if (!plan.objectSizeAfter.empty())
        {
            writeRaw(plan.objectSizeAfter.data(), plan.objectSizeAfter.size());
        }
    }

    void writeFunctionParameter(const CppFunctionParameter& p)
    {
        writeStr(p.name);
        writeStr(p.typeSpelling);
        writeStr(p.canonicalTypeSpelling);
        writeCppType(p.type);
        std::uint8_t flags = 0;
        if (p.hasDefaultArgument)
        {
            flags |= (1U << 0);
        }
        if (p.cMacroReference)
        {
            flags |= (1U << 1);
        }
        if (p.nonNull)
        {
            flags |= (1U << 2);
        }
        if (p.objectSizeMode)
        {
            flags |= (1U << 3);
        }
        if (p.objectSizeDynamic)
        {
            flags |= (1U << 4);
        }
        if (p.cppByValueRecord)
        {
            flags |= (1U << 5);
        }
        writeU8(flags);
        if (p.objectSizeMode)
        {
            writeU8(*p.objectSizeMode);
        }
        writeU8(static_cast<std::uint8_t>(p.defaultArgumentKind));
        writeU64(p.defaultArgumentBits);
    }

    void writeRecordField(const CppRecordField& f)
    {
        writeStr(f.name);
        writeCppType(f.type);
        writeU8(static_cast<std::uint8_t>(f.access));
        std::uint8_t flags = 0;
        if (f.offsetBits)
        {
            flags |= (1U << 0);
        }
        if (f.bitWidth)
        {
            flags |= (1U << 1);
        }
        if (f.isAnonymousCarrier)
        {
            flags |= (1U << 2);
        }
        writeU8(flags);
        if (f.offsetBits)
        {
            writeU64(*f.offsetBits);
        }
        if (f.bitWidth)
        {
            writeU32(static_cast<std::uint32_t>(*f.bitWidth));
        }
        writeOptStr(f.clangUsr);
    }

    void writeMethodDeclaration(const CppMethodDeclaration& m)
    {
        writeU8(static_cast<std::uint8_t>(m.kind));
        writeU8(static_cast<std::uint8_t>(m.refQualifier));
        writeU8(static_cast<std::uint8_t>(m.access));
        std::uint16_t flags = 0;
        if (m.isStatic)
        {
            flags |= (1U << 0);
        }
        if (m.isConst)
        {
            flags |= (1U << 1);
        }
        if (m.isVolatile)
        {
            flags |= (1U << 2);
        }
        if (m.isNonThrowing)
        {
            flags |= (1U << 3);
        }
        if (m.dllImport)
        {
            flags |= (1U << 4);
        }
        if (m.isVirtual)
        {
            flags |= (1U << 5);
        }
        if (m.isPureVirtual)
        {
            flags |= (1U << 6);
        }
        if (m.isDeleted)
        {
            flags |= (1U << 7);
        }
        if (m.isTrivial)
        {
            flags |= (1U << 8);
        }
        if (m.inherited)
        {
            flags |= (1U << 9);
        }
        if (m.variadic)
        {
            flags |= (1U << 10);
        }
        if (m.viableForSiblings)
        {
            flags |= (1U << 11);
        }
        if (m.isExplicit)
        {
            flags |= (1U << 12);
        }
        writeU16(flags);
        writeStr(m.name);
        writeStr(m.qualifiedName);
        writeStr(m.canonicalFunctionType);
        writeStr(m.callingConvention);
        writeCppType(m.returnType);
        writeU32(static_cast<std::uint32_t>(m.parameters.size()));
        for (const auto& p : m.parameters)
        {
            writeFunctionParameter(p);
        }
        if (m.viableForSiblings)
        {
            writeStrVec(*m.viableForSiblings);
        }
        writeOptStr(m.dispatchSymbol);
        writeOptStr(m.externalSymbol);
        writeOptStr(m.clangUsr);
    }

    void writeSpecialMemberSelection(const CppSpecialMemberSelection& s)
    {
        writeU8(static_cast<std::uint8_t>(s.status));
        std::uint8_t flags = 0;
        if (s.access)
        {
            flags |= (1U << 0);
        }
        if (s.isDeleted)
        {
            flags |= (1U << 1);
        }
        if (s.isDeleted && *s.isDeleted)
        {
            flags |= (1U << 2);
        }
        if (s.isTrivial)
        {
            flags |= (1U << 3);
        }
        if (s.isTrivial && *s.isTrivial)
        {
            flags |= (1U << 4);
        }
        writeU8(flags);
        if (s.access)
        {
            writeU8(static_cast<std::uint8_t>(*s.access));
        }
    }

    void writeDiagnostic(const CppSessionDiagnostic& d)
    {
        writeU8(static_cast<std::uint8_t>(d.severity));
        writeStr(d.message);
        if (d.originalId)
        {
            writeU8(1);
            writeU32(static_cast<std::uint32_t>(*d.originalId));
        }
        else
        {
            writeU8(0);
        }
        writeOptSourcePoint(d.location);
        writeU32(static_cast<std::uint32_t>(d.notes.size()));
        for (const auto& note : d.notes)
        {
            writeDiagnostic(note);
        }
    }

private:
    StringPoolBuilder& strings_;
    std::vector<std::uint8_t> buf_;
};

struct PendingNameEntry
{
    std::string name;
    CppIndexNameKind kind = CppIndexNameKind::Empty;
    std::uint32_t targetIndex = 0;
    std::uint32_t flags = 0;
};

void addNameEntries(std::vector<PendingNameEntry>& out, std::string_view name, std::string_view qualifiedName,
                    CppIndexNameKind kind, std::uint32_t targetIndex, bool isTypeName)
{
    const std::uint32_t typeFlag = isTypeName ? kCppIndexNameFlagTypeName : 0U;
    if (!qualifiedName.empty())
    {
        out.push_back(
            PendingNameEntry{std::string(qualifiedName), kind, targetIndex, kCppIndexNameFlagQualified | typeFlag});
        const auto dotted = toDottedCppName(qualifiedName);
        if (!dotted.empty() && dotted != qualifiedName)
        {
            out.push_back(PendingNameEntry{dotted, kind, targetIndex, kCppIndexNameFlagDotted | typeFlag});
        }
    }
    if (!name.empty() && name != qualifiedName)
    {
        out.push_back(PendingNameEntry{std::string(name), kind, targetIndex, kCppIndexNameFlagUnqualified | typeFlag});
    }
}

bool atomicWriteFile(const std::filesystem::path& targetPath, const std::vector<std::uint8_t>& bytes,
                     std::string& error)
{
    std::error_code ec;
    if (targetPath.has_parent_path())
    {
        std::filesystem::create_directories(targetPath.parent_path(), ec);
        if (ec)
        {
            error = "failed to create header index cache directory: " + ec.message();
            return false;
        }
    }

    const auto ordinal = gTempFileOrdinal.fetch_add(1, std::memory_order_relaxed);
    auto tempPath = targetPath;
    tempPath += ".tmp." + std::to_string(currentProcessId()) + "." + std::to_string(ordinal);

    {
        std::ofstream stream(tempPath, std::ios::binary | std::ios::trunc);
        if (!stream)
        {
            error = "failed to open temporary header index file for writing";
            return false;
        }
        if (!bytes.empty())
        {
            stream.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        }
        stream.flush();
        if (!stream.good())
        {
            error = "failed to write temporary header index file";
            stream.close();
            std::filesystem::remove(tempPath, ec);
            return false;
        }
    }

#ifdef _WIN32
    if (!MoveFileExW(tempPath.c_str(), targetPath.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
    {
        const DWORD lastErr = GetLastError();
        std::filesystem::remove(tempPath, ec);
        error = "failed to publish header index file (Win32 error " + std::to_string(lastErr) + ")";
        return false;
    }
#else
    std::filesystem::rename(tempPath, targetPath, ec);
    if (ec)
    {
        std::filesystem::remove(tempPath, ec);
        error = "failed to publish header index file: " + ec.message();
        return false;
    }
#endif
    return true;
}
} // namespace

bool CppHeaderIndexWriter::serialize(const CppHeaderIndexInput& input, std::vector<std::uint8_t>& outBytes,
                                     std::string& error)
{
    outBytes.clear();
    error.clear();

    StringPoolBuilder strings;
    // AB0 T226: source locations and provenance paths are written against the session's prefixes.
    const CppPathTokens sourceTokens = CppPathTokens::fromSessionOptions(input.options);
    strings.setSourcePathTokens(&sourceTokens);
    std::vector<PendingNameEntry> nameEntries;

    // --- Section 1: DependencyTable ---
    struct SortedDep
    {
        std::string normalizedPath;
        CppSourceFileContent content;
        std::int64_t mtimeUtc100ns = 0;
        std::uint32_t flags = 0;
    };

    std::vector<SortedDep> sortedDeps;
    sortedDeps.reserve(input.dependencies.size());
    std::string virtualBufferNormPath;
    if (const auto* bufInput = std::get_if<CppBufferInput>(&input.options.input))
    {
        virtualBufferNormPath = normalizePathForCppCacheKey(bufInput->virtualPath);
    }

    for (const auto& dep : input.dependencies)
    {
        SortedDep item;
        item.normalizedPath = normalizePathForCppCacheKey(dep.path);
        item.content = dep;
        if (!virtualBufferNormPath.empty() && item.normalizedPath == virtualBufferNormPath)
        {
            item.flags |= kCppIndexDepFlagVirtualBuffer;
        }
        else if (queryFileMtimeUtc100ns(dep.path, item.mtimeUtc100ns))
        {
            item.flags |= kCppIndexDepFlagHasMtime;
            // AB0 T184: the session's buffer of a file can be larger than the file (the initialize snippet
            // reparses the main file with text appended, ClangSession), and verifyDependenciesFresh compares
            // against the disk, so such an entry was stale on every build (T161: glew.h, stb_truetype.h,
            // stb_image_write.h, "dependency size changed"). As .cppdeps does (T041), the disk contents are
            // recorded when the size differs; the appended text is a function of the session options, which the
            // key already holds.
            std::error_code sizeEc;
            const auto diskSize = std::filesystem::file_size(dep.path, sizeEc);
            if (!sizeEc && diskSize != dep.size)
            {
                basic::Sha256Digest diskDigest{};
                std::uintmax_t hashedSize = 0;
                std::string hashError;
                if (basic::sha256File(dep.path, diskDigest, hashedSize, hashError))
                {
                    item.content.size = hashedSize;
                    item.content.digest = diskDigest;
                }
            }
        }
        sortedDeps.push_back(std::move(item));
    }
    std::sort(sortedDeps.begin(), sortedDeps.end(),
              [](const SortedDep& a, const SortedDep& b)
              {
                  return a.normalizedPath < b.normalizedPath;
              });

    std::vector<CppHeaderDependencyEntry> depEntries;
    depEntries.reserve(sortedDeps.size());
    // AB0 I3 (T150): each dependency under a prefix of the session (<vc>, <winsdk>, <clang>) is stored as
    // `<name>/rest`, with its spelling; CppHeaderIndexReader resolves it against the reading machine's table
    // (T151). A dependency under no prefix is stored as the absolute path, as before. The virtual buffer is
    // never resolved (kCppIndexDepFlagVirtualBuffer).
    const CppPathTokens dependencyTokens = CppPathTokens::fromSessionOptions(input.options);
    for (const auto& dep : sortedDeps)
    {
        CppHeaderDependencyEntry entry{};
        entry.fileSize = static_cast<std::uint64_t>(dep.content.size);
        entry.mtimeUtc100ns = dep.mtimeUtc100ns;
        entry.pathStrOffset = (dep.flags & kCppIndexDepFlagVirtualBuffer) != 0
                                  ? strings.internPath(dep.content.path)
                                  : strings.intern(dependencyTokens.toSymbolic(dep.content.path, true));
        entry.flags = dep.flags;
        std::memcpy(entry.sha256, dep.content.digest.data(), 32);
        depEntries.push_back(entry);
    }

    // --- Section 3: NamespaceTable ---
    std::vector<CppHeaderNamespaceEntry> nsEntries;
    nsEntries.reserve(input.namespaces.size());
    for (std::uint32_t i = 0; i < input.namespaces.size(); ++i)
    {
        const auto& ns = input.namespaces[i];
        CppHeaderNamespaceEntry entry{};
        entry.qualifiedNameStrOffset = strings.intern(ns.qualifiedName);
        entry.clangUsrStrOffset = strings.internOptional(ns.clangUsr);
        if (ns.location)
        {
            entry.locationFileStrOffset = strings.internSourcePath(ns.location->file);
            entry.locationLine = ns.location->line;
            entry.locationColumn = ns.location->column;
            entry.flags |= kCppIndexNsFlagHasLocation;
        }
        if (ns.isInline)
        {
            entry.flags |= kCppIndexNsFlagInline;
        }
        if (ns.isAnonymous)
        {
            entry.flags |= kCppIndexNsFlagAnonymous;
        }
        if (ns.insideAnonymous)
        {
            entry.flags |= kCppIndexNsFlagInsideAnonymous;
        }
        nsEntries.push_back(entry);

        if (!ns.isAnonymous && !ns.qualifiedName.empty())
        {
            addNameEntries(nameEntries, {}, ns.qualifiedName, CppIndexNameKind::Namespace, i, false);
        }
    }

    // --- Section 4: TypeAliasTable ---
    BlobWriter aliasDetailBlob(strings);
    std::vector<CppHeaderTypeAliasEntry> aliasEntries;
    aliasEntries.reserve(input.typeAliases.size());
    for (std::uint32_t i = 0; i < input.typeAliases.size(); ++i)
    {
        const auto& alias = input.typeAliases[i];
        CppHeaderTypeAliasEntry entry{};
        entry.nameStrOffset = strings.intern(alias.name);
        entry.qualifiedNameStrOffset = strings.intern(alias.qualifiedName);
        const auto dotted = toDottedCppName(alias.qualifiedName.empty() ? alias.name : alias.qualifiedName);
        entry.dottedNameStrOffset = strings.intern(dotted);
        entry.clangUsrStrOffset = strings.internOptional(alias.clangUsr);
        if (alias.location)
        {
            entry.locationFileStrOffset = strings.internSourcePath(alias.location->file);
            entry.locationLine = alias.location->line;
            entry.locationColumn = alias.location->column;
            entry.flags |= kCppIndexAliasFlagHasLocation;
        }
        if (alias.insideAnonymousNamespace)
        {
            entry.flags |= kCppIndexAliasFlagInsideAnonymousNs;
        }
        if (alias.abiPlan)
        {
            entry.flags |= kCppIndexAliasFlagHasAbiPlan;
        }

        const std::uint64_t detailStart = aliasDetailBlob.size();
        aliasDetailBlob.writeCppType(alias.underlyingType);
        if (alias.abiPlan)
        {
            aliasDetailBlob.writeAbiPlan(*alias.abiPlan);
        }
        entry.detailOffset = detailStart;
        entry.detailSize = aliasDetailBlob.size() - detailStart;
        aliasEntries.push_back(entry);

        addNameEntries(nameEntries, alias.name, alias.qualifiedName, CppIndexNameKind::TypeAlias, i, true);
    }

    // --- Section 5: EnumTable + EnumeratorHashIndex ---
    BlobWriter enumDetailBlob(strings);
    std::vector<CppHeaderEnumSummaryEntry> enumEntries;
    enumEntries.reserve(input.enums.size());

    struct PendingEnumerator
    {
        std::string name;
        std::uint32_t enumIndex = 0;
        std::uint32_t enumeratorIndex = 0;
    };

    std::vector<PendingEnumerator> pendingEnumerators;

    for (std::uint32_t i = 0; i < input.enums.size(); ++i)
    {
        const auto& e = input.enums[i];
        CppHeaderEnumSummaryEntry entry{};
        entry.nameStrOffset = strings.intern(e.name);
        entry.qualifiedNameStrOffset = strings.intern(e.qualifiedName);
        entry.clangUsrStrOffset = strings.internOptional(e.clangUsr);
        entry.enumeratorCount = static_cast<std::uint32_t>(e.enumerators.size());
        entry.access = static_cast<std::uint32_t>(e.access);
        if (e.complete)
        {
            entry.flags |= kCppIndexEnumFlagComplete;
        }
        if (e.scoped)
        {
            entry.flags |= kCppIndexEnumFlagScoped;
        }
        if (e.isCxx)
        {
            entry.flags |= kCppIndexEnumFlagIsCxx;
        }
        if (e.sizeBits)
        {
            entry.flags |= kCppIndexEnumFlagHasSizeBits;
            entry.sizeBits = *e.sizeBits;
        }
        if (e.alignmentBits)
        {
            entry.flags |= kCppIndexEnumFlagHasAlignBits;
            entry.alignmentBits = *e.alignmentBits;
        }
        if (e.underlyingType)
        {
            entry.flags |= kCppIndexEnumFlagHasUnderlyingType;
        }

        const std::uint64_t detailStart = enumDetailBlob.size();
        enumDetailBlob.writeOptSourcePoint(e.location);
        if (e.underlyingType)
        {
            enumDetailBlob.writeCppType(*e.underlyingType);
        }
        enumDetailBlob.writeStrVec(e.containingRecords);
        if (e.sourceProvenance)
        {
            enumDetailBlob.writeU8(1);
            enumDetailBlob.writeU32(strings.internSourcePath(e.sourceProvenance->sourcePath));
            enumDetailBlob.writeStr(e.sourceProvenance->bufferSha256);
            enumDetailBlob.writeU32(e.sourceProvenance->byteOffset);
        }
        else
        {
            enumDetailBlob.writeU8(0);
        }
        enumDetailBlob.writeU32(static_cast<std::uint32_t>(e.enumerators.size()));
        for (std::uint32_t j = 0; j < e.enumerators.size(); ++j)
        {
            const auto& enumerator = e.enumerators[j];
            enumDetailBlob.writeStr(enumerator.name);
            enumDetailBlob.writeStr(enumerator.decimalValue);
            enumDetailBlob.writeU32(enumerator.valueBits);
            enumDetailBlob.writeU8(enumerator.valueIsUnsigned ? 1U : 0U);
            enumDetailBlob.writeOptSourcePoint(enumerator.location);
            enumDetailBlob.writeCppType(enumerator.valueType);
            enumDetailBlob.writeOptStr(enumerator.clangUsr);

            if (!enumerator.name.empty())
            {
                pendingEnumerators.push_back(PendingEnumerator{enumerator.name, i, j});
                addNameEntries(nameEntries, enumerator.name, {}, CppIndexNameKind::Enumerator, i, false);
            }
        }
        entry.detailOffset = detailStart;
        entry.detailSize = enumDetailBlob.size() - detailStart;
        enumEntries.push_back(entry);

        addNameEntries(nameEntries, e.name, e.qualifiedName, CppIndexNameKind::Enum, i, true);
    }

    std::sort(pendingEnumerators.begin(), pendingEnumerators.end(),
              [](const PendingEnumerator& a, const PendingEnumerator& b)
              {
                  if (a.name != b.name)
                  {
                      return a.name < b.name;
                  }
                  if (a.enumIndex != b.enumIndex)
                  {
                      return a.enumIndex < b.enumIndex;
                  }
                  return a.enumeratorIndex < b.enumeratorIndex;
              });
    std::vector<CppHeaderEnumeratorHashBucket> enumBuckets(nextHashTableCapacity(pendingEnumerators.size()));
    if (!enumBuckets.empty())
    {
        const std::size_t mask = enumBuckets.size() - 1;
        for (const auto& pe : pendingEnumerators)
        {
            const std::uint64_t hash = cppHeaderIndexFnv1a64(pe.name);
            std::size_t slot = static_cast<std::size_t>(hash) & mask;
            while (enumBuckets[slot].enumIndex != kCppHeaderIndexInvalidIndex)
            {
                slot = (slot + 1) & mask;
            }
            enumBuckets[slot].nameHash = hash;
            enumBuckets[slot].nameStrOffset = strings.intern(pe.name);
            enumBuckets[slot].enumIndex = pe.enumIndex;
            enumBuckets[slot].enumeratorIndex = pe.enumeratorIndex;
            enumBuckets[slot].flags = 0;
        }
    }

    // --- Section 6 & 7: RecordSummaryTable + RecordDetailBlob ---
    BlobWriter recordDetailBlob(strings);
    std::vector<CppHeaderRecordSummaryEntry> recordSummaries;
    recordSummaries.reserve(input.records.size());
    bool hasTemplatesOrInline = !input.templates.empty() || !input.memberTemplateNames.empty();

    for (std::uint32_t i = 0; i < input.records.size(); ++i)
    {
        const auto& r = input.records[i];
        const CppHeaderIndexRecordExtra* extra = (i < input.recordExtras.size()) ? &input.recordExtras[i] : nullptr;

        CppHeaderRecordSummaryEntry summary{};
        summary.nameStrOffset = strings.intern(r.name);
        summary.qualifiedNameStrOffset = strings.intern(r.qualifiedName);
        summary.clangUsrStrOffset = strings.internOptional(r.clangUsr);
        summary.kindAndAccess =
            (static_cast<std::uint32_t>(r.kind) & 0xFFFFU) | ((static_cast<std::uint32_t>(r.access) & 0xFFFFU) << 16);
        if (r.complete)
        {
            summary.flags |= kCppIndexRecFlagComplete;
        }
        if (r.isCxx)
        {
            summary.flags |= kCppIndexRecFlagIsCxx;
        }
        if (r.anonymousContext)
        {
            summary.flags |= kCppIndexRecFlagAnonymousContext;
        }
        if (r.specializationContext)
        {
            summary.flags |= kCppIndexRecFlagSpecializationContext;
        }
        if (r.sizeBits)
        {
            summary.flags |= kCppIndexRecFlagHasSizeBits;
            summary.sizeBits = *r.sizeBits;
        }
        if (r.alignmentBits)
        {
            summary.flags |= kCppIndexRecFlagHasAlignBits;
            summary.alignmentBits = *r.alignmentBits;
        }
        if (r.odrHash)
        {
            summary.flags |= kCppIndexRecFlagHasOdrHash;
            summary.odrHash = *r.odrHash;
        }
        if (r.hasVirtualBases)
        {
            summary.flags |= kCppIndexRecFlagHasVirtualBases;
        }
        if (r.hasConstructorTemplates)
        {
            summary.flags |= kCppIndexRecFlagHasCtorTemplates;
            hasTemplatesOrInline = true;
        }
        if (r.isAnonymousCInternal)
        {
            summary.flags |= kCppIndexRecFlagIsAnonymousCInternal;
        }
        if (extra && extra->valueOperations)
        {
            summary.flags |= kCppIndexRecFlagHasValueOps;
        }
        if (extra && extra->implicitLifetimeDeclarations)
        {
            summary.flags |= kCppIndexRecFlagHasImplicitLifetime;
        }
        if (extra && extra->hasMemberTemplates)
        {
            summary.flags |= kCppIndexRecFlagHasMemberTemplates;
            hasTemplatesOrInline = true;
        }
        summary.fieldCount = static_cast<std::uint32_t>(r.fields.size());
        summary.methodCount = static_cast<std::uint32_t>(r.methods.size());

        const std::uint64_t detailStart = recordDetailBlob.size();
        recordDetailBlob.writeStrVec(r.namespaceSegments);
        recordDetailBlob.writeStrVec(r.containingRecords);
        if (r.implicitLifetimeMembers)
        {
            recordDetailBlob.writeU8(1);
            const std::uint8_t mask = (r.implicitLifetimeMembers->defaultConstructor ? 1U : 0U) |
                                      (r.implicitLifetimeMembers->copyConstructor ? 2U : 0U) |
                                      (r.implicitLifetimeMembers->moveConstructor ? 4U : 0U) |
                                      (r.implicitLifetimeMembers->destructor ? 8U : 0U);
            recordDetailBlob.writeU8(mask);
        }
        else
        {
            recordDetailBlob.writeU8(0);
        }
        recordDetailBlob.writeOptSourcePoint(r.location);
        if (r.sourceProvenance)
        {
            recordDetailBlob.writeU8(1);
            recordDetailBlob.writeU32(strings.internSourcePath(r.sourceProvenance->sourcePath));
            recordDetailBlob.writeStr(r.sourceProvenance->bufferSha256);
            recordDetailBlob.writeU32(r.sourceProvenance->byteOffset);
        }
        else
        {
            recordDetailBlob.writeU8(0);
        }

        // Bases
        recordDetailBlob.writeU32(static_cast<std::uint32_t>(r.bases.size()));
        for (const auto& b : r.bases)
        {
            recordDetailBlob.writeCppType(b.type);
            recordDetailBlob.writeU8(static_cast<std::uint8_t>(b.access));
            const std::uint8_t bFlags = (b.isVirtual ? 1U : 0U) | (b.offsetBits ? 2U : 0U);
            recordDetailBlob.writeU8(bFlags);
            if (b.offsetBits)
            {
                recordDetailBlob.writeU64(*b.offsetBits);
            }
        }

        // Upcasts
        recordDetailBlob.writeU32(static_cast<std::uint32_t>(r.upcasts.size()));
        for (const auto& u : r.upcasts)
        {
            recordDetailBlob.writeStr(u.baseClangUsr);
            recordDetailBlob.writeU64(u.offsetBytes);
        }

        // Fields
        recordDetailBlob.writeU32(static_cast<std::uint32_t>(r.fields.size()));
        for (const auto& f : r.fields)
        {
            recordDetailBlob.writeRecordField(f);
        }

        // Static fields
        recordDetailBlob.writeU32(static_cast<std::uint32_t>(r.staticFields.size()));
        for (const auto& sf : r.staticFields)
        {
            recordDetailBlob.writeStr(sf.name);
            recordDetailBlob.writeCppType(sf.type);
            recordDetailBlob.writeU8(static_cast<std::uint8_t>(sf.access));
            const std::uint8_t sfFlags = (sf.threadLocal ? 1U : 0U) | (sf.cppTlsOnDemand ? 2U : 0U) |
                                         (sf.dllImport ? 4U : 0U) | (sf.constantValue ? 8U : 0U);
            recordDetailBlob.writeU8(sfFlags);
            recordDetailBlob.writeOptStr(sf.externalSymbol);
            recordDetailBlob.writeOptStr(sf.clangUsr);
            if (sf.constantValue)
            {
                recordDetailBlob.writeU8(static_cast<std::uint8_t>(sf.constantValue->kind));
                recordDetailBlob.writeU64(sf.constantValue->integerBits);
                std::uint64_t doubleBits = 0;
                std::memcpy(&doubleBits, &sf.constantValue->floating, sizeof(doubleBits));
                recordDetailBlob.writeU64(doubleBits);
                recordDetailBlob.writeU8(sf.constantValue->boolean ? 1U : 0U);
            }
        }

        // Methods
        recordDetailBlob.writeU32(static_cast<std::uint32_t>(r.methods.size()));
        for (const auto& m : r.methods)
        {
            if (r.isCxx && !m.isDeleted)
            {
                hasTemplatesOrInline = true;
            }
            recordDetailBlob.writeMethodDeclaration(m);
        }

        // Deduced constructors
        recordDetailBlob.writeU32(static_cast<std::uint32_t>(r.deducedConstructors.size()));
        for (const auto& dc : r.deducedConstructors)
        {
            recordDetailBlob.writeMethodDeclaration(dc);
        }

        // Anonymous C records
        recordDetailBlob.writeU32(static_cast<std::uint32_t>(r.anonymousCRecords.size()));
        for (const auto& anon : r.anonymousCRecords)
        {
            recordDetailBlob.writeU32(static_cast<std::uint32_t>(anon.carrierPath.size()));
            for (const auto idx : anon.carrierPath)
            {
                recordDetailBlob.writeU64(static_cast<std::uint64_t>(idx));
            }
            recordDetailBlob.writeU8(static_cast<std::uint8_t>(anon.kind));
            recordDetailBlob.writeU64(anon.sizeBits);
            recordDetailBlob.writeU64(anon.alignmentBits);
            recordDetailBlob.writeU32(static_cast<std::uint32_t>(anon.fields.size()));
            for (const auto& f : anon.fields)
            {
                recordDetailBlob.writeRecordField(f);
            }
            recordDetailBlob.writeStr(anon.memberName);
            recordDetailBlob.writeU32(static_cast<std::uint32_t>(anon.siblingMemberIndices.size()));
            for (const auto idx : anon.siblingMemberIndices)
            {
                recordDetailBlob.writeU64(static_cast<std::uint64_t>(idx));
            }
        }

        // ValueTraits
        if (r.valueTraits)
        {
            recordDetailBlob.writeU8(1);
            std::uint8_t vt = 0;
            if (r.valueTraits->triviallyCopyable)
            {
                vt |= (1U << 0);
            }
            if (r.valueTraits->standardLayout)
            {
                vt |= (1U << 1);
            }
            if (r.valueTraits->trivialDefaultConstructor)
            {
                vt |= (1U << 2);
            }
            if (r.valueTraits->trivialDestructor)
            {
                vt |= (1U << 3);
            }
            if (r.valueTraits->plainOldData)
            {
                vt |= (1U << 4);
            }
            if (r.valueTraits->hasNonLiteralOrVolatileFieldsOrBases)
            {
                vt |= (1U << 5);
            }
            if (r.valueTraits->hasVolatileFieldsOrBases)
            {
                vt |= (1U << 6);
            }
            recordDetailBlob.writeU8(vt);
        }
        else
        {
            recordDetailBlob.writeU8(0);
        }

        // indirectReturn
        if (!r.indirectReturn)
        {
            recordDetailBlob.writeU8(0);
        }
        else
        {
            recordDetailBlob.writeU8(*r.indirectReturn ? 2U : 1U);
        }

        // Cached Sema ValueOperations
        if (extra && extra->valueOperations)
        {
            recordDetailBlob.writeU8(1);
            const auto& vo = *extra->valueOperations;
            recordDetailBlob.writeSpecialMemberSelection(vo.copyFromConst);
            recordDetailBlob.writeSpecialMemberSelection(vo.copyFromMutable);
            recordDetailBlob.writeSpecialMemberSelection(vo.destructor);
            recordDetailBlob.writeSpecialMemberSelection(vo.defaultConstructor);
            recordDetailBlob.writeSpecialMemberSelection(vo.assignFromConst);
            recordDetailBlob.writeSpecialMemberSelection(vo.assignFromMutable);
            recordDetailBlob.writeOptStr(vo.clangUsr);
            recordDetailBlob.writeU8(vo.constructFromRvalue.has_value() ? 1U : 0U);
            if (vo.constructFromRvalue)
            {
                recordDetailBlob.writeSpecialMemberSelection(*vo.constructFromRvalue);
            }
        }
        else
        {
            recordDetailBlob.writeU8(0);
        }

        // Cached Sema ImplicitLifetimeDeclarations
        if (extra && extra->implicitLifetimeDeclarations)
        {
            recordDetailBlob.writeU8(1);
            const auto& list = *extra->implicitLifetimeDeclarations;
            recordDetailBlob.writeU32(static_cast<std::uint32_t>(list.size()));
            for (const auto& decl : list)
            {
                recordDetailBlob.writeU8(static_cast<std::uint8_t>(decl.kind));
                recordDetailBlob.writeU8(static_cast<std::uint8_t>(decl.access));
                recordDetailBlob.writeU8(static_cast<std::uint8_t>(decl.exceptionSpecification));
                const std::uint8_t dFlags =
                    (decl.isDeleted ? 1U : 0U) | (decl.isTrivial ? 2U : 0U) | (decl.dllImport ? 4U : 0U);
                recordDetailBlob.writeU8(dFlags);
                recordDetailBlob.writeStr(decl.canonicalFunctionType);
                recordDetailBlob.writeU32(static_cast<std::uint32_t>(decl.parameters.size()));
                for (const auto& p : decl.parameters)
                {
                    recordDetailBlob.writeFunctionParameter(p);
                }
                recordDetailBlob.writeOptStr(decl.abiSymbol);
            }
        }
        else
        {
            recordDetailBlob.writeU8(0);
        }

        // Cached replay syntax flags
        std::uint8_t replayFlags = 0;
        if (extra)
        {
            if (extra->cPlainReplaySyntax)
            {
                replayFlags |= (1U << 0);
                if (*extra->cPlainReplaySyntax)
                {
                    replayFlags |= (1U << 1);
                }
            }
            if (extra->cppPlainReplaySyntax)
            {
                replayFlags |= (1U << 2);
                if (*extra->cppPlainReplaySyntax)
                {
                    replayFlags |= (1U << 3);
                }
            }
            if (extra->cPackedReplaySyntax)
            {
                replayFlags |= (1U << 4);
                if (*extra->cPackedReplaySyntax)
                {
                    replayFlags |= (1U << 5);
                }
            }
        }
        recordDetailBlob.writeU8(replayFlags);

        summary.detailOffset = detailStart;
        summary.detailSize = recordDetailBlob.size() - detailStart;
        recordSummaries.push_back(summary);

        addNameEntries(nameEntries, r.name, r.qualifiedName, CppIndexNameKind::Record, i, true);
    }

    // --- Section 8: FunctionTable (FunctionHashIndex + FunctionSummaryEntry + FunctionDetailBlob) ---
    BlobWriter fnDetailBlob(strings);
    std::vector<CppHeaderFunctionSummaryEntry> fnSummaries;
    fnSummaries.reserve(input.freeFunctions.size());
    std::unordered_map<std::string, std::vector<std::uint32_t>> fnGroups;
    std::unordered_set<std::string> fnQualifiedKeys;

    for (std::uint32_t i = 0; i < input.freeFunctions.size(); ++i)
    {
        const auto& fn = input.freeFunctions[i];
        CppHeaderFunctionSummaryEntry summary{};
        summary.nameStrOffset = strings.intern(fn.name);
        summary.qualifiedNameStrOffset = strings.intern(fn.qualifiedName);
        summary.externalSymbolStrOffset = strings.internOptional(fn.externalSymbol);
        summary.clangUsrStrOffset = strings.internOptional(fn.clangUsr);
        summary.parameterCount = static_cast<std::uint32_t>(fn.parameters.size());
        if (fn.variadic)
        {
            summary.flags |= kCppIndexFnFlagVariadic;
        }
        if (fn.externalLinkage)
        {
            summary.flags |= kCppIndexFnFlagExternalLinkage;
        }
        if (fn.isNonThrowing)
        {
            summary.flags |= kCppIndexFnFlagNonThrowing;
        }
        if (fn.dllImport)
        {
            summary.flags |= kCppIndexFnFlagDllImport;
        }
        if (fn.isCStaticInlineDefinition)
        {
            summary.flags |= kCppIndexFnFlagCStaticInline;
            hasTemplatesOrInline = true;
        }
        if (fn.cppInternalDefinition)
        {
            summary.flags |= kCppIndexFnFlagCppInternalDef;
            hasTemplatesOrInline = true;
        }
        if (fn.templateSpecialization)
        {
            summary.flags |= kCppIndexFnFlagTemplateSpec;
        }
        if (fn.isDeleted)
        {
            summary.flags |= kCppIndexFnFlagDeleted;
        }
        if (fn.abiPlan)
        {
            summary.flags |= kCppIndexFnFlagHasAbiPlan;
        }

        const std::uint64_t detailStart = fnDetailBlob.size();
        fnDetailBlob.writeStr(fn.name);
        fnDetailBlob.writeStr(fn.qualifiedName);
        fnDetailBlob.writeStr(fn.canonicalFunctionType);
        fnDetailBlob.writeStr(fn.callingConvention);
        fnDetailBlob.writeU8(static_cast<std::uint8_t>(fn.languageLinkage));
        fnDetailBlob.writeStr(fn.returnTypeSpelling);
        fnDetailBlob.writeStr(fn.canonicalReturnTypeSpelling);
        fnDetailBlob.writeCppType(fn.returnType);
        fnDetailBlob.writeU32(static_cast<std::uint32_t>(fn.parameters.size()));
        for (const auto& p : fn.parameters)
        {
            fnDetailBlob.writeFunctionParameter(p);
        }

        std::uint32_t dFlags = 0;
        if (fn.variadic)
        {
            dFlags |= (1U << 0);
        }
        if (fn.externalLinkage)
        {
            dFlags |= (1U << 1);
        }
        if (fn.isNonThrowing)
        {
            dFlags |= (1U << 2);
        }
        if (fn.dllImport)
        {
            dFlags |= (1U << 3);
        }
        if (fn.returnsTwice)
        {
            dFlags |= (1U << 4);
        }
        if (fn.hasPrototype)
        {
            dFlags |= (1U << 5);
        }
        if (fn.isCStaticInlineDefinition)
        {
            dFlags |= (1U << 6);
        }
        if (fn.cppInternalDefinition)
        {
            dFlags |= (1U << 7);
        }
        if (fn.templateSpecialization)
        {
            dFlags |= (1U << 8);
        }
        if (fn.isDeleted)
        {
            dFlags |= (1U << 9);
        }
        if (fn.cppFactoryResult)
        {
            dFlags |= (1U << 10);
        }
        if (fn.cppMemberTemplate)
        {
            dFlags |= (1U << 11);
        }
        if (fn.cppByValueDirectDllImport)
        {
            dFlags |= (1U << 12);
        }
        if (fn.abiPlan)
        {
            dFlags |= (1U << 13);
        }
        if (fn.cppInaccessibleAssignment)
        {
            dFlags |= (1U << 14);
        }
        fnDetailBlob.writeU32(dFlags);

        fnDetailBlob.writeOptStr(fn.externalSymbol);
        fnDetailBlob.writeOptSourcePoint(fn.location);
        fnDetailBlob.writeStrVec(fn.alternateQualifiedNames);
        fnDetailBlob.writeOptStr(fn.clangUsr);
        fnDetailBlob.writeStr(fn.cMacroWrapper);
        fnDetailBlob.writeOptStr(fn.cppMemberTemplateOwnerUsr);
        fnDetailBlob.writeOptStr(fn.cppByValueDirectSymbol);
        if (fn.abiPlan)
        {
            fnDetailBlob.writeAbiPlan(*fn.abiPlan);
        }

        summary.detailOffset = detailStart;
        summary.detailSize = fnDetailBlob.size() - detailStart;
        fnSummaries.push_back(summary);

        auto registerFnKey = [&](const std::string& key, bool isQualified)
        {
            if (key.empty())
            {
                return;
            }
            auto& vec = fnGroups[key];
            if (vec.empty() || vec.back() != i)
            {
                vec.push_back(i);
            }
            if (isQualified)
            {
                fnQualifiedKeys.insert(key);
            }
        };
        registerFnKey(fn.name, false);
        registerFnKey(fn.qualifiedName, true);
        for (const auto& alt : fn.alternateQualifiedNames)
        {
            registerFnKey(alt, true);
        }

        addNameEntries(nameEntries, fn.name, fn.qualifiedName, CppIndexNameKind::Function, i, false);
    }

    std::vector<std::string> sortedFnKeys;
    sortedFnKeys.reserve(fnGroups.size());
    for (const auto& [k, _] : fnGroups)
    {
        sortedFnKeys.push_back(k);
    }
    std::sort(sortedFnKeys.begin(), sortedFnKeys.end());

    std::vector<std::uint32_t> overloadList;
    std::vector<CppHeaderFunctionHashBucket> fnBuckets(nextHashTableCapacity(sortedFnKeys.size()));
    if (!fnBuckets.empty())
    {
        const std::size_t mask = fnBuckets.size() - 1;
        for (const auto& key : sortedFnKeys)
        {
            auto& indices = fnGroups[key];
            std::sort(indices.begin(), indices.end());
            indices.erase(std::unique(indices.begin(), indices.end()), indices.end());
            const std::uint32_t groupStart = static_cast<std::uint32_t>(overloadList.size());
            overloadList.insert(overloadList.end(), indices.begin(), indices.end());

            const std::uint64_t hash = cppHeaderIndexFnv1a64(key);
            std::size_t slot = static_cast<std::size_t>(hash) & mask;
            while (fnBuckets[slot].groupStart != kCppHeaderIndexInvalidIndex)
            {
                slot = (slot + 1) & mask;
            }
            fnBuckets[slot].nameHash = hash;
            fnBuckets[slot].nameStrOffset = strings.intern(key);
            fnBuckets[slot].groupStart = groupStart;
            fnBuckets[slot].groupCount = static_cast<std::uint32_t>(indices.size());
            fnBuckets[slot].flags = fnQualifiedKeys.contains(key) ? 1U : 0U;
        }
    }

    // --- Section 9: GlobalAndMacroTable (+ session metadata) ---
    BlobWriter globalDetailBlob(strings);
    std::vector<CppHeaderGlobalEntry> globalEntries;
    globalEntries.reserve(input.globals.size());
    for (std::uint32_t i = 0; i < input.globals.size(); ++i)
    {
        const auto& g = input.globals[i];
        CppHeaderGlobalEntry entry{};
        entry.nameStrOffset = strings.intern(g.name);
        entry.qualifiedNameStrOffset = strings.intern(g.qualifiedName);
        entry.externalSymbolStrOffset = strings.internOptional(g.externalSymbol);
        entry.clangUsrStrOffset = strings.internOptional(g.clangUsr);
        if (g.externalLinkage)
        {
            entry.flags |= kCppIndexGlobalFlagExternalLinkage;
        }
        if (g.threadLocal)
        {
            entry.flags |= kCppIndexGlobalFlagThreadLocal;
        }
        if (g.cppTlsOnDemand)
        {
            entry.flags |= kCppIndexGlobalFlagCppTlsOnDemand;
        }
        if (g.dllImport)
        {
            entry.flags |= kCppIndexGlobalFlagDllImport;
        }
        if (g.macro)
        {
            entry.flags |= kCppIndexGlobalFlagMacro;
        }
        if (g.constantValue)
        {
            entry.flags |= kCppIndexGlobalFlagHasConstantValue;
        }

        const std::uint64_t detailStart = globalDetailBlob.size();
        globalDetailBlob.writeCppType(g.type);
        globalDetailBlob.writeOptSourcePoint(g.location);
        if (g.declarationAlignmentBits)
        {
            globalDetailBlob.writeU8(1);
            globalDetailBlob.writeU64(*g.declarationAlignmentBits);
        }
        else
        {
            globalDetailBlob.writeU8(0);
        }
        if (g.constantValue)
        {
            globalDetailBlob.writeU8(static_cast<std::uint8_t>(g.constantValue->kind));
            globalDetailBlob.writeU64(g.constantValue->integerBits);
            std::uint64_t doubleBits = 0;
            std::memcpy(&doubleBits, &g.constantValue->floating, sizeof(doubleBits));
            globalDetailBlob.writeU64(doubleBits);
            globalDetailBlob.writeU8(g.constantValue->boolean ? 1U : 0U);
        }
        globalDetailBlob.writeStr(g.cMacroStorage);
        globalDetailBlob.writeStr(g.cMacroAccessor);

        entry.detailOffset = detailStart;
        entry.detailSize = globalDetailBlob.size() - detailStart;
        globalEntries.push_back(entry);

        addNameEntries(nameEntries, g.name, g.qualifiedName, CppIndexNameKind::Global, i, false);
    }

    BlobWriter macroBlob(strings);
    macroBlob.writeU32(static_cast<std::uint32_t>(input.macros.size()));
    for (std::uint32_t i = 0; i < input.macros.size(); ++i)
    {
        const auto& m = input.macros[i];
        macroBlob.writeStr(m.name);
        const std::uint8_t mFlags = (m.functionLike ? 1U : 0U) | (m.constant ? 2U : 0U);
        macroBlob.writeU8(mFlags);
        macroBlob.writeU32(static_cast<std::uint32_t>(m.tokenParameters.size()));
        for (const auto p : m.tokenParameters)
        {
            macroBlob.writeU32(static_cast<std::uint32_t>(p));
        }
        macroBlob.writeU64(static_cast<std::uint64_t>(m.argumentListCount));
        macroBlob.writeStrVec(m.braceInitializerTypes);

        addNameEntries(nameEntries, m.name, {}, CppIndexNameKind::Macro, i, false);
    }

    BlobWriter metadataBlob(strings);
    // AB0 T227: the writer's prefix roots, first (format 3): the diagnostics after them
    // hold source points, which are read through them.
    metadataBlob.writeU32(static_cast<std::uint32_t>(strings.sourceRoots().size()));
    for (const auto& [name, root] : strings.sourceRoots())
    {
        metadataBlob.writeStr(name);
        metadataBlob.writeStr(root);
    }
    metadataBlob.writeU32(static_cast<std::uint32_t>(input.diagnostics.size()));
    for (const auto& d : input.diagnostics)
    {
        metadataBlob.writeDiagnostic(d);
    }
    metadataBlob.writeStrVec(input.memberTemplateNames);
    metadataBlob.writeStrVec(input.recordsWithMemberTemplates);
    metadataBlob.writeU32(static_cast<std::uint32_t>(input.identifierMacroExpansions.size()));
    for (const auto& [k, v] : input.identifierMacroExpansions)
    {
        metadataBlob.writeStr(k);
        metadataBlob.writeStr(v);
    }
    metadataBlob.writeU32(static_cast<std::uint32_t>(input.macroProvenances.size()));
    for (const auto& [k, v] : input.macroProvenances)
    {
        metadataBlob.writeStr(k);
        metadataBlob.writeStr(v);
    }
    metadataBlob.writeU32(static_cast<std::uint32_t>(input.functionTemplateProvenances.size()));
    for (const auto& [k, v] : input.functionTemplateProvenances)
    {
        metadataBlob.writeStr(k);
        metadataBlob.writeStr(v);
    }

    // --- Section 10: TemplateSummaryTable ---
    std::vector<CppHeaderTemplateSummaryEntry> templateEntries;
    templateEntries.reserve(input.templates.size());
    for (std::uint32_t i = 0; i < input.templates.size(); ++i)
    {
        const auto& t = input.templates[i];
        CppHeaderTemplateSummaryEntry entry{};
        entry.qualifiedNameStrOffset = strings.intern(t.qualifiedName);
        if (t.function)
        {
            entry.flags |= kCppIndexTemplateFlagFunction;
        }
        templateEntries.push_back(entry);

        addNameEntries(nameEntries, {}, t.qualifiedName, CppIndexNameKind::Template, i, !t.function);
    }

    // --- Section 2: NameHashIndex (built after all sections have registered names) ---
    std::sort(nameEntries.begin(), nameEntries.end(),
              [](const PendingNameEntry& a, const PendingNameEntry& b)
              {
                  if (a.name != b.name)
                  {
                      return a.name < b.name;
                  }
                  if (a.kind != b.kind)
                  {
                      return static_cast<std::uint32_t>(a.kind) < static_cast<std::uint32_t>(b.kind);
                  }
                  if (a.targetIndex != b.targetIndex)
                  {
                      return a.targetIndex < b.targetIndex;
                  }
                  return a.flags < b.flags;
              });
    nameEntries.erase(std::unique(nameEntries.begin(), nameEntries.end(),
                                  [](const PendingNameEntry& a, const PendingNameEntry& b)
                                  {
                                      return a.name == b.name && a.kind == b.kind && a.targetIndex == b.targetIndex;
                                  }),
                      nameEntries.end());

    std::vector<CppHeaderNameHashBucket> nameBuckets(nextHashTableCapacity(nameEntries.size()));
    if (!nameBuckets.empty())
    {
        const std::size_t mask = nameBuckets.size() - 1;
        for (const auto& ne : nameEntries)
        {
            const std::uint64_t hash = cppHeaderIndexFnv1a64(ne.name);
            std::size_t slot = static_cast<std::size_t>(hash) & mask;
            while (nameBuckets[slot].targetKind != static_cast<std::uint32_t>(CppIndexNameKind::Empty))
            {
                slot = (slot + 1) & mask;
            }
            nameBuckets[slot].nameHash = hash;
            nameBuckets[slot].nameStrOffset = strings.intern(ne.name);
            nameBuckets[slot].targetKind = static_cast<std::uint32_t>(ne.kind);
            nameBuckets[slot].targetIndex = ne.targetIndex;
            nameBuckets[slot].flags = ne.flags;
        }
    }

    // --- Assemble composite section payloads (each internally 8-byte aligned) ---
    auto appendAlignedBytes = [](std::vector<std::uint8_t>& dst, const void* src, std::size_t len) -> std::uint64_t
    {
        while ((dst.size() & 7U) != 0U)
        {
            dst.push_back(0);
        }
        const std::uint64_t off = dst.size();
        if (len > 0)
        {
            const auto* p = static_cast<const std::uint8_t*>(src);
            dst.insert(dst.end(), p, p + len);
        }
        return off;
    };

    // Composite Section 4: TypeAliasTable
    std::vector<std::uint8_t> aliasSection(sizeof(CppHeaderTypeAliasSectionHeader), 0);
    CppHeaderTypeAliasSectionHeader aliasSecHdr{};
    aliasSecHdr.entriesOffset =
        appendAlignedBytes(aliasSection, aliasEntries.data(), aliasEntries.size() * sizeof(CppHeaderTypeAliasEntry));
    aliasSecHdr.entryCount = aliasEntries.size();
    aliasSecHdr.detailBlobOffset =
        appendAlignedBytes(aliasSection, aliasDetailBlob.buffer().data(), aliasDetailBlob.buffer().size());
    aliasSecHdr.detailBlobSize = aliasDetailBlob.buffer().size();
    std::memcpy(aliasSection.data(), &aliasSecHdr, sizeof(aliasSecHdr));

    // Composite Section 5: EnumTable
    std::vector<std::uint8_t> enumSection(sizeof(CppHeaderEnumSectionHeader), 0);
    CppHeaderEnumSectionHeader enumSecHdr{};
    enumSecHdr.summaryTableOffset =
        appendAlignedBytes(enumSection, enumEntries.data(), enumEntries.size() * sizeof(CppHeaderEnumSummaryEntry));
    enumSecHdr.summaryCount = enumEntries.size();
    enumSecHdr.enumeratorBucketOffset =
        appendAlignedBytes(enumSection, enumBuckets.data(), enumBuckets.size() * sizeof(CppHeaderEnumeratorHashBucket));
    enumSecHdr.enumeratorBucketCount = enumBuckets.size();
    enumSecHdr.detailBlobOffset =
        appendAlignedBytes(enumSection, enumDetailBlob.buffer().data(), enumDetailBlob.buffer().size());
    enumSecHdr.detailBlobSize = enumDetailBlob.buffer().size();
    std::memcpy(enumSection.data(), &enumSecHdr, sizeof(enumSecHdr));

    // Composite Section 8: FunctionTable
    std::vector<std::uint8_t> fnSection(sizeof(CppHeaderFunctionSectionHeader), 0);
    CppHeaderFunctionSectionHeader fnSecHdr{};
    fnSecHdr.bucketOffset =
        appendAlignedBytes(fnSection, fnBuckets.data(), fnBuckets.size() * sizeof(CppHeaderFunctionHashBucket));
    fnSecHdr.bucketCount = fnBuckets.size();
    fnSecHdr.overloadListOffset =
        appendAlignedBytes(fnSection, overloadList.data(), overloadList.size() * sizeof(std::uint32_t));
    fnSecHdr.overloadListCount = overloadList.size();
    fnSecHdr.summaryOffset =
        appendAlignedBytes(fnSection, fnSummaries.data(), fnSummaries.size() * sizeof(CppHeaderFunctionSummaryEntry));
    fnSecHdr.summaryCount = fnSummaries.size();
    fnSecHdr.detailBlobOffset =
        appendAlignedBytes(fnSection, fnDetailBlob.buffer().data(), fnDetailBlob.buffer().size());
    fnSecHdr.detailBlobSize = fnDetailBlob.buffer().size();
    std::memcpy(fnSection.data(), &fnSecHdr, sizeof(fnSecHdr));

    // Composite Section 9: GlobalAndMacroTable
    std::vector<std::uint8_t> globalSection(sizeof(CppHeaderGlobalSectionHeader), 0);
    CppHeaderGlobalSectionHeader globalSecHdr{};
    globalSecHdr.globalEntriesOffset =
        appendAlignedBytes(globalSection, globalEntries.data(), globalEntries.size() * sizeof(CppHeaderGlobalEntry));
    globalSecHdr.globalCount = globalEntries.size();
    globalSecHdr.globalDetailBlobOffset =
        appendAlignedBytes(globalSection, globalDetailBlob.buffer().data(), globalDetailBlob.buffer().size());
    globalSecHdr.globalDetailBlobSize = globalDetailBlob.buffer().size();
    globalSecHdr.macroBlobOffset =
        appendAlignedBytes(globalSection, macroBlob.buffer().data(), macroBlob.buffer().size());
    globalSecHdr.macroBlobSize = macroBlob.buffer().size();
    globalSecHdr.metadataBlobOffset =
        appendAlignedBytes(globalSection, metadataBlob.buffer().data(), metadataBlob.buffer().size());
    globalSecHdr.metadataBlobSize = metadataBlob.buffer().size();
    std::memcpy(globalSection.data(), &globalSecHdr, sizeof(globalSecHdr));

    // --- Assemble final binary image ---
    CppHeaderIndexHeader header{};
    std::memcpy(header.magic, kCppHeaderIndexMagic, sizeof(kCppHeaderIndexMagic));
    header.version = kCppHeaderIndexVersion;
    if (input.preprocessingFingerprint)
    {
        header.flags |= kCppIndexHeaderFlagHasPreprocessingFingerprint;
        std::memcpy(header.preprocessingFingerprint, input.preprocessingFingerprint->data(), 32);
    }
    if (input.microsoftVolatileSemantics)
    {
        header.flags |= kCppIndexHeaderFlagHasMsVolatileSemantics;
        if (*input.microsoftVolatileSemantics)
        {
            header.flags |= kCppIndexHeaderFlagMsVolatileSemanticsValue;
        }
    }
    if (input.hasVariableTemplates)
    {
        header.flags |= kCppIndexHeaderFlagHasVariableTemplates;
    }
    if (hasTemplatesOrInline)
    {
        header.flags |= kCppIndexHeaderFlagHasTemplatesOrInline;
    }
    if (input.options.language == CppLanguageMode::Cpp)
    {
        header.flags |= kCppIndexHeaderFlagIsCxx;
    }
    if (input.topLevelDeclarationCount)
    {
        header.flags |= kCppIndexHeaderFlagHasTopLevelDeclCount;
        header.topLevelDeclarationCount = static_cast<std::uint64_t>(*input.topLevelDeclarationCount);
    }

    const auto buildDigest = cppHeaderIndexHashString(input.compilerBuildId);
    const auto clangDigest = cppHeaderIndexHashString(input.clangVersion);
    const auto configDigest = computeCppHeaderConfigHash(input.options);
    std::memcpy(header.compilerBuildHash, buildDigest.data(), 32);
    std::memcpy(header.clangVersionHash, clangDigest.data(), 32);
    std::memcpy(header.configHash, configDigest.data(), 32);

    outBytes.assign(sizeof(CppHeaderIndexHeader), 0);

    auto writeSection = [&](CppHeaderIndexSection sec, const void* data, std::size_t size, std::uint64_t count)
    {
        const std::uint64_t offset = appendAlignedBytes(outBytes, data, size);
        auto& desc = header.sections[static_cast<std::size_t>(sec)];
        desc.offset = offset;
        desc.size = size;
        desc.count = count;
    };

    writeSection(CppHeaderIndexSection::StringPool, strings.bytes().data(), strings.bytes().size(),
                 strings.bytes().size());
    writeSection(CppHeaderIndexSection::DependencyTable, depEntries.data(),
                 depEntries.size() * sizeof(CppHeaderDependencyEntry), depEntries.size());
    writeSection(CppHeaderIndexSection::NameHashIndex, nameBuckets.data(),
                 nameBuckets.size() * sizeof(CppHeaderNameHashBucket), nameBuckets.size());
    writeSection(CppHeaderIndexSection::NamespaceTable, nsEntries.data(),
                 nsEntries.size() * sizeof(CppHeaderNamespaceEntry), nsEntries.size());
    writeSection(CppHeaderIndexSection::TypeAliasTable, aliasSection.data(), aliasSection.size(), aliasEntries.size());
    writeSection(CppHeaderIndexSection::EnumTable, enumSection.data(), enumSection.size(), enumEntries.size());
    writeSection(CppHeaderIndexSection::RecordSummaryTable, recordSummaries.data(),
                 recordSummaries.size() * sizeof(CppHeaderRecordSummaryEntry), recordSummaries.size());
    writeSection(CppHeaderIndexSection::RecordDetailBlob, recordDetailBlob.buffer().data(),
                 recordDetailBlob.buffer().size(), recordSummaries.size());
    writeSection(CppHeaderIndexSection::FunctionTable, fnSection.data(), fnSection.size(), fnSummaries.size());
    writeSection(CppHeaderIndexSection::GlobalAndMacroTable, globalSection.data(), globalSection.size(),
                 globalEntries.size());
    writeSection(CppHeaderIndexSection::TemplateSummaryTable, templateEntries.data(),
                 templateEntries.size() * sizeof(CppHeaderTemplateSummaryEntry), templateEntries.size());

    // Final 8-byte alignment padding
    while ((outBytes.size() & 7U) != 0U)
    {
        outBytes.push_back(0);
    }
    header.totalFileSize = outBytes.size();
    std::memcpy(outBytes.data(), &header, sizeof(header));
    return true;
}

bool CppHeaderIndexWriter::writeToFile(const CppHeaderIndexInput& input, const std::filesystem::path& outputPath,
                                       std::string& error)
{
    std::vector<std::uint8_t> bytes;
    if (!serialize(input, bytes, error))
    {
        return false;
    }
    return atomicWriteFile(outputPath, bytes, error);
}

bool CppHeaderIndexWriter::writeFromSession(const CppInteropSession& session, const std::filesystem::path& outputPath,
                                            std::string_view compilerBuildId, std::string_view clangVersion,
                                            std::string& error)
{
    if (session.state() != CppSessionState::Ready)
    {
        error = "cannot serialize header index from a non-ready session";
        return false;
    }

    CppHeaderIndexInput input;
    input.options = session.optionsSnapshot();
    input.compilerBuildId = std::string(compilerBuildId);
    input.clangVersion = std::string(clangVersion);
    input.topLevelDeclarationCount = session.topLevelDeclarationCount();
    input.microsoftVolatileSemantics = session.microsoftVolatileSemantics();
    input.preprocessingFingerprint = session.preprocessingFingerprint();
    input.hasVariableTemplates = session.hasVariableTemplates();
    input.diagnostics = session.diagnosticsSnapshot();

    if (auto deps = session.sourceFileContentsSnapshot())
    {
        input.dependencies = std::move(*deps);
    }
    if (auto namespaces = session.namespacesSnapshot())
    {
        input.namespaces = std::move(*namespaces);
    }
    if (auto aliases = session.typeAliasesSnapshotShared())
    {
        input.typeAliases = *aliases;
    }
    if (auto enums = session.enumsSnapshotShared())
    {
        input.enums = *enums;
    }
    if (auto records = session.recordsSnapshotShared())
    {
        input.records = *records;
    }
    if (auto functions = session.freeFunctionsSnapshotShared())
    {
        input.freeFunctions = *functions;
    }
    if (auto globals = session.globalsSnapshot())
    {
        input.globals = std::move(*globals);
    }
    input.macros = session.macrosSnapshot();
    input.templates = session.templatesSnapshot();
    input.memberTemplateNames = session.memberTemplateNames();

    // Capture per-record Sema queries & replay flags so IndexedCppSession can answer without Clang.
    input.recordExtras.resize(input.records.size());
    std::unordered_set<std::string> seenMemberTemplateUsrs;
    for (std::size_t i = 0; i < input.records.size(); ++i)
    {
        const auto& r = input.records[i];
        auto& extra = input.recordExtras[i];
        if (r.complete && !r.qualifiedName.empty())
        {
            if (r.isCxx)
            {
                extra.valueOperations = session.recordValueOperations(r.qualifiedName);
                extra.implicitLifetimeDeclarations = session.implicitLifetimeDeclarations(r.qualifiedName);
                extra.cppPlainReplaySyntax = session.cppRecordHasPlainReplaySyntax(r.qualifiedName);
            }
            else
            {
                extra.cPlainReplaySyntax = session.cRecordHasPlainReplaySyntax(r.qualifiedName);
                extra.cPackedReplaySyntax = session.cRecordHasPackedReplaySyntax(r.qualifiedName);
            }
        }
        if (r.clangUsr && !r.clangUsr->empty() && session.recordHasMemberTemplates(*r.clangUsr))
        {
            extra.hasMemberTemplates = true;
            if (seenMemberTemplateUsrs.insert(*r.clangUsr).second)
            {
                input.recordsWithMemberTemplates.push_back(*r.clangUsr);
            }
        }
    }
    std::sort(input.recordsWithMemberTemplates.begin(), input.recordsWithMemberTemplates.end());

    // Capture identifier macro expansions & provenances for macros / function templates.
    for (const auto& m : input.macros)
    {
        if (!m.functionLike)
        {
            if (auto expanded = session.identifierMacroExpansion(m.name))
            {
                input.identifierMacroExpansions.emplace_back(m.name, std::move(*expanded));
            }
        }
        if (auto prov = session.macroDefinitionProvenance(m.name))
        {
            input.macroProvenances.emplace_back(m.name, std::move(*prov));
        }
    }
    std::sort(input.identifierMacroExpansions.begin(), input.identifierMacroExpansions.end());
    std::sort(input.macroProvenances.begin(), input.macroProvenances.end());

    for (const auto& t : input.templates)
    {
        if (t.function)
        {
            if (auto prov = session.functionTemplateProvenance(t.qualifiedName))
            {
                input.functionTemplateProvenances.emplace_back(t.qualifiedName, std::move(*prov));
            }
        }
    }
    std::sort(input.functionTemplateProvenances.begin(), input.functionTemplateProvenances.end());

    return writeToFile(input, outputPath, error);
}
} // namespace nativesharp::interop
