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
// AB0 S3 (T055): v2, because the hash in the header is now the index's configHash plus its dependency digest
// (CppCachedSessionFactory.cpp, incrementalCacheIdentity): a v1 file carries the bare configHash and must be a
// miss, not a hit with values from older headers.
// AB0 S11 (T073): v3, for the object-like macro constant section that follows the integer constants.
constexpr std::uint32_t kIncVersion = 3;
std::atomic<std::uint64_t> gIncTempOrdinal{0};

void appendU8(std::vector<std::uint8_t>& out, std::uint8_t v) { out.push_back(v); }
void appendU32(std::vector<std::uint8_t>& out, std::uint32_t v)
{
    for (unsigned i = 0; i < 4; ++i) out.push_back(static_cast<std::uint8_t>((v >> (i * 8)) & 0xFFU));
}
void appendU64(std::vector<std::uint8_t>& out, std::uint64_t v)
{
    for (unsigned i = 0; i < 8; ++i) out.push_back(static_cast<std::uint8_t>((v >> (i * 8)) & 0xFFU));
}
void appendStr(std::vector<std::uint8_t>& out, std::string_view s)
{
    appendU32(out, static_cast<std::uint32_t>(s.size()));
    out.insert(out.end(), s.begin(), s.end());
}
void appendOptStr(std::vector<std::uint8_t>& out, const std::optional<std::string>& s)
{
    if (!s) { appendU8(out, 0); return; }
    appendU8(out, 1);
    appendStr(out, *s);
}
void appendStrVec(std::vector<std::uint8_t>& out, const std::vector<std::string>& vec)
{
    appendU32(out, static_cast<std::uint32_t>(vec.size()));
    for (const auto& s : vec) appendStr(out, s);
}

class Reader
{
public:
    Reader(const std::uint8_t* data, std::size_t size) noexcept : cur_(data), end_(data + size) {}
    std::size_t rem() const noexcept { return static_cast<std::size_t>(end_ - cur_); }
    bool u8(std::uint8_t& v) noexcept
    {
        if (rem() < 1) return false;
        v = *cur_++;
        return true;
    }
    bool u32(std::uint32_t& v) noexcept
    {
        if (rem() < 4) return false;
        v = static_cast<std::uint32_t>(cur_[0]) | (static_cast<std::uint32_t>(cur_[1]) << 8) |
            (static_cast<std::uint32_t>(cur_[2]) << 16) | (static_cast<std::uint32_t>(cur_[3]) << 24);
        cur_ += 4;
        return true;
    }
    bool u64(std::uint64_t& v) noexcept
    {
        if (rem() < 8) return false;
        v = 0;
        for (unsigned i = 0; i < 8; ++i) v |= static_cast<std::uint64_t>(cur_[i]) << (i * 8);
        cur_ += 8;
        return true;
    }
    bool bytes(std::uint8_t* dst, std::size_t n) noexcept
    {
        if (rem() < n) return false;
        if (n > 0) std::memcpy(dst, cur_, n);
        cur_ += n;
        return true;
    }
    bool str(std::string& out)
    {
        std::uint32_t len = 0;
        if (!u32(len) || rem() < len) return false;
        out.assign(reinterpret_cast<const char*>(cur_), len);
        cur_ += len;
        return true;
    }
    bool optStr(std::optional<std::string>& out)
    {
        std::uint8_t has = 0;
        if (!u8(has)) return false;
        if (!has) { out.reset(); return true; }
        std::string s;
        if (!str(s)) return false;
        out = std::move(s);
        return true;
    }
    bool strVec(std::vector<std::string>& out)
    {
        std::uint32_t count = 0;
        if (!u32(count) || count > rem() / 4 + 1) return false;
        out.resize(count);
        for (std::uint32_t i = 0; i < count; ++i)
            if (!str(out[i])) return false;
        return true;
    }

private:
    const std::uint8_t* cur_ = nullptr;
    const std::uint8_t* end_ = nullptr;
};

void appendNativeStructKey(std::vector<std::uint8_t>& out, const CppNativeStruct& ns, unsigned depth);
void appendNativeParamKey(std::vector<std::uint8_t>& out, const CppNativeStructParameter& p, unsigned depth)
{
    if (depth > 16) return;
    appendStr(out, p.builtin);
    appendOptStr(out, p.recordUsr);
    appendU32(out, p.pointerDepth);
    appendU8(out, (p.reference ? 1U : 0U) | (p.constReference ? 2U : 0U) | (p.pointeeConst ? 4U : 0U));
    if (p.structure) { appendU8(out, 1); appendNativeStructKey(out, *p.structure, depth + 1); }
    else appendU8(out, 0);
}
void appendNativeStructKey(std::vector<std::uint8_t>& out, const CppNativeStruct& ns, unsigned depth)
{
    if (depth > 16) return;
    appendStr(out, ns.moduleName);
    appendStrVec(out, ns.namespaceSegments);
    appendStr(out, ns.name);
    appendU64(out, ns.alignmentBytes);
    appendU8(out, ns.opaque ? 1U : 0U);
    appendU32(out, static_cast<std::uint32_t>(ns.fields.size()));
    for (const auto& f : ns.fields)
    {
        appendStr(out, f.name);
        appendStr(out, f.builtin);
        appendOptStr(out, f.recordUsr);
        appendU32(out, f.pointerDepth);
        appendU8(out, f.pointeeConst ? 1U : 0U);
        appendU32(out, static_cast<std::uint32_t>(f.arrayExtents.size()));
        for (const auto ext : f.arrayExtents) appendU64(out, ext);
        if (f.structure) { appendU8(out, 1); appendNativeStructKey(out, *f.structure, depth + 1); }
        else appendU8(out, 0);
    }
    appendU32(out, static_cast<std::uint32_t>(ns.methods.size()));
    for (const auto& m : ns.methods)
    {
        appendStr(out, m.name);
        appendStr(out, m.returnBuiltin);
        appendU8(out, m.isConst ? 1U : 0U);
        if (m.result) { appendU8(out, 1); appendNativeParamKey(out, *m.result, depth + 1); }
        else appendU8(out, 0);
        appendU32(out, static_cast<std::uint32_t>(m.parameters.size()));
        for (const auto& p : m.parameters) appendNativeParamKey(out, p, depth + 1);
    }
}

void appendTemplateArgKey(std::vector<std::uint8_t>& out, const CppTemplateArgument& arg, unsigned depth = 0)
{
    if (depth > 16) return;
    appendU8(out, static_cast<std::uint8_t>(arg.kind));
    appendStr(out, arg.builtin);
    appendOptStr(out, arg.recordUsr);
    appendStr(out, arg.recordQualifiedName);
    appendU32(out, arg.pointerDepth);
    appendU64(out, static_cast<std::uint64_t>(arg.integral));
    appendStr(out, arg.templateName);
    appendStr(out, arg.sourceSpelling);
    const std::uint8_t flags =
        (arg.integralUnsigned ? 1U : 0U) |
        (arg.boolean ? 2U : 0U) |
        (arg.lvalue ? 4U : 0U) |
        (arg.constQualified ? 8U : 0U) |
        (arg.token ? 16U : 0U) |
        (arg.sideEffectFree ? 32U : 0U) |
        (arg.cSignedChar ? 64U : 0U) |
        (arg.pointeeConst ? 128U : 0U);
    appendU8(out, flags);
    appendU32(out, static_cast<std::uint32_t>(arg.functionParts.size()));
    for (const auto& part : arg.functionParts) appendTemplateArgKey(out, part, depth + 1);
    if (arg.nativeStruct) { appendU8(out, 1); appendNativeStructKey(out, *arg.nativeStruct, depth + 1); }
    else appendU8(out, 0);
    if (arg.recordSpecialization)
    {
        appendU8(out, 1);
        appendStr(out, arg.recordSpecialization->templateName);
        appendU32(out, static_cast<std::uint32_t>(arg.recordSpecialization->arguments.size()));
        for (const auto& sub : arg.recordSpecialization->arguments)
            appendTemplateArgKey(out, sub, depth + 1);
    }
    else appendU8(out, 0);
}
}

void CppIncrementalTemplateCache::reset(const basic::Sha256Digest& configHash)
{
    configHash_ = configHash;
    dirty_ = false;
    instantiations_.clear();
    intConstExprs_.clear();
    macroConstants_.clear();
}

std::string CppIncrementalTemplateCache::makeTemplateKey(
    std::string_view kindTag,
    std::string_view name,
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
    for (const auto& a : arguments) appendTemplateArgKey(bytes, a);
    appendU32(bytes, static_cast<std::uint32_t>(explicitArguments.size()));
    for (const auto& a : explicitArguments) appendTemplateArgKey(bytes, a);
    if (site)
    {
        appendU8(bytes, 1);
        appendStr(bytes, site->file);
        appendU32(bytes, site->line);
    }
    else
    {
        appendU8(bytes, 0);
    }
    return basic::sha256Hex(basic::sha256(bytes));
}

std::optional<CppTemplateInstantiation> CppIncrementalTemplateCache::findInstantiation(
    std::string_view key) const
{
    if (const auto it = instantiations_.find(key); it != instantiations_.end())
        return it->second;
    return std::nullopt;
}

void CppIncrementalTemplateCache::recordInstantiation(std::string key, CppTemplateInstantiation value)
{
    instantiations_.insert_or_assign(std::move(key), std::move(value));
    dirty_ = true;
}

std::optional<std::optional<std::pair<std::uint64_t, bool>>>
CppIncrementalTemplateCache::findIntegerConstExpr(std::string_view expr) const
{
    if (const auto it = intConstExprs_.find(expr); it != intConstExprs_.end())
        return it->second;
    return std::nullopt;
}

void CppIncrementalTemplateCache::recordIntegerConstExpr(
    std::string expr, std::optional<std::pair<std::uint64_t, bool>> value)
{
    intConstExprs_.insert_or_assign(std::move(expr), value);
    dirty_ = true;
}

std::optional<std::optional<CppGlobalDeclaration>>
CppIncrementalTemplateCache::findObjectMacroConstant(std::string_view name) const
{
    if (const auto it = macroConstants_.find(name); it != macroConstants_.end())
        return it->second;
    return std::nullopt;
}

void CppIncrementalTemplateCache::recordObjectMacroConstant(std::string name,
                                                           std::optional<CppGlobalDeclaration> value)
{
    macroConstants_.insert_or_assign(std::move(name), std::move(value));
    dirty_ = true;
}

bool CppIncrementalTemplateCache::loadForInspection(const std::filesystem::path& path,
                                                    basic::Sha256Digest& fileConfigHash,
                                                    std::string& error)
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
    if (load(path, fileConfigHash, error)) return true;
    if (error.empty()) error = "truncated or malformed incremental template cache";
    return false;
}

bool CppIncrementalTemplateCache::load(const std::filesystem::path& path,
                                       const basic::Sha256Digest& expectedConfigHash,
                                       std::string& error)
{
    reset(expectedConfigHash);
    error.clear();
    std::ifstream stream(path, std::ios::binary | std::ios::ate);
    if (!stream) return false;
    const auto pos = stream.tellg();
    if (pos < 44) return false;
    std::vector<std::uint8_t> buf(static_cast<std::size_t>(pos));
    stream.seekg(0, std::ios::beg);
    if (!stream.read(reinterpret_cast<char*>(buf.data()), pos)) return false;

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
    if (!r.u32(instCount)) return false;
    instantiations_.reserve(instCount);
    for (std::uint32_t i = 0; i < instCount; ++i)
    {
        std::string key;
        CppTemplateInstantiation val;
        std::uint8_t instFlag = 0, hasAlias = 0, hasMemberNs = 0;
        if (!r.str(key) || !r.u8(instFlag) || !r.str(val.name) || !r.optStr(val.clangUsr) ||
            !r.u8(hasAlias))
            return false;
        val.instantiated = instFlag != 0;
        if (hasAlias)
        {
            CppTemplateAliasTarget alias;
            std::uint32_t ptrDepth = 0;
            if (!r.str(alias.builtin) || !r.strVec(alias.path) || !r.u32(ptrDepth)) return false;
            alias.pointerDepth = ptrDepth;
            val.aliasTarget = std::move(alias);
        }
        if (!r.strVec(val.diagnostics)) return false;
        std::uint32_t layoutCount = 0;
        if (!r.u32(layoutCount)) return false;
        val.nativeLayouts.resize(layoutCount);
        for (std::uint32_t j = 0; j < layoutCount; ++j)
        {
            auto& l = val.nativeLayouts[j];
            if (!r.str(l.moduleName) || !r.strVec(l.namespaceSegments) || !r.str(l.name) ||
                !r.u64(l.sizeBytes) || !r.u64(l.alignmentBytes))
                return false;
            std::uint32_t offCount = 0;
            if (!r.u32(offCount)) return false;
            l.fieldOffsets.resize(offCount);
            for (std::uint32_t k = 0; k < offCount; ++k)
                if (!r.u64(l.fieldOffsets[k])) return false;
            std::uint32_t methCount = 0;
            if (!r.u32(methCount)) return false;
            l.methodSymbols.reserve(methCount);
            for (std::uint32_t k = 0; k < methCount; ++k)
            {
                std::string mName, mSym;
                std::uint64_t pCount = 0;
                if (!r.str(mName) || !r.u64(pCount) || !r.str(mSym)) return false;
                l.methodSymbols.emplace_back(std::move(mName), static_cast<std::size_t>(pCount), std::move(mSym));
            }
        }
        if (!r.str(val.cMacroWrapper) || !r.u8(hasMemberNs)) return false;
        if (hasMemberNs)
        {
            std::vector<std::string> ns;
            if (!r.strVec(ns)) return false;
            val.memberNamespace = std::move(ns);
        }
        instantiations_.emplace(std::move(key), std::move(val));
    }

    std::uint32_t exprCount = 0;
    if (!r.u32(exprCount)) return false;
    intConstExprs_.reserve(exprCount);
    for (std::uint32_t i = 0; i < exprCount; ++i)
    {
        std::string expr;
        std::uint8_t hasVal = 0;
        if (!r.str(expr) || !r.u8(hasVal)) return false;
        if (hasVal)
        {
            std::uint64_t bits = 0;
            std::uint8_t isSigned = 0;
            if (!r.u64(bits) || !r.u8(isSigned)) return false;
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
    if (!r.u32(macroCount)) return false;
    std::vector<std::pair<std::string, bool>> macroNames;
    macroNames.reserve(macroCount);
    std::size_t withValue = 0;
    for (std::uint32_t i = 0; i < macroCount; ++i)
    {
        std::string name;
        std::uint8_t hasValue = 0;
        if (!r.str(name) || !r.u8(hasValue)) return false;
        if (hasValue != 0) ++withValue;
        macroNames.emplace_back(std::move(name), hasValue != 0);
    }
    std::uint32_t imageSize = 0;
    if (!r.u32(imageSize)) return false;
    std::vector<std::uint8_t> image(imageSize);
    if (imageSize != 0 && !r.bytes(image.data(), imageSize)) return false;
    std::vector<CppGlobalDeclaration> declarations;
    if (imageSize != 0)
    {
        CppHeaderIndexReader imageReader;
        std::string imageError;
        if (!imageReader.openFromBytes(std::move(image), CppHeaderIndexValidation{}, imageError)) return false;
        declarations = imageReader.readAllGlobals();
    }
    if (declarations.size() != withValue) return false;
    std::size_t next = 0;
    for (auto& [name, hasValue] : macroNames)
    {
        if (hasValue) macroConstants_.insert_or_assign(std::move(name), std::move(declarations[next++]));
        else macroConstants_.insert_or_assign(std::move(name), std::nullopt);
    }
    dirty_ = false;
    return true;
}

bool CppIncrementalTemplateCache::saveAtomic(const std::filesystem::path& path, std::string& error) const
{
    error.clear();
    if (path.empty()) return false;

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
        else appendU8(out, 0);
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
            for (const auto off : l.fieldOffsets) appendU64(out, off);
            appendU32(out, static_cast<std::uint32_t>(l.methodSymbols.size()));
            for (const auto& [mName, pCount, mSym] : l.methodSymbols)
            {
                appendStr(out, mName);
                appendU64(out, static_cast<std::uint64_t>(pCount));
                appendStr(out, mSym);
            }
        }
        appendStr(out, val.cMacroWrapper);
        if (val.memberNamespace)
        {
            appendU8(out, 1);
            appendStrVec(out, *val.memberNamespace);
        }
        else appendU8(out, 0);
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
        else appendU8(out, 0);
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
        if (value) image.globals.push_back(*value);
    }
    std::vector<std::uint8_t> imageBytes;
    if (!image.globals.empty() && !CppHeaderIndexWriter::serialize(image, imageBytes, error)) return false;
    appendU32(out, static_cast<std::uint32_t>(imageBytes.size()));
    out.insert(out.end(), imageBytes.begin(), imageBytes.end());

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
}
