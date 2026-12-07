#include "nativesharp/Frontend/CppMemberProjectionCache.h"
#include "../Basic/PhaseCounters.h"
#include "nativesharp/Basic/Sha256.h"
#include "nativesharp/Basic/Version.h"

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>
#include <unordered_map>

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

namespace nativesharp::frontend
{
namespace
{
constexpr char kProjMagic[8] = {'N', 'S', 'C', 'M', 'E', 'M', 'P', 'R'};
constexpr std::uint32_t kProjSchema = 1;
std::atomic<std::uint64_t> gProjTempOrdinal{0};

std::string pathToUtf8(const std::filesystem::path& p)
{
    const auto u8 = p.lexically_normal().generic_u8string();
    return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
}

void pushU8(std::vector<std::uint8_t>& out, std::uint8_t v) { out.push_back(v); }
void pushBool(std::vector<std::uint8_t>& out, bool v) { out.push_back(v ? 1U : 0U); }
void pushU32(std::vector<std::uint8_t>& out, std::uint32_t v)
{
    for (unsigned i = 0; i < 4; ++i) out.push_back(static_cast<std::uint8_t>((v >> (i * 8)) & 0xFFU));
}
void pushU64(std::vector<std::uint8_t>& out, std::uint64_t v)
{
    for (unsigned i = 0; i < 8; ++i) out.push_back(static_cast<std::uint8_t>((v >> (i * 8)) & 0xFFU));
}
void pushStr(std::vector<std::uint8_t>& out, std::string_view s)
{
    pushU32(out, static_cast<std::uint32_t>(s.size()));
    out.insert(out.end(), s.begin(), s.end());
}
void pushOptStr(std::vector<std::uint8_t>& out, const std::optional<std::string>& s)
{
    if (!s) { pushU8(out, 0); return; }
    pushU8(out, 1);
    pushStr(out, *s);
}
void pushOptU64(std::vector<std::uint8_t>& out, const std::optional<std::uint64_t>& v)
{
    if (!v) { pushU8(out, 0); return; }
    pushU8(out, 1);
    pushU64(out, *v);
}
void pushOptBool(std::vector<std::uint8_t>& out, const std::optional<bool>& v)
{
    if (!v) { pushU8(out, 0); return; }
    pushU8(out, 1);
    pushBool(out, *v);
}
void pushStrVec(std::vector<std::uint8_t>& out, const std::vector<std::string>& vec)
{
    pushU32(out, static_cast<std::uint32_t>(vec.size()));
    for (const auto& s : vec) pushStr(out, s);
}
void pushBoolVec(std::vector<std::uint8_t>& out, const std::vector<bool>& vec)
{
    pushU32(out, static_cast<std::uint32_t>(vec.size()));
    for (const bool b : vec) pushBool(out, b);
}
void pushU8Vec(std::vector<std::uint8_t>& out, const std::vector<std::uint8_t>& vec)
{
    pushU32(out, static_cast<std::uint32_t>(vec.size()));
    out.insert(out.end(), vec.begin(), vec.end());
}
void pushPassKindVec(std::vector<std::uint8_t>& out, const std::vector<ParameterPassKind>& vec)
{
    pushU32(out, static_cast<std::uint32_t>(vec.size()));
    for (const auto k : vec) pushU8(out, static_cast<std::uint8_t>(k));
}

class BinaryReader final
{
public:
    BinaryReader(const std::uint8_t* data, std::size_t size) noexcept : cur_(data), end_(data + size) {}
    std::size_t rem() const noexcept { return static_cast<std::size_t>(end_ - cur_); }
    bool bytes(std::uint8_t* dst, std::size_t n) noexcept
    {
        if (rem() < n) return false;
        if (n > 0) std::memcpy(dst, cur_, n);
        cur_ += n;
        return true;
    }
    bool u8(std::uint8_t& v) noexcept
    {
        if (rem() < 1) return false;
        v = *cur_++;
        return true;
    }
    bool flag(bool& v) noexcept
    {
        std::uint8_t b = 0;
        if (!u8(b)) return false;
        v = b != 0;
        return true;
    }
    bool u32(std::uint32_t& v) noexcept
    {
        if (rem() < 4) return false;
        v = static_cast<std::uint32_t>(cur_[0]) |
            (static_cast<std::uint32_t>(cur_[1]) << 8) |
            (static_cast<std::uint32_t>(cur_[2]) << 16) |
            (static_cast<std::uint32_t>(cur_[3]) << 24);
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
    bool optU64(std::optional<std::uint64_t>& out)
    {
        std::uint8_t has = 0;
        if (!u8(has)) return false;
        if (!has) { out.reset(); return true; }
        std::uint64_t v = 0;
        if (!u64(v)) return false;
        out = v;
        return true;
    }
    bool optBool(std::optional<bool>& out)
    {
        std::uint8_t has = 0;
        if (!u8(has)) return false;
        if (!has) { out.reset(); return true; }
        bool v = false;
        if (!flag(v)) return false;
        out = v;
        return true;
    }
    bool strVec(std::vector<std::string>& out)
    {
        std::uint32_t n = 0;
        if (!u32(n) || n > rem() / 4 + 1) return false;
        out.resize(n);
        for (std::uint32_t i = 0; i < n; ++i)
            if (!str(out[i])) return false;
        return true;
    }
    bool boolVec(std::vector<bool>& out)
    {
        std::uint32_t n = 0;
        if (!u32(n) || n > rem()) return false;
        out.resize(n);
        for (std::uint32_t i = 0; i < n; ++i)
        {
            bool b = false;
            if (!flag(b)) return false;
            out[i] = b;
        }
        return true;
    }
    bool u8Vec(std::vector<std::uint8_t>& out)
    {
        std::uint32_t n = 0;
        if (!u32(n) || n > rem()) return false;
        out.resize(n);
        if (n > 0) std::memcpy(out.data(), cur_, n);
        cur_ += n;
        return true;
    }
    bool passKindVec(std::vector<ParameterPassKind>& out)
    {
        std::uint32_t n = 0;
        if (!u32(n) || n > rem()) return false;
        out.resize(n);
        for (std::uint32_t i = 0; i < n; ++i)
        {
            std::uint8_t b = 0;
            if (!u8(b)) return false;
            out[i] = static_cast<ParameterPassKind>(b);
        }
        return true;
    }

private:
    const std::uint8_t* cur_ = nullptr;
    const std::uint8_t* end_ = nullptr;
};

std::vector<std::uint8_t> serializeBundle(const std::string& keyHex, const CppMemberProjectionBundle& b)
{
    std::vector<std::uint8_t> body;
    body.reserve(1024 + b.instanceMethods.size() * 128 + b.instanceFields.size() * 96);

    pushU32(body, static_cast<std::uint32_t>(b.lifetimeMethods.size()));
    for (const auto& m : b.lifetimeMethods)
    {
        pushU64(body, m.projectOrdinal);
        pushStr(body, m.ownerIdentityKey);
        pushU8(body, static_cast<std::uint8_t>(m.kind));
        pushStr(body, m.externalSymbol);
        pushStrVec(body, m.parameterTypeKeys);
        pushBool(body, m.dllImport);
        pushBool(body, m.isNonThrowing);
        pushBool(body, m.isImplicit);
        pushBool(body, m.isTrivial);
        pushBoolVec(body, m.parameterPointeeReadonly);
        pushPassKindVec(body, m.parameterPassKinds);
        pushU8(body, static_cast<std::uint8_t>(m.accessibility));
        pushStrVec(body, m.cppParameterSpellings);
        pushStr(body, m.cppSignatureSuffix);
        pushStr(body, m.cppDeclarationSpelling);
        pushBoolVec(body, m.parameterRvalueReferences);
        pushBool(body, m.factory);
        pushBool(body, m.implicitMoveOnly);
        pushBool(body, m.templateSpecialization);
        pushBoolVec(body, m.parameterPointeeWideCharacter);
    }

    pushU32(body, static_cast<std::uint32_t>(b.instanceMethods.size()));
    for (const auto& m : b.instanceMethods)
    {
        pushU64(body, m.projectOrdinal);
        pushStr(body, m.ownerIdentityKey);
        pushStr(body, m.name);
        pushStr(body, m.externalSymbol);
        pushStr(body, m.returnTypeKey);
        pushStrVec(body, m.parameterTypeKeys);
        pushBool(body, m.receiverConst);
        pushBool(body, m.dllImport);
        pushBool(body, m.returnPointeeReadonly);
        pushBoolVec(body, m.parameterPointeeReadonly);
        pushU8Vec(body, m.objectSizeModes);
        pushBool(body, m.sharedExternalSymbolVerified);
        pushPassKindVec(body, m.parameterPassKinds);
        pushBool(body, m.returnsReference);
        pushBool(body, m.returnsReadonlyReference);
        pushBool(body, m.constructedResult);
        pushU8(body, static_cast<std::uint8_t>(m.accessibility));
        pushStrVec(body, m.cppParameterSpellings);
        pushStr(body, m.cppSignatureSuffix);
        pushStr(body, m.cppDeclarationSpelling);
        pushBoolVec(body, m.parameterRvalueReferences);
        pushBool(body, m.isDeleted);
        pushBool(body, m.receiverRvalue);
        pushBoolVec(body, m.parameterPointeeWideCharacter);
    }

    pushU32(body, static_cast<std::uint32_t>(b.instanceFields.size()));
    for (const auto& f : b.instanceFields)
    {
        pushU64(body, f.projectOrdinal);
        pushStr(body, f.ownerIdentityKey);
        pushStr(body, f.name);
        pushStr(body, f.typeKey);
        pushU64(body, f.byteOffset);
        pushBool(body, f.isConst);
        pushBool(body, f.isVolatile);
        pushBool(body, f.pointeeReadonly);
        pushU64(body, f.byteSize);
        pushU64(body, f.byteAlignment);
        pushOptBool(body, f.microsoftVolatileSemantics);
        pushOptStr(body, f.clangUsr);
        pushOptU64(body, f.bitOffset);
        pushOptU64(body, f.bitWidth);
        pushBool(body, f.isAnonymousCarrier);
        pushBool(body, f.pointeeVolatile);
        pushBool(body, f.pointeeAtomic);
        pushU32(body, static_cast<std::uint32_t>(f.cppArrayElementStrides.size()));
        for (const auto s : f.cppArrayElementStrides) pushU64(body, s);
        pushU32(body, static_cast<std::uint32_t>(f.cppArrayPhysicalLayouts.size()));
        for (const auto& [sz, al] : f.cppArrayPhysicalLayouts) { pushU64(body, sz); pushU64(body, al); }
        pushU8(body, static_cast<std::uint8_t>(f.accessibility));
        pushOptStr(body, f.notImportedReason);
        pushU8(body, f.pointerLevelQualifiers);
        pushBool(body, f.atomicStorage);
        pushOptU64(body, f.volatileUnitByteOffset);
        pushOptU64(body, f.volatileUnitBitOffset);
        pushOptU64(body, f.volatileUnitBytes);
    }

    pushU32(body, static_cast<std::uint32_t>(b.staticMethods.size()));
    for (const auto& m : b.staticMethods)
    {
        pushU64(body, m.projectOrdinal);
        pushStr(body, m.ownerIdentityKey);
        pushStr(body, m.name);
        pushStr(body, m.externalSymbol);
        pushStr(body, m.returnTypeKey);
        pushStrVec(body, m.parameterTypeKeys);
        pushBool(body, m.dllImport);
        pushBool(body, m.returnPointeeReadonly);
        pushBoolVec(body, m.parameterPointeeReadonly);
        pushU8Vec(body, m.objectSizeModes);
        pushBool(body, m.sharedExternalSymbolVerified);
        pushU8(body, static_cast<std::uint8_t>(m.accessibility));
        pushStrVec(body, m.cppParameterSpellings);
        pushStr(body, m.cppSignatureSuffix);
        pushStr(body, m.cppDeclarationSpelling);
        pushPassKindVec(body, m.parameterPassKinds);
        pushBool(body, m.returnsReference);
        pushBool(body, m.returnsReadonlyReference);
        pushBool(body, m.constructedResult);
        pushBoolVec(body, m.parameterRvalueReferences);
        pushBoolVec(body, m.parameterPointeeWideCharacter);
    }

    pushU32(body, static_cast<std::uint32_t>(b.staticFields.size()));
    for (const auto& f : b.staticFields)
    {
        pushU64(body, f.projectOrdinal);
        pushStr(body, f.ownerIdentityKey);
        pushStr(body, f.name);
        pushStr(body, f.externalSymbol);
        pushStr(body, f.typeKey);
        pushBool(body, f.isConst);
        pushBool(body, f.isVolatile);
        pushBool(body, f.dllImport);
        pushBool(body, f.pointeeReadonly);
        pushU8(body, static_cast<std::uint8_t>(f.accessibility));
        pushBool(body, f.threadLocal);
        pushBool(body, f.tlsOnDemand);
        pushBool(body, f.referenceStorage);
        pushBool(body, f.sharedExternalSymbolVerified);
    }

    const auto bodyHash = basic::sha256(body);
    std::vector<std::uint8_t> out;
    out.reserve(8 + 4 + 4 + keyHex.size() + 32 + body.size());
    out.insert(out.end(), std::begin(kProjMagic), std::end(kProjMagic));
    pushU32(out, kProjSchema);
    pushStr(out, keyHex);
    out.insert(out.end(), bodyHash.begin(), bodyHash.end());
    out.insert(out.end(), body.begin(), body.end());
    return out;
}

bool deserializeBundle(std::span<const std::uint8_t> data,
                       std::string_view expectedKeyHex,
                       CppMemberProjectionBundle& out)
{
    BinaryReader r(data.data(), data.size());
    std::uint8_t magic[8]{};
    std::uint32_t schema = 0;
    std::string storedKey;
    basic::Sha256Digest storedHash{};
    if (!r.bytes(magic, 8) || std::memcmp(magic, kProjMagic, 8) != 0) return false;
    if (!r.u32(schema) || schema != kProjSchema) return false;
    if (!r.str(storedKey) || storedKey != expectedKeyHex) return false;
    if (!r.bytes(storedHash.data(), storedHash.size())) return false;

    const std::size_t bodyOffset = data.size() - r.rem();
    const auto actualHash = basic::sha256(data.subspan(bodyOffset));
    if (actualHash != storedHash) return false;

    CppMemberProjectionBundle b;
    std::uint32_t count = 0;

    if (!r.u32(count)) return false;
    b.lifetimeMethods.resize(count);
    for (std::uint32_t i = 0; i < count; ++i)
    {
        auto& m = b.lifetimeMethods[i];
        std::uint64_t ord = 0;
        std::uint8_t kind = 0, acc = 0;
        if (!r.u64(ord) || !r.str(m.ownerIdentityKey) || !r.u8(kind) || !r.str(m.externalSymbol) ||
            !r.strVec(m.parameterTypeKeys) || !r.flag(m.dllImport) || !r.flag(m.isNonThrowing) ||
            !r.flag(m.isImplicit) || !r.flag(m.isTrivial) || !r.boolVec(m.parameterPointeeReadonly) ||
            !r.passKindVec(m.parameterPassKinds) || !r.u8(acc) || !r.strVec(m.cppParameterSpellings) ||
            !r.str(m.cppSignatureSuffix) || !r.str(m.cppDeclarationSpelling) ||
            !r.boolVec(m.parameterRvalueReferences) || !r.flag(m.factory) || !r.flag(m.implicitMoveOnly) ||
            !r.flag(m.templateSpecialization) || !r.boolVec(m.parameterPointeeWideCharacter))
            return false;
        m.projectOrdinal = static_cast<std::size_t>(ord);
        m.kind = static_cast<CppImportedLifetimeKind>(kind);
        m.accessibility = static_cast<ClassMemberAccessibility>(acc);
    }

    if (!r.u32(count)) return false;
    b.instanceMethods.resize(count);
    for (std::uint32_t i = 0; i < count; ++i)
    {
        auto& m = b.instanceMethods[i];
        std::uint64_t ord = 0;
        std::uint8_t acc = 0;
        if (!r.u64(ord) || !r.str(m.ownerIdentityKey) || !r.str(m.name) || !r.str(m.externalSymbol) ||
            !r.str(m.returnTypeKey) || !r.strVec(m.parameterTypeKeys) || !r.flag(m.receiverConst) ||
            !r.flag(m.dllImport) || !r.flag(m.returnPointeeReadonly) ||
            !r.boolVec(m.parameterPointeeReadonly) || !r.u8Vec(m.objectSizeModes) ||
            !r.flag(m.sharedExternalSymbolVerified) || !r.passKindVec(m.parameterPassKinds) ||
            !r.flag(m.returnsReference) || !r.flag(m.returnsReadonlyReference) ||
            !r.flag(m.constructedResult) || !r.u8(acc) || !r.strVec(m.cppParameterSpellings) ||
            !r.str(m.cppSignatureSuffix) || !r.str(m.cppDeclarationSpelling) ||
            !r.boolVec(m.parameterRvalueReferences) || !r.flag(m.isDeleted) ||
            !r.flag(m.receiverRvalue) || !r.boolVec(m.parameterPointeeWideCharacter))
            return false;
        m.projectOrdinal = static_cast<std::size_t>(ord);
        m.accessibility = static_cast<ClassMemberAccessibility>(acc);
    }

    if (!r.u32(count)) return false;
    b.instanceFields.resize(count);
    for (std::uint32_t i = 0; i < count; ++i)
    {
        auto& f = b.instanceFields[i];
        std::uint64_t ord = 0;
        std::uint32_t strideCount = 0, physCount = 0;
        std::uint8_t acc = 0;
        if (!r.u64(ord) || !r.str(f.ownerIdentityKey) || !r.str(f.name) || !r.str(f.typeKey) ||
            !r.u64(f.byteOffset) || !r.flag(f.isConst) || !r.flag(f.isVolatile) ||
            !r.flag(f.pointeeReadonly) || !r.u64(f.byteSize) || !r.u64(f.byteAlignment) ||
            !r.optBool(f.microsoftVolatileSemantics) || !r.optStr(f.clangUsr) ||
            !r.optU64(f.bitOffset) || !r.optU64(f.bitWidth) || !r.flag(f.isAnonymousCarrier) ||
            !r.flag(f.pointeeVolatile) || !r.flag(f.pointeeAtomic) || !r.u32(strideCount))
            return false;
        f.projectOrdinal = static_cast<std::size_t>(ord);
        f.cppArrayElementStrides.resize(strideCount);
        for (std::uint32_t s = 0; s < strideCount; ++s)
            if (!r.u64(f.cppArrayElementStrides[s])) return false;
        if (!r.u32(physCount)) return false;
        f.cppArrayPhysicalLayouts.resize(physCount);
        for (std::uint32_t p = 0; p < physCount; ++p)
            if (!r.u64(f.cppArrayPhysicalLayouts[p].first) || !r.u64(f.cppArrayPhysicalLayouts[p].second))
                return false;
        if (!r.u8(acc) || !r.optStr(f.notImportedReason) || !r.u8(f.pointerLevelQualifiers) ||
            !r.flag(f.atomicStorage) || !r.optU64(f.volatileUnitByteOffset) ||
            !r.optU64(f.volatileUnitBitOffset) || !r.optU64(f.volatileUnitBytes))
            return false;
        f.accessibility = static_cast<ClassMemberAccessibility>(acc);
    }

    if (!r.u32(count)) return false;
    b.staticMethods.resize(count);
    for (std::uint32_t i = 0; i < count; ++i)
    {
        auto& m = b.staticMethods[i];
        std::uint64_t ord = 0;
        std::uint8_t acc = 0;
        if (!r.u64(ord) || !r.str(m.ownerIdentityKey) || !r.str(m.name) || !r.str(m.externalSymbol) ||
            !r.str(m.returnTypeKey) || !r.strVec(m.parameterTypeKeys) || !r.flag(m.dllImport) ||
            !r.flag(m.returnPointeeReadonly) || !r.boolVec(m.parameterPointeeReadonly) ||
            !r.u8Vec(m.objectSizeModes) || !r.flag(m.sharedExternalSymbolVerified) || !r.u8(acc) ||
            !r.strVec(m.cppParameterSpellings) || !r.str(m.cppSignatureSuffix) ||
            !r.str(m.cppDeclarationSpelling) || !r.passKindVec(m.parameterPassKinds) ||
            !r.flag(m.returnsReference) || !r.flag(m.returnsReadonlyReference) ||
            !r.flag(m.constructedResult) || !r.boolVec(m.parameterRvalueReferences) ||
            !r.boolVec(m.parameterPointeeWideCharacter))
            return false;
        m.projectOrdinal = static_cast<std::size_t>(ord);
        m.accessibility = static_cast<ClassMemberAccessibility>(acc);
    }

    if (!r.u32(count)) return false;
    b.staticFields.resize(count);
    for (std::uint32_t i = 0; i < count; ++i)
    {
        auto& f = b.staticFields[i];
        std::uint64_t ord = 0;
        std::uint8_t acc = 0;
        if (!r.u64(ord) || !r.str(f.ownerIdentityKey) || !r.str(f.name) || !r.str(f.externalSymbol) ||
            !r.str(f.typeKey) || !r.flag(f.isConst) || !r.flag(f.isVolatile) || !r.flag(f.dllImport) ||
            !r.flag(f.pointeeReadonly) || !r.u8(acc) || !r.flag(f.threadLocal) ||
            !r.flag(f.tlsOnDemand) || !r.flag(f.referenceStorage) || !r.flag(f.sharedExternalSymbolVerified))
            return false;
        f.projectOrdinal = static_cast<std::size_t>(ord);
        f.accessibility = static_cast<ClassMemberAccessibility>(acc);
    }

    if (r.rem() != 0) return false;
    out = std::move(b);
    return true;
}

class ProjectionRamStore final
{
public:
    static ProjectionRamStore& instance()
    {
        static ProjectionRamStore store;
        return store;
    }

    bool find(const std::string& key, CppMemberProjectionBundle& out)
    {
        std::lock_guard lock(mutex_);
        const auto it = entries_.find(key);
        if (it == entries_.end()) return false;
        out = it->second;
        return true;
    }

    void put(std::string key, CppMemberProjectionBundle bundle)
    {
        std::lock_guard lock(mutex_);
        if (entries_.size() >= 8) entries_.clear();
        entries_.insert_or_assign(std::move(key), std::move(bundle));
    }

private:
    std::mutex mutex_;
    std::unordered_map<std::string, CppMemberProjectionBundle> entries_;
};

std::filesystem::path projectionFilePath(const CppMemberProjectionCacheKey& key)
{
    return key.projectionsDir / ("members-" + key.digestHex.substr(0, 16) + ".nscppproj");
}

bool projectionRamEnabled() noexcept
{
    static const bool enabled = []() -> bool {
#ifdef _WIN32
        char* env = nullptr;
        std::size_t len = 0;
        if (_dupenv_s(&env, &len, "NSC_CPP_RAM_CACHE") == 0 && env != nullptr)
        {
            const std::string_view v(env);
            const bool off = (v == "0" || v == "false" || v == "off" || v == "OFF");
            std::free(env);
            return !off;
        }
#else
        if (const char* env = std::getenv("NSC_CPP_RAM_CACHE"))
        {
            const std::string_view v(env);
            if (v == "0" || v == "false" || v == "off" || v == "OFF") return false;
        }
#endif
        return true;
    }();
    return enabled;
}

bool readBinaryFile(const std::filesystem::path& path, std::vector<std::uint8_t>& out)
{
    out.clear();
    std::ifstream stream(path, std::ios::binary | std::ios::ate);
    if (!stream) return false;
    const auto sz = stream.tellg();
    if (sz < 0) return false;
    out.resize(static_cast<std::size_t>(sz));
    stream.seekg(0, std::ios::beg);
    if (!out.empty() && !stream.read(reinterpret_cast<char*>(out.data()), sz))
    {
        out.clear();
        return false;
    }
    return true;
}
} // namespace

std::optional<CppMemberProjectionCacheKey> CppMemberProjectionCache::computeKey(
    const compilation::ProjectGraph& graph,
    std::span<const interop::CppProjectSessions> sessions,
    const ProjectNameLookup& nameLookup,
    std::uint8_t activeProviderMask)
{
    if (sessions.empty() || activeProviderMask == 0) return std::nullopt;

    std::filesystem::path cppInteropRoot;
    std::vector<std::uint8_t> bytes;
    bytes.reserve(4096);
    pushStr(bytes, "NativeSharp.CppMemberProjectionKey.v1");
    pushStr(bytes, kCompilerReleaseVersion);
    pushU8(bytes, activeProviderMask);

    // 1. Project graph structure (ordinals, names, project files).
    pushU32(bytes, static_cast<std::uint32_t>(graph.projects().size()));
    for (const auto& project : graph.projects())
    {
        pushStr(bytes, pathToUtf8(project.projectFile()));
        pushStr(bytes, project.moduleName());
        pushU32(bytes, static_cast<std::uint32_t>(project.cppLibraryReferences().size()));
    }

    // 2. Full C++ session identities + active specialization digests + NativeSharp mirror layouts.
    pushU32(bytes, static_cast<std::uint32_t>(sessions.size()));
    for (const auto& group : sessions)
    {
        pushStr(bytes, pathToUtf8(group.projectFile));
        pushU32(bytes, static_cast<std::uint32_t>(group.sessions.size()));
        for (const auto& session : group.sessions)
        {
            if (!session) { pushU8(bytes, 0); continue; }
            const auto id = session->cacheIdentity();
            if (!id || id->libraryDir.empty() || id->headersHash.empty())
                return std::nullopt; // Cache disabled or non-persistent session: bypass cleanly.
            if (cppInteropRoot.empty() && id->libraryDir.has_parent_path())
                cppInteropRoot = id->libraryDir.parent_path();
            pushU8(bytes, 1);
            pushStr(bytes, id->compilerRelease);
            pushStr(bytes, id->clangVersion);
            pushStr(bytes, id->abi);
            pushStr(bytes, id->libraryKey);
            pushStr(bytes, id->optionsHash);
            pushStr(bytes, id->headersHash);
            pushStr(bytes, session->activeSpecializationDigest());

            auto layouts = session->nativeStructLayoutsSnapshot();
            std::sort(layouts.begin(), layouts.end(),
                      [](const interop::CppNativeStructLayout& a, const interop::CppNativeStructLayout& b) {
                          if (a.moduleName != b.moduleName) return a.moduleName < b.moduleName;
                          if (a.namespaceSegments != b.namespaceSegments) return a.namespaceSegments < b.namespaceSegments;
                          return a.name < b.name;
                      });
            pushU32(bytes, static_cast<std::uint32_t>(layouts.size()));
            for (const auto& l : layouts)
            {
                pushStr(bytes, l.moduleName);
                pushStrVec(bytes, l.namespaceSegments);
                pushStr(bytes, l.name);
                pushU64(bytes, l.sizeBytes);
                pushU64(bytes, l.alignmentBytes);
                pushU32(bytes, static_cast<std::uint32_t>(l.fieldOffsets.size()));
                for (const auto off : l.fieldOffsets) pushU64(bytes, off);
                pushU32(bytes, static_cast<std::uint32_t>(l.methodSymbols.size()));
                for (const auto& [mName, pCount, mSym] : l.methodSymbols)
                {
                    pushStr(bytes, mName);
                    pushU64(bytes, static_cast<std::uint64_t>(pCount));
                    pushStr(bytes, mSym);
                }
            }
        }
    }
    if (cppInteropRoot.empty()) return std::nullopt;

    // 3. Exact C++ imported type table and named type identities visible to the member providers.
    const auto importedTypes = nameLookup.cppImportedTypes();
    pushU32(bytes, static_cast<std::uint32_t>(importedTypes.size()));
    for (const auto& t : importedTypes)
    {
        pushU64(bytes, t.projectOrdinal);
        pushStr(bytes, t.identity.key());
        pushU8(bytes, static_cast<std::uint8_t>(t.kind));
        pushU8(bytes, static_cast<std::uint8_t>(t.accessibility));
        pushOptStr(bytes, t.clangUsr);
        pushOptStr(bytes, t.reconciledIdentityKey);
        pushOptStr(bytes, t.targetTriple);
        pushBool(bytes, t.isIncomplete);
        pushBool(bytes, t.hasCFlexibleArrayMember);
        pushBool(bytes, t.fromPrecompiledCatalog);
        pushBool(bytes, t.cppIndirectReturn);
        pushBool(bytes, t.cppHasConstructorTemplates);
        pushU8(bytes, static_cast<std::uint8_t>(t.origin));
        pushStr(bytes, t.deferredImportError);
        if (t.objectLayout)
        {
            pushU8(bytes, 1);
            pushU64(bytes, t.objectLayout->sizeBytes);
            pushU64(bytes, t.objectLayout->alignmentBytes);
        }
        else pushU8(bytes, 0);
        if (t.memberAccessLayout)
        {
            pushU8(bytes, 1);
            pushU64(bytes, t.memberAccessLayout->sizeBytes);
            pushU64(bytes, t.memberAccessLayout->alignmentBytes);
        }
        else pushU8(bytes, 0);
        if (t.enumBase)
        {
            pushU8(bytes, 1);
            pushU32(bytes, static_cast<std::uint32_t>(t.enumBase->token));
            pushStr(bytes, t.enumBase->name);
        }
        else pushU8(bytes, 0);
        pushStrVec(bytes, t.cppInterfaceMethods);
        pushStrVec(bytes, t.cppInterfacePureMethods);
        pushStrVec(bytes, t.cppInterfacePureOverloads);
        pushBool(bytes, t.cppInterfaceDestructor);
        pushBool(bytes, t.cppInterfaceDefaultConstructible);
    }

    const auto namedTypes = nameLookup.namedTypes();
    pushU32(bytes, static_cast<std::uint32_t>(namedTypes.size()));
    for (const auto& nt : namedTypes)
    {
        pushU64(bytes, nt.projectOrdinal);
        pushStr(bytes, nt.identity.key());
        pushU8(bytes, static_cast<std::uint8_t>(nt.kind));
        pushBool(bytes, nt.isPrecompiled);
    }

    const auto importedNs = nameLookup.importedNamespaces();
    pushU32(bytes, static_cast<std::uint32_t>(importedNs.size()));
    for (const auto& [projOrd, ns] : importedNs)
    {
        pushU64(bytes, projOrd);
        pushStr(bytes, ns);
    }

    return CppMemberProjectionCacheKey{
        cppInteropRoot / "_projections",
        basic::sha256Hex(basic::sha256(bytes))};
}

bool CppMemberProjectionCache::lookup(const CppMemberProjectionCacheKey& key,
                                      CppMemberProjectionBundle& out)
{
    if (projectionRamEnabled())
    {
        if (ProjectionRamStore::instance().find(key.digestHex, out))
        {
            basic::PhaseCounters::add("cpp.member-projection.ram-hit");
            return true;
        }
    }

    const auto path = projectionFilePath(key);
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec) || ec)
    {
        basic::PhaseCounters::add("cpp.member-projection.miss");
        return false;
    }

    std::vector<std::uint8_t> bytes;
    if (!readBinaryFile(path, bytes) || !deserializeBundle(bytes, key.digestHex, out))
    {
        basic::PhaseCounters::add("cpp.member-projection.fallback");
        basic::PhaseCounters::add("cpp.member-projection.miss");
        return false;
    }

    if (projectionRamEnabled())
        ProjectionRamStore::instance().put(key.digestHex, out);
    basic::PhaseCounters::add("cpp.member-projection.disk-hit");
    return true;
}

void CppMemberProjectionCache::store(const CppMemberProjectionCacheKey& key,
                                     const CppMemberProjectionBundle& bundle)
{
    const auto path = projectionFilePath(key);
    std::error_code ec;
    std::filesystem::create_directories(key.projectionsDir, ec);
    if (ec) return;

    const auto payload = serializeBundle(key.digestHex, bundle);
    const auto ord = gProjTempOrdinal.fetch_add(1, std::memory_order_relaxed);
#ifdef _WIN32
    const auto pid = static_cast<std::uint64_t>(_getpid());
#else
    const auto pid = static_cast<std::uint64_t>(getpid());
#endif
    auto tmpPath = path;
    tmpPath += ".tmp." + std::to_string(pid) + "." + std::to_string(ord);
    {
        std::ofstream stream(tmpPath, std::ios::binary | std::ios::trunc);
        if (!stream) return;
        stream.write(reinterpret_cast<const char*>(payload.data()), static_cast<std::streamsize>(payload.size()));
        stream.flush();
        if (!stream.good())
        {
            stream.close();
            std::filesystem::remove(tmpPath, ec);
            return;
        }
    }
#ifdef _WIN32
    if (!MoveFileExW(tmpPath.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
    {
        std::filesystem::remove(tmpPath, ec);
        return;
    }
#else
    std::filesystem::rename(tmpPath, path, ec);
    if (ec) { std::filesystem::remove(tmpPath, ec); return; }
#endif

    if (projectionRamEnabled())
        ProjectionRamStore::instance().put(key.digestHex, bundle);
    basic::PhaseCounters::add("cpp.member-projection.store");
}
}
