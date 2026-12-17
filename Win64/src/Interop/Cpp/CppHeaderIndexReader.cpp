#include "nativesharp/Interop/CppHeaderIndexReader.h"
#include "CppPathTokens.h"

#include <cstring>
#include <fstream>
#include <limits>
#include <utility>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace nativesharp::interop
{
namespace
{
std::filesystem::path utf8ToPath(std::string_view text)
{
    if (text.empty())
    {
        return {};
    }
    return std::filesystem::path(reinterpret_cast<const char8_t*>(text.data()),
                                 reinterpret_cast<const char8_t*>(text.data() + text.size()));
}

bool isPowerOfTwo(std::uint64_t value) noexcept
{
    return value != 0 && (value & (value - 1)) == 0;
}

bool checkRange(std::uint64_t offset, std::uint64_t length, std::uint64_t totalSize) noexcept
{
    return offset <= totalSize && length <= (totalSize - offset);
}

bool checkArrayRange(std::uint64_t offset, std::uint64_t count, std::size_t elemSize, std::uint64_t totalSize) noexcept
{
    if (count > ((std::numeric_limits<std::uint64_t>::max)() / elemSize))
    {
        return false;
    }
    return checkRange(offset, count * elemSize, totalSize);
}

bool statDependencyFile(const std::filesystem::path& path, std::uint64_t& outSize, std::int64_t& outMtimeUtc100ns,
                        bool& outHasMtime) noexcept
{
    outSize = 0;
    outMtimeUtc100ns = 0;
    outHasMtime = false;
#ifdef _WIN32
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data))
    {
        return false;
    }
    if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0)
    {
        return false;
    }
    outSize = (static_cast<std::uint64_t>(data.nFileSizeHigh) << 32) | static_cast<std::uint64_t>(data.nFileSizeLow);
    const std::uint64_t ticks = (static_cast<std::uint64_t>(data.ftLastWriteTime.dwHighDateTime) << 32) |
                                static_cast<std::uint64_t>(data.ftLastWriteTime.dwLowDateTime);
    outMtimeUtc100ns = static_cast<std::int64_t>(ticks);
    outHasMtime = true;
    return true;
#else
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec) || ec)
    {
        return false;
    }
    const auto sz = std::filesystem::file_size(path, ec);
    if (ec)
    {
        return false;
    }
    outSize = static_cast<std::uint64_t>(sz);
    const auto ftime = std::filesystem::last_write_time(path, ec);
    if (!ec)
    {
        outMtimeUtc100ns = static_cast<std::int64_t>(ftime.time_since_epoch().count());
        outHasMtime = true;
    }
    return true;
#endif
}

class BlobReader
{
public:
    BlobReader(const CppHeaderIndexReader& owner, const std::uint8_t* ptr, std::size_t size) noexcept
        : owner_(owner), cur_(ptr), end_(ptr + size)
    {
    }

    bool ok() const noexcept
    {
        return ok_;
    }

    std::size_t remaining() const noexcept
    {
        return static_cast<std::size_t>(end_ - cur_);
    }

    bool readU8(std::uint8_t& out) noexcept
    {
        if (!ok_ || remaining() < 1)
        {
            ok_ = false;
            return false;
        }
        out = *cur_++;
        return true;
    }

    bool readU16(std::uint16_t& out) noexcept
    {
        if (!ok_ || remaining() < 2)
        {
            ok_ = false;
            return false;
        }
        out = static_cast<std::uint16_t>(cur_[0]) | (static_cast<std::uint16_t>(cur_[1]) << 8);
        cur_ += 2;
        return true;
    }

    bool readU32(std::uint32_t& out) noexcept
    {
        if (!ok_ || remaining() < 4)
        {
            ok_ = false;
            return false;
        }
        out = static_cast<std::uint32_t>(cur_[0]) | (static_cast<std::uint32_t>(cur_[1]) << 8) |
              (static_cast<std::uint32_t>(cur_[2]) << 16) | (static_cast<std::uint32_t>(cur_[3]) << 24);
        cur_ += 4;
        return true;
    }

    bool readU64(std::uint64_t& out) noexcept
    {
        if (!ok_ || remaining() < 8)
        {
            ok_ = false;
            return false;
        }
        out = 0;
        for (unsigned i = 0; i < 8; ++i)
        {
            out |= static_cast<std::uint64_t>(cur_[i]) << (i * 8);
        }
        cur_ += 8;
        return true;
    }

    bool readBytes(std::uint8_t* dst, std::size_t count) noexcept
    {
        if (!ok_ || remaining() < count)
        {
            ok_ = false;
            return false;
        }
        if (count > 0)
        {
            std::memcpy(dst, cur_, count);
        }
        cur_ += count;
        return true;
    }

    bool readStr(std::string& out)
    {
        std::uint32_t off = 0;
        if (!readU32(off))
        {
            return false;
        }
        const auto sv = owner_.stringAt(off);
        if (!sv)
        {
            ok_ = false;
            return false;
        }
        out.assign(sv->data(), sv->size());
        return true;
    }

    bool readOptStr(std::optional<std::string>& out)
    {
        std::uint32_t off = 0;
        if (!readU32(off))
        {
            return false;
        }
        if (off == kCppHeaderIndexInvalidString)
        {
            out.reset();
            return true;
        }
        const auto sv = owner_.stringAt(off);
        if (!sv)
        {
            ok_ = false;
            return false;
        }
        out.emplace(sv->data(), sv->size());
        return true;
    }

    bool readStrVec(std::vector<std::string>& out)
    {
        std::uint32_t count = 0;
        if (!readU32(count))
        {
            return false;
        }
        if (count > remaining() / 4 + 1)
        {
            ok_ = false;
            return false;
        }
        out.clear();
        out.reserve(count);
        for (std::uint32_t i = 0; i < count; ++i)
        {
            std::string s;
            if (!readStr(s))
            {
                return false;
            }
            out.push_back(std::move(s));
        }
        return true;
    }

    bool readOptSourcePoint(std::optional<CppSourcePoint>& out)
    {
        std::uint8_t present = 0;
        if (!readU8(present))
        {
            return false;
        }
        if (!present)
        {
            out.reset();
            return true;
        }
        std::uint32_t fileOff = 0, line = 0, col = 0;
        if (!readU32(fileOff) || !readU32(line) || !readU32(col))
        {
            return false;
        }
        // AB0 T227: symbolic paths resolved through the prefix tables.
        auto file = owner_.sourcePathAt(fileOff);
        if (!file)
        {
            ok_ = false;
            return false;
        }
        out = CppSourcePoint{std::move(*file), line, col};
        return true;
    }

    bool readRecordTypeIdentity(CppRecordTypeIdentity& id)
    {
        std::uint8_t flags = 0;
        if (!readStr(id.name) || !readStrVec(id.namespaceSegments) || !readStrVec(id.containingRecords) ||
            !readU8(flags) || !readOptStr(id.clangUsr))
        {
            return false;
        }
        id.anonymousContext = (flags & 1U) != 0;
        id.specializationContext = (flags & 2U) != 0;
        return true;
    }

    bool readEnumTypeIdentity(CppEnumTypeIdentity& id)
    {
        std::uint8_t anon = 0;
        if (!readStr(id.name) || !readStr(id.qualifiedName) || !readU8(anon) || !readOptStr(id.clangUsr) ||
            !readStrVec(id.containingRecords))
        {
            return false;
        }
        id.anonymousContext = anon != 0;
        return true;
    }

    bool readFunctionType(CppFunctionType& fn, unsigned depth = 0)
    {
        if (depth > 64)
        {
            ok_ = false;
            return false;
        }
        if (!readCppType(fn.returnType, depth + 1))
        {
            return false;
        }
        std::uint32_t count = 0;
        if (!readU32(count))
        {
            return false;
        }
        fn.parameterTypes.clear();
        fn.parameterTypes.reserve(count);
        for (std::uint32_t i = 0; i < count; ++i)
        {
            CppType p;
            if (!readCppType(p, depth + 1))
            {
                return false;
            }
            fn.parameterTypes.push_back(std::move(p));
        }
        std::uint8_t flags = 0;
        if (!readStr(fn.callingConvention) || !readU8(flags))
        {
            return false;
        }
        fn.hasPrototype = (flags & 1U) != 0;
        fn.variadic = (flags & 2U) != 0;
        return true;
    }

    bool readCppType(CppType& type, unsigned depth = 0)
    {
        if (depth > 64)
        {
            ok_ = false;
            return false;
        }
        std::uint8_t kind = 0;
        std::uint16_t flags = 0;
        std::uint8_t extraFlags = 0;
        if (!readU8(kind) || !readU16(flags) || !readU8(extraFlags))
        {
            return false;
        }
        type.kind = static_cast<CppTypeKind>(kind);
        type.isConst = (flags & (1U << 0)) != 0;
        type.isVolatile = (flags & (1U << 1)) != 0;
        type.isRestrict = (flags & (1U << 2)) != 0;
        type.isIncompleteArray = (flags & (1U << 3)) != 0;
        type.ieeeBinary64 = (flags & (1U << 4)) != 0;
        type.memberPointer = (flags & (1U << 5)) != 0;
        type.wideCharacter = (flags & (1U << 6)) != 0;

        if (!readStr(type.spelling) || !readStr(type.canonicalSpelling) || !readStr(type.unqualifiedCanonicalSpelling))
        {
            return false;
        }

        if (flags & (1U << 7))
        {
            std::uint64_t v = 0;
            if (!readU64(v))
            {
                return false;
            }
            type.sizeBits = v;
        }
        if (flags & (1U << 8))
        {
            std::uint64_t v = 0;
            if (!readU64(v))
            {
                return false;
            }
            type.alignmentBits = v;
        }
        if (flags & (1U << 9))
        {
            std::uint64_t v = 0;
            if (!readU64(v))
            {
                return false;
            }
            type.arrayCount = v;
        }
        if (flags & (1U << 15))
        {
            std::uint32_t v = 0;
            if (!readU32(v))
            {
                return false;
            }
            type.bitIntWidth = v;
        }
        if (flags & (1U << 10))
        {
            CppRecordTypeIdentity id;
            if (!readRecordTypeIdentity(id))
            {
                return false;
            }
            type.recordIdentity = std::move(id);
        }
        if (flags & (1U << 11))
        {
            CppEnumTypeIdentity id;
            if (!readEnumTypeIdentity(id))
            {
                return false;
            }
            type.enumIdentity = std::move(id);
        }
        if (flags & (1U << 12))
        {
            auto underlying = std::make_shared<CppType>();
            if (!readCppType(*underlying, depth + 1))
            {
                return false;
            }
            type.enumUnderlying = std::move(underlying);
        }
        if (flags & (1U << 13))
        {
            auto element = std::make_shared<CppType>();
            if (!readCppType(*element, depth + 1))
            {
                return false;
            }
            type.element = std::move(element);
        }
        if (flags & (1U << 14))
        {
            auto fn = std::make_shared<CppFunctionType>();
            if (!readFunctionType(*fn, depth + 1))
            {
                return false;
            }
            type.function = std::move(fn);
        }
        if (extraFlags & 1U)
        {
            std::uint32_t count = 0;
            if (!readU32(count))
            {
                return false;
            }
            auto members = std::make_shared<std::vector<CppType>>();
            members->reserve(count);
            for (std::uint32_t i = 0; i < count; ++i)
            {
                CppType m;
                if (!readCppType(m, depth + 1))
                {
                    return false;
                }
                members->push_back(std::move(m));
            }
            type.transparentUnionMembers = std::move(members);
        }
        return true;
    }

    bool readAbiType(abi_plan::Type& type, unsigned depth = 0)
    {
        if (depth > 64)
        {
            ok_ = false;
            return false;
        }
        std::uint8_t kind = 0, packed = 0;
        std::uint32_t count = 0;
        if (!readU8(kind) || !readU8(packed) || !readU64(type.widthOrCount) || !readU32(count))
        {
            return false;
        }
        type.kind = static_cast<abi_plan::TypeKind>(kind);
        type.packed = packed != 0;
        type.elements.clear();
        type.elements.reserve(count);
        for (std::uint32_t i = 0; i < count; ++i)
        {
            abi_plan::Type el;
            if (!readAbiType(el, depth + 1))
            {
                return false;
            }
            type.elements.push_back(std::move(el));
        }
        return true;
    }

    bool readAbiLogicalValue(abi_plan::LogicalValue& lv)
    {
        std::uint8_t passing = 0, flags = 0;
        if (!readU8(passing) || !readU8(flags) || !readU64(lv.offset) || !readU64(lv.alignment) ||
            !readU64(lv.firstPhysical) || !readU64(lv.physicalCount))
        {
            return false;
        }
        lv.passing = static_cast<abi_plan::Passing>(passing);
        lv.flatten = (flags & (1U << 1)) != 0;
        lv.byValue = (flags & (1U << 2)) != 0;
        lv.signExtend = (flags & (1U << 3)) != 0;
        lv.zeroExtend = (flags & (1U << 4)) != 0;
        if (flags & (1U << 0))
        {
            abi_plan::Type c;
            if (!readAbiType(c))
            {
                return false;
            }
            lv.coercion = std::move(c);
        }
        std::uint32_t count = 0;
        if (!readU32(count))
        {
            return false;
        }
        if (count > remaining() / 8 + 1)
        {
            ok_ = false;
            return false;
        }
        lv.expandedOffsets.resize(count);
        for (std::uint32_t i = 0; i < count; ++i)
        {
            if (!readU64(lv.expandedOffsets[i]))
            {
                return false;
            }
        }
        return true;
    }

    bool readAbiPhysicalParameter(abi_plan::PhysicalParameter& pp)
    {
        std::uint8_t flags = 0;
        if (!readAbiType(pp.type) || !readU8(flags) || !readU64(pp.alignment))
        {
            return false;
        }
        pp.structureReturn = (flags & (1U << 1)) != 0;
        pp.byValue = (flags & (1U << 2)) != 0;
        pp.signExtend = (flags & (1U << 3)) != 0;
        pp.zeroExtend = (flags & (1U << 4)) != 0;
        pp.inRegister = (flags & (1U << 5)) != 0;
        pp.noAlias = (flags & (1U << 6)) != 0;
        if (flags & (1U << 0))
        {
            abi_plan::Type pt;
            if (!readAbiType(pt))
            {
                return false;
            }
            pp.pointee = std::move(pt);
        }
        return true;
    }

    bool readAbiPlan(abi_plan::Plan& plan)
    {
        std::uint32_t cc = 0;
        std::uint8_t flags = 0;
        if (!readStr(plan.symbol) || !readStr(plan.targetTriple) || !readStr(plan.dataLayout) || !readU32(cc) ||
            !readU8(flags))
        {
            return false;
        }
        plan.callingConvention = cc;
        plan.variadic = (flags & 1U) != 0;
        plan.returnSignExtend = (flags & 2U) != 0;
        plan.returnZeroExtend = (flags & 4U) != 0;
        if (!readAbiType(plan.physicalReturn) || !readAbiLogicalValue(plan.logicalReturn))
        {
            return false;
        }
        std::uint32_t lpCount = 0;
        if (!readU32(lpCount))
        {
            return false;
        }
        plan.logicalParameters.resize(lpCount);
        for (std::uint32_t i = 0; i < lpCount; ++i)
        {
            if (!readAbiLogicalValue(plan.logicalParameters[i]))
            {
                return false;
            }
        }
        std::uint32_t ppCount = 0;
        if (!readU32(ppCount))
        {
            return false;
        }
        plan.physicalParameters.resize(ppCount);
        for (std::uint32_t i = 0; i < ppCount; ++i)
        {
            if (!readAbiPhysicalParameter(plan.physicalParameters[i]))
            {
                return false;
            }
        }
        std::uint32_t osaCount = 0;
        if (!readU32(osaCount))
        {
            return false;
        }
        if (osaCount > remaining())
        {
            ok_ = false;
            return false;
        }
        plan.objectSizeAfter.resize(osaCount);
        return readBytes(plan.objectSizeAfter.data(), osaCount);
    }

    bool readFunctionParameter(CppFunctionParameter& p)
    {
        std::uint8_t flags = 0, defKind = 0;
        if (!readStr(p.name) || !readStr(p.typeSpelling) || !readStr(p.canonicalTypeSpelling) || !readCppType(p.type) ||
            !readU8(flags))
        {
            return false;
        }
        p.hasDefaultArgument = (flags & (1U << 0)) != 0;
        p.cMacroReference = (flags & (1U << 1)) != 0;
        p.nonNull = (flags & (1U << 2)) != 0;
        p.objectSizeDynamic = (flags & (1U << 4)) != 0;
        p.cppByValueRecord = (flags & (1U << 5)) != 0;
        if (flags & (1U << 3))
        {
            std::uint8_t mode = 0;
            if (!readU8(mode))
            {
                return false;
            }
            p.objectSizeMode = mode;
        }
        if (!readU8(defKind) || !readU64(p.defaultArgumentBits))
        {
            return false;
        }
        p.defaultArgumentKind = static_cast<CppDefaultArgumentKind>(defKind);
        return true;
    }

    bool readRecordField(CppRecordField& f)
    {
        std::uint8_t access = 0, flags = 0;
        if (!readStr(f.name) || !readCppType(f.type) || !readU8(access) || !readU8(flags))
        {
            return false;
        }
        f.access = static_cast<CppAccess>(access);
        f.isAnonymousCarrier = (flags & (1U << 2)) != 0;
        if (flags & (1U << 0))
        {
            std::uint64_t off = 0;
            if (!readU64(off))
            {
                return false;
            }
            f.offsetBits = off;
        }
        if (flags & (1U << 1))
        {
            std::uint32_t bw = 0;
            if (!readU32(bw))
            {
                return false;
            }
            f.bitWidth = bw;
        }
        return readOptStr(f.clangUsr);
    }

    bool readMethodDeclaration(CppMethodDeclaration& m)
    {
        std::uint8_t kind = 0, refQual = 0, access = 0;
        std::uint16_t flags = 0;
        if (!readU8(kind) || !readU8(refQual) || !readU8(access) || !readU16(flags))
        {
            return false;
        }
        m.kind = static_cast<CppMethodKind>(kind);
        m.refQualifier = static_cast<CppMethodRefQualifier>(refQual);
        m.access = static_cast<CppAccess>(access);
        m.isStatic = (flags & (1U << 0)) != 0;
        m.isConst = (flags & (1U << 1)) != 0;
        m.isVolatile = (flags & (1U << 2)) != 0;
        m.isNonThrowing = (flags & (1U << 3)) != 0;
        m.dllImport = (flags & (1U << 4)) != 0;
        m.isVirtual = (flags & (1U << 5)) != 0;
        m.isPureVirtual = (flags & (1U << 6)) != 0;
        m.isDeleted = (flags & (1U << 7)) != 0;
        m.isTrivial = (flags & (1U << 8)) != 0;
        m.inherited = (flags & (1U << 9)) != 0;
        m.variadic = (flags & (1U << 10)) != 0;
        m.isExplicit = (flags & (1U << 12)) != 0;

        if (!readStr(m.name) || !readStr(m.qualifiedName) || !readStr(m.canonicalFunctionType) ||
            !readStr(m.callingConvention) || !readCppType(m.returnType))
        {
            return false;
        }

        std::uint32_t pCount = 0;
        if (!readU32(pCount))
        {
            return false;
        }
        m.parameters.resize(pCount);
        for (std::uint32_t i = 0; i < pCount; ++i)
        {
            if (!readFunctionParameter(m.parameters[i]))
            {
                return false;
            }
        }
        if (flags & (1U << 11))
        {
            std::vector<std::string> siblings;
            if (!readStrVec(siblings))
            {
                return false;
            }
            m.viableForSiblings = std::move(siblings);
        }
        return readOptStr(m.dispatchSymbol) && readOptStr(m.externalSymbol) && readOptStr(m.clangUsr);
    }

    bool readSpecialMemberSelection(CppSpecialMemberSelection& s)
    {
        std::uint8_t status = 0, flags = 0;
        if (!readU8(status) || !readU8(flags))
        {
            return false;
        }
        s.status = static_cast<CppSpecialMemberSelectionStatus>(status);
        if (flags & (1U << 0))
        {
            std::uint8_t access = 0;
            if (!readU8(access))
            {
                return false;
            }
            s.access = static_cast<CppAccess>(access);
        }
        if (flags & (1U << 1))
        {
            s.isDeleted = (flags & (1U << 2)) != 0;
        }
        if (flags & (1U << 3))
        {
            s.isTrivial = (flags & (1U << 4)) != 0;
        }
        return true;
    }

    bool readDiagnostic(CppSessionDiagnostic& d, unsigned depth = 0)
    {
        if (depth > 32)
        {
            ok_ = false;
            return false;
        }
        std::uint8_t sev = 0, hasId = 0;
        if (!readU8(sev) || !readStr(d.message) || !readU8(hasId))
        {
            return false;
        }
        d.severity = static_cast<CppSessionDiagnosticSeverity>(sev);
        if (hasId)
        {
            std::uint32_t id = 0;
            if (!readU32(id))
            {
                return false;
            }
            d.originalId = id;
        }
        if (!readOptSourcePoint(d.location))
        {
            return false;
        }
        std::uint32_t noteCount = 0;
        if (!readU32(noteCount))
        {
            return false;
        }
        d.notes.resize(noteCount);
        for (std::uint32_t i = 0; i < noteCount; ++i)
        {
            if (!readDiagnostic(d.notes[i], depth + 1))
            {
                return false;
            }
        }
        return true;
    }

private:
    const CppHeaderIndexReader& owner_;
    const std::uint8_t* cur_ = nullptr;
    const std::uint8_t* end_ = nullptr;
    bool ok_ = true;
};
} // namespace

CppHeaderIndexReader::~CppHeaderIndexReader() noexcept
{
    close();
}

CppHeaderIndexReader::CppHeaderIndexReader(CppHeaderIndexReader&& other) noexcept
    : fileHandle_(std::exchange(other.fileHandle_, nullptr)),
      mappingHandle_(std::exchange(other.mappingHandle_, nullptr)),
      mappedView_(std::exchange(other.mappedView_, nullptr)), fallbackBuffer_(std::move(other.fallbackBuffer_)),
      data_(std::exchange(other.data_, nullptr)), size_(std::exchange(other.size_, 0)),
      stringPool_(std::exchange(other.stringPool_, nullptr)), stringPoolSize_(std::exchange(other.stringPoolSize_, 0)),
      localPathRoots_(std::move(other.localPathRoots_)), writerPathRoots_(std::move(other.writerPathRoots_))
{
    if (!mappedView_ && !fallbackBuffer_.empty())
    {
        data_ = fallbackBuffer_.data();
    }
}

CppHeaderIndexReader& CppHeaderIndexReader::operator=(CppHeaderIndexReader&& other) noexcept
{
    if (this == &other)
    {
        return *this;
    }
    close();
    fileHandle_ = std::exchange(other.fileHandle_, nullptr);
    mappingHandle_ = std::exchange(other.mappingHandle_, nullptr);
    mappedView_ = std::exchange(other.mappedView_, nullptr);
    fallbackBuffer_ = std::move(other.fallbackBuffer_);
    data_ = std::exchange(other.data_, nullptr);
    size_ = std::exchange(other.size_, 0);
    stringPool_ = std::exchange(other.stringPool_, nullptr);
    stringPoolSize_ = std::exchange(other.stringPoolSize_, 0);
    localPathRoots_ = std::move(other.localPathRoots_);
    writerPathRoots_ = std::move(other.writerPathRoots_);
    if (!mappedView_ && !fallbackBuffer_.empty())
    {
        data_ = fallbackBuffer_.data();
    }
    return *this;
}

void CppHeaderIndexReader::close() noexcept
{
#ifdef _WIN32
    if (mappedView_)
    {
        UnmapViewOfFile(mappedView_);
        mappedView_ = nullptr;
    }
    if (mappingHandle_)
    {
        CloseHandle(static_cast<HANDLE>(mappingHandle_));
        mappingHandle_ = nullptr;
    }
    if (fileHandle_)
    {
        CloseHandle(static_cast<HANDLE>(fileHandle_));
        fileHandle_ = nullptr;
    }
#else
    mappedView_ = nullptr;
    mappingHandle_ = nullptr;
    fileHandle_ = nullptr;
#endif
    fallbackBuffer_.clear();
    data_ = nullptr;
    size_ = 0;
    stringPool_ = nullptr;
    stringPoolSize_ = 0;
    writerPathRoots_.clear();
}

bool CppHeaderIndexReader::open(const std::filesystem::path& path, const CppHeaderIndexValidation& validation,
                                std::string& error)
{
    close();
    error.clear();

    bool mapped = false;
#ifdef _WIN32
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                              FILE_ATTRIBUTE_NORMAL | FILE_FLAG_RANDOM_ACCESS, nullptr);
    if (file == INVALID_HANDLE_VALUE)
    {
        error = "failed to open header index file";
        return false;
    }

    LARGE_INTEGER fileSize{};
    if (!GetFileSizeEx(file, &fileSize) || fileSize.QuadPart < static_cast<LONGLONG>(sizeof(CppHeaderIndexHeader)))
    {
        CloseHandle(file);
        error = "header index file is smaller than header size";
        return false;
    }

    HANDLE mapping = CreateFileMappingW(file, nullptr, PAGE_READONLY, 0, 0, nullptr);
    if (mapping != nullptr)
    {
        const void* view = MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, 0);
        if (view != nullptr)
        {
            fileHandle_ = static_cast<void*>(file);
            mappingHandle_ = static_cast<void*>(mapping);
            mappedView_ = static_cast<const std::uint8_t*>(view);
            data_ = mappedView_;
            size_ = static_cast<std::size_t>(fileSize.QuadPart);
            mapped = true;
        }
        else
        {
            CloseHandle(mapping);
            CloseHandle(file);
        }
    }
    else
    {
        CloseHandle(file);
    }
#endif

    if (!mapped)
    {
        std::ifstream stream(path, std::ios::binary | std::ios::ate);
        if (!stream)
        {
            error = "failed to open header index file for fallback read";
            return false;
        }
        const auto pos = stream.tellg();
        if (pos < static_cast<std::streamoff>(sizeof(CppHeaderIndexHeader)))
        {
            error = "header index file is smaller than header size";
            return false;
        }
        fallbackBuffer_.resize(static_cast<std::size_t>(pos));
        stream.seekg(0, std::ios::beg);
        if (!stream.read(reinterpret_cast<char*>(fallbackBuffer_.data()), pos))
        {
            close();
            error = "failed to read header index file";
            return false;
        }
        data_ = fallbackBuffer_.data();
        size_ = fallbackBuffer_.size();
    }

    if (!validateImage(validation, error))
    {
        close();
        return false;
    }
    loadWriterPathRoots();
    return true;
}

bool CppHeaderIndexReader::openFromBytes(std::vector<std::uint8_t> bytes, const CppHeaderIndexValidation& validation,
                                         std::string& error)
{
    close();
    error.clear();
    if (bytes.size() < sizeof(CppHeaderIndexHeader))
    {
        error = "header index buffer is smaller than header size";
        return false;
    }
    fallbackBuffer_ = std::move(bytes);
    data_ = fallbackBuffer_.data();
    size_ = fallbackBuffer_.size();
    if (!validateImage(validation, error))
    {
        close();
        return false;
    }
    loadWriterPathRoots();
    return true;
}

const CppHeaderIndexHeader* CppHeaderIndexReader::header() const noexcept
{
    if (!isOpen())
    {
        return nullptr;
    }
    return reinterpret_cast<const CppHeaderIndexHeader*>(data_);
}

bool CppHeaderIndexReader::hasTemplatesOrInlineCode() const noexcept
{
    const auto* hdr = header();
    return hdr && (hdr->flags & kCppIndexHeaderFlagHasTemplatesOrInline) != 0;
}

const std::uint8_t* CppHeaderIndexReader::sectionBytes(CppHeaderIndexSection section,
                                                       std::size_t& outSize) const noexcept
{
    outSize = 0;
    const auto* hdr = header();
    if (!hdr)
    {
        return nullptr;
    }
    const auto& desc = hdr->sections[static_cast<std::size_t>(section)];
    outSize = static_cast<std::size_t>(desc.size);
    return data_ + desc.offset;
}

std::optional<std::string_view> CppHeaderIndexReader::stringAt(std::uint32_t offset) const noexcept
{
    if (!stringPool_ || offset == kCppHeaderIndexInvalidString || offset >= stringPoolSize_)
    {
        return std::nullopt;
    }
    // validateImage guarantees stringPool_[stringPoolSize_ - 1] == '\0', so strlen cannot overrun.
    return std::string_view(stringPool_ + offset);
}

bool CppHeaderIndexReader::validateImage(const CppHeaderIndexValidation& validation, std::string& error)
{
    if (!data_ || size_ < sizeof(CppHeaderIndexHeader))
    {
        error = "invalid header index size";
        return false;
    }
    const auto* hdr = reinterpret_cast<const CppHeaderIndexHeader*>(data_);
    if (std::memcmp(hdr->magic, kCppHeaderIndexMagic, sizeof(kCppHeaderIndexMagic)) != 0)
    {
        error = "invalid header index magic";
        return false;
    }
    if (hdr->version != kCppHeaderIndexVersion)
    {
        error = "unsupported header index version";
        return false;
    }
    if (hdr->totalFileSize != size_)
    {
        error = "header index file size mismatch";
        return false;
    }
    if (validation.expectedCompilerBuildHash &&
        std::memcmp(hdr->compilerBuildHash, validation.expectedCompilerBuildHash->data(), 32) != 0)
    {
        error = "header index compiler build hash mismatch";
        return false;
    }
    if (validation.expectedClangVersionHash &&
        std::memcmp(hdr->clangVersionHash, validation.expectedClangVersionHash->data(), 32) != 0)
    {
        error = "header index Clang version hash mismatch";
        return false;
    }
    if (validation.expectedConfigHash && std::memcmp(hdr->configHash, validation.expectedConfigHash->data(), 32) != 0)
    {
        error = "header index configuration hash mismatch";
        return false;
    }

    // Validate all 11 section descriptors against physical file size & 8-byte alignment.
    for (std::size_t i = 0; i < kCppHeaderIndexSectionCount; ++i)
    {
        const auto& desc = hdr->sections[i];
        if ((desc.offset & 7ULL) != 0ULL)
        {
            error = "unaligned section offset in header index";
            return false;
        }
        if (desc.offset < sizeof(CppHeaderIndexHeader) && desc.size > 0)
        {
            error = "section overlaps header";
            return false;
        }
        if (!checkRange(desc.offset, desc.size, size_))
        {
            error = "section exceeds header index file size";
            return false;
        }
    }

    // Section 0: StringPool
    {
        const auto& sp = hdr->sections[static_cast<std::size_t>(CppHeaderIndexSection::StringPool)];
        if (sp.size == 0)
        {
            error = "empty StringPool section";
            return false;
        }
        stringPool_ = reinterpret_cast<const char*>(data_ + sp.offset);
        stringPoolSize_ = static_cast<std::size_t>(sp.size);
        if (stringPool_[0] != '\0' || stringPool_[stringPoolSize_ - 1] != '\0')
        {
            error = "unterminated StringPool section";
            return false;
        }
    }

    // Section 1: DependencyTable
    {
        const auto& d = hdr->sections[static_cast<std::size_t>(CppHeaderIndexSection::DependencyTable)];
        if (!checkArrayRange(0, d.count, sizeof(CppHeaderDependencyEntry), d.size))
        {
            error = "invalid DependencyTable bounds";
            return false;
        }
    }

    // Section 2: NameHashIndex
    {
        const auto& n = hdr->sections[static_cast<std::size_t>(CppHeaderIndexSection::NameHashIndex)];
        if ((n.count != 0 && !isPowerOfTwo(n.count)) ||
            !checkArrayRange(0, n.count, sizeof(CppHeaderNameHashBucket), n.size))
        {
            error = "invalid NameHashIndex bounds";
            return false;
        }
    }

    // Section 3: NamespaceTable
    {
        const auto& ns = hdr->sections[static_cast<std::size_t>(CppHeaderIndexSection::NamespaceTable)];
        if (!checkArrayRange(0, ns.count, sizeof(CppHeaderNamespaceEntry), ns.size))
        {
            error = "invalid NamespaceTable bounds";
            return false;
        }
    }

    // Section 4: TypeAliasTable
    {
        std::size_t secSize = 0;
        const auto* sec = sectionBytes(CppHeaderIndexSection::TypeAliasTable, secSize);
        if (secSize < sizeof(CppHeaderTypeAliasSectionHeader))
        {
            error = "truncated TypeAliasTable section";
            return false;
        }
        const auto* sub = reinterpret_cast<const CppHeaderTypeAliasSectionHeader*>(sec);
        if (!checkArrayRange(sub->entriesOffset, sub->entryCount, sizeof(CppHeaderTypeAliasEntry), secSize) ||
            !checkRange(sub->detailBlobOffset, sub->detailBlobSize, secSize))
        {
            error = "invalid TypeAliasTable sub-section bounds";
            return false;
        }
    }

    // Section 5: EnumTable
    {
        std::size_t secSize = 0;
        const auto* sec = sectionBytes(CppHeaderIndexSection::EnumTable, secSize);
        if (secSize < sizeof(CppHeaderEnumSectionHeader))
        {
            error = "truncated EnumTable section";
            return false;
        }
        const auto* sub = reinterpret_cast<const CppHeaderEnumSectionHeader*>(sec);
        if (!checkArrayRange(sub->summaryTableOffset, sub->summaryCount, sizeof(CppHeaderEnumSummaryEntry), secSize) ||
            (sub->enumeratorBucketCount != 0 && !isPowerOfTwo(sub->enumeratorBucketCount)) ||
            !checkArrayRange(sub->enumeratorBucketOffset, sub->enumeratorBucketCount,
                             sizeof(CppHeaderEnumeratorHashBucket), secSize) ||
            !checkRange(sub->detailBlobOffset, sub->detailBlobSize, secSize))
        {
            error = "invalid EnumTable sub-section bounds";
            return false;
        }
    }

    // Section 6 & 7: RecordSummaryTable + RecordDetailBlob
    {
        const auto& rs = hdr->sections[static_cast<std::size_t>(CppHeaderIndexSection::RecordSummaryTable)];
        if (!checkArrayRange(0, rs.count, sizeof(CppHeaderRecordSummaryEntry), rs.size))
        {
            error = "invalid RecordSummaryTable bounds";
            return false;
        }
    }

    // Section 8: FunctionTable
    {
        std::size_t secSize = 0;
        const auto* sec = sectionBytes(CppHeaderIndexSection::FunctionTable, secSize);
        if (secSize < sizeof(CppHeaderFunctionSectionHeader))
        {
            error = "truncated FunctionTable section";
            return false;
        }
        const auto* sub = reinterpret_cast<const CppHeaderFunctionSectionHeader*>(sec);
        if ((sub->bucketCount != 0 && !isPowerOfTwo(sub->bucketCount)) ||
            !checkArrayRange(sub->bucketOffset, sub->bucketCount, sizeof(CppHeaderFunctionHashBucket), secSize) ||
            !checkArrayRange(sub->overloadListOffset, sub->overloadListCount, sizeof(std::uint32_t), secSize) ||
            !checkArrayRange(sub->summaryOffset, sub->summaryCount, sizeof(CppHeaderFunctionSummaryEntry), secSize) ||
            !checkRange(sub->detailBlobOffset, sub->detailBlobSize, secSize))
        {
            error = "invalid FunctionTable sub-section bounds";
            return false;
        }
    }

    // Section 9: GlobalAndMacroTable
    {
        std::size_t secSize = 0;
        const auto* sec = sectionBytes(CppHeaderIndexSection::GlobalAndMacroTable, secSize);
        if (secSize < sizeof(CppHeaderGlobalSectionHeader))
        {
            error = "truncated GlobalAndMacroTable section";
            return false;
        }
        const auto* sub = reinterpret_cast<const CppHeaderGlobalSectionHeader*>(sec);
        if (!checkArrayRange(sub->globalEntriesOffset, sub->globalCount, sizeof(CppHeaderGlobalEntry), secSize) ||
            !checkRange(sub->globalDetailBlobOffset, sub->globalDetailBlobSize, secSize) ||
            !checkRange(sub->macroBlobOffset, sub->macroBlobSize, secSize) ||
            !checkRange(sub->metadataBlobOffset, sub->metadataBlobSize, secSize))
        {
            error = "invalid GlobalAndMacroTable sub-section bounds";
            return false;
        }
    }

    // Section 10: TemplateSummaryTable
    {
        const auto& ts = hdr->sections[static_cast<std::size_t>(CppHeaderIndexSection::TemplateSummaryTable)];
        if (!checkArrayRange(0, ts.count, sizeof(CppHeaderTemplateSummaryEntry), ts.size))
        {
            error = "invalid TemplateSummaryTable bounds";
            return false;
        }
    }

    return true;
}

bool CppHeaderIndexReader::verifyDependenciesFresh(std::string& reason, const CppPathTokens* tokens) const
{
    reason.clear();
    const auto* hdr = header();
    if (!hdr)
    {
        reason = "header index is not open";
        return false;
    }
    const auto& desc = hdr->sections[static_cast<std::size_t>(CppHeaderIndexSection::DependencyTable)];
    const auto* entries = reinterpret_cast<const CppHeaderDependencyEntry*>(data_ + desc.offset);
    for (std::uint64_t i = 0; i < desc.count; ++i)
    {
        const auto& entry = entries[i];
        if ((entry.flags & kCppIndexDepFlagVirtualBuffer) != 0)
        {
            continue;
        }
        const auto pathSv = stringAt(entry.pathStrOffset);
        if (!pathSv)
        {
            reason = "corrupted dependency path offset";
            return false;
        }
        // AB0 I3 (T151): `<name>/rest` against the local table.
        std::filesystem::path path;
        if (!pathSv->empty() && pathSv->front() == '<')
        {
            const auto resolved = tokens != nullptr ? tokens->toReal(*pathSv) : std::nullopt;
            if (!resolved)
            {
                reason = "dependency prefix not known on this machine: " + std::string(*pathSv);
                return false;
            }
            path = *resolved;
        }
        else
        {
            path = utf8ToPath(*pathSv);
        }
        std::uint64_t currentSize = 0;
        std::int64_t currentMtime = 0;
        bool hasMtime = false;
        if (!statDependencyFile(path, currentSize, currentMtime, hasMtime))
        {
            reason = "dependency missing on disk: " + std::string(*pathSv);
            return false;
        }
        if (currentSize != entry.fileSize)
        {
            reason = "dependency size changed: " + std::string(*pathSv);
            return false;
        }
        if ((entry.flags & kCppIndexDepFlagHasMtime) != 0 && hasMtime && currentMtime == entry.mtimeUtc100ns)
        {
            continue;
        }

        // mtime differed (or wasn't recorded): confirm content with SHA-256.
        basic::Sha256Digest actualDigest{};
        std::uintmax_t actualSize = 0;
        std::string hashErr;
        if (!basic::sha256File(path, actualDigest, actualSize, hashErr))
        {
            reason = "failed to hash dependency: " + std::string(*pathSv);
            return false;
        }
        if (actualSize != entry.fileSize || std::memcmp(actualDigest.data(), entry.sha256, 32) != 0)
        {
            reason = "dependency digest changed: " + std::string(*pathSv);
            return false;
        }
    }
    return true;
}

std::vector<CppSourceFileContent> CppHeaderIndexReader::readDependencies(const CppPathTokens* tokens) const
{
    std::vector<CppSourceFileContent> result;
    const auto* hdr = header();
    if (!hdr)
    {
        return result;
    }
    const auto& desc = hdr->sections[static_cast<std::size_t>(CppHeaderIndexSection::DependencyTable)];
    const auto* entries = reinterpret_cast<const CppHeaderDependencyEntry*>(data_ + desc.offset);
    result.reserve(static_cast<std::size_t>(desc.count));
    for (std::uint64_t i = 0; i < desc.count; ++i)
    {
        const auto& e = entries[i];
        const auto sv = stringAt(e.pathStrOffset);
        if (!sv)
        {
            continue;
        }
        CppSourceFileContent item;
        item.path = utf8ToPath(*sv);
        // AB0 I3 (T151): resolved when the table knows the prefix; otherwise kept as stored.
        if (tokens != nullptr && !sv->empty() && sv->front() == '<')
        {
            if (const auto resolved = tokens->toReal(*sv))
            {
                item.path = *resolved;
            }
        }
        item.size = static_cast<std::uintmax_t>(e.fileSize);
        std::memcpy(item.digest.data(), e.sha256, 32);
        result.push_back(std::move(item));
    }
    return result;
}

basic::Sha256Digest CppHeaderIndexReader::dependencyTableDigest() const
{
    // AB0 S3 (T055): length-prefixed UTF-8 path, size (8 bytes, little endian) and SHA-256 of each dependency,
    // under a version tag, so a change of any header, or of the set of headers, changes the digest.
    std::vector<std::uint8_t> bytes;
    const auto appendNumber = [&](std::uint64_t value)
    {
        for (unsigned i = 0; i < 8; ++i)
        {
            bytes.push_back(static_cast<std::uint8_t>(value >> (i * 8)));
        }
    };
    const auto appendText = [&](std::string_view text)
    {
        appendNumber(text.size());
        bytes.insert(bytes.end(), text.begin(), text.end());
    };
    appendText("NativeSharp.CppHeaderDependencyDigest.v1");
    for (const CppSourceFileContent& dependency : readDependencies())
    {
        const auto encoded = dependency.path.generic_u8string();
        appendText(std::string_view(reinterpret_cast<const char*>(encoded.data()), encoded.size()));
        appendNumber(static_cast<std::uint64_t>(dependency.size));
        bytes.insert(bytes.end(), dependency.digest.begin(), dependency.digest.end());
    }
    return basic::sha256(bytes);
}

std::vector<std::filesystem::path> CppHeaderIndexReader::readSourceFiles() const
{
    std::vector<std::filesystem::path> result;
    const auto* hdr = header();
    if (!hdr)
    {
        return result;
    }
    const auto& desc = hdr->sections[static_cast<std::size_t>(CppHeaderIndexSection::DependencyTable)];
    const auto* entries = reinterpret_cast<const CppHeaderDependencyEntry*>(data_ + desc.offset);
    result.reserve(static_cast<std::size_t>(desc.count));
    for (std::uint64_t i = 0; i < desc.count; ++i)
    {
        const auto sv = stringAt(entries[i].pathStrOffset);
        if (sv)
        {
            result.push_back(utf8ToPath(*sv));
        }
    }
    return result;
}

std::vector<CppHeaderNameHit> CppHeaderIndexReader::lookupName(std::string_view name) const
{
    std::vector<CppHeaderNameHit> hits;
    const auto* hdr = header();
    if (!hdr || name.empty())
    {
        return hits;
    }
    const auto& desc = hdr->sections[static_cast<std::size_t>(CppHeaderIndexSection::NameHashIndex)];
    if (desc.count == 0)
    {
        return hits;
    }
    const auto* buckets = reinterpret_cast<const CppHeaderNameHashBucket*>(data_ + desc.offset);
    const std::uint64_t hash = cppHeaderIndexFnv1a64(name);
    const std::size_t mask = static_cast<std::size_t>(desc.count - 1);
    std::size_t slot = static_cast<std::size_t>(hash) & mask;
    for (std::size_t probed = 0; probed < desc.count; ++probed)
    {
        const auto& b = buckets[slot];
        if (b.targetKind == static_cast<std::uint32_t>(CppIndexNameKind::Empty))
        {
            break;
        }
        if (b.nameHash == hash)
        {
            if (const auto sv = stringAt(b.nameStrOffset); sv && *sv == name)
            {
                hits.push_back(CppHeaderNameHit{static_cast<CppIndexNameKind>(b.targetKind), b.targetIndex, b.flags});
            }
        }
        slot = (slot + 1) & mask;
    }
    return hits;
}

std::vector<std::pair<std::uint32_t, std::uint32_t>> CppHeaderIndexReader::lookupEnumerator(std::string_view name) const
{
    std::vector<std::pair<std::uint32_t, std::uint32_t>> hits;
    if (!isOpen() || name.empty())
    {
        return hits;
    }
    std::size_t secSize = 0;
    const auto* sec = sectionBytes(CppHeaderIndexSection::EnumTable, secSize);
    const auto* sub = reinterpret_cast<const CppHeaderEnumSectionHeader*>(sec);
    if (sub->enumeratorBucketCount == 0)
    {
        return hits;
    }
    const auto* buckets = reinterpret_cast<const CppHeaderEnumeratorHashBucket*>(sec + sub->enumeratorBucketOffset);
    const std::uint64_t hash = cppHeaderIndexFnv1a64(name);
    const std::size_t mask = static_cast<std::size_t>(sub->enumeratorBucketCount - 1);
    std::size_t slot = static_cast<std::size_t>(hash) & mask;
    for (std::size_t probed = 0; probed < sub->enumeratorBucketCount; ++probed)
    {
        const auto& b = buckets[slot];
        if (b.enumIndex == kCppHeaderIndexInvalidIndex)
        {
            break;
        }
        if (b.nameHash == hash)
        {
            if (const auto sv = stringAt(b.nameStrOffset); sv && *sv == name)
            {
                hits.emplace_back(b.enumIndex, b.enumeratorIndex);
            }
        }
        slot = (slot + 1) & mask;
    }
    return hits;
}

std::size_t CppHeaderIndexReader::recordCount() const noexcept
{
    const auto* hdr = header();
    if (!hdr)
    {
        return 0;
    }
    return static_cast<std::size_t>(
        hdr->sections[static_cast<std::size_t>(CppHeaderIndexSection::RecordSummaryTable)].count);
}

std::optional<CppHeaderRecordSummaryView> CppHeaderIndexReader::readRecordSummary(std::size_t index) const
{
    const auto* hdr = header();
    if (!hdr)
    {
        return std::nullopt;
    }
    const auto& desc = hdr->sections[static_cast<std::size_t>(CppHeaderIndexSection::RecordSummaryTable)];
    if (index >= desc.count)
    {
        return std::nullopt;
    }
    const auto& entry = reinterpret_cast<const CppHeaderRecordSummaryEntry*>(data_ + desc.offset)[index];
    const auto nameSv = stringAt(entry.nameStrOffset);
    const auto qualSv = stringAt(entry.qualifiedNameStrOffset);
    if (!nameSv || !qualSv)
    {
        return std::nullopt;
    }

    CppHeaderRecordSummaryView view{};
    view.name = *nameSv;
    view.qualifiedName = *qualSv;
    if (entry.clangUsrStrOffset != kCppHeaderIndexInvalidString)
    {
        const auto usrSv = stringAt(entry.clangUsrStrOffset);
        if (!usrSv)
        {
            return std::nullopt;
        }
        view.clangUsr = *usrSv;
    }
    view.kind = static_cast<CppRecordKind>(entry.kindAndAccess & 0xFFFFU);
    view.access = static_cast<CppAccess>((entry.kindAndAccess >> 16) & 0xFFFFU);
    view.complete = (entry.flags & kCppIndexRecFlagComplete) != 0;
    view.isCxx = (entry.flags & kCppIndexRecFlagIsCxx) != 0;
    if (entry.flags & kCppIndexRecFlagHasSizeBits)
    {
        view.sizeBits = entry.sizeBits;
    }
    if (entry.flags & kCppIndexRecFlagHasAlignBits)
    {
        view.alignmentBits = entry.alignmentBits;
    }
    if (entry.flags & kCppIndexRecFlagHasOdrHash)
    {
        view.odrHash = entry.odrHash;
    }
    view.fieldCount = entry.fieldCount;
    view.methodCount = entry.methodCount;
    view.flags = entry.flags;
    return view;
}

bool CppHeaderIndexReader::readRecordDetail(std::size_t index, CppHeaderRecordDetail& out) const
{
    out = CppHeaderRecordDetail{};
    const auto* hdr = header();
    if (!hdr)
    {
        return false;
    }
    const auto& sumDesc = hdr->sections[static_cast<std::size_t>(CppHeaderIndexSection::RecordSummaryTable)];
    if (index >= sumDesc.count)
    {
        return false;
    }
    const auto& entry = reinterpret_cast<const CppHeaderRecordSummaryEntry*>(data_ + sumDesc.offset)[index];

    std::size_t blobSecSize = 0;
    const auto* blobSec = sectionBytes(CppHeaderIndexSection::RecordDetailBlob, blobSecSize);
    if (!checkRange(entry.detailOffset, entry.detailSize, blobSecSize))
    {
        return false;
    }

    const auto nameSv = stringAt(entry.nameStrOffset);
    const auto qualSv = stringAt(entry.qualifiedNameStrOffset);
    if (!nameSv || !qualSv)
    {
        return false;
    }

    auto& r = out.record;
    r.name.assign(nameSv->data(), nameSv->size());
    r.qualifiedName.assign(qualSv->data(), qualSv->size());
    if (entry.clangUsrStrOffset != kCppHeaderIndexInvalidString)
    {
        const auto usrSv = stringAt(entry.clangUsrStrOffset);
        if (!usrSv)
        {
            return false;
        }
        r.clangUsr.emplace(usrSv->data(), usrSv->size());
    }
    r.kind = static_cast<CppRecordKind>(entry.kindAndAccess & 0xFFFFU);
    r.access = static_cast<CppAccess>((entry.kindAndAccess >> 16) & 0xFFFFU);
    r.complete = (entry.flags & kCppIndexRecFlagComplete) != 0;
    r.isCxx = (entry.flags & kCppIndexRecFlagIsCxx) != 0;
    r.anonymousContext = (entry.flags & kCppIndexRecFlagAnonymousContext) != 0;
    r.specializationContext = (entry.flags & kCppIndexRecFlagSpecializationContext) != 0;
    if (entry.flags & kCppIndexRecFlagHasSizeBits)
    {
        r.sizeBits = entry.sizeBits;
    }
    if (entry.flags & kCppIndexRecFlagHasAlignBits)
    {
        r.alignmentBits = entry.alignmentBits;
    }
    if (entry.flags & kCppIndexRecFlagHasOdrHash)
    {
        r.odrHash = entry.odrHash;
    }
    r.hasVirtualBases = (entry.flags & kCppIndexRecFlagHasVirtualBases) != 0;
    r.hasConstructorTemplates = (entry.flags & kCppIndexRecFlagHasCtorTemplates) != 0;
    r.isAnonymousCInternal = (entry.flags & kCppIndexRecFlagIsAnonymousCInternal) != 0;
    out.extra.hasMemberTemplates = (entry.flags & kCppIndexRecFlagHasMemberTemplates) != 0;

    BlobReader br(*this, blobSec + entry.detailOffset, static_cast<std::size_t>(entry.detailSize));
    if (!br.readStrVec(r.namespaceSegments) || !br.readStrVec(r.containingRecords))
    {
        return false;
    }

    std::uint8_t hasImplicit = 0;
    if (!br.readU8(hasImplicit))
    {
        return false;
    }
    if (hasImplicit)
    {
        std::uint8_t mask = 0;
        if (!br.readU8(mask))
        {
            return false;
        }
        r.implicitLifetimeMembers =
            CppImplicitLifetimeMembers{(mask & 1U) != 0, (mask & 2U) != 0, (mask & 4U) != 0, (mask & 8U) != 0};
    }

    if (!br.readOptSourcePoint(r.location))
    {
        return false;
    }

    std::uint8_t hasProv = 0;
    if (!br.readU8(hasProv))
    {
        return false;
    }
    if (hasProv)
    {
        std::uint32_t pathOff = 0, byteOff = 0;
        std::string sha;
        if (!br.readU32(pathOff) || !br.readStr(sha) || !br.readU32(byteOff))
        {
            return false;
        }
        auto provenancePath = sourcePathAt(pathOff); // AB0 T227
        if (!provenancePath)
        {
            return false;
        }
        r.sourceProvenance =
            CppRecordDeclaration::SourceProvenance{std::move(*provenancePath), std::move(sha), byteOff};
    }

    std::uint32_t baseCount = 0;
    if (!br.readU32(baseCount))
    {
        return false;
    }
    r.bases.resize(baseCount);
    for (std::uint32_t i = 0; i < baseCount; ++i)
    {
        std::uint8_t access = 0, bFlags = 0;
        if (!br.readCppType(r.bases[i].type) || !br.readU8(access) || !br.readU8(bFlags))
        {
            return false;
        }
        r.bases[i].access = static_cast<CppAccess>(access);
        r.bases[i].isVirtual = (bFlags & 1U) != 0;
        if (bFlags & 2U)
        {
            std::uint64_t off = 0;
            if (!br.readU64(off))
            {
                return false;
            }
            r.bases[i].offsetBits = off;
        }
    }

    std::uint32_t upcastCount = 0;
    if (!br.readU32(upcastCount))
    {
        return false;
    }
    r.upcasts.resize(upcastCount);
    for (std::uint32_t i = 0; i < upcastCount; ++i)
    {
        if (!br.readStr(r.upcasts[i].baseClangUsr) || !br.readU64(r.upcasts[i].offsetBytes))
        {
            return false;
        }
    }

    std::uint32_t fieldCount = 0;
    if (!br.readU32(fieldCount))
    {
        return false;
    }
    r.fields.resize(fieldCount);
    for (std::uint32_t i = 0; i < fieldCount; ++i)
    {
        if (!br.readRecordField(r.fields[i]))
        {
            return false;
        }
    }

    std::uint32_t sfCount = 0;
    if (!br.readU32(sfCount))
    {
        return false;
    }
    r.staticFields.resize(sfCount);
    for (std::uint32_t i = 0; i < sfCount; ++i)
    {
        auto& sf = r.staticFields[i];
        std::uint8_t access = 0, sfFlags = 0;
        if (!br.readStr(sf.name) || !br.readCppType(sf.type) || !br.readU8(access) || !br.readU8(sfFlags) ||
            !br.readOptStr(sf.externalSymbol) || !br.readOptStr(sf.clangUsr))
        {
            return false;
        }
        sf.access = static_cast<CppAccess>(access);
        sf.threadLocal = (sfFlags & 1U) != 0;
        sf.cppTlsOnDemand = (sfFlags & 2U) != 0;
        sf.dllImport = (sfFlags & 4U) != 0;
        if ((sfFlags & 8U) != 0)
        {
            std::uint8_t cKind = 0, bVal = 0;
            std::uint64_t intBits = 0, dblBits = 0;
            if (!br.readU8(cKind) || !br.readU64(intBits) || !br.readU64(dblBits) || !br.readU8(bVal))
            {
                return false;
            }
            CppConstantValue cv;
            cv.kind = static_cast<CppConstantValue::Kind>(cKind);
            cv.integerBits = intBits;
            std::memcpy(&cv.floating, &dblBits, sizeof(cv.floating));
            cv.boolean = bVal != 0;
            sf.constantValue = cv;
        }
    }

    std::uint32_t methodCount = 0;
    if (!br.readU32(methodCount))
    {
        return false;
    }
    r.methods.resize(methodCount);
    for (std::uint32_t i = 0; i < methodCount; ++i)
    {
        if (!br.readMethodDeclaration(r.methods[i]))
        {
            return false;
        }
    }

    std::uint32_t dcCount = 0;
    if (!br.readU32(dcCount))
    {
        return false;
    }
    r.deducedConstructors.resize(dcCount);
    for (std::uint32_t i = 0; i < dcCount; ++i)
    {
        if (!br.readMethodDeclaration(r.deducedConstructors[i]))
        {
            return false;
        }
    }

    std::uint32_t anonCount = 0;
    if (!br.readU32(anonCount))
    {
        return false;
    }
    r.anonymousCRecords.resize(anonCount);
    for (std::uint32_t i = 0; i < anonCount; ++i)
    {
        auto& a = r.anonymousCRecords[i];
        std::uint32_t cpCount = 0;
        if (!br.readU32(cpCount))
        {
            return false;
        }
        a.carrierPath.resize(cpCount);
        for (std::uint32_t j = 0; j < cpCount; ++j)
        {
            std::uint64_t idx = 0;
            if (!br.readU64(idx))
            {
                return false;
            }
            a.carrierPath[j] = static_cast<std::size_t>(idx);
        }
        std::uint8_t aKind = 0;
        if (!br.readU8(aKind) || !br.readU64(a.sizeBits) || !br.readU64(a.alignmentBits))
        {
            return false;
        }
        a.kind = static_cast<CppRecordKind>(aKind);
        std::uint32_t afCount = 0;
        if (!br.readU32(afCount))
        {
            return false;
        }
        a.fields.resize(afCount);
        for (std::uint32_t j = 0; j < afCount; ++j)
        {
            if (!br.readRecordField(a.fields[j]))
            {
                return false;
            }
        }
        if (!br.readStr(a.memberName))
        {
            return false;
        }
        std::uint32_t sibCount = 0;
        if (!br.readU32(sibCount))
        {
            return false;
        }
        a.siblingMemberIndices.resize(sibCount);
        for (std::uint32_t j = 0; j < sibCount; ++j)
        {
            std::uint64_t idx = 0;
            if (!br.readU64(idx))
            {
                return false;
            }
            a.siblingMemberIndices[j] = static_cast<std::size_t>(idx);
        }
    }

    std::uint8_t hasVt = 0;
    if (!br.readU8(hasVt))
    {
        return false;
    }
    if (hasVt)
    {
        std::uint8_t vt = 0;
        if (!br.readU8(vt))
        {
            return false;
        }
        r.valueTraits = CppRecordValueTraits{(vt & (1U << 0)) != 0, (vt & (1U << 1)) != 0, (vt & (1U << 2)) != 0,
                                             (vt & (1U << 3)) != 0, (vt & (1U << 4)) != 0, (vt & (1U << 5)) != 0,
                                             (vt & (1U << 6)) != 0};
    }

    std::uint8_t indRet = 0;
    if (!br.readU8(indRet))
    {
        return false;
    }
    if (indRet == 1U)
    {
        r.indirectReturn = false;
    }
    else if (indRet == 2U)
    {
        r.indirectReturn = true;
    }

    std::uint8_t hasVo = 0;
    if (!br.readU8(hasVo))
    {
        return false;
    }
    if (hasVo)
    {
        CppRecordValueOperations vo;
        if (!br.readSpecialMemberSelection(vo.copyFromConst) || !br.readSpecialMemberSelection(vo.copyFromMutable) ||
            !br.readSpecialMemberSelection(vo.destructor) || !br.readSpecialMemberSelection(vo.defaultConstructor) ||
            !br.readSpecialMemberSelection(vo.assignFromConst) ||
            !br.readSpecialMemberSelection(vo.assignFromMutable) || !br.readOptStr(vo.clangUsr))
        {
            return false;
        }
        std::uint8_t hasRvalueConstructor = 0;
        if (!br.readU8(hasRvalueConstructor) || hasRvalueConstructor > 1)
        {
            return false;
        }
        if (hasRvalueConstructor)
        {
            CppSpecialMemberSelection selection;
            if (!br.readSpecialMemberSelection(selection))
            {
                return false;
            }
            vo.constructFromRvalue = selection;
        }
        out.extra.valueOperations = std::move(vo);
    }

    std::uint8_t hasIld = 0;
    if (!br.readU8(hasIld))
    {
        return false;
    }
    if (hasIld)
    {
        std::uint32_t count = 0;
        if (!br.readU32(count))
        {
            return false;
        }
        std::vector<CppImplicitLifetimeDeclaration> list;
        list.reserve(count);
        for (std::uint32_t i = 0; i < count; ++i)
        {
            std::uint8_t kind = 0, access = 0, exc = 0, dFlags = 0;
            std::string canonical;
            if (!br.readU8(kind) || !br.readU8(access) || !br.readU8(exc) || !br.readU8(dFlags) ||
                !br.readStr(canonical))
            {
                return false;
            }
            std::uint32_t pCount = 0;
            if (!br.readU32(pCount))
            {
                return false;
            }
            std::vector<CppFunctionParameter> params(pCount);
            for (std::uint32_t j = 0; j < pCount; ++j)
            {
                if (!br.readFunctionParameter(params[j]))
                {
                    return false;
                }
            }
            std::optional<std::string> abiSym;
            if (!br.readOptStr(abiSym))
            {
                return false;
            }
            list.push_back(CppImplicitLifetimeDeclaration{
                static_cast<CppImplicitLifetimeKind>(kind), std::move(canonical), std::move(params),
                static_cast<CppAccess>(access), (dFlags & 1U) != 0, (dFlags & 2U) != 0,
                static_cast<CppExceptionSpecification>(exc), std::move(abiSym), (dFlags & 4U) != 0});
        }
        out.extra.implicitLifetimeDeclarations = std::move(list);
    }

    std::uint8_t replayFlags = 0;
    if (!br.readU8(replayFlags))
    {
        return false;
    }
    if (replayFlags & (1U << 0))
    {
        out.extra.cPlainReplaySyntax = (replayFlags & (1U << 1)) != 0;
    }
    if (replayFlags & (1U << 2))
    {
        out.extra.cppPlainReplaySyntax = (replayFlags & (1U << 3)) != 0;
    }
    if (replayFlags & (1U << 4))
    {
        out.extra.cPackedReplaySyntax = (replayFlags & (1U << 5)) != 0;
    }

    return br.ok();
}

std::optional<std::size_t> CppHeaderIndexReader::findUniqueRecordIndex(std::string_view nameOrUsr) const
{
    if (!isOpen() || nameOrUsr.empty())
    {
        return std::nullopt;
    }
    // Fast path: probe NameHashIndex for records matching `nameOrUsr`.
    const auto hits = lookupName(nameOrUsr);
    std::optional<std::size_t> found;
    for (const auto& hit : hits)
    {
        if (hit.kind != CppIndexNameKind::Record)
        {
            continue;
        }
        if (!found)
        {
            found = hit.targetIndex;
        }
        else if (*found != hit.targetIndex)
        {
            return std::nullopt; // Ambiguous
        }
    }
    if (found)
    {
        return found;
    }

    // Fallback: match by Clang USR across RecordSummaryTable.
    const auto count = recordCount();
    for (std::size_t i = 0; i < count; ++i)
    {
        const auto sum = readRecordSummary(i);
        if (sum && sum->clangUsr && *sum->clangUsr == nameOrUsr)
        {
            if (!found)
            {
                found = i;
            }
            else
            {
                return std::nullopt;
            }
        }
    }
    return found;
}

std::size_t CppHeaderIndexReader::functionCount() const noexcept
{
    if (!isOpen())
    {
        return 0;
    }
    std::size_t secSize = 0;
    const auto* sec = sectionBytes(CppHeaderIndexSection::FunctionTable, secSize);
    const auto* sub = reinterpret_cast<const CppHeaderFunctionSectionHeader*>(sec);
    return static_cast<std::size_t>(sub->summaryCount);
}

bool CppHeaderIndexReader::readFunctionDetail(std::size_t index, CppFunctionDeclaration& out) const
{
    out = CppFunctionDeclaration{};
    if (!isOpen())
    {
        return false;
    }
    std::size_t secSize = 0;
    const auto* sec = sectionBytes(CppHeaderIndexSection::FunctionTable, secSize);
    const auto* sub = reinterpret_cast<const CppHeaderFunctionSectionHeader*>(sec);
    if (index >= sub->summaryCount)
    {
        return false;
    }
    const auto* summaries = reinterpret_cast<const CppHeaderFunctionSummaryEntry*>(sec + sub->summaryOffset);
    const auto& entry = summaries[index];
    if (!checkRange(entry.detailOffset, entry.detailSize, sub->detailBlobSize))
    {
        return false;
    }

    BlobReader br(*this, sec + sub->detailBlobOffset + entry.detailOffset, static_cast<std::size_t>(entry.detailSize));
    std::uint8_t linkage = 0;
    if (!br.readStr(out.name) || !br.readStr(out.qualifiedName) || !br.readStr(out.canonicalFunctionType) ||
        !br.readStr(out.callingConvention) || !br.readU8(linkage) || !br.readStr(out.returnTypeSpelling) ||
        !br.readStr(out.canonicalReturnTypeSpelling) || !br.readCppType(out.returnType))
    {
        return false;
    }
    out.languageLinkage = static_cast<CppLanguageLinkage>(linkage);

    std::uint32_t pCount = 0;
    if (!br.readU32(pCount))
    {
        return false;
    }
    out.parameters.resize(pCount);
    for (std::uint32_t i = 0; i < pCount; ++i)
    {
        if (!br.readFunctionParameter(out.parameters[i]))
        {
            return false;
        }
    }

    std::uint32_t dFlags = 0;
    if (!br.readU32(dFlags))
    {
        return false;
    }
    out.variadic = (dFlags & (1U << 0)) != 0;
    out.externalLinkage = (dFlags & (1U << 1)) != 0;
    out.isNonThrowing = (dFlags & (1U << 2)) != 0;
    out.dllImport = (dFlags & (1U << 3)) != 0;
    out.returnsTwice = (dFlags & (1U << 4)) != 0;
    out.hasPrototype = (dFlags & (1U << 5)) != 0;
    out.isCStaticInlineDefinition = (dFlags & (1U << 6)) != 0;
    out.cppInternalDefinition = (dFlags & (1U << 7)) != 0;
    out.templateSpecialization = (dFlags & (1U << 8)) != 0;
    out.isDeleted = (dFlags & (1U << 9)) != 0;
    out.cppFactoryResult = (dFlags & (1U << 10)) != 0;
    out.cppMemberTemplate = (dFlags & (1U << 11)) != 0;
    out.cppByValueDirectDllImport = (dFlags & (1U << 12)) != 0;
    out.cppInaccessibleAssignment = (dFlags & (1U << 14)) != 0;

    if (!br.readOptStr(out.externalSymbol) || !br.readOptSourcePoint(out.location) ||
        !br.readStrVec(out.alternateQualifiedNames) || !br.readOptStr(out.clangUsr) || !br.readStr(out.cMacroWrapper) ||
        !br.readOptStr(out.cppMemberTemplateOwnerUsr) || !br.readOptStr(out.cppByValueDirectSymbol))
    {
        return false;
    }

    if (dFlags & (1U << 13))
    {
        auto plan = std::make_shared<abi_plan::Plan>();
        if (!br.readAbiPlan(*plan))
        {
            return false;
        }
        out.abiPlan = std::move(plan);
    }
    return br.ok();
}

std::vector<CppFunctionDeclaration> CppHeaderIndexReader::lookupFunctionsByName(std::string_view name) const
{
    std::vector<CppFunctionDeclaration> result;
    if (!isOpen() || name.empty())
    {
        return result;
    }
    std::size_t secSize = 0;
    const auto* sec = sectionBytes(CppHeaderIndexSection::FunctionTable, secSize);
    const auto* sub = reinterpret_cast<const CppHeaderFunctionSectionHeader*>(sec);
    if (sub->bucketCount == 0)
    {
        return result;
    }
    const auto* buckets = reinterpret_cast<const CppHeaderFunctionHashBucket*>(sec + sub->bucketOffset);
    const auto* overloads = reinterpret_cast<const std::uint32_t*>(sec + sub->overloadListOffset);

    const std::uint64_t hash = cppHeaderIndexFnv1a64(name);
    const std::size_t mask = static_cast<std::size_t>(sub->bucketCount - 1);
    std::size_t slot = static_cast<std::size_t>(hash) & mask;
    for (std::size_t probed = 0; probed < sub->bucketCount; ++probed)
    {
        const auto& b = buckets[slot];
        if (b.groupStart == kCppHeaderIndexInvalidIndex)
        {
            break;
        }
        if (b.nameHash == hash)
        {
            if (const auto sv = stringAt(b.nameStrOffset); sv && *sv == name)
            {
                if (checkRange(b.groupStart, b.groupCount, sub->overloadListCount))
                {
                    result.reserve(b.groupCount);
                    for (std::uint32_t i = 0; i < b.groupCount; ++i)
                    {
                        CppFunctionDeclaration fn;
                        if (readFunctionDetail(overloads[b.groupStart + i], fn))
                        {
                            result.push_back(std::move(fn));
                        }
                    }
                }
                break;
            }
        }
        slot = (slot + 1) & mask;
    }
    return result;
}

std::vector<CppNamespaceDeclaration> CppHeaderIndexReader::readAllNamespaces() const
{
    std::vector<CppNamespaceDeclaration> result;
    const auto* hdr = header();
    if (!hdr)
    {
        return result;
    }
    const auto& desc = hdr->sections[static_cast<std::size_t>(CppHeaderIndexSection::NamespaceTable)];
    const auto* entries = reinterpret_cast<const CppHeaderNamespaceEntry*>(data_ + desc.offset);
    result.reserve(static_cast<std::size_t>(desc.count));
    for (std::uint64_t i = 0; i < desc.count; ++i)
    {
        const auto& e = entries[i];
        const auto qsv = stringAt(e.qualifiedNameStrOffset);
        if (!qsv)
        {
            continue;
        }
        CppNamespaceDeclaration ns;
        ns.qualifiedName.assign(qsv->data(), qsv->size());
        ns.isInline = (e.flags & kCppIndexNsFlagInline) != 0;
        ns.isAnonymous = (e.flags & kCppIndexNsFlagAnonymous) != 0;
        ns.insideAnonymous = (e.flags & kCppIndexNsFlagInsideAnonymous) != 0;
        if (e.clangUsrStrOffset != kCppHeaderIndexInvalidString)
        {
            if (const auto usv = stringAt(e.clangUsrStrOffset))
            {
                ns.clangUsr.emplace(usv->data(), usv->size());
            }
        }
        if (e.flags & kCppIndexNsFlagHasLocation)
        {
            if (auto file = sourcePathAt(e.locationFileStrOffset)) // AB0 T227
            {
                ns.location = CppSourcePoint{std::move(*file), e.locationLine, e.locationColumn};
            }
        }
        result.push_back(std::move(ns));
    }
    return result;
}

std::vector<CppTypeAliasDeclaration> CppHeaderIndexReader::readAllTypeAliases() const
{
    std::vector<CppTypeAliasDeclaration> result;
    if (!isOpen())
    {
        return result;
    }
    std::size_t secSize = 0;
    const auto* sec = sectionBytes(CppHeaderIndexSection::TypeAliasTable, secSize);
    const auto* sub = reinterpret_cast<const CppHeaderTypeAliasSectionHeader*>(sec);
    const auto* entries = reinterpret_cast<const CppHeaderTypeAliasEntry*>(sec + sub->entriesOffset);
    result.reserve(static_cast<std::size_t>(sub->entryCount));
    for (std::uint64_t i = 0; i < sub->entryCount; ++i)
    {
        const auto& e = entries[i];
        const auto nsv = stringAt(e.nameStrOffset);
        const auto qsv = stringAt(e.qualifiedNameStrOffset);
        if (!nsv || !qsv || !checkRange(e.detailOffset, e.detailSize, sub->detailBlobSize))
        {
            continue;
        }
        CppTypeAliasDeclaration alias;
        alias.name.assign(nsv->data(), nsv->size());
        alias.qualifiedName.assign(qsv->data(), qsv->size());
        alias.insideAnonymousNamespace = (e.flags & kCppIndexAliasFlagInsideAnonymousNs) != 0;
        if (e.clangUsrStrOffset != kCppHeaderIndexInvalidString)
        {
            if (const auto usv = stringAt(e.clangUsrStrOffset))
            {
                alias.clangUsr.emplace(usv->data(), usv->size());
            }
        }
        if (e.flags & kCppIndexAliasFlagHasLocation)
        {
            if (auto file = sourcePathAt(e.locationFileStrOffset)) // AB0 T227
            {
                alias.location = CppSourcePoint{std::move(*file), e.locationLine, e.locationColumn};
            }
        }
        BlobReader br(*this, sec + sub->detailBlobOffset + e.detailOffset, static_cast<std::size_t>(e.detailSize));
        if (!br.readCppType(alias.underlyingType))
        {
            continue;
        }
        if (e.flags & kCppIndexAliasFlagHasAbiPlan)
        {
            auto plan = std::make_shared<abi_plan::Plan>();
            if (!br.readAbiPlan(*plan))
            {
                continue;
            }
            alias.abiPlan = std::move(plan);
        }
        result.push_back(std::move(alias));
    }
    return result;
}

std::vector<CppEnumDeclaration> CppHeaderIndexReader::readAllEnums() const
{
    std::vector<CppEnumDeclaration> result;
    if (!isOpen())
    {
        return result;
    }
    std::size_t secSize = 0;
    const auto* sec = sectionBytes(CppHeaderIndexSection::EnumTable, secSize);
    const auto* sub = reinterpret_cast<const CppHeaderEnumSectionHeader*>(sec);
    const auto* entries = reinterpret_cast<const CppHeaderEnumSummaryEntry*>(sec + sub->summaryTableOffset);
    result.reserve(static_cast<std::size_t>(sub->summaryCount));
    for (std::uint64_t i = 0; i < sub->summaryCount; ++i)
    {
        const auto& e = entries[i];
        const auto nsv = stringAt(e.nameStrOffset);
        const auto qsv = stringAt(e.qualifiedNameStrOffset);
        if (!nsv || !qsv || !checkRange(e.detailOffset, e.detailSize, sub->detailBlobSize))
        {
            continue;
        }
        CppEnumDeclaration decl;
        decl.name.assign(nsv->data(), nsv->size());
        decl.qualifiedName.assign(qsv->data(), qsv->size());
        decl.complete = (e.flags & kCppIndexEnumFlagComplete) != 0;
        decl.scoped = (e.flags & kCppIndexEnumFlagScoped) != 0;
        decl.isCxx = (e.flags & kCppIndexEnumFlagIsCxx) != 0;
        decl.access = static_cast<CppAccess>(e.access);
        if (e.flags & kCppIndexEnumFlagHasSizeBits)
        {
            decl.sizeBits = e.sizeBits;
        }
        if (e.flags & kCppIndexEnumFlagHasAlignBits)
        {
            decl.alignmentBits = e.alignmentBits;
        }
        if (e.clangUsrStrOffset != kCppHeaderIndexInvalidString)
        {
            if (const auto usv = stringAt(e.clangUsrStrOffset))
            {
                decl.clangUsr.emplace(usv->data(), usv->size());
            }
        }

        BlobReader br(*this, sec + sub->detailBlobOffset + e.detailOffset, static_cast<std::size_t>(e.detailSize));
        if (!br.readOptSourcePoint(decl.location))
        {
            continue;
        }
        if (e.flags & kCppIndexEnumFlagHasUnderlyingType)
        {
            CppType ut;
            if (!br.readCppType(ut))
            {
                continue;
            }
            decl.underlyingType = std::move(ut);
        }
        if (!br.readStrVec(decl.containingRecords))
        {
            continue;
        }
        std::uint8_t hasProv = 0;
        if (!br.readU8(hasProv))
        {
            continue;
        }
        if (hasProv)
        {
            std::uint32_t pathOff = 0, byteOff = 0;
            std::string sha;
            if (!br.readU32(pathOff) || !br.readStr(sha) || !br.readU32(byteOff))
            {
                continue;
            }
            auto provenancePath = sourcePathAt(pathOff); // AB0 T227
            if (!provenancePath)
            {
                continue;
            }
            decl.sourceProvenance =
                CppEnumDeclaration::SourceProvenance{std::move(*provenancePath), std::move(sha), byteOff};
        }
        std::uint32_t enumCount = 0;
        if (!br.readU32(enumCount))
        {
            continue;
        }
        decl.enumerators.resize(enumCount);
        bool ok = true;
        for (std::uint32_t j = 0; j < enumCount; ++j)
        {
            auto& ev = decl.enumerators[j];
            std::uint8_t isUnsigned = 0;
            if (!br.readStr(ev.name) || !br.readStr(ev.decimalValue) || !br.readU32(ev.valueBits) ||
                !br.readU8(isUnsigned) || !br.readOptSourcePoint(ev.location) || !br.readCppType(ev.valueType) ||
                !br.readOptStr(ev.clangUsr))
            {
                ok = false;
                break;
            }
            ev.valueIsUnsigned = isUnsigned != 0;
        }
        if (!ok)
        {
            continue;
        }
        result.push_back(std::move(decl));
    }
    return result;
}

std::vector<CppRecordDeclaration> CppHeaderIndexReader::readAllRecords() const
{
    const auto count = recordCount();
    std::vector<CppRecordDeclaration> result;
    result.reserve(count);
    for (std::size_t i = 0; i < count; ++i)
    {
        CppHeaderRecordDetail detail;
        if (readRecordDetail(i, detail))
        {
            result.push_back(std::move(detail.record));
        }
    }
    return result;
}

std::vector<CppFunctionDeclaration> CppHeaderIndexReader::readAllFreeFunctions() const
{
    const auto count = functionCount();
    std::vector<CppFunctionDeclaration> result;
    result.reserve(count);
    for (std::size_t i = 0; i < count; ++i)
    {
        CppFunctionDeclaration fn;
        if (readFunctionDetail(i, fn))
        {
            result.push_back(std::move(fn));
        }
    }
    return result;
}

std::vector<CppGlobalDeclaration> CppHeaderIndexReader::readAllGlobals() const
{
    std::vector<CppGlobalDeclaration> result;
    if (!isOpen())
    {
        return result;
    }
    std::size_t secSize = 0;
    const auto* sec = sectionBytes(CppHeaderIndexSection::GlobalAndMacroTable, secSize);
    const auto* sub = reinterpret_cast<const CppHeaderGlobalSectionHeader*>(sec);
    const auto* entries = reinterpret_cast<const CppHeaderGlobalEntry*>(sec + sub->globalEntriesOffset);
    result.reserve(static_cast<std::size_t>(sub->globalCount));
    for (std::uint64_t i = 0; i < sub->globalCount; ++i)
    {
        const auto& e = entries[i];
        const auto nsv = stringAt(e.nameStrOffset);
        const auto qsv = stringAt(e.qualifiedNameStrOffset);
        if (!nsv || !qsv || !checkRange(e.detailOffset, e.detailSize, sub->globalDetailBlobSize))
        {
            continue;
        }
        CppGlobalDeclaration g;
        g.name.assign(nsv->data(), nsv->size());
        g.qualifiedName.assign(qsv->data(), qsv->size());
        g.externalLinkage = (e.flags & kCppIndexGlobalFlagExternalLinkage) != 0;
        g.threadLocal = (e.flags & kCppIndexGlobalFlagThreadLocal) != 0;
        g.cppTlsOnDemand = (e.flags & kCppIndexGlobalFlagCppTlsOnDemand) != 0;
        g.dllImport = (e.flags & kCppIndexGlobalFlagDllImport) != 0;
        g.macro = (e.flags & kCppIndexGlobalFlagMacro) != 0;
        if (e.externalSymbolStrOffset != kCppHeaderIndexInvalidString)
        {
            if (const auto ssv = stringAt(e.externalSymbolStrOffset))
            {
                g.externalSymbol.emplace(ssv->data(), ssv->size());
            }
        }
        if (e.clangUsrStrOffset != kCppHeaderIndexInvalidString)
        {
            if (const auto usv = stringAt(e.clangUsrStrOffset))
            {
                g.clangUsr.emplace(usv->data(), usv->size());
            }
        }

        BlobReader br(*this, sec + sub->globalDetailBlobOffset + e.detailOffset,
                      static_cast<std::size_t>(e.detailSize));
        if (!br.readCppType(g.type) || !br.readOptSourcePoint(g.location))
        {
            continue;
        }
        std::uint8_t hasAlign = 0;
        if (!br.readU8(hasAlign))
        {
            continue;
        }
        if (hasAlign)
        {
            std::uint64_t alignBits = 0;
            if (!br.readU64(alignBits))
            {
                continue;
            }
            g.declarationAlignmentBits = alignBits;
        }
        if (e.flags & kCppIndexGlobalFlagHasConstantValue)
        {
            std::uint8_t kind = 0, bVal = 0;
            std::uint64_t intBits = 0, dblBits = 0;
            if (!br.readU8(kind) || !br.readU64(intBits) || !br.readU64(dblBits) || !br.readU8(bVal))
            {
                continue;
            }
            CppConstantValue cv;
            cv.kind = static_cast<CppConstantValue::Kind>(kind);
            cv.integerBits = intBits;
            std::memcpy(&cv.floating, &dblBits, sizeof(cv.floating));
            cv.boolean = bVal != 0;
            g.constantValue = cv;
        }
        if (!br.readStr(g.cMacroStorage) || !br.readStr(g.cMacroAccessor))
        {
            continue;
        }
        result.push_back(std::move(g));
    }
    return result;
}

std::vector<CppMacroName> CppHeaderIndexReader::readAllMacros() const
{
    std::vector<CppMacroName> result;
    if (!isOpen())
    {
        return result;
    }
    std::size_t secSize = 0;
    const auto* sec = sectionBytes(CppHeaderIndexSection::GlobalAndMacroTable, secSize);
    const auto* sub = reinterpret_cast<const CppHeaderGlobalSectionHeader*>(sec);
    BlobReader br(*this, sec + sub->macroBlobOffset, static_cast<std::size_t>(sub->macroBlobSize));
    std::uint32_t count = 0;
    if (!br.readU32(count))
    {
        return result;
    }
    result.reserve(count);
    for (std::uint32_t i = 0; i < count; ++i)
    {
        CppMacroName m;
        std::uint8_t mFlags = 0;
        std::uint32_t tpCount = 0;
        std::uint64_t argListCount = 0;
        if (!br.readStr(m.name) || !br.readU8(mFlags) || !br.readU32(tpCount))
        {
            break;
        }
        m.functionLike = (mFlags & 1U) != 0;
        m.constant = (mFlags & 2U) != 0;
        m.tokenParameters.resize(tpCount);
        bool ok = true;
        for (std::uint32_t j = 0; j < tpCount; ++j)
        {
            std::uint32_t tp = 0;
            if (!br.readU32(tp))
            {
                ok = false;
                break;
            }
            m.tokenParameters[j] = tp;
        }
        if (!ok || !br.readU64(argListCount) || !br.readStrVec(m.braceInitializerTypes))
        {
            break;
        }
        m.argumentListCount = static_cast<std::size_t>(argListCount);
        result.push_back(std::move(m));
    }
    return result;
}

std::vector<CppTemplateName> CppHeaderIndexReader::readAllTemplates() const
{
    std::vector<CppTemplateName> result;
    const auto* hdr = header();
    if (!hdr)
    {
        return result;
    }
    const auto& desc = hdr->sections[static_cast<std::size_t>(CppHeaderIndexSection::TemplateSummaryTable)];
    const auto* entries = reinterpret_cast<const CppHeaderTemplateSummaryEntry*>(data_ + desc.offset);
    result.reserve(static_cast<std::size_t>(desc.count));
    for (std::uint64_t i = 0; i < desc.count; ++i)
    {
        const auto sv = stringAt(entries[i].qualifiedNameStrOffset);
        if (!sv)
        {
            continue;
        }
        result.push_back(CppTemplateName{std::string(*sv), (entries[i].flags & kCppIndexTemplateFlagFunction) != 0});
    }
    return result;
}

bool CppHeaderIndexReader::readSessionMetadata(CppHeaderIndexSessionMetadata& out) const
{
    out = CppHeaderIndexSessionMetadata{};
    const auto* hdr = header();
    if (!hdr)
    {
        return false;
    }
    if (hdr->flags & kCppIndexHeaderFlagHasTopLevelDeclCount)
    {
        out.topLevelDeclarationCount = static_cast<std::size_t>(hdr->topLevelDeclarationCount);
    }
    if (hdr->flags & kCppIndexHeaderFlagHasMsVolatileSemantics)
    {
        out.microsoftVolatileSemantics = (hdr->flags & kCppIndexHeaderFlagMsVolatileSemanticsValue) != 0;
    }
    if (hdr->flags & kCppIndexHeaderFlagHasPreprocessingFingerprint)
    {
        basic::Sha256Digest fp{};
        std::memcpy(fp.data(), hdr->preprocessingFingerprint, 32);
        out.preprocessingFingerprint = fp;
    }
    out.hasVariableTemplates = (hdr->flags & kCppIndexHeaderFlagHasVariableTemplates) != 0;

    std::size_t secSize = 0;
    const auto* sec = sectionBytes(CppHeaderIndexSection::GlobalAndMacroTable, secSize);
    const auto* sub = reinterpret_cast<const CppHeaderGlobalSectionHeader*>(sec);
    BlobReader br(*this, sec + sub->metadataBlobOffset, static_cast<std::size_t>(sub->metadataBlobSize));

    // AB0 T227: the writer's prefix roots come first (format 3).
    std::uint32_t rootCount = 0;
    if (!br.readU32(rootCount))
    {
        return false;
    }
    for (std::uint32_t i = 0; i < rootCount; ++i)
    {
        std::string name, root;
        if (!br.readStr(name) || !br.readStr(root))
        {
            return false;
        }
        out.sourcePathRoots.emplace_back(std::move(name), std::move(root));
    }

    std::uint32_t diagCount = 0;
    if (!br.readU32(diagCount))
    {
        return false;
    }
    out.diagnostics.resize(diagCount);
    for (std::uint32_t i = 0; i < diagCount; ++i)
    {
        if (!br.readDiagnostic(out.diagnostics[i]))
        {
            return false;
        }
    }
    if (!br.readStrVec(out.memberTemplateNames) || !br.readStrVec(out.recordsWithMemberTemplates))
    {
        return false;
    }

    auto readPairVec = [&](std::vector<std::pair<std::string, std::string>>& vec) -> bool
    {
        std::uint32_t count = 0;
        if (!br.readU32(count))
        {
            return false;
        }
        vec.reserve(count);
        for (std::uint32_t i = 0; i < count; ++i)
        {
            std::string k, v;
            if (!br.readStr(k) || !br.readStr(v))
            {
                return false;
            }
            vec.emplace_back(std::move(k), std::move(v));
        }
        return true;
    };
    return readPairVec(out.identifierMacroExpansions) && readPairVec(out.macroProvenances) &&
           readPairVec(out.functionTemplateProvenances) && br.ok();
}

void CppHeaderIndexReader::loadWriterPathRoots()
{
    writerPathRoots_.clear();
    if (!isOpen())
    {
        return;
    }
    std::size_t secSize = 0;
    const auto* sec = sectionBytes(CppHeaderIndexSection::GlobalAndMacroTable, secSize);
    if (sec == nullptr || secSize < sizeof(CppHeaderGlobalSectionHeader))
    {
        return;
    }
    const auto* sub = reinterpret_cast<const CppHeaderGlobalSectionHeader*>(sec);
    if (!checkRange(sub->metadataBlobOffset, sub->metadataBlobSize, secSize))
    {
        return;
    }
    BlobReader br(*this, sec + sub->metadataBlobOffset, static_cast<std::size_t>(sub->metadataBlobSize));
    std::uint32_t rootCount = 0;
    if (!br.readU32(rootCount))
    {
        return;
    }
    for (std::uint32_t i = 0; i < rootCount; ++i)
    {
        std::string name, root;
        if (!br.readStr(name) || !br.readStr(root))
        {
            writerPathRoots_.clear();
            return;
        }
        writerPathRoots_.emplace_back(std::move(name), std::move(root));
    }
}

void CppHeaderIndexReader::setPathTokens(const CppPathTokens& tokens)
{
    localPathRoots_.clear();
    for (const auto& [name, root] : tokens.roots())
    {
        const auto encoded = root.generic_u8string();
        localPathRoots_.emplace_back(name, std::string(reinterpret_cast<const char*>(encoded.data()), encoded.size()));
    }
}

std::optional<std::filesystem::path> CppHeaderIndexReader::sourcePathAt(std::uint32_t offset) const
{
    const auto text = stringAt(offset);
    if (!text)
    {
        return std::nullopt;
    }
    const std::size_t close = text->find('>');
    if (text->empty() || text->front() != '<' || close == std::string_view::npos)
    {
        return utf8ToPath(*text);
    }
    const std::string_view name = text->substr(1, close - 1);
    std::string_view rest = text->substr(close + 1);
    if (!rest.empty() && rest.front() == '/')
    {
        rest.remove_prefix(1);
    }
    for (const auto* table : {&localPathRoots_, &writerPathRoots_})
    {
        for (const auto& [rootName, root] : *table)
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
            return utf8ToPath(joined);
        }
    }
    return std::nullopt;
}
} // namespace nativesharp::interop
