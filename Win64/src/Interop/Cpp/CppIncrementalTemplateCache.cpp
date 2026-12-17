#include "nativesharp/Interop/CppIncrementalTemplateCache.h"
#include "nativesharp/Interop/CppHeaderIndexReader.h"
#include "nativesharp/Interop/CppHeaderIndexWriter.h"

#include <atomic>
#include <cstring>
#include <fstream>
#include <vector>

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
constexpr char kIncMagic[8] = {'N', 'S', 'C', 'P', 'P', 'I', 'N', 'C'};
// Single canonical format carrying instantiations, integer/macro constants, record specialization descriptions,
// and full semantic deltas (reusing CppHeaderIndexWriter/Reader) keyed by release+clang+options+headers.
constexpr std::uint32_t kIncVersion = 9;
std::atomic<std::uint64_t> gIncTempOrdinal{0};

void appendU8(std::vector<std::uint8_t>& out, std::uint8_t v)
{
    out.push_back(v);
}

void appendU32(std::vector<std::uint8_t>& out, std::uint32_t v)
{
    for (unsigned i = 0; i < 4; ++i)
    {
        out.push_back(static_cast<std::uint8_t>((v >> (i * 8)) & 0xFFU));
    }
}

void appendU64(std::vector<std::uint8_t>& out, std::uint64_t v)
{
    for (unsigned i = 0; i < 8; ++i)
    {
        out.push_back(static_cast<std::uint8_t>((v >> (i * 8)) & 0xFFU));
    }
}

void appendStr(std::vector<std::uint8_t>& out, std::string_view s)
{
    appendU32(out, static_cast<std::uint32_t>(s.size()));
    out.insert(out.end(), s.begin(), s.end());
}

void appendOptStr(std::vector<std::uint8_t>& out, const std::optional<std::string>& s)
{
    if (!s)
    {
        appendU8(out, 0);
        return;
    }
    appendU8(out, 1);
    appendStr(out, *s);
}

void appendStrVec(std::vector<std::uint8_t>& out, const std::vector<std::string>& vec)
{
    appendU32(out, static_cast<std::uint32_t>(vec.size()));
    for (const auto& s : vec)
    {
        appendStr(out, s);
    }
}

class Reader
{
public:
    Reader(const std::uint8_t* data, std::size_t size) noexcept : cur_(data), end_(data + size)
    {
    }

    std::size_t rem() const noexcept
    {
        return static_cast<std::size_t>(end_ - cur_);
    }

    bool u8(std::uint8_t& v) noexcept
    {
        if (rem() < 1)
        {
            return false;
        }
        v = *cur_++;
        return true;
    }

    bool u32(std::uint32_t& v) noexcept
    {
        if (rem() < 4)
        {
            return false;
        }
        v = static_cast<std::uint32_t>(cur_[0]) | (static_cast<std::uint32_t>(cur_[1]) << 8) |
            (static_cast<std::uint32_t>(cur_[2]) << 16) | (static_cast<std::uint32_t>(cur_[3]) << 24);
        cur_ += 4;
        return true;
    }

    bool u64(std::uint64_t& v) noexcept
    {
        if (rem() < 8)
        {
            return false;
        }
        v = 0;
        for (unsigned i = 0; i < 8; ++i)
        {
            v |= static_cast<std::uint64_t>(cur_[i]) << (i * 8);
        }
        cur_ += 8;
        return true;
    }

    bool bytes(std::uint8_t* dst, std::size_t n) noexcept
    {
        if (rem() < n)
        {
            return false;
        }
        if (n > 0)
        {
            std::memcpy(dst, cur_, n);
        }
        cur_ += n;
        return true;
    }

    bool str(std::string& out)
    {
        std::uint32_t len = 0;
        if (!u32(len) || rem() < len)
        {
            return false;
        }
        out.assign(reinterpret_cast<const char*>(cur_), len);
        cur_ += len;
        return true;
    }

    bool optStr(std::optional<std::string>& out)
    {
        std::uint8_t has = 0;
        if (!u8(has))
        {
            return false;
        }
        if (!has)
        {
            out.reset();
            return true;
        }
        std::string s;
        if (!str(s))
        {
            return false;
        }
        out = std::move(s);
        return true;
    }

    bool strVec(std::vector<std::string>& out)
    {
        std::uint32_t count = 0;
        if (!u32(count) || count > rem() / 4 + 1)
        {
            return false;
        }
        out.resize(count);
        for (std::uint32_t i = 0; i < count; ++i)
        {
            if (!str(out[i]))
            {
                return false;
            }
        }
        return true;
    }

private:
    const std::uint8_t* cur_ = nullptr;
    const std::uint8_t* end_ = nullptr;
};

void appendNativeStructKey(std::vector<std::uint8_t>& out, const CppNativeStruct& ns, unsigned depth);

void appendNativeParamKey(std::vector<std::uint8_t>& out, const CppNativeStructParameter& p, unsigned depth)
{
    if (depth > 16)
    {
        return;
    }
    appendStr(out, p.builtin);
    appendOptStr(out, p.recordUsr);
    appendU32(out, p.pointerDepth);
    appendU8(out, (p.reference ? 1U : 0U) | (p.constReference ? 2U : 0U) | (p.pointeeConst ? 4U : 0U));
    if (p.structure)
    {
        appendU8(out, 1);
        appendNativeStructKey(out, *p.structure, depth + 1);
    }
    else
    {
        appendU8(out, 0);
    }
}

void appendNativeStructKey(std::vector<std::uint8_t>& out, const CppNativeStruct& ns, unsigned depth)
{
    if (depth > 16)
    {
        return;
    }
    appendStr(out, ns.moduleName);
    appendStrVec(out, ns.namespaceSegments);
    appendStr(out, ns.name);
    appendU64(out, ns.alignmentBytes);
    appendU8(out, (ns.opaque ? 1U : 0U) | (ns.isClass ? 2U : 0U));
    appendU32(out, static_cast<std::uint32_t>(ns.fields.size()));
    for (const auto& f : ns.fields)
    {
        appendStr(out, f.name);
        appendStr(out, f.builtin);
        appendOptStr(out, f.recordUsr);
        appendU32(out, f.pointerDepth);
        appendU8(out, f.pointeeConst ? 1U : 0U);
        appendU32(out, static_cast<std::uint32_t>(f.arrayExtents.size()));
        for (const auto ext : f.arrayExtents)
        {
            appendU64(out, ext);
        }
        if (f.structure)
        {
            appendU8(out, 1);
            appendNativeStructKey(out, *f.structure, depth + 1);
        }
        else
        {
            appendU8(out, 0);
        }
    }
    appendU32(out, static_cast<std::uint32_t>(ns.methods.size()));
    for (const auto& m : ns.methods)
    {
        appendStr(out, m.name);
        appendU32(out, m.sourceFileId);
        appendU32(out, m.sourceOffset);
        appendStr(out, m.returnBuiltin);
        appendU8(out, m.isConst ? 1U : 0U);
        if (m.result)
        {
            appendU8(out, 1);
            appendNativeParamKey(out, *m.result, depth + 1);
        }
        else
        {
            appendU8(out, 0);
        }
        appendU32(out, static_cast<std::uint32_t>(m.parameters.size()));
        for (const auto& p : m.parameters)
        {
            appendNativeParamKey(out, p, depth + 1);
        }
    }
    appendOptStr(out, ns.baseRecordUsr);       // L-106
    appendU8(out, ns.hasDestructor ? 1U : 0U); // L-105
}

void appendTemplateArgKey(std::vector<std::uint8_t>& out, const CppTemplateArgument& arg, unsigned depth = 0)
{
    if (depth > 16)
    {
        return;
    }
    appendU8(out, static_cast<std::uint8_t>(arg.kind));
    appendStr(out, arg.builtin);
    appendOptStr(out, arg.recordUsr);
    appendStr(out, arg.recordQualifiedName);
    appendStrVec(out, arg.nestedMembers);
    appendU32(out, arg.pointerDepth);
    appendU64(out, static_cast<std::uint64_t>(arg.integral));
    appendStr(out, arg.templateName);
    appendStr(out, arg.sourceSpelling);
    const std::uint8_t flags = (arg.integralUnsigned ? 1U : 0U) | (arg.boolean ? 2U : 0U) | (arg.lvalue ? 4U : 0U) |
                               (arg.constQualified ? 8U : 0U) | (arg.token ? 16U : 0U) |
                               (arg.sideEffectFree ? 32U : 0U) | (arg.cSignedChar ? 64U : 0U) |
                               (arg.pointeeConst ? 128U : 0U);
    appendU8(out, flags);
    appendU8(out, arg.prvalue ? 1U : 0U);
    appendU32(out, static_cast<std::uint32_t>(arg.functionParts.size()));
    for (const auto& part : arg.functionParts)
    {
        appendTemplateArgKey(out, part, depth + 1);
    }
    if (arg.nativeStruct)
    {
        appendU8(out, 1);
        appendNativeStructKey(out, *arg.nativeStruct, depth + 1);
    }
    else
    {
        appendU8(out, 0);
    }
    if (arg.recordSpecialization)
    {
        appendU8(out, 1);
        appendStr(out, arg.recordSpecialization->templateName);
        appendU32(out, static_cast<std::uint32_t>(arg.recordSpecialization->arguments.size()));
        for (const auto& sub : arg.recordSpecialization->arguments)
        {
            appendTemplateArgKey(out, sub, depth + 1);
        }
    }
    else
    {
        appendU8(out, 0);
    }
}

void appendRecordSpecialization(std::vector<std::uint8_t>& out, const CppRecordSpecialization& spec,
                                unsigned depth = 0);

void appendTemplateArgFull(std::vector<std::uint8_t>& out, const CppTemplateArgument& arg, unsigned depth = 0)
{
    appendTemplateArgKey(out, arg, depth);
}

void appendRecordSpecialization(std::vector<std::uint8_t>& out, const CppRecordSpecialization& spec, unsigned depth)
{
    if (depth > 16)
    {
        appendStr(out, {});
        appendU32(out, 0);
        return;
    }
    appendStr(out, spec.templateName);
    appendU32(out, static_cast<std::uint32_t>(spec.arguments.size()));
    for (const auto& arg : spec.arguments)
    {
        appendTemplateArgFull(out, arg, depth + 1);
    }
}

bool readNativeStruct(Reader& r, CppNativeStruct& ns, unsigned depth);

bool readNativeParam(Reader& r, CppNativeStructParameter& p, unsigned depth)
{
    if (depth > 16)
    {
        return false;
    }
    std::uint8_t flags = 0, hasStruct = 0;
    if (!r.str(p.builtin) || !r.optStr(p.recordUsr) || !r.u32(p.pointerDepth) || !r.u8(flags) || !r.u8(hasStruct))
    {
        return false;
    }
    p.reference = (flags & 1U) != 0;
    p.constReference = (flags & 2U) != 0;
    p.pointeeConst = (flags & 4U) != 0;
    if (hasStruct)
    {
        auto s = std::make_shared<CppNativeStruct>();
        if (!readNativeStruct(r, *s, depth + 1))
        {
            return false;
        }
        p.structure = std::move(s);
    }
    return true;
}

bool readNativeStruct(Reader& r, CppNativeStruct& ns, unsigned depth)
{
    if (depth > 16)
    {
        return false;
    }
    std::uint8_t opaque = 0;
    std::uint32_t fieldCount = 0;
    if (!r.str(ns.moduleName) || !r.strVec(ns.namespaceSegments) || !r.str(ns.name) || !r.u64(ns.alignmentBytes) ||
        !r.u8(opaque) || !r.u32(fieldCount))
    {
        return false;
    }
    ns.opaque = (opaque & 1U) != 0;
    ns.isClass = (opaque & 2U) != 0;
    ns.fields.resize(fieldCount);
    for (std::uint32_t i = 0; i < fieldCount; ++i)
    {
        auto& f = ns.fields[i];
        std::uint8_t pConst = 0, hasStruct = 0;
        std::uint32_t extCount = 0;
        if (!r.str(f.name) || !r.str(f.builtin) || !r.optStr(f.recordUsr) || !r.u32(f.pointerDepth) || !r.u8(pConst) ||
            !r.u32(extCount))
        {
            return false;
        }
        f.pointeeConst = pConst != 0;
        f.arrayExtents.resize(extCount);
        for (std::uint32_t e = 0; e < extCount; ++e)
        {
            if (!r.u64(f.arrayExtents[e]))
            {
                return false;
            }
        }
        if (!r.u8(hasStruct))
        {
            return false;
        }
        if (hasStruct)
        {
            auto s = std::make_shared<CppNativeStruct>();
            if (!readNativeStruct(r, *s, depth + 1))
            {
                return false;
            }
            f.structure = std::move(s);
        }
    }
    std::uint32_t methCount = 0;
    if (!r.u32(methCount))
    {
        return false;
    }
    ns.methods.resize(methCount);
    for (std::uint32_t i = 0; i < methCount; ++i)
    {
        auto& m = ns.methods[i];
        std::uint8_t isConst = 0, hasRes = 0;
        std::uint32_t paramCount = 0;
        if (!r.str(m.name) || !r.u32(m.sourceFileId) || !r.u32(m.sourceOffset) || !r.str(m.returnBuiltin) ||
            !r.u8(isConst) || !r.u8(hasRes))
        {
            return false;
        }
        m.isConst = isConst != 0;
        if (hasRes)
        {
            CppNativeStructParameter res;
            if (!readNativeParam(r, res, depth + 1))
            {
                return false;
            }
            m.result = std::move(res);
        }
        if (!r.u32(paramCount))
        {
            return false;
        }
        m.parameters.resize(paramCount);
        for (std::uint32_t p = 0; p < paramCount; ++p)
        {
            if (!readNativeParam(r, m.parameters[p], depth + 1))
            {
                return false;
            }
        }
    }
    std::uint8_t hasDestructor = 0;
    if (!r.optStr(ns.baseRecordUsr) || !r.u8(hasDestructor))
    {
        return false; // L-106, L-105
    }
    ns.hasDestructor = hasDestructor != 0;
    return true;
}

bool readTemplateArgFull(Reader& r, CppTemplateArgument& arg, unsigned depth = 0)
{
    if (depth > 16)
    {
        return false;
    }
    std::uint8_t kind = 0, flags = 0, prvalueFlag = 0, hasNative = 0, hasSpec = 0;
    std::uint64_t integral = 0;
    std::uint32_t fnPartsCount = 0;
    if (!r.u8(kind) || !r.str(arg.builtin) || !r.optStr(arg.recordUsr) || !r.str(arg.recordQualifiedName) ||
        !r.strVec(arg.nestedMembers) || !r.u32(arg.pointerDepth) || !r.u64(integral) || !r.str(arg.templateName) ||
        !r.str(arg.sourceSpelling) || !r.u8(flags) || !r.u8(prvalueFlag) || !r.u32(fnPartsCount))
    {
        return false;
    }
    arg.kind = static_cast<CppTemplateArgument::Kind>(kind);
    arg.integral = static_cast<std::int64_t>(integral);
    arg.integralUnsigned = (flags & 1U) != 0;
    arg.boolean = (flags & 2U) != 0;
    arg.lvalue = (flags & 4U) != 0;
    arg.constQualified = (flags & 8U) != 0;
    arg.token = (flags & 16U) != 0;
    arg.sideEffectFree = (flags & 32U) != 0;
    arg.cSignedChar = (flags & 64U) != 0;
    arg.pointeeConst = (flags & 128U) != 0;
    arg.prvalue = prvalueFlag != 0;
    arg.functionParts.resize(fnPartsCount);
    for (std::uint32_t i = 0; i < fnPartsCount; ++i)
    {
        if (!readTemplateArgFull(r, arg.functionParts[i], depth + 1))
        {
            return false;
        }
    }
    if (!r.u8(hasNative))
    {
        return false;
    }
    if (hasNative)
    {
        auto ns = std::make_shared<CppNativeStruct>();
        if (!readNativeStruct(r, *ns, depth + 1))
        {
            return false;
        }
        arg.nativeStruct = std::move(ns);
    }
    if (!r.u8(hasSpec))
    {
        return false;
    }
    if (hasSpec)
    {
        auto spec = std::make_shared<CppRecordSpecialization>();
        std::uint32_t subCount = 0;
        if (!r.str(spec->templateName) || !r.u32(subCount))
        {
            return false;
        }
        spec->arguments.resize(subCount);
        for (std::uint32_t i = 0; i < subCount; ++i)
        {
            if (!readTemplateArgFull(r, spec->arguments[i], depth + 1))
            {
                return false;
            }
        }
        arg.recordSpecialization = std::move(spec);
    }
    return true;
}

bool readRecordSpecialization(Reader& r, CppRecordSpecialization& spec, unsigned depth = 0)
{
    if (depth > 16)
    {
        return false;
    }
    std::uint32_t argCount = 0;
    if (!r.str(spec.templateName) || !r.u32(argCount))
    {
        return false;
    }
    spec.arguments.resize(argCount);
    for (std::uint32_t i = 0; i < argCount; ++i)
    {
        if (!readTemplateArgFull(r, spec.arguments[i], depth + 1))
        {
            return false;
        }
    }
    return true;
}

void appendNativeLayout(std::vector<std::uint8_t>& out, const CppNativeStructLayout& l)
{
    appendStr(out, l.moduleName);
    appendStrVec(out, l.namespaceSegments);
    appendStr(out, l.name);
    appendU64(out, l.sizeBytes);
    appendU64(out, l.alignmentBytes);
    appendU32(out, static_cast<std::uint32_t>(l.fieldOffsets.size()));
    for (const auto off : l.fieldOffsets)
    {
        appendU64(out, off);
    }
    appendU32(out, static_cast<std::uint32_t>(l.methodSymbols.size()));
    for (const auto& [mName, pCount, mSym, fileId, offset] : l.methodSymbols)
    {
        appendStr(out, mName);
        appendU64(out, static_cast<std::uint64_t>(pCount));
        appendStr(out, mSym);
        appendU32(out, fileId);
        appendU32(out, offset);
    }
}

bool readNativeLayout(Reader& r, CppNativeStructLayout& l)
{
    if (!r.str(l.moduleName) || !r.strVec(l.namespaceSegments) || !r.str(l.name) || !r.u64(l.sizeBytes) ||
        !r.u64(l.alignmentBytes))
    {
        return false;
    }
    std::uint32_t offCount = 0;
    if (!r.u32(offCount))
    {
        return false;
    }
    l.fieldOffsets.resize(offCount);
    for (std::uint32_t k = 0; k < offCount; ++k)
    {
        if (!r.u64(l.fieldOffsets[k]))
        {
            return false;
        }
    }
    std::uint32_t methCount = 0;
    if (!r.u32(methCount))
    {
        return false;
    }
    l.methodSymbols.reserve(methCount);
    for (std::uint32_t k = 0; k < methCount; ++k)
    {
        std::string mName, mSym;
        std::uint64_t pCount = 0;
        std::uint32_t fileId = 0, offset = 0;
        if (!r.str(mName) || !r.u64(pCount) || !r.str(mSym) || !r.u32(fileId) || !r.u32(offset))
        {
            return false;
        }
        l.methodSymbols.emplace_back(std::move(mName), static_cast<std::size_t>(pCount), std::move(mSym), fileId,
                                     offset);
    }
    return true;
}

std::string normalizeSiteFileForKey(std::string_view raw)
{
    if (raw.empty())
    {
        return {};
    }
    const auto norm = std::filesystem::path(std::u8string(raw.begin(), raw.end())).lexically_normal();
    const auto u8 = norm.generic_u8string();
    std::string out(reinterpret_cast<const char*>(u8.data()), u8.size());
#ifdef _WIN32
    for (char& ch : out)
    {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
#endif
    return out;
}
} // namespace

void CppIncrementalTemplateCache::reset(const basic::Sha256Digest& configHash)
{
    configHash_ = configHash;
    dirty_ = false;
    instantiations_.clear();
    absentInstantiations_.clear();
    intConstExprs_.clear();
    macroConstants_.clear();
    deltaIndexes_.clear();
    deltas_.clear();
    recordSpecializations_.clear();
}

std::string CppIncrementalTemplateCache::makeTemplateKey(std::string_view kindTag, std::string_view name,
                                                         bool isFunction,
                                                         std::span<const CppTemplateArgument> arguments,
                                                         std::span<const CppTemplateArgument> explicitArguments,
                                                         const CppMacroCallSite* site)
{
    std::vector<std::uint8_t> bytes;
    bytes.reserve(128);
    appendStr(bytes, kindTag);
    appendStr(bytes, name);
    appendU8(bytes, isFunction ? 1U : 0U);
    appendU32(bytes, static_cast<std::uint32_t>(arguments.size()));
    for (const auto& a : arguments)
    {
        appendTemplateArgKey(bytes, a);
    }
    appendU32(bytes, static_cast<std::uint32_t>(explicitArguments.size()));
    for (const auto& a : explicitArguments)
    {
        appendTemplateArgKey(bytes, a);
    }
    if (site)
    {
        appendU8(bytes, 1);
        appendStr(bytes, normalizeSiteFileForKey(site->file));
        appendU32(bytes, site->line);
    }
    else
    {
        appendU8(bytes, 0);
    }
    return basic::sha256Hex(basic::sha256(bytes));
}

std::optional<CppTemplateInstantiation> CppIncrementalTemplateCache::findInstantiation(std::string_view key) const
{
    if (const auto it = instantiations_.find(key); it != instantiations_.end())
    {
        return it->second;
    }
    return std::nullopt;
}

void CppIncrementalTemplateCache::recordInstantiation(std::string key, CppTemplateInstantiation value)
{
    absentInstantiations_.erase(key);
    instantiations_.insert_or_assign(std::move(key), std::move(value));
    dirty_ = true;
}

bool CppIncrementalTemplateCache::isInstantiationAbsent(std::string_view key) const
{
    return absentInstantiations_.contains(key);
}

void CppIncrementalTemplateCache::recordInstantiationAbsent(std::string key)
{
    if (!instantiations_.contains(key) && absentInstantiations_.insert(std::move(key)).second)
    {
        dirty_ = true;
    }
}

const CppIncrementalTemplateCache::InstantiationDelta*
CppIncrementalTemplateCache::findInstantiationDelta(std::string_view key) const
{
    if (const auto it = deltas_.find(key); it != deltas_.end())
    {
        return &it->second;
    }
    return nullptr;
}

void CppIncrementalTemplateCache::DeltaIndex::addRecord(const CppRecordDeclaration& record)
{
    recordNames.insert(record.qualifiedName);
    if (record.clangUsr && !record.clangUsr->empty())
    {
        recordUsrs.insert(*record.clangUsr);
    }
    else
    {
        namesWithoutUsr.insert(record.qualifiedName);
    }
}

bool CppIncrementalTemplateCache::DeltaIndex::containsRecord(const CppRecordDeclaration& record) const
{
    // Compare USRs only when both declarations have one. Name equivalence
    // with an unkeyed declaration is not transitive across distinct USRs.
    if (!record.clangUsr || record.clangUsr->empty())
    {
        return recordNames.contains(record.qualifiedName);
    }
    return recordUsrs.contains(*record.clangUsr) || namesWithoutUsr.contains(record.qualifiedName);
}

CppIncrementalTemplateCache::DeltaIndex::DeltaIndex(const InstantiationDelta& delta)
{
    for (const auto& record : delta.records)
    {
        addRecord(record);
    }
    for (const auto& fn : delta.freeFunctions)
    {
        functions.emplace(fn.qualifiedName, fn.canonicalFunctionType, fn.externalSymbol, fn.cMacroWrapper);
    }
    for (const auto& alias : delta.typeAliases)
    {
        aliases.insert(alias.qualifiedName);
    }
    for (std::size_t i = 0; i < delta.nativeStructLayouts.size(); ++i)
    {
        const auto& layout = delta.nativeStructLayouts[i];
        layouts.try_emplace(std::tie(layout.moduleName, layout.namespaceSegments, layout.name), i);
    }
    for (const auto& item : delta.recordSpecializations)
    {
        specializations.insert(item.first);
    }
}

void CppIncrementalTemplateCache::recordInstantiationDelta(std::string key, InstantiationDelta delta)
{
    auto [it, inserted] = deltas_.try_emplace(std::move(key), std::move(delta));
    if (inserted)
    {
        dirty_ = true;
        return;
    }
    auto& dst = it->second;
    auto& index = deltaIndexes_.try_emplace(it->first, dst).first->second;
    for (std::size_t i = 0; i < delta.records.size(); ++i)
    {
        auto& record = delta.records[i];
        if (index.containsRecord(record))
        {
            continue;
        }
        index.addRecord(record);
        dst.records.push_back(std::move(record));
        dst.recordExtras.push_back(i < delta.recordExtras.size() ? std::move(delta.recordExtras[i])
                                                                 : CppHeaderIndexRecordExtra{});
        dirty_ = true;
    }
    for (auto& fn : delta.freeFunctions)
    {
        if (!index.functions.emplace(fn.qualifiedName, fn.canonicalFunctionType, fn.externalSymbol, fn.cMacroWrapper)
                 .second)
        {
            continue;
        }
        dst.freeFunctions.push_back(std::move(fn));
        dirty_ = true;
    }
    for (auto& alias : delta.typeAliases)
    {
        if (!index.aliases.insert(alias.qualifiedName).second)
        {
            continue;
        }
        dst.typeAliases.push_back(std::move(alias));
        dirty_ = true;
    }
    for (auto& layout : delta.nativeStructLayouts)
    {
        const auto [position, added] = index.layouts.try_emplace(
            std::tie(layout.moduleName, layout.namespaceSegments, layout.name), dst.nativeStructLayouts.size());
        if (added)
        {
            dst.nativeStructLayouts.push_back(std::move(layout));
        }
        else
        {
            auto& existing = dst.nativeStructLayouts[position->second];
            if (layout.methodSymbols.size() <= existing.methodSymbols.size() &&
                layout.fieldOffsets.size() <= existing.fieldOffsets.size())
            {
                continue;
            }
            existing = std::move(layout);
        }
        dirty_ = true;
    }
    for (auto& item : delta.recordSpecializations)
    {
        if (!index.specializations.insert(item.first).second)
        {
            continue;
        }
        dst.recordSpecializations.push_back(std::move(item));
        dirty_ = true;
    }
}

std::optional<std::optional<CppRecordSpecialization>>
CppIncrementalTemplateCache::findRecordSpecialization(std::string_view usr) const
{
    if (const auto it = recordSpecializations_.find(usr); it != recordSpecializations_.end())
    {
        return it->second;
    }
    return std::nullopt;
}

void CppIncrementalTemplateCache::recordRecordSpecialization(std::string usr,
                                                             std::optional<CppRecordSpecialization> value)
{
    recordSpecializations_.insert_or_assign(std::move(usr), std::move(value));
    dirty_ = true;
}

std::optional<std::optional<std::pair<std::uint64_t, bool>>>
CppIncrementalTemplateCache::findIntegerConstExpr(std::string_view expr) const
{
    if (const auto it = intConstExprs_.find(expr); it != intConstExprs_.end())
    {
        return it->second;
    }
    return std::nullopt;
}

void CppIncrementalTemplateCache::recordIntegerConstExpr(std::string expr,
                                                         std::optional<std::pair<std::uint64_t, bool>> value)
{
    intConstExprs_.insert_or_assign(std::move(expr), value);
    dirty_ = true;
}

std::optional<std::optional<CppGlobalDeclaration>>
CppIncrementalTemplateCache::findObjectMacroConstant(std::string_view name) const
{
    if (const auto it = macroConstants_.find(name); it != macroConstants_.end())
    {
        return it->second;
    }
    return std::nullopt;
}

void CppIncrementalTemplateCache::recordObjectMacroConstant(std::string name, std::optional<CppGlobalDeclaration> value)
{
    macroConstants_.insert_or_assign(std::move(name), std::move(value));
    dirty_ = true;
}

bool CppIncrementalTemplateCache::loadForInspection(const std::filesystem::path& path,
                                                    basic::Sha256Digest& fileConfigHash, std::string& error)
{
    // AB0 S9 (T052): magic (8 bytes) and version (4) precede the configuration hash (32); load() checks the first
    // two and then compares the hash with the one read here, which always matches.
    error.clear();
    std::ifstream stream(path, std::ios::binary);
    std::uint8_t prefix[44]{};
    if (!stream || !stream.read(reinterpret_cast<char*>(prefix), sizeof(prefix)))
    {
        error = "cannot read incremental template cache header";
        return false;
    }
    std::memcpy(fileConfigHash.data(), prefix + 12, fileConfigHash.size());
    stream.close();
    if (load(path, fileConfigHash, error))
    {
        return true;
    }
    if (error.empty())
    {
        error = "truncated or malformed incremental template cache";
    }
    return false;
}

bool CppIncrementalTemplateCache::load(const std::filesystem::path& path, const basic::Sha256Digest& expectedConfigHash,
                                       std::string& error)
{
    reset(expectedConfigHash);
    error.clear();
    std::ifstream stream(path, std::ios::binary | std::ios::ate);
    if (!stream)
    {
        return false;
    }
    const auto pos = stream.tellg();
    if (pos < 44)
    {
        return false;
    }
    std::vector<std::uint8_t> buf(static_cast<std::size_t>(pos));
    stream.seekg(0, std::ios::beg);
    if (!stream.read(reinterpret_cast<char*>(buf.data()), pos))
    {
        return false;
    }

    Reader r(buf.data(), buf.size());
    std::uint8_t magic[8]{};
    std::uint32_t version = 0;
    basic::Sha256Digest fileConfigHash{};
    if (!r.bytes(magic, 8) || std::memcmp(magic, kIncMagic, 8) != 0)
    {
        error = "invalid incremental template cache magic";
        return false;
    }
    if (!r.u32(version) || version != kIncVersion)
    {
        error = "unsupported incremental template cache version";
        return false;
    }
    if (!r.bytes(fileConfigHash.data(), 32) || fileConfigHash != expectedConfigHash)
    {
        error = "incremental template cache configHash mismatch";
        return false;
    }

    std::uint32_t instCount = 0;
    if (!r.u32(instCount))
    {
        return false;
    }
    instantiations_.reserve(instCount);
    for (std::uint32_t i = 0; i < instCount; ++i)
    {
        std::string key;
        CppTemplateInstantiation val;
        std::uint8_t instFlag = 0, hasAlias = 0, hasMemberNs = 0;
        if (!r.str(key) || !r.u8(instFlag) || !r.str(val.name) || !r.optStr(val.clangUsr) || !r.u8(hasAlias))
        {
            return false;
        }
        val.instantiated = instFlag != 0;
        if (hasAlias)
        {
            CppTemplateAliasTarget alias;
            std::uint32_t ptrDepth = 0;
            if (!r.str(alias.builtin) || !r.strVec(alias.path) || !r.u32(ptrDepth))
            {
                return false;
            }
            alias.pointerDepth = ptrDepth;
            val.aliasTarget = std::move(alias);
        }
        if (!r.strVec(val.diagnostics))
        {
            return false;
        }
        std::uint32_t layoutCount = 0;
        if (!r.u32(layoutCount))
        {
            return false;
        }
        val.nativeLayouts.resize(layoutCount);
        for (std::uint32_t j = 0; j < layoutCount; ++j)
        {
            auto& l = val.nativeLayouts[j];
            if (!r.str(l.moduleName) || !r.strVec(l.namespaceSegments) || !r.str(l.name) || !r.u64(l.sizeBytes) ||
                !r.u64(l.alignmentBytes))
            {
                return false;
            }
            std::uint32_t offCount = 0;
            if (!r.u32(offCount))
            {
                return false;
            }
            l.fieldOffsets.resize(offCount);
            for (std::uint32_t k = 0; k < offCount; ++k)
            {
                if (!r.u64(l.fieldOffsets[k]))
                {
                    return false;
                }
            }
            std::uint32_t methCount = 0;
            if (!r.u32(methCount))
            {
                return false;
            }
            l.methodSymbols.reserve(methCount);
            for (std::uint32_t k = 0; k < methCount; ++k)
            {
                std::string mName, mSym;
                std::uint64_t pCount = 0;
                std::uint32_t fileId = 0, offset = 0;
                if (!r.str(mName) || !r.u64(pCount) || !r.str(mSym) || !r.u32(fileId) || !r.u32(offset))
                {
                    return false;
                }
                l.methodSymbols.emplace_back(std::move(mName), static_cast<std::size_t>(pCount), std::move(mSym),
                                             fileId, offset);
            }
        }
        if (!r.str(val.cMacroWrapper) || !r.u8(hasMemberNs))
        {
            return false;
        }
        if (hasMemberNs)
        {
            std::vector<std::string> ns;
            if (!r.strVec(ns))
            {
                return false;
            }
            val.memberNamespace = std::move(ns);
        }
        instantiations_.emplace(std::move(key), std::move(val));
    }

    std::uint32_t exprCount = 0;
    if (!r.u32(exprCount))
    {
        return false;
    }
    intConstExprs_.reserve(exprCount);
    for (std::uint32_t i = 0; i < exprCount; ++i)
    {
        std::string expr;
        std::uint8_t hasVal = 0;
        if (!r.str(expr) || !r.u8(hasVal))
        {
            return false;
        }
        if (hasVal)
        {
            std::uint64_t bits = 0;
            std::uint8_t isSigned = 0;
            if (!r.u64(bits) || !r.u8(isSigned))
            {
                return false;
            }
            intConstExprs_.emplace(std::move(expr), std::make_pair(bits, isSigned != 0));
        }
        else
        {
            intConstExprs_.emplace(std::move(expr), std::nullopt);
        }
    }

    // AB0 S11 (T073): object-like macro constants: the names with a "has value" flag, then one header index image
    // (CppHeaderIndexWriter::serialize) holding the declarations of the names that have one, in the same order.
    // The image reuses the codec the header index uses for its globals, so a constant read back is exactly what
    // an index-served session would give. Anything that does not add up leaves the section empty: never partial.
    std::uint32_t macroCount = 0;
    if (!r.u32(macroCount))
    {
        return false;
    }
    std::vector<std::pair<std::string, bool>> macroNames;
    macroNames.reserve(macroCount);
    std::size_t withValue = 0;
    for (std::uint32_t i = 0; i < macroCount; ++i)
    {
        std::string name;
        std::uint8_t hasValue = 0;
        if (!r.str(name) || !r.u8(hasValue))
        {
            return false;
        }
        if (hasValue != 0)
        {
            ++withValue;
        }
        macroNames.emplace_back(std::move(name), hasValue != 0);
    }
    std::uint32_t imageSize = 0;
    if (!r.u32(imageSize))
    {
        return false;
    }
    std::vector<std::uint8_t> image(imageSize);
    if (imageSize != 0 && !r.bytes(image.data(), imageSize))
    {
        return false;
    }
    std::vector<CppGlobalDeclaration> declarations;
    if (imageSize != 0)
    {
        CppHeaderIndexReader imageReader;
        std::string imageError;
        if (!imageReader.openFromBytes(std::move(image), CppHeaderIndexValidation{}, imageError))
        {
            return false;
        }
        declarations = imageReader.readAllGlobals();
    }
    if (declarations.size() != withValue)
    {
        return false;
    }
    std::size_t next = 0;
    for (auto& [name, hasValue] : macroNames)
    {
        if (hasValue)
        {
            macroConstants_.insert_or_assign(std::move(name), std::move(declarations[next++]));
        }
        else
        {
            macroConstants_.insert_or_assign(std::move(name), std::nullopt);
        }
    }

    // Record specialization descriptions (`describeRecordSpecialization`).
    std::uint32_t specCount = 0;
    if (!r.u32(specCount))
    {
        return false;
    }
    recordSpecializations_.reserve(specCount);
    for (std::uint32_t i = 0; i < specCount; ++i)
    {
        std::string usr;
        std::uint8_t hasVal = 0;
        if (!r.str(usr) || !r.u8(hasVal))
        {
            return false;
        }
        if (hasVal)
        {
            CppRecordSpecialization spec;
            if (!readRecordSpecialization(r, spec))
            {
                return false;
            }
            recordSpecializations_.insert_or_assign(std::move(usr), std::move(spec));
        }
        else
        {
            recordSpecializations_.insert_or_assign(std::move(usr), std::nullopt);
        }
    }

    // Positive instantiation / deduction semantic deltas (reusing CppHeaderIndexReader).
    std::uint32_t deltaCount = 0;
    if (!r.u32(deltaCount))
    {
        return false;
    }

    struct DeltaHeader
    {
        std::string key;
        std::uint32_t recBegin = 0, recCount = 0;
        std::uint32_t fnBegin = 0, fnCount = 0;
        std::uint32_t aliasBegin = 0, aliasCount = 0;
        std::vector<CppNativeStructLayout> layouts;
        std::vector<std::pair<std::string, CppRecordSpecialization>> specs;
    };

    std::vector<DeltaHeader> deltaHeaders;
    deltaHeaders.reserve(deltaCount);
    for (std::uint32_t i = 0; i < deltaCount; ++i)
    {
        DeltaHeader dh;
        std::uint32_t layoutCount = 0, recSpecCount = 0;
        if (!r.str(dh.key) || !r.u32(dh.recBegin) || !r.u32(dh.recCount) || !r.u32(dh.fnBegin) || !r.u32(dh.fnCount) ||
            !r.u32(dh.aliasBegin) || !r.u32(dh.aliasCount) || !r.u32(layoutCount))
        {
            return false;
        }
        dh.layouts.resize(layoutCount);
        for (std::uint32_t j = 0; j < layoutCount; ++j)
        {
            if (!readNativeLayout(r, dh.layouts[j]))
            {
                return false;
            }
        }
        if (!r.u32(recSpecCount))
        {
            return false;
        }
        dh.specs.reserve(recSpecCount);
        for (std::uint32_t j = 0; j < recSpecCount; ++j)
        {
            std::string usr;
            CppRecordSpecialization spec;
            if (!r.str(usr) || !readRecordSpecialization(r, spec))
            {
                return false;
            }
            dh.specs.emplace_back(std::move(usr), std::move(spec));
        }
        deltaHeaders.push_back(std::move(dh));
    }
    std::uint32_t deltaImageSize = 0;
    if (!r.u32(deltaImageSize))
    {
        return false;
    }
    std::vector<std::uint8_t> deltaImage(deltaImageSize);
    if (deltaImageSize != 0 && !r.bytes(deltaImage.data(), deltaImageSize))
    {
        return false;
    }
    std::vector<CppRecordDeclaration> allDeltaRecords;
    std::vector<CppHeaderIndexRecordExtra> allDeltaExtras;
    std::vector<CppFunctionDeclaration> allDeltaFunctions;
    std::vector<CppTypeAliasDeclaration> allDeltaTypeAliases;
    if (deltaImageSize != 0)
    {
        CppHeaderIndexReader deltaReader;
        std::string deltaErr;
        if (!deltaReader.openFromBytes(std::move(deltaImage), CppHeaderIndexValidation{}, deltaErr))
        {
            return false;
        }
        const std::size_t rCount = deltaReader.recordCount();
        allDeltaRecords.reserve(rCount);
        allDeltaExtras.reserve(rCount);
        for (std::size_t idx = 0; idx < rCount; ++idx)
        {
            CppHeaderRecordDetail detail;
            if (!deltaReader.readRecordDetail(idx, detail))
            {
                return false;
            }
            allDeltaRecords.push_back(std::move(detail.record));
            allDeltaExtras.push_back(std::move(detail.extra));
        }
        allDeltaFunctions = deltaReader.readAllFreeFunctions();
        allDeltaTypeAliases = deltaReader.readAllTypeAliases();
    }
    deltas_.reserve(deltaHeaders.size());
    for (auto& dh : deltaHeaders)
    {
        if (static_cast<std::size_t>(dh.recBegin) + dh.recCount > allDeltaRecords.size() ||
            static_cast<std::size_t>(dh.fnBegin) + dh.fnCount > allDeltaFunctions.size() ||
            static_cast<std::size_t>(dh.aliasBegin) + dh.aliasCount > allDeltaTypeAliases.size())
        {
            return false;
        }
        InstantiationDelta delta;
        delta.records.reserve(dh.recCount);
        delta.recordExtras.reserve(dh.recCount);
        for (std::uint32_t k = 0; k < dh.recCount; ++k)
        {
            delta.records.push_back(allDeltaRecords[dh.recBegin + k]);
            delta.recordExtras.push_back(allDeltaExtras[dh.recBegin + k]);
        }
        delta.freeFunctions.reserve(dh.fnCount);
        for (std::uint32_t k = 0; k < dh.fnCount; ++k)
        {
            delta.freeFunctions.push_back(allDeltaFunctions[dh.fnBegin + k]);
        }
        delta.typeAliases.reserve(dh.aliasCount);
        for (std::uint32_t k = 0; k < dh.aliasCount; ++k)
        {
            delta.typeAliases.push_back(allDeltaTypeAliases[dh.aliasBegin + k]);
        }
        delta.nativeStructLayouts = std::move(dh.layouts);
        delta.recordSpecializations = std::move(dh.specs);
        deltas_.insert_or_assign(std::move(dh.key), std::move(delta));
    }

    std::uint32_t absentCount = 0;
    if (!r.u32(absentCount))
    {
        return false;
    }
    absentInstantiations_.reserve(absentCount);
    for (std::uint32_t i = 0; i < absentCount; ++i)
    {
        std::string key;
        if (!r.str(key))
        {
            return false;
        }
        absentInstantiations_.insert(std::move(key));
    }

    dirty_ = false;
    return true;
}

bool CppIncrementalTemplateCache::saveAtomic(const std::filesystem::path& path, std::string& error) const
{
    error.clear();
    if (path.empty())
    {
        return false;
    }

    std::vector<std::uint8_t> out;
    out.reserve(512 + instantiations_.size() * 128 + intConstExprs_.size() * 48);
    out.insert(out.end(), std::begin(kIncMagic), std::end(kIncMagic));
    appendU32(out, kIncVersion);
    out.insert(out.end(), configHash_.begin(), configHash_.end());

    appendU32(out, static_cast<std::uint32_t>(instantiations_.size()));
    for (const auto& [key, val] : instantiations_)
    {
        appendStr(out, key);
        appendU8(out, val.instantiated ? 1U : 0U);
        appendStr(out, val.name);
        appendOptStr(out, val.clangUsr);
        if (val.aliasTarget)
        {
            appendU8(out, 1);
            appendStr(out, val.aliasTarget->builtin);
            appendStrVec(out, val.aliasTarget->path);
            appendU32(out, val.aliasTarget->pointerDepth);
        }
        else
        {
            appendU8(out, 0);
        }
        appendStrVec(out, val.diagnostics);
        appendU32(out, static_cast<std::uint32_t>(val.nativeLayouts.size()));
        for (const auto& l : val.nativeLayouts)
        {
            appendStr(out, l.moduleName);
            appendStrVec(out, l.namespaceSegments);
            appendStr(out, l.name);
            appendU64(out, l.sizeBytes);
            appendU64(out, l.alignmentBytes);
            appendU32(out, static_cast<std::uint32_t>(l.fieldOffsets.size()));
            for (const auto off : l.fieldOffsets)
            {
                appendU64(out, off);
            }
            appendU32(out, static_cast<std::uint32_t>(l.methodSymbols.size()));
            for (const auto& [mName, pCount, mSym, fileId, offset] : l.methodSymbols)
            {
                appendStr(out, mName);
                appendU64(out, static_cast<std::uint64_t>(pCount));
                appendStr(out, mSym);
                appendU32(out, fileId);
                appendU32(out, offset);
            }
        }
        appendStr(out, val.cMacroWrapper);
        if (val.memberNamespace)
        {
            appendU8(out, 1);
            appendStrVec(out, *val.memberNamespace);
        }
        else
        {
            appendU8(out, 0);
        }
    }

    appendU32(out, static_cast<std::uint32_t>(intConstExprs_.size()));
    for (const auto& [expr, val] : intConstExprs_)
    {
        appendStr(out, expr);
        if (val)
        {
            appendU8(out, 1);
            appendU64(out, val->first);
            appendU8(out, val->second ? 1U : 0U);
        }
        else
        {
            appendU8(out, 0);
        }
    }

    // AB0 S11 (T073): object-like macro constants (layout in load()).
    appendU32(out, static_cast<std::uint32_t>(macroConstants_.size()));
    CppHeaderIndexInput image;
    image.compilerBuildId = "nscppinc-macro-constants";
    image.clangVersion = "nscppinc-macro-constants";
    for (const auto& [name, value] : macroConstants_)
    {
        appendStr(out, name);
        appendU8(out, value ? 1U : 0U);
        if (value)
        {
            image.globals.push_back(*value);
        }
    }
    std::vector<std::uint8_t> imageBytes;
    if (!image.globals.empty() && !CppHeaderIndexWriter::serialize(image, imageBytes, error))
    {
        return false;
    }
    appendU32(out, static_cast<std::uint32_t>(imageBytes.size()));
    out.insert(out.end(), imageBytes.begin(), imageBytes.end());

    // Record specialization descriptions (`describeRecordSpecialization`).
    appendU32(out, static_cast<std::uint32_t>(recordSpecializations_.size()));
    for (const auto& [usr, spec] : recordSpecializations_)
    {
        appendStr(out, usr);
        if (spec)
        {
            appendU8(out, 1);
            appendRecordSpecialization(out, *spec);
        }
        else
        {
            appendU8(out, 0);
        }
    }

    // Positive instantiation / deduction semantic deltas packed into one CppHeaderIndex image.
    CppHeaderIndexInput deltaImage;
    deltaImage.compilerBuildId = "nscppinc-semantic-deltas";
    deltaImage.clangVersion = "nscppinc-semantic-deltas";
    appendU32(out, static_cast<std::uint32_t>(deltas_.size()));
    for (const auto& [key, delta] : deltas_)
    {
        const auto recBegin = static_cast<std::uint32_t>(deltaImage.records.size());
        const auto recCount = static_cast<std::uint32_t>(delta.records.size());
        for (std::size_t i = 0; i < delta.records.size(); ++i)
        {
            deltaImage.records.push_back(delta.records[i]);
            deltaImage.recordExtras.push_back(i < delta.recordExtras.size() ? delta.recordExtras[i]
                                                                            : CppHeaderIndexRecordExtra{});
        }
        const auto fnBegin = static_cast<std::uint32_t>(deltaImage.freeFunctions.size());
        const auto fnCount = static_cast<std::uint32_t>(delta.freeFunctions.size());
        for (const auto& fn : delta.freeFunctions)
        {
            deltaImage.freeFunctions.push_back(fn);
        }
        const auto aliasBegin = static_cast<std::uint32_t>(deltaImage.typeAliases.size());
        const auto aliasCount = static_cast<std::uint32_t>(delta.typeAliases.size());
        for (const auto& alias : delta.typeAliases)
        {
            deltaImage.typeAliases.push_back(alias);
        }

        appendStr(out, key);
        appendU32(out, recBegin);
        appendU32(out, recCount);
        appendU32(out, fnBegin);
        appendU32(out, fnCount);
        appendU32(out, aliasBegin);
        appendU32(out, aliasCount);
        appendU32(out, static_cast<std::uint32_t>(delta.nativeStructLayouts.size()));
        for (const auto& l : delta.nativeStructLayouts)
        {
            appendNativeLayout(out, l);
        }
        appendU32(out, static_cast<std::uint32_t>(delta.recordSpecializations.size()));
        for (const auto& [usr, spec] : delta.recordSpecializations)
        {
            appendStr(out, usr);
            appendRecordSpecialization(out, spec);
        }
    }
    std::vector<std::uint8_t> deltaImageBytes;
    if ((!deltaImage.records.empty() || !deltaImage.freeFunctions.empty() || !deltaImage.typeAliases.empty()) &&
        !CppHeaderIndexWriter::serialize(deltaImage, deltaImageBytes, error))
    {
        return false;
    }
    appendU32(out, static_cast<std::uint32_t>(deltaImageBytes.size()));
    out.insert(out.end(), deltaImageBytes.begin(), deltaImageBytes.end());

    appendU32(out, static_cast<std::uint32_t>(absentInstantiations_.size()));
    for (const auto& key : absentInstantiations_)
    {
        appendStr(out, key);
    }

    std::error_code ec;
    if (path.has_parent_path())
    {
        std::filesystem::create_directories(path.parent_path(), ec);
        if (ec)
        {
            error = "failed to create incremental template cache directory: " + ec.message();
            return false;
        }
    }

    const auto ord = gIncTempOrdinal.fetch_add(1, std::memory_order_relaxed);
#ifdef _WIN32
    const auto pid = static_cast<std::uint64_t>(_getpid());
#else
    const auto pid = static_cast<std::uint64_t>(getpid());
#endif
    auto tmpPath = path;
    tmpPath += ".tmp." + std::to_string(pid) + "." + std::to_string(ord);

    {
        std::ofstream stream(tmpPath, std::ios::binary | std::ios::trunc);
        if (!stream)
        {
            error = "failed to open temporary incremental template cache file";
            return false;
        }
        stream.write(reinterpret_cast<const char*>(out.data()), static_cast<std::streamsize>(out.size()));
        stream.flush();
        if (!stream.good())
        {
            stream.close();
            std::filesystem::remove(tmpPath, ec);
            error = "failed to write temporary incremental template cache file";
            return false;
        }
    }

#ifdef _WIN32
    if (!MoveFileExW(tmpPath.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
    {
        std::filesystem::remove(tmpPath, ec);
        error = "failed to publish incremental template cache";
        return false;
    }
#else
    std::filesystem::rename(tmpPath, path, ec);
    if (ec)
    {
        std::filesystem::remove(tmpPath, ec);
        error = "failed to publish incremental template cache: " + ec.message();
        return false;
    }
#endif
    return true;
}
} // namespace nativesharp::interop
